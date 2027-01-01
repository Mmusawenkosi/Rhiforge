// SPDX-License-Identifier: Apache-2.0
// The D3D12 ICommandList implementation. Windows-only (see D3D12Device.hpp).
// HLSL generated from RHI/shaders/internal, one string per entry point.
#include "kInternalBlitMip_vsMain.hpp"
#include "kInternalBlitMip_psMain.hpp"
#include "RHI/Error.hpp"

#include "RHI/d3d12/D3D12CommandList.hpp"
#include "RHI/d3d12/D3D12Device.hpp"
#include "RHI/d3d12/D3D12Shared.hpp"
#include "RHI/Log.hpp"

#include <d3d12.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <cstring>
#include <stdexcept>

namespace rhi::Dx12 {
    using Microsoft::WRL::ComPtr;

    namespace {
        // LoadOp / StoreOp as the D3D12_CLEAR_FLAG + render-pass emulation needs. D3D12 has no
        // loadOp — a Clear happens at pass open, a Load is "do nothing", a DontCare clears
        // (the cheap valid behavior).
        bool NeedsClear(LoadOp op) { return op != LoadOp::Load; }
    }

    D3D12CommandList::D3D12CommandList(D3D12Device& device, QueueType queue) : m_device(device) {
        // The queue type matters only here: it picks the allocator / list type (the async compute
        // queue, when present, gets COMPUTE lists — the member itself is not kept, the submit
        // side always executes through the device's queues).
        auto& impl = device.Impl();
        ComPtr<ID3D12CommandAllocator> allocator;
        const D3D12_COMMAND_LIST_TYPE type = queue == QueueType::AsyncCompute && impl.computeQueue ? D3D12_COMMAND_LIST_TYPE_COMPUTE : D3D12_COMMAND_LIST_TYPE_DIRECT;
        if (FAILED(impl.device->CreateCommandAllocator(type, IID_PPV_ARGS(&allocator))))
            throw rhi::Error(rhi::ErrorCode::DeviceCreationFailed, "D3D12: CreateCommandAllocator failed");
        if (FAILED(impl.device->CreateCommandList(0, type, allocator.Get(), nullptr, IID_PPV_ARGS(&m_list))))
            throw rhi::Error(rhi::ErrorCode::DeviceCreationFailed, "D3D12: CreateCommandList failed");
        m_compute = type == D3D12_COMMAND_LIST_TYPE_COMPUTE;
        m_allocator = allocator.Detach(); // fresh lists start OPEN in D3D12; Close it (EnsureOpen re-opens)
        m_list->Close();
        m_allocators.push_back({m_allocator});
        std::lock_guard lock(impl.listAllocatorsMutex);
        impl.listAllocators.push_back(ComPtr<ID3D12CommandAllocator>(m_allocator));
    }

    D3D12CommandList::~D3D12CommandList() {
        if (m_open) --m_device.Impl().openLists;
        if (m_list) m_list->Release();
        for (const PooledAllocator& pooled : m_allocators) pooled.allocator->Release();
    }

    void D3D12CommandList::EnsureOpen() {
        if (m_open) return;
        const auto idle = [](const PooledAllocator& p) {
            return !p.fence || static_cast<ID3D12Fence*>(p.fence)->GetCompletedValue() >= p.value;
        };
        if (!idle(m_allocators[m_current])) {
            size_t i = 0;
            while (i < m_allocators.size() && !idle(m_allocators[i])) ++i;
            if (i == m_allocators.size()) { // grows to about the number of frames in flight
                auto& impl = m_device.Impl();
                ComPtr<ID3D12CommandAllocator> made;
                if (FAILED(impl.device->CreateCommandAllocator(m_compute ? D3D12_COMMAND_LIST_TYPE_COMPUTE : D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                               IID_PPV_ARGS(&made))))
                    throw rhi::Error(rhi::ErrorCode::OutOfMemory, "D3D12: CreateCommandAllocator failed");
                std::lock_guard lock(impl.listAllocatorsMutex);
                impl.listAllocators.push_back(made);
                m_allocators.push_back({made.Detach()});
            }
            m_current = i;
            m_allocator = m_allocators[i].allocator;
        }
        m_allocator->Reset();
        m_list->Reset(m_allocator, nullptr);
        // A command list starts with NO descriptor heap bound, and every root descriptor table (the
        // textures, via SetBindGroup / the blit) indexes the frame slot's shader-visible CBV/SRV/UAV
        // heap. Without SetDescriptorHeaps the GPU reads garbage descriptors: the Intel driver removes
        // the device (DXGI_ERROR_INVALID_CALL) on the first draw - the blank window.
        {
            auto& impl = m_device.Impl();
            ID3D12DescriptorHeap* heaps[] = {impl.frameHeaps[impl.currentSlot].Get(), impl.samplerHeap.Get()};
            m_list->SetDescriptorHeaps(2, heaps);
        }
        // A fresh list has no root signature, root arguments or vertex buffers: forget last frame's.
        m_pipeline = {};
        m_boundGroups = {};
        m_vertexBound = {};
        m_indexBound = false;
        m_states.Reset(); // a recording that was never submitted changes nothing
        m_bufferStates.Reset();
        m_computeActive = false;
        m_usesUav = false;
        m_timestamps.clear();
        m_open = true;
        ++m_device.Impl().openLists;
        m_hasWork = true;
    }

    void D3D12CommandList::TransitionTexture(TextureHandle texture, uint32_t targetState) {
        auto* rec = m_device.Texture(texture);
        if (!rec) return;
        const std::optional<uint32_t> before = m_states.Require(texture, targetState);
        if (!before) return;
        D3D12_RESOURCE_BARRIER barrier{};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition.pResource = static_cast<ID3D12Resource*>(rec->resource);
        barrier.Transition.StateBefore = static_cast<D3D12_RESOURCE_STATES>(*before);
        barrier.Transition.StateAfter = static_cast<D3D12_RESOURCE_STATES>(targetState);
        barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        m_list->ResourceBarrier(1, &barrier);
    }

    void D3D12CommandList::BeginRenderPass(const RenderPassDesc& desc) {
        if (m_compute) { RHI_LOG_ERROR("D3D12: BeginRenderPass on a compute-queue list"); return; }
        EnsureOpen();
        m_pass = RenderPassState{};
        m_pass.colorCount = desc.colorCount;
        m_pass.depth = desc.depth.target;
        m_pass.clearDepth = desc.depth.clearDepth;
        m_pass.clearStencil = desc.depth.clearStencil;
        m_pass.depthLoad = static_cast<uint32_t>(desc.depth.load);
        m_pass.baseLayer = desc.depth.baseLayer;

        for (uint32_t i = 0; i < desc.colorCount; ++i) {
            m_pass.colors[i] = desc.colors[i].target;
            m_pass.clearColors[i] = desc.colors[i].clear;
            TransitionTexture(desc.colors[i].target, kStateRenderTarget);
        }
        if (desc.depth.target.IsValid()) TransitionTexture(desc.depth.target, kStateDepthWrite);

        // Bind the targets (heap offsets recorded at texture creation) and run the clears.
        D3D12_CPU_DESCRIPTOR_HANDLE rtvs[kMaxColorAttachments];
        D3D12_CPU_DESCRIPTOR_HANDLE rtvBase = m_device.Impl().rtvHeap->GetCPUDescriptorHandleForHeapStart();
        for (uint32_t i = 0; i < desc.colorCount; ++i) {
            auto* rec = m_device.Texture(desc.colors[i].target);
            if (!rec) continue;
            rtvs[i] = rtvBase;
            rtvs[i].ptr += static_cast<SIZE_T>(rec->rtvOffset);
        }
        D3D12_CPU_DESCRIPTOR_HANDLE dsv{};
        if (desc.depth.target.IsValid()) {
            auto* depth = m_device.Texture(desc.depth.target);
            dsv = m_device.Impl().dsvHeap->GetCPUDescriptorHandleForHeapStart();
            dsv.ptr += static_cast<SIZE_T>(depth ? depth->dsvOffset : 0);
        }
        m_list->OMSetRenderTargets(desc.colorCount, desc.colorCount ? rtvs : nullptr, FALSE, desc.depth.target.IsValid() ? &dsv : nullptr);

        for (uint32_t i = 0; i < desc.colorCount; ++i) {
            auto* rec = m_device.Texture(desc.colors[i].target);
            if (!rec) continue;
            if (NeedsClear(desc.colors[i].load)) m_list->ClearRenderTargetView(rtvs[i], desc.colors[i].clear.data(), 0, nullptr);
        }
        if (desc.depth.target.IsValid()) {
            auto* depthRec = m_device.Texture(desc.depth.target);
            const D3D12_CLEAR_FLAGS flags = static_cast<D3D12_CLEAR_FLAGS>(
                (NeedsClear(desc.depth.load) ? D3D12_CLEAR_FLAG_DEPTH : 0) |
                (depthRec && rhi::HasStencil(depthRec->format) && NeedsClear(desc.depth.load) ? D3D12_CLEAR_FLAG_STENCIL : 0));
            if (flags != 0) m_list->ClearDepthStencilView(dsv, flags, desc.depth.clearDepth, desc.depth.clearStencil, 0, nullptr);
        }
        // RHI contract (CommandList.hpp): a pass starts with a full-target viewport + scissor.
        // D3D12 has none by default, so draws were silently discarded until something set them.
        TextureHandle sized = desc.colorCount ? desc.colors[0].target : desc.depth.target;
        if (const auto* rec = m_device.Texture(sized)) {
            SetViewport({0.0f, 0.0f, static_cast<float>(rec->width), static_cast<float>(rec->height), 0.0f, 1.0f});
            SetScissor({0, 0, rec->width, rec->height});
        }
        m_resolveColors = {};
        for (uint32_t i = 0; i < desc.colorCount; ++i) m_resolveColors[i] = desc.colors[i].resolveTarget;
        m_resolveDepth = desc.depth.target.IsValid() ? desc.depth.resolveTarget : TextureHandle{};
        m_pass.open = true;
    }

    void D3D12CommandList::EndRenderPass() {
        if (!m_pass.open) return;
        ResolvePassTargets();
        // After the pass the targets become sampleable + copyable (the Vulkan convention the
        // renderer relies on: a rendered-to texture can be sampled by the next pass).
        // The swapchain's PRESENT transition is the swapchain's business (Present()).
        for (uint32_t i = 0; i < m_pass.colorCount; ++i)
            TransitionTexture(m_pass.colors[i], kStatePixelShaderResource | kStateCopySource);
        if (m_pass.depth.IsValid())
            TransitionTexture(m_pass.depth, static_cast<uint32_t>(D3D12_RESOURCE_STATE_DEPTH_READ));
        m_pass.open = false;
    }

    void D3D12CommandList::ResolvePassTargets() {
        for (uint32_t i = 0; i < m_pass.colorCount; ++i) {
            auto* source = m_device.Texture(m_pass.colors[i]);
            auto* target = m_device.Texture(m_resolveColors[i]);
            if (!source || !target) continue;
            TransitionTexture(m_pass.colors[i], static_cast<uint32_t>(D3D12_RESOURCE_STATE_RESOLVE_SOURCE));
            TransitionTexture(m_resolveColors[i], static_cast<uint32_t>(D3D12_RESOURCE_STATE_RESOLVE_DEST));
            m_list->ResolveSubresource(static_cast<ID3D12Resource*>(target->resource), 0, static_cast<ID3D12Resource*>(source->resource), 0,
                                       static_cast<DXGI_FORMAT>(ToDxgiFormat(target->format)));
            TransitionTexture(m_resolveColors[i], kStatePixelShaderResource | kStateCopySource);
        }

        auto* source = m_device.Texture(m_pass.depth);
        auto* target = m_device.Texture(m_resolveDepth);
        if (!source || !target) return;
        auto& impl = m_device.Impl();
        auto* pipeline = impl.EnsureDepthResolvePipeline(static_cast<uint32_t>(ToDxgiFormat(target->format)));
        if (!pipeline) return;
        const std::optional<uint32_t> frameSlot = impl.AllocateFrameDescriptor();
        if (!frameSlot) return;
        TransitionTexture(m_pass.depth, kStatePixelShaderResource);
        TransitionTexture(m_resolveDepth, kStateDepthWrite);

        D3D12_CPU_DESCRIPTOR_HANDLE from = impl.stagingHeap->GetCPUDescriptorHandleForHeapStart();
        from.ptr += static_cast<SIZE_T>(source->srvOffset);
        const uint64_t slot = uint64_t(*frameSlot) * impl.descriptorSizeCbvSrvUav;
        D3D12_CPU_DESCRIPTOR_HANDLE to = impl.frameHeaps[impl.currentSlot]->GetCPUDescriptorHandleForHeapStart();
        to.ptr += static_cast<SIZE_T>(slot);
        impl.device->CopyDescriptorsSimple(1, to, from, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        D3D12_GPU_DESCRIPTOR_HANDLE table = impl.frameHeaps[impl.currentSlot]->GetGPUDescriptorHandleForHeapStart();
        table.ptr += slot;

        D3D12_CPU_DESCRIPTOR_HANDLE dsv = impl.dsvHeap->GetCPUDescriptorHandleForHeapStart();
        dsv.ptr += static_cast<SIZE_T>(target->dsvOffset);
        m_list->OMSetRenderTargets(0, nullptr, FALSE, &dsv);
        m_list->SetPipelineState(static_cast<ID3D12PipelineState*>(pipeline->pso));
        m_list->SetGraphicsRootSignature(static_cast<ID3D12RootSignature*>(pipeline->rootSignature));
        m_list->SetGraphicsRootDescriptorTable(0, table);
        m_list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        SetViewport({0.0f, 0.0f, static_cast<float>(target->width), static_cast<float>(target->height), 0.0f, 1.0f});
        SetScissor({0, 0, target->width, target->height});
        m_list->DrawInstanced(3, 1, 0, 0);
        TransitionTexture(m_resolveDepth, static_cast<uint32_t>(D3D12_RESOURCE_STATE_DEPTH_READ));
        m_pipeline = {};
    }

    void D3D12CommandList::TransitionBuffer(BufferHandle buffer, uint32_t state) {
        auto* rec = m_device.Buffer(buffer);
        if (!rec || !rec->tracked) return; // plain buffers are promoted from / decay to COMMON by themselves
        const std::optional<uint32_t> before = m_bufferStates.Require(buffer, state);
        if (!before) return;
        D3D12_RESOURCE_BARRIER barrier{};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition.pResource = static_cast<ID3D12Resource*>(rec->resource);
        barrier.Transition.StateBefore = static_cast<D3D12_RESOURCE_STATES>(*before);
        barrier.Transition.StateAfter = static_cast<D3D12_RESOURCE_STATES>(state);
        barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        m_list->ResourceBarrier(1, &barrier);
    }

    void D3D12CommandList::RootCbv(uint32_t i, uint64_t a) { if (m_computeActive) m_list->SetComputeRootConstantBufferView(i, a); else m_list->SetGraphicsRootConstantBufferView(i, a); }
    void D3D12CommandList::RootSrv(uint32_t i, uint64_t a) { if (m_computeActive) m_list->SetComputeRootShaderResourceView(i, a); else m_list->SetGraphicsRootShaderResourceView(i, a); }
    void D3D12CommandList::RootUav(uint32_t i, uint64_t a) { if (m_computeActive) m_list->SetComputeRootUnorderedAccessView(i, a); }
    void D3D12CommandList::RootTable(uint32_t i, uint64_t ptr) { const D3D12_GPU_DESCRIPTOR_HANDLE h{ptr}; if (m_computeActive) m_list->SetComputeRootDescriptorTable(i, h); else m_list->SetGraphicsRootDescriptorTable(i, h); }
    void D3D12CommandList::RootConstants(uint32_t i, uint32_t words, const void* data) { if (m_computeActive) m_list->SetComputeRoot32BitConstants(i, words, data, 0); else m_list->SetGraphicsRoot32BitConstants(i, words, data, 0); }

    D3D12CommandList::ActiveBinding D3D12CommandList::ActiveBindings() const {
        auto& impl = m_device.Impl();
        ActiveBinding active;
        if (m_computeActive) {
            if (const auto it = impl.computeParamMaps.find(m_computePipeline.value); it != impl.computeParamMaps.end()) {
                active.map = &it->second;
                active.sets = &impl.computeSetLayouts.at(m_computePipeline.value);
                active.layout = impl.computeLayouts.at(m_computePipeline.value);
            }
        } else if (m_device.Pipeline(m_pipeline)) {
            if (const auto it = impl.pipelineParamMaps.find(m_pipeline.value); it != impl.pipelineParamMaps.end()) {
                active.map = &it->second;
                active.sets = &impl.pipelineSetLayouts.at(m_pipeline.value);
                active.layout = impl.pipelineLayouts.at(m_pipeline.value);
            }
        }
        return active;
    }

    void D3D12CommandList::SetPipeline(PipelineHandle pipeline) {
        EnsureOpen();
        if (m_compute) { RHI_LOG_ERROR("D3D12: SetPipeline on a compute-queue list"); return; }
        m_computeActive = false;
        auto* rec = m_device.Pipeline(pipeline);
        if (!rec) return;
        m_list->SetPipelineState(static_cast<ID3D12PipelineState*>(rec->pso));
        m_list->SetGraphicsRootSignature(static_cast<ID3D12RootSignature*>(rec->rootSignature));
        m_list->IASetPrimitiveTopology(static_cast<D3D12_PRIMITIVE_TOPOLOGY>(ToD3D12Topology(rec->topology)));
        m_pipeline = pipeline;
        m_layout = {};
        // SetGraphicsRootSignature drops every root argument. The RHI lets a group be bound before
        // the pipeline and keeps it across pipeline changes (as Vulkan / WebGPU do), so re-apply.
        for (uint32_t set = 0; set < m_boundGroups.size(); ++set) ApplyBindGroup(set);
        // Buffers bound before this pipeline did not know their stride yet.
        const auto& strides = m_device.Impl().pipelineVertexStrides[m_pipeline.value];
        for (uint32_t slot = 0; slot < kMaxVertexBuffers && slot < strides.size(); ++slot) {
            if (!m_vertexBound[slot]) continue;
            m_vertexViews[slot].strideInBytes = strides[slot];
            m_list->IASetVertexBuffers(slot, 1, reinterpret_cast<const D3D12_VERTEX_BUFFER_VIEW*>(&m_vertexViews[slot]));
        }
    }

    void D3D12CommandList::SetBindGroup(uint32_t set, BindGroupHandle group, std::span<const uint32_t> dynamicOffsets) {
        EnsureOpen();
        if (set >= m_boundGroups.size()) return;
        m_boundGroups[set].group = group;
        m_boundGroups[set].dynamicOffsets.assign(dynamicOffsets.begin(), dynamicOffsets.end());
        ApplyBindGroup(set);
    }

    void D3D12CommandList::ApplyBindGroup(uint32_t set) {
        const BindGroupHandle group = m_boundGroups[set].group;
        const std::vector<uint32_t>& dynamicOffsets = m_boundGroups[set].dynamicOffsets;
        auto* groupRec = m_device.BindGroup(group);
        auto* layoutRec = groupRec ? m_device.BindLayout(groupRec->layout) : nullptr;
        if (!groupRec || !layoutRec) return;
        const ActiveBinding active = ActiveBindings();
        if (!active.map) return;
        auto& impl = m_device.Impl();

        // Per-frame shader-visible descriptor allocation + descriptor copies. The parameter map
        // (binding → root param) rides the device's pipeline side storage; the map's order is the
        // pipeline layout's (set, binding) order EXCLUDING static samplers (they became signature
        // statics at pipeline creation) — the same exclusion this walk applies.
        const auto& paramMap = *active.map;
        const auto& sets = *active.sets;
        // Layout identity FIRST: the parameter map is positional, so a bind group made for
        // another pipeline's layout resolves to the WRONG root parameter here - potentially a
        // wrong KIND (a CBV write where this signature declares a descriptor table). The
        // validation layer blocks that combination at draw time, but this backend must stay
        // safe without it (release builds run unvalidated): skip the bind instead of writing
        // illegal root arguments (the device-hung old Intel drivers report on the submit).
        if (set >= sets.size() || sets[set] != groupRec->layout) return;
        uint32_t dynamicIndex = 0;
        for (const BindingDesc& binding : layoutRec->bindings) {
            const BindGroupEntry* entry = nullptr;
            for (const auto& e : groupRec->entries) if (e.binding == binding.binding) { entry = &e; break; }
            // Positional resolution: the Nth non-static root parameter across the layout's sets.
            size_t paramPos = 0;
            for (uint32_t s = 0; s < set && s < sets.size(); ++s) {
                auto* prior = m_device.BindLayout(sets[s]);
                if (!prior) continue;
                for (const BindingDesc& b : prior->bindings)
                    if (!(b.type == BindingType::Sampler && b.staticSampler.IsValid())) ++paramPos;
            }
            bool found = false;
            if (auto* current = m_device.BindLayout(groupRec->layout)) {
                for (const BindingDesc& b : current->bindings) {
                    if (b.type == BindingType::Sampler && b.staticSampler.IsValid()) continue;
                    ++paramPos;
                    if (b.binding == binding.binding) { found = true; break; }
                }
            }
            // paramPos counts up to and including this binding, so its map index is one less.
            if (!found || paramPos == 0 || paramPos > paramMap.size()) continue;
            const RootParam matched = paramMap[paramPos - 1];

            auto* bufferRec = entry ? m_device.Buffer(entry->buffer) : nullptr;
            switch (matched.kind) {
                case RootParam::Kind::Cbv: {
                    if (!bufferRec || !bufferRec->gpuAddress) break;
                    const uint64_t offset = entry->offset + (binding.dynamicOffset && dynamicIndex < dynamicOffsets.size()
                                                                  ? dynamicOffsets[dynamicIndex++] : 0);
                    TransitionBuffer(entry->buffer, static_cast<uint32_t>(D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER));
                    RootCbv(matched.paramIndex, bufferRec->gpuAddress + offset);
                    break;
                }
                case RootParam::Kind::Srv: {
                    if (!bufferRec || !bufferRec->gpuAddress) break;
                    const uint64_t offset = entry->offset + (binding.dynamicOffset && dynamicIndex < dynamicOffsets.size()
                                                                  ? dynamicOffsets[dynamicIndex++] : 0);
                    TransitionBuffer(entry->buffer, m_compute ? static_cast<uint32_t>(D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)
                                                              : static_cast<uint32_t>(D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE));
                    RootSrv(matched.paramIndex, bufferRec->gpuAddress + offset);
                    break;
                }
                case RootParam::Kind::Uav: {
                    if (!bufferRec || !bufferRec->gpuAddress || !m_computeActive) break;
                    const uint64_t offset = entry->offset + (binding.dynamicOffset && dynamicIndex < dynamicOffsets.size()
                                                                  ? dynamicOffsets[dynamicIndex++] : 0);
                    TransitionBuffer(entry->buffer, static_cast<uint32_t>(D3D12_RESOURCE_STATE_UNORDERED_ACCESS));
                    RootUav(matched.paramIndex, bufferRec->gpuAddress + offset);
                    m_usesUav = true;
                    break;
                }
                case RootParam::Kind::Table: {
                    if (binding.type == BindingType::Sampler) {
                        // Sampler tables point into the sampler heap, never the CBV/SRV/UAV ring.
                        auto* sampler = entry ? m_device.Sampler(entry->sampler) : nullptr;
                        if (!sampler) break;
                        D3D12_GPU_DESCRIPTOR_HANDLE gpu = impl.samplerHeap->GetGPUDescriptorHandleForHeapStart();
                        gpu.ptr += static_cast<UINT64>(sampler->heapIndex) * impl.descriptorSizeSampler;
                        RootTable(matched.paramIndex, gpu.ptr);
                        break;
                    }
                    if (binding.type == BindingType::StorageTexture) {
                        // Write-only image: a compute dispatch writes it through a UAV of the chosen mip.
                        if (!entry || !m_computeActive) break;
                        auto* storage = m_device.Texture(entry->texture);
                        if (!storage || !storage->uavOffset || entry->mipLevel >= storage->mipLevels) break;
                        const std::optional<uint32_t> slot = impl.AllocateFrameDescriptor();
                        if (!slot) break;
                        TransitionTexture(entry->texture, static_cast<uint32_t>(D3D12_RESOURCE_STATE_UNORDERED_ACCESS));
                        D3D12_CPU_DESCRIPTOR_HANDLE from = impl.stagingHeap->GetCPUDescriptorHandleForHeapStart();
                        from.ptr += static_cast<SIZE_T>(storage->uavOffset + uint64_t(entry->mipLevel) * impl.descriptorSizeCbvSrvUav);
                        D3D12_CPU_DESCRIPTOR_HANDLE to = impl.frameHeaps[impl.currentSlot]->GetCPUDescriptorHandleForHeapStart();
                        to.ptr += static_cast<SIZE_T>(*slot) * impl.descriptorSizeCbvSrvUav;
                        impl.device->CopyDescriptorsSimple(1, to, from, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
                        D3D12_GPU_DESCRIPTOR_HANDLE table = impl.frameHeaps[impl.currentSlot]->GetGPUDescriptorHandleForHeapStart();
                        table.ptr += uint64_t(*slot) * impl.descriptorSizeCbvSrvUav;
                        RootTable(matched.paramIndex, table.ptr);
                        m_usesUav = true; // the UAV barrier after each dispatch covers textures too
                        break;
                    }
                    const std::optional<uint32_t> slot = impl.AllocateFrameDescriptor(binding.count);
                    if (!slot) break;
                    for (uint32_t element = 0; element < binding.count; ++element) {
                        const BindGroupEntry* arrayEntry = nullptr;
                        for (const BindGroupEntry& candidate : groupRec->entries) {
                            if (candidate.binding == binding.binding && candidate.arrayElement == element) {
                                arrayEntry = &candidate;
                                break;
                            }
                        }
                        TextureRec* tex = arrayEntry ? m_device.Texture(arrayEntry->texture) : nullptr;
                        D3D12_CPU_DESCRIPTOR_HANDLE dst = impl.frameHeaps[impl.currentSlot]->GetCPUDescriptorHandleForHeapStart();
                        dst.ptr += static_cast<SIZE_T>(*slot + element) * impl.descriptorSizeCbvSrvUav;
                        if (!tex || !tex->srvOffset) {
                            if (arrayEntry) {
                                static std::atomic<uint32_t> warned{0};
                                if (warned.fetch_add(1, std::memory_order_relaxed) < 8)
                                    RHI_LOG_WARN("D3D12: bind group '{}' binding {} element {} names an unavailable texture",
                                                 groupRec->name, binding.binding, element);
                            }
                            D3D12_SHADER_RESOURCE_VIEW_DESC nullView{};
                            nullView.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
                            nullView.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
                            nullView.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
                            nullView.Texture2D.MipLevels = 1;
                            impl.device->CreateShaderResourceView(nullptr, &nullView, dst);
                            continue;
                        }
                        // A texture must be in a shader-readable state before it is sampled.
                        const uint32_t sampled = m_compute ? static_cast<uint32_t>(D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)
                                                           : kStatePixelShaderResource;
                        const uint32_t wanted = IsDepthFormat(tex->format) && !m_compute
                            ? (kStatePixelShaderResource | static_cast<uint32_t>(D3D12_RESOURCE_STATE_DEPTH_READ))
                            : sampled;
                        const std::optional<uint32_t> now = m_states.Current(arrayEntry->texture);
                        if (!now || ((*now & wanted) != wanted && *now != kStateRenderTarget && *now != kStateDepthWrite))
                            TransitionTexture(arrayEntry->texture, wanted);
                        D3D12_CPU_DESCRIPTOR_HANDLE src = impl.stagingHeap->GetCPUDescriptorHandleForHeapStart();
                        src.ptr += static_cast<SIZE_T>(tex->srvOffset);
                        impl.device->CopyDescriptorsSimple(1, dst, src, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
                    }
                    D3D12_GPU_DESCRIPTOR_HANDLE gpu = impl.frameHeaps[impl.currentSlot]->GetGPUDescriptorHandleForHeapStart();
                    gpu.ptr += uint64_t(*slot) * impl.descriptorSizeCbvSrvUav;
                    RootTable(matched.paramIndex, gpu.ptr);
                    break;
                }
                default: break;
            }
        }
    }

    void D3D12CommandList::SetVertexBuffer(uint32_t slot, BufferHandle buffer, uint64_t offset) {
        EnsureOpen();
        auto* rec = m_device.Buffer(buffer);
        if (!rec || slot >= kMaxVertexBuffers) return;
        TransitionBuffer(buffer, static_cast<uint32_t>(D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER));
        m_vertexViews[slot] = {rec->gpuAddress + offset, static_cast<uint32_t>(rec->size - offset), 0};
        m_vertexBound[slot] = true;
        // The stride comes from the pipeline's input layout; IASetVertexBuffers needs it here —
        // D3D12 binds views at draw time, so store and flush at SetPipeline / Draw.
        auto* pipeline = m_device.Pipeline(m_pipeline);
        if (pipeline && m_device.Impl().pipelineVertexStrides.contains(m_pipeline.value)) {
            const auto& strides = m_device.Impl().pipelineVertexStrides[m_pipeline.value];
            if (slot < strides.size()) m_vertexViews[slot].strideInBytes = strides[slot];
        }
        D3D12_VERTEX_BUFFER_VIEW views[kMaxVertexBuffers];
        UINT count = 0;
        for (uint32_t i = 0; i < kMaxVertexBuffers; ++i) {
            if (!m_vertexBound[i]) continue;
            views[count++] = *reinterpret_cast<D3D12_VERTEX_BUFFER_VIEW*>(&m_vertexViews[i]);
        }
        m_list->IASetVertexBuffers(0, count, views);
    }

    void D3D12CommandList::SetIndexBuffer(BufferHandle buffer, IndexType type, uint64_t offset) {
        EnsureOpen();
        auto* rec = m_device.Buffer(buffer);
        if (!rec) return;
        TransitionBuffer(buffer, static_cast<uint32_t>(D3D12_RESOURCE_STATE_INDEX_BUFFER));
        m_indexView = {rec->gpuAddress + offset, static_cast<uint32_t>(rec->size - offset),
                       static_cast<uint32_t>(type == IndexType::UInt32 ? DXGI_FORMAT_R32_UINT : DXGI_FORMAT_R16_UINT)};
        m_indexBound = true;
        m_list->IASetIndexBuffer(reinterpret_cast<D3D12_INDEX_BUFFER_VIEW*>(&m_indexView));
    }

    void D3D12CommandList::SetViewport(const Viewport& viewport) {
        EnsureOpen();
        D3D12_VIEWPORT vp{viewport.x, viewport.y, viewport.width, viewport.height, viewport.minDepth, viewport.maxDepth};
        m_list->RSSetViewports(1, &vp);
    }

    void D3D12CommandList::SetScissor(const Rect2D& rect) {
        EnsureOpen();
        D3D12_RECT scissor{rect.x, rect.y, static_cast<LONG>(rect.x + static_cast<int32_t>(rect.width)), static_cast<LONG>(rect.y + static_cast<int32_t>(rect.height))};
        m_list->RSSetScissorRects(1, &scissor);
    }

    void D3D12CommandList::SetStencilReference(uint32_t reference) {
        EnsureOpen();
        m_list->OMSetStencilRef(reference);
    }

    void D3D12CommandList::Draw(uint32_t vertexCount, uint32_t instanceCount, uint32_t firstVertex, uint32_t firstInstance) {
        EnsureOpen();
        m_list->DrawInstanced(vertexCount, instanceCount, firstVertex, firstInstance);
    }

    void D3D12CommandList::DrawIndexed(uint32_t indexCount, uint32_t instanceCount, uint32_t firstIndex, int32_t baseVertex, uint32_t firstInstance) {
        EnsureOpen();
        m_list->DrawIndexedInstanced(indexCount, instanceCount, firstIndex, baseVertex, firstInstance);
    }

    void D3D12CommandList::DrawIndirect(BufferHandle argsBuffer, uint64_t offset) {
        EnsureOpen();
        auto* rec = m_device.Buffer(argsBuffer);
        if (!rec) return;
        TransitionBuffer(argsBuffer, static_cast<uint32_t>(D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT));
        m_list->ExecuteIndirect(m_device.Impl().signatures.draw.Get(), 1, static_cast<ID3D12Resource*>(rec->resource), offset, nullptr, 0);
    }

    void D3D12CommandList::DrawIndexedIndirect(BufferHandle argsBuffer, uint64_t offset) {
        EnsureOpen();
        auto* rec = m_device.Buffer(argsBuffer);
        if (!rec) return;
        TransitionBuffer(argsBuffer, static_cast<uint32_t>(D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT));
        m_list->ExecuteIndirect(m_device.Impl().signatures.drawIndexed.Get(), 1, static_cast<ID3D12Resource*>(rec->resource), offset, nullptr, 0);
    }

    void D3D12CommandList::DrawIndexedIndirectCount(BufferHandle argsBuffer, BufferHandle countBuffer,
                                                    uint32_t maxDraws, uint64_t argsOffset, uint64_t countOffset) {
        EnsureOpen();
        auto* args = m_device.Buffer(argsBuffer);
        auto* count = m_device.Buffer(countBuffer);
        if (!args || !count) return;
        TransitionBuffer(argsBuffer, static_cast<uint32_t>(D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT));
        TransitionBuffer(countBuffer, static_cast<uint32_t>(D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT));
        m_list->ExecuteIndirect(m_device.Impl().signatures.drawIndexed.Get(), maxDraws,
                                static_cast<ID3D12Resource*>(args->resource), argsOffset,
                                static_cast<ID3D12Resource*>(count->resource), countOffset);
    }

    void D3D12CommandList::BeginComputePass(const char* name) {
        EnsureOpen();
        (void)name;
        m_pass.computeOpen = true;
    }

    void D3D12CommandList::EndComputePass() {
        m_pass.computeOpen = false;
    }

    void D3D12CommandList::SetComputePipeline(ComputePipelineHandle pipeline) {
        EnsureOpen();
        auto* rec = m_device.ComputePipeline(pipeline);
        if (!rec) return;
        m_list->SetPipelineState(static_cast<ID3D12PipelineState*>(rec->pso));
        if (rec->rootSignature) m_list->SetComputeRootSignature(static_cast<ID3D12RootSignature*>(rec->rootSignature));
        m_computePipeline = pipeline;
        m_computeActive = true;
        // SetComputeRootSignature drops every root argument: re-apply the remembered groups.
        for (uint32_t set = 0; set < m_boundGroups.size(); ++set) ApplyBindGroup(set);
    }

    // The group counts come from a buffer a previous dispatch may have written: TransitionBuffer
    // moves a tracked (UAV) buffer to INDIRECT_ARGUMENT first, which also orders the two dispatches.
    void D3D12CommandList::DispatchIndirect(BufferHandle argsBuffer, uint64_t offset) {
        EnsureOpen();
        auto* rec = m_device.Buffer(argsBuffer);
        if (!rec || !m_device.Impl().signatures.dispatch) return;
        TransitionBuffer(argsBuffer, static_cast<uint32_t>(D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT));
        m_list->ExecuteIndirect(m_device.Impl().signatures.dispatch.Get(), 1, static_cast<ID3D12Resource*>(rec->resource), offset, nullptr, 0);
        if (m_usesUav) {
            D3D12_RESOURCE_BARRIER barrier{};
            barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
            barrier.UAV.pResource = nullptr;
            m_list->ResourceBarrier(1, &barrier);
        }
    }

    void D3D12CommandList::Dispatch(uint32_t x, uint32_t y, uint32_t z) {
        EnsureOpen();
        m_list->Dispatch(x, y, z);
        if (m_usesUav) { // a later dispatch may read what this one wrote
            D3D12_RESOURCE_BARRIER barrier{};
            barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
            barrier.UAV.pResource = nullptr; // all UAVs
            m_list->ResourceBarrier(1, &barrier);
        }
    }

    void D3D12CommandList::CopyTextureToTexture(const TextureCopyRegion& region) {
        EnsureOpen();
        auto* src = m_device.Texture(region.src);
        auto* dst = m_device.Texture(region.dst);
        if (!src || !dst) return;
        TransitionTexture(region.src, kStateCopySource);
        TransitionTexture(region.dst, kStateCopyDest);
        const uint32_t width = region.width ? region.width : (region.srcMip < src->mipLevels ? src->width >> region.srcMip : src->width);
        const uint32_t height = region.height ? region.height : (region.srcMip < src->mipLevels ? src->height >> region.srcMip : src->height);
        // The copy location's payload is a UNION (PlacedFootprint | SubresourceIndex): field-by-field
        // assignment picks the SubresourceIndex arm (a braced {mip} would try the footprint arm).
        D3D12_TEXTURE_COPY_LOCATION srcLoc{};
        srcLoc.pResource = static_cast<ID3D12Resource*>(src->resource);
        srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        srcLoc.SubresourceIndex = region.srcMip;
        D3D12_TEXTURE_COPY_LOCATION dstLoc{};
        dstLoc.pResource = static_cast<ID3D12Resource*>(dst->resource);
        dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        dstLoc.SubresourceIndex = region.dstMip;
        D3D12_BOX box{region.srcX, region.srcY, 0, region.srcX + width, region.srcY + height, 1};
        m_list->CopyTextureRegion(&dstLoc, region.dstX, region.dstY, 0, &srcLoc, &box);
    }

    void D3D12CommandList::CopyBuffer(BufferHandle src, BufferHandle dst, uint64_t size, uint64_t srcOffset, uint64_t dstOffset) {
        EnsureOpen();
        auto* s = m_device.Buffer(src);
        auto* d = m_device.Buffer(dst);
        if (!s || !d) return;
        TransitionBuffer(src, static_cast<uint32_t>(D3D12_RESOURCE_STATE_COPY_SOURCE));
        TransitionBuffer(dst, static_cast<uint32_t>(D3D12_RESOURCE_STATE_COPY_DEST));
        m_list->CopyBufferRegion(static_cast<ID3D12Resource*>(d->resource), dstOffset, static_cast<ID3D12Resource*>(s->resource), srcOffset, size);
        // A GPU-only buffer was promoted to COPY_DEST by that copy. Back to COMMON, so a later command
        // of this list can use it as vertex / index / uniform / indirect data (promoted again).
        if (d->memory == MemoryType::GpuOnly && !d->tracked) { // tracked buffers are managed by TransitionBuffer
            D3D12_RESOURCE_BARRIER barrier{};
            barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            barrier.Transition.pResource = static_cast<ID3D12Resource*>(d->resource);
            barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
            barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COMMON;
            barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            m_list->ResourceBarrier(1, &barrier);
        }
    }

    void D3D12CommandList::CopyBufferToTexture(BufferHandle src, TextureHandle dst, const TextureCopy& copy) {
        EnsureOpen();
        auto* buf = m_device.Buffer(src);
        auto* tex = m_device.Texture(dst);
        if (!buf || !tex) return;
        TransitionTexture(dst, kStateCopyDest);
        const uint32_t mipWidth = (std::max)(1u, tex->width >> copy.mipLevel); // (std::max): windows.h's max macro would eat the unparenthesized form
        const uint32_t mipHeight = (std::max)(1u, tex->height >> copy.mipLevel);
        // D3D12 requires a 256-aligned RowPitch and a 512-aligned footprint Offset — a tight
        // pitch is an INVALID copy (the Intel TDR that removed the device on first upload).
        const uint64_t tightPitch = copy.bytesPerRow ? copy.bytesPerRow : FormatRowPitch(tex->format, mipWidth);
        const uint32_t pitch = static_cast<uint32_t>((tightPitch + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1) / D3D12_TEXTURE_DATA_PITCH_ALIGNMENT * D3D12_TEXTURE_DATA_PITCH_ALIGNMENT);
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
        footprint.Offset = (copy.bufferOffset + D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT - 1) / D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT * D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT;
        footprint.Footprint.Format = static_cast<DXGI_FORMAT>(ToDxgiFormat(tex->format));
        footprint.Footprint.Width = copy.width ? copy.width : mipWidth;
        footprint.Footprint.Height = copy.height ? copy.height : mipHeight;
        footprint.Footprint.Depth = 1;
        footprint.Footprint.RowPitch = pitch;
        D3D12_TEXTURE_COPY_LOCATION srcLoc{static_cast<ID3D12Resource*>(buf->resource), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {footprint}};
        D3D12_TEXTURE_COPY_LOCATION dstLoc{};
        dstLoc.pResource = static_cast<ID3D12Resource*>(tex->resource);
        dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        dstLoc.SubresourceIndex = copy.mipLevel + copy.z;
        m_list->CopyTextureRegion(&dstLoc, copy.x, copy.y, 0, &srcLoc, nullptr);
    }

    void D3D12CommandList::CopyTextureToBuffer(TextureHandle src, BufferHandle dst, const TextureCopy& copy) {
        EnsureOpen();
        auto* tex = m_device.Texture(src);
        auto* buf = m_device.Buffer(dst);
        if (!tex || !buf) return;
        TransitionTexture(src, kStateCopySource);
        const uint32_t mipWidth = (std::max)(1u, tex->width >> copy.mipLevel); // (std::max): windows.h's max macro would eat the unparenthesized form
        const uint32_t mipHeight = (std::max)(1u, tex->height >> copy.mipLevel);
        // Same alignment contract as CopyBufferToTexture: 256-aligned RowPitch, 512-aligned Offset.
        const uint64_t tightPitch = copy.bytesPerRow ? copy.bytesPerRow : FormatRowPitch(tex->format, mipWidth);
        const uint32_t pitch = static_cast<uint32_t>((tightPitch + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1) / D3D12_TEXTURE_DATA_PITCH_ALIGNMENT * D3D12_TEXTURE_DATA_PITCH_ALIGNMENT);
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
        footprint.Offset = (copy.bufferOffset + D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT - 1) / D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT * D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT;
        footprint.Footprint.Format = static_cast<DXGI_FORMAT>(ToDxgiFormat(tex->format));
        footprint.Footprint.Width = copy.width ? copy.width : mipWidth;
        footprint.Footprint.Height = copy.height ? copy.height : mipHeight;
        footprint.Footprint.Depth = 1;
        footprint.Footprint.RowPitch = pitch;
        D3D12_TEXTURE_COPY_LOCATION srcLoc{};
        srcLoc.pResource = static_cast<ID3D12Resource*>(tex->resource);
        srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        srcLoc.SubresourceIndex = copy.mipLevel + copy.z;
        D3D12_TEXTURE_COPY_LOCATION dstLoc{static_cast<ID3D12Resource*>(buf->resource), D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {footprint}};
        m_list->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);
    }

    void D3D12CommandList::GenerateMipmaps(TextureHandle texture) {
        auto* rec = m_device.Texture(texture);
        if (!rec || rec->mipLevels <= 1) return;
        EnsureOpen();
        for (uint32_t mip = 1; mip < rec->mipLevels; ++mip) {
            // Empty rects mean "the whole level": each side then gets its own mip's size.
            BlitInternal(texture, mip - 1, texture, mip, Rect2D{}, Rect2D{}, FilterMode::Linear, true);
        }
    }

    void D3D12CommandList::BlitTexture(const BlitRegion& region) {
        EnsureOpen();
        BlitInternal(region.src, region.srcMip, region.dst, region.dstMip, region.srcRect, region.dstRect, region.filter, false);
    }

    // The internal fullscreen-triangle blit (embedded HLSL, compiled once and cached on the device).
    void D3D12CommandList::BlitInternal(TextureHandle src, uint32_t srcMip, TextureHandle dst, uint32_t dstMip,
                                        const Rect2D& requestedSrc, const Rect2D& requestedDst, FilterMode filter, bool forMips) {
        auto* srcTex = m_device.Texture(src);
        auto* dstTex = m_device.Texture(dst);
        if (!srcTex || !dstTex) return;
        const uint32_t srcWidth = (std::max)(1u, srcTex->width >> srcMip), srcHeight = (std::max)(1u, srcTex->height >> srcMip);
        const uint32_t dstWidth = (std::max)(1u, dstTex->width >> dstMip), dstHeight = (std::max)(1u, dstTex->height >> dstMip);
        Rect2D srcRect = requestedSrc, dstRect = requestedDst;
        if (!srcRect.width || !srcRect.height) srcRect = {0, 0, srcWidth, srcHeight};
        if (!dstRect.width || !dstRect.height) dstRect = {0, 0, dstWidth, dstHeight};
        const char* vsSource = reinterpret_cast<const char*>(kInternalBlitMip_vsMain);
        const char* psSource = reinterpret_cast<const char*>(kInternalBlitMip_psMain);
        auto* pipeline = m_device.Impl().EnsureBlitPipeline(*this, filter == FilterMode::Nearest, ToDxgiFormat(dstTex->format), vsSource, psSource);
        if (!pipeline) return;
        if (!HasFlag(srcTex->usage, TextureUsage::Sampled) && !HasFlag(srcTex->usage, TextureUsage::CopySrc)) return; // no SRV to read
        const std::optional<uint32_t> frameSlot = m_device.Impl().AllocateFrameDescriptor();
        if (!frameSlot) return; // before any barrier, so states stay as tracked

        // states. Mip generation blits level N-1 -> N of the SAME resource, so the barriers must be
        // PER SUBRESOURCE: mip N-1 is a pixel-shader resource while mip N is the render target (one
        // whole-resource state cannot be both - sampling a texture that is in RENDER_TARGET is invalid).
        auto* srcRes = static_cast<ID3D12Resource*>(srcTex->resource);
        auto* dstRes = static_cast<ID3D12Resource*>(dstTex->resource);
        const bool sameResource = srcRes == dstRes;
        // Whole-resource states go through the tracker. Mip generation then flips only the
        // destination mip and flips it back, so the resource stays uniform for the tracker.
        auto makeBarrier = [](ID3D12Resource* res, UINT sub, uint32_t before, uint32_t after) {
            D3D12_RESOURCE_BARRIER b{};
            b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            b.Transition.pResource = res;
            b.Transition.Subresource = sub;
            b.Transition.StateBefore = static_cast<D3D12_RESOURCE_STATES>(before);
            b.Transition.StateAfter = static_cast<D3D12_RESOURCE_STATES>(after);
            return b;
        };
        TransitionTexture(src, kStatePixelShaderResource);
        if (sameResource) {
            const D3D12_RESOURCE_BARRIER b = makeBarrier(dstRes, dstMip, kStatePixelShaderResource, kStateRenderTarget);
            m_list->ResourceBarrier(1, &b);
            if (forMips) {
                // Initialises a placed subresource; the draw below overwrites all of it.
                const D3D12_DISCARD_REGION region{0, nullptr, dstMip, 1};
                m_list->DiscardResource(dstRes, &region);
            }
        } else {
            TransitionTexture(dst, kStateRenderTarget);
        }

        m_list->SetPipelineState(static_cast<ID3D12PipelineState*>(pipeline->pso));
        if (pipeline->rootSignature) m_list->SetGraphicsRootSignature(static_cast<ID3D12RootSignature*>(pipeline->rootSignature));
        // Root param [0]: the source rectangle as UV scale and offset, then the source mip.
        struct { float uvRect[4]; uint32_t mip; } params{
            {static_cast<float>(srcRect.width) / srcWidth, static_cast<float>(srcRect.height) / srcHeight,
             static_cast<float>(srcRect.x) / srcWidth, static_cast<float>(srcRect.y) / srcHeight},
            srcMip};
        m_list->SetGraphicsRoot32BitConstants(0, 5, &params, 0);
        {
            // Root param [1]: the source's SRV, copied into this frame slot's shader-visible heap (the
            // table was never set before: the draw sampled an unbound descriptor table).
            auto& impl = m_device.Impl();
            D3D12_CPU_DESCRIPTOR_HANDLE srcCpu = impl.stagingHeap->GetCPUDescriptorHandleForHeapStart();
            srcCpu.ptr += static_cast<SIZE_T>(srcTex->srvOffset);
            D3D12_CPU_DESCRIPTOR_HANDLE dstCpu = impl.frameHeaps[impl.currentSlot]->GetCPUDescriptorHandleForHeapStart();
            dstCpu.ptr += static_cast<SIZE_T>(*frameSlot) * impl.descriptorSizeCbvSrvUav;
            impl.device->CopyDescriptorsSimple(1, dstCpu, srcCpu, D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
            D3D12_GPU_DESCRIPTOR_HANDLE gpu = impl.frameHeaps[impl.currentSlot]->GetGPUDescriptorHandleForHeapStart();
            gpu.ptr += uint64_t(*frameSlot) * impl.descriptorSizeCbvSrvUav;
            m_list->SetGraphicsRootDescriptorTable(1, gpu);
        }
        m_list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        // The per-mip render target: the persistent RTV descriptors target mip 0, so the blit owns
        // a dedicated heap slot (kRtvHeapSize - 1) where it rebuilds an RTV for (dst, dstMip) every
        // use — cheap, and it keeps GenerateMipmaps writing into the RIGHT mip.
        D3D12_CPU_DESCRIPTOR_HANDLE rtvBase = m_device.Impl().rtvHeap->GetCPUDescriptorHandleForHeapStart();
        D3D12_CPU_DESCRIPTOR_HANDLE rtv = rtvBase;
        rtv.ptr += static_cast<SIZE_T>(kRtvHeapSize - 1) * m_device.Impl().descriptorSizeRtv;
        D3D12_RENDER_TARGET_VIEW_DESC rtvDesc{};
        rtvDesc.Format = static_cast<DXGI_FORMAT>(ToDxgiFormat(dstTex->format));
        rtvDesc.ViewDimension = dstTex->samples > 1 ? D3D12_RTV_DIMENSION_TEXTURE2DMS : D3D12_RTV_DIMENSION_TEXTURE2D;
        rtvDesc.Texture2D.MipSlice = dstMip;
        m_device.Impl().device->CreateRenderTargetView(dstRes, &rtvDesc, rtv);
        m_list->OMSetRenderTargets(1, &rtv, FALSE, nullptr);
        D3D12_VIEWPORT vp{static_cast<float>(dstRect.x), static_cast<float>(dstRect.y),
                          static_cast<float>(dstRect.width), static_cast<float>(dstRect.height), 0.0f, 1.0f};
        D3D12_RECT scissor{dstRect.x, dstRect.y, static_cast<LONG>(dstRect.x + static_cast<int32_t>(dstRect.width)), static_cast<LONG>(dstRect.y + static_cast<int32_t>(dstRect.height))};
        m_list->RSSetViewports(1, &vp);
        m_list->RSSetScissorRects(1, &scissor);
        m_list->DrawInstanced(3, 1, 0, 0);
        // A mip-chain blit puts the one subresource back; a blit between two textures leaves the
        // destination sampleable + copyable, as the renderer expects of a rendered-to texture.
        if (sameResource) {
            const D3D12_RESOURCE_BARRIER b = makeBarrier(dstRes, dstMip, kStateRenderTarget, kStatePixelShaderResource);
            m_list->ResourceBarrier(1, &b);
        } else {
            TransitionTexture(dst, kStatePixelShaderResource | kStateCopySource);
        }
        m_pipeline = {}; // the blit replaced the PSO / root signature / render targets: the next draw re-binds
    }

    void D3D12CommandList::SetPushConstants(ShaderStage stages, std::span<const std::byte> data) {
        EnsureOpen();
        const ActiveBinding active = ActiveBindings();
        auto* layoutRec = active.map ? m_device.PipelineLayout(active.layout) : nullptr;
        if (!layoutRec) return;
        const auto& paramMap = *active.map;
        // Each declared range is one root constant parameter; the map's order is the pipeline
        // layout's set params FIRST (static samplers excluded) then the ranges in declared order.
        size_t setParams = 0;
        for (auto set : layoutRec->sets) { // elements are BindLayoutHandle (not pointers)
            auto* bl = m_device.BindLayout(set);
            if (!bl) continue;
            for (const BindingDesc& b : bl->bindings)
                if (!(b.type == BindingType::Sampler && b.staticSampler.IsValid())) ++setParams;
        }
        for (size_t i = 0; i < layoutRec->pushConstants.size(); ++i) {
            const auto& range = layoutRec->pushConstants[i];
            if (!Any(range.stages & stages)) continue;
            const size_t paramPos = setParams + i;
            if (paramPos >= paramMap.size()) continue;
            RootConstants(paramMap[paramPos].paramIndex, range.size / 4, data.data() + range.offset);
        }
    }

    void D3D12CommandList::WriteTimestamp(QueryPoolHandle pool, uint32_t index) {
        EnsureOpen();
        auto* rec = m_device.QueryPool(pool);
        if (!rec) return;
        m_list->EndQuery(static_cast<ID3D12QueryHeap*>(rec->heap), D3D12_QUERY_TYPE_TIMESTAMP, index);
        m_timestamps.emplace_back(pool, index);
    }

    // Timestamps are End-only: BeginQuery on one is an invalid call.
    void D3D12CommandList::BeginQuery(QueryPoolHandle, uint32_t) {}

    void D3D12CommandList::EndQuery(QueryPoolHandle pool, uint32_t index) {
        WriteTimestamp(pool, index); // D3D12 timestamps are End-only; BeginQuery arms nothing
    }

    // Raw BeginEvent / EndEvent are reserved for tools (debug layer error id 4); named markers
    // need the PIX runtime (PIXBeginEvent), which the engine does not ship.
    void D3D12CommandList::PushDebugGroup(const char* /*name*/) {}

    void D3D12CommandList::PopDebugGroup() {}

    void D3D12CommandList::RecordNative(std::function<void(const NativeCommandContext&)> fn) {
        EnsureOpen();
        NativeCommandContext ctx;
        ctx.api = GraphicsAPI::D3D12;
        ctx.commandBuffer = m_list;
        ctx.inRenderPass = m_pass.open;
        fn(ctx);
    }

    bool D3D12CommandList::CloseForSubmit() {
        if (!m_open) return false;
        // Timestamps live in the query heap until they are resolved into the readback buffer.
        for (const auto& [pool, index] : m_timestamps) {
            if (auto* rec = m_device.QueryPool(pool))
                m_list->ResolveQueryData(static_cast<ID3D12QueryHeap*>(rec->heap), D3D12_QUERY_TYPE_TIMESTAMP, index, 1,
                                         static_cast<ID3D12Resource*>(rec->readback), index * sizeof(uint64_t));
        }
        m_timestamps.clear();
        m_list->Close();
        m_open = false;
        --m_device.Impl().openLists;
        return true;
    }
}
