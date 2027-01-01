// SPDX-License-Identifier: Apache-2.0
#include "RHI/webgpu/WgpuCommandList.hpp"

#include <utility>

#include <algorithm>

#include "RHI/webgpu/WgpuConvert.hpp"
#include "RHI/Log.hpp"

namespace rhi::Wgpu {
    WgpuCommandList::~WgpuCommandList() {
        if (m_computePass) {
            wgpuComputePassEncoderEnd(m_computePass);
            wgpuComputePassEncoderRelease(m_computePass);
        }
        if (m_pass) {
            wgpuRenderPassEncoderEnd(m_pass);
            wgpuRenderPassEncoderRelease(m_pass);
        }
        FlushPendingTimestamps(); // before the encoder goes away with the list
        if (m_encoder) wgpuCommandEncoderRelease(m_encoder);
    }

    WGPUCommandEncoder WgpuCommandList::Encoder() {
        if (!m_encoder) m_encoder = wgpuDeviceCreateCommandEncoder(m_dev.Device(), nullptr);
        return m_encoder;
    }

    void WgpuCommandList::BeginRenderPass(const RenderPassDesc& d) {
        if (m_computePass) { RHI_LOG_ERROR("WebGPU RHI: BeginRenderPass inside a compute pass"); return; }
        if (m_pass) { RHI_LOG_ERROR("WebGPU RHI: BeginRenderPass inside a render pass"); return; }

        WGPURenderPassColorAttachment colors[kMaxColorAttachments] = {};
        for (uint32_t i = 0; i < d.colorCount && i < kMaxColorAttachments; ++i) {
            const WgpuDevice::TextureRec* t = m_dev.m_textures.Get(d.colors[i].target);
            if (!t || !t->view) { RHI_LOG_ERROR("WebGPU RHI: colour attachment {} is not a renderable texture", i); return; }
            colors[i].view = t->view.get();
            colors[i].depthSlice = WGPU_DEPTH_SLICE_UNDEFINED;
            colors[i].loadOp = ToWgpu(d.colors[i].load);
            colors[i].storeOp = ToWgpu(d.colors[i].store);
            const auto& c = d.colors[i].clear; // used as given: the renderer already converted sRGB -> target space
            colors[i].clearValue = {c[0], c[1], c[2], c[3]};
            // MSAA resolve: native in WebGPU - the pass resolves into the single-sample view
            // when the attachment is multisampled (depth resolve has no core equivalent: caps false).
            if (d.colors[i].resolveTarget) {
                const WgpuDevice::TextureRec* r = m_dev.m_textures.Get(d.colors[i].resolveTarget);
                if (r && r->view) colors[i].resolveTarget = r->view.get();
            }
        }

        WGPURenderPassDepthStencilAttachment depth = {};
        bool hasDepth = false;
        if (d.depth.target) {
            const WgpuDevice::TextureRec* t = m_dev.m_textures.Get(d.depth.target);
            if (!t || !t->view) { RHI_LOG_ERROR("WebGPU RHI: the depth attachment is not a renderable texture"); return; }
            depth.view = t->view.get();
            depth.depthLoadOp = ToWgpu(d.depth.load);
            depth.depthStoreOp = ToWgpu(d.depth.store);
            m_depthSource = m_depthTarget = TextureHandle{};
            if (d.depth.resolveTarget) {
                depth.depthStoreOp = WGPUStoreOp_Store; // the resolve pass reads it: it must not be discarded
                m_depthSource = d.depth.target;
                m_depthTarget = d.depth.resolveTarget;
            }
            depth.depthClearValue = d.depth.clearDepth;
            if (HasStencil(t->desc.format)) { // a stencil aspect must have ops too
                depth.stencilLoadOp = ToWgpu(d.depth.load);
                depth.stencilStoreOp = ToWgpu(d.depth.store);
                depth.stencilClearValue = d.depth.clearStencil;
            }
            hasDepth = true;
        }

        WGPURenderPassDescriptor passDesc = {};
        passDesc.label = View(d.name ? d.name : "");
        passDesc.colorAttachmentCount = d.colorCount;
        passDesc.colorAttachments = colors;
        passDesc.depthStencilAttachment = hasDepth ? &depth : nullptr;
        m_pass = wgpuCommandEncoderBeginRenderPass(Encoder(), &passDesc);
    }

    void WgpuCommandList::EndRenderPass() {
        if (!m_pass) return;
        wgpuRenderPassEncoderEnd(m_pass);
        wgpuRenderPassEncoderRelease(m_pass);
        m_pass = nullptr;
        FlushPendingTimestamps();
        ResolveDepth();
    }

    // Core WebGPU resolves colour only. Depth goes through a fullscreen pass that writes sample 0
    // of the multisampled depth into the target (the same result as Vulkan's SAMPLE_ZERO).
    void WgpuCommandList::ResolveDepth() {
        if (!m_depthSource.IsValid() || !m_depthTarget.IsValid()) return;
        const TextureHandle sourceHandle = std::exchange(m_depthSource, TextureHandle{});
        const TextureHandle targetHandle = std::exchange(m_depthTarget, TextureHandle{});
        const WgpuDevice::TextureRec* source = m_dev.m_textures.Get(sourceHandle);
        const WgpuDevice::TextureRec* target = m_dev.m_textures.Get(targetHandle);
        if (!source || !target || !source->view || !target->view) return;
        if (source->desc.format != Format::Depth32Float || !m_dev.EnsureDepthResolvePipeline()) {
            RHI_LOG_ERROR("WebGPU RHI: depth resolve supports Depth32Float only; '{}' was not resolved", target->desc.name ? target->desc.name : "");
            return;
        }
        WGPUBindGroupEntry entry = {};
        entry.binding = 0;
        entry.textureView = source->view.get();
        WGPUBindGroupDescriptor groupDesc = {};
        groupDesc.label = View("titan.depthResolve.group");
        groupDesc.layout = m_dev.DepthResolveBindLayout();
        groupDesc.entryCount = 1;
        groupDesc.entries = &entry;
        BindGroupRef group(wgpuDeviceCreateBindGroup(m_dev.m_device.get(), &groupDesc));
        if (!group) return;

        WGPURenderPassDepthStencilAttachment depth = {};
        depth.view = target->view.get();
        depth.depthLoadOp = WGPULoadOp_Clear; // every pixel is overwritten
        depth.depthStoreOp = WGPUStoreOp_Store;
        depth.depthClearValue = 1.0f;
        WGPURenderPassDescriptor passDesc = {};
        passDesc.label = View("titan.depthResolve");
        passDesc.depthStencilAttachment = &depth;
        WGPURenderPassEncoder pass = wgpuCommandEncoderBeginRenderPass(Encoder(), &passDesc);
        wgpuRenderPassEncoderSetPipeline(pass, m_dev.DepthResolvePipeline());
        wgpuRenderPassEncoderSetBindGroup(pass, 0, group.get(), 0, nullptr);
        wgpuRenderPassEncoderDraw(pass, 3, 1, 0, 0);
        wgpuRenderPassEncoderEnd(pass);
        wgpuRenderPassEncoderRelease(pass);
    }

    void WgpuCommandList::SetPipeline(PipelineHandle pipeline) {
        const WgpuDevice::PipelineRec* p = m_dev.m_pipelines.Get(pipeline);
        if (!m_pass || !p) return;
        wgpuRenderPassEncoderSetPipeline(m_pass, p->pipeline.get());
        // WebGPU has no pipeline-static stencil reference, so the pipeline's initial value
        // becomes current on the pass encoder at bind time (SetStencilReference can change it later)
        wgpuRenderPassEncoderSetStencilReference(m_pass, p->stencilReference);
        // Push constants: the reserved group index comes from the pipeline's layout.
        if (const WgpuDevice::PipelineLayoutRec* pl = m_dev.m_pipelineLayouts.Get(p->layout))
            m_pushGroupIndex = pl->pushGroupIndex;
    }

    // Rebinds the reserved push-constants group with the pending slot's offset (what a draw or
    // a dispatch needs to see the latest SetPushConstants values). No-op without a group.
    void WgpuCommandList::FlushPush() {
        if (!m_pushDirty || m_pushGroupIndex == UINT32_MAX) return;
        const uint32_t offset = static_cast<uint32_t>(m_pushOffset);
        if (m_pass) wgpuRenderPassEncoderSetBindGroup(m_pass, m_pushGroupIndex, m_dev.PushBindGroup(), 1, &offset);
        else if (m_computePass) wgpuComputePassEncoderSetBindGroup(m_computePass, m_pushGroupIndex, m_dev.PushBindGroup(), 1, &offset);
        m_pushDirty = false;
    }

    void WgpuCommandList::SetBindGroup(uint32_t set, BindGroupHandle group, std::span<const uint32_t> dynamicOffsets) {
        const WgpuDevice::BindGroupRec* g = m_dev.m_bindGroups.Get(group);
        if (m_computePass) {
            if (!g) return;
            wgpuComputePassEncoderSetBindGroup(m_computePass, set, g->group.get(), dynamicOffsets.size(), dynamicOffsets.empty() ? nullptr : dynamicOffsets.data());
            return;
        }
        if (!m_pass || !g) return;
        wgpuRenderPassEncoderSetBindGroup(m_pass, set, g->group.get(), dynamicOffsets.size(), dynamicOffsets.empty() ? nullptr : dynamicOffsets.data());
    }

    void WgpuCommandList::SetVertexBuffer(uint32_t slot, BufferHandle buffer, uint64_t offset) {
        const WgpuDevice::BufferRec* b = m_dev.m_buffers.Get(buffer);
        if (!m_pass || !b) return;
        wgpuRenderPassEncoderSetVertexBuffer(m_pass, slot, b->buffer.get(), offset, WGPU_WHOLE_SIZE);
    }

    void WgpuCommandList::SetIndexBuffer(BufferHandle buffer, IndexType type, uint64_t offset) {
        const WgpuDevice::BufferRec* b = m_dev.m_buffers.Get(buffer);
        if (!m_pass || !b) return;
        wgpuRenderPassEncoderSetIndexBuffer(m_pass, b->buffer.get(), ToWgpu(type), offset, WGPU_WHOLE_SIZE);
    }

    void WgpuCommandList::SetViewport(const Viewport& v) {
        if (!m_pass) return;
        wgpuRenderPassEncoderSetViewport(m_pass, v.x, v.y, v.width, v.height, v.minDepth, v.maxDepth);
    }

    void WgpuCommandList::SetScissor(const Rect2D& r) {
        if (!m_pass) return;
        wgpuRenderPassEncoderSetScissorRect(m_pass, static_cast<uint32_t>(r.x < 0 ? 0 : r.x), static_cast<uint32_t>(r.y < 0 ? 0 : r.y), r.width, r.height);
    }

    void WgpuCommandList::SetStencilReference(uint32_t reference) {
        if (!m_pass) return;
        wgpuRenderPassEncoderSetStencilReference(m_pass, reference);
    }

    void WgpuCommandList::Draw(uint32_t vertexCount, uint32_t instanceCount, uint32_t firstVertex, uint32_t firstInstance) {
        if (!m_pass) return;
        FlushPush();
        wgpuRenderPassEncoderDraw(m_pass, vertexCount, instanceCount, firstVertex, firstInstance);
    }

    void WgpuCommandList::DrawIndexed(uint32_t indexCount, uint32_t instanceCount, uint32_t firstIndex, int32_t baseVertex, uint32_t firstInstance) {
        if (!m_pass) return;
        FlushPush();
        wgpuRenderPassEncoderDrawIndexed(m_pass, indexCount, instanceCount, firstIndex, baseVertex, firstInstance);
    }

    // GPU-driven / indirect draws (core WebGPU; the args buffer carries the counts)
    void WgpuCommandList::DrawIndirect(BufferHandle argsBuffer, uint64_t offset) {
        const WgpuDevice::BufferRec* args = m_dev.m_buffers.Get(argsBuffer);
        if (!m_pass || !args) return;
        FlushPush();
        wgpuRenderPassEncoderDrawIndirect(m_pass, args->buffer.get(), offset);
    }

    void WgpuCommandList::DrawIndexedIndirect(BufferHandle argsBuffer, uint64_t offset) {
        const WgpuDevice::BufferRec* args = m_dev.m_buffers.Get(argsBuffer);
        if (!m_pass || !args) return;
        FlushPush();
        wgpuRenderPassEncoderDrawIndexedIndirect(m_pass, args->buffer.get(), offset);
    }

    // compute
    void WgpuCommandList::BeginComputePass(const char* name) {
        if (m_pass) { RHI_LOG_ERROR("WebGPU RHI: BeginComputePass inside a render pass"); return; }
        if (m_computePass) { RHI_LOG_ERROR("WebGPU RHI: BeginComputePass inside a compute pass"); return; }
        WGPUComputePassDescriptor desc = {};
        desc.label = View(name ? name : "");
        m_computePass = wgpuCommandEncoderBeginComputePass(Encoder(), &desc);
    }

    void WgpuCommandList::EndComputePass() {
        if (!m_computePass) return;
        wgpuComputePassEncoderEnd(m_computePass);
        wgpuComputePassEncoderRelease(m_computePass);
        m_computePass = nullptr;
        FlushPendingTimestamps();
    }

    void WgpuCommandList::SetComputePipeline(ComputePipelineHandle pipeline) {
        const WgpuDevice::ComputePipelineRec* p = m_dev.m_computePipelines.Get(pipeline);
        if (!m_computePass || !p) return;
        wgpuComputePassEncoderSetPipeline(m_computePass, p->pipeline.get());
        if (const WgpuDevice::PipelineLayoutRec* pl = m_dev.m_pipelineLayouts.Get(p->layout))
            m_pushGroupIndex = pl->pushGroupIndex;
    }

    void WgpuCommandList::Dispatch(uint32_t x, uint32_t y, uint32_t z) {
        if (!m_computePass) return;
        FlushPush();
        wgpuComputePassEncoderDispatchWorkgroups(m_computePass, x, y, z);
    }

    void WgpuCommandList::DispatchIndirect(BufferHandle argsBuffer, uint64_t offset) {
        if (!m_computePass) return;
        const WgpuDevice::BufferRec* args = m_dev.m_buffers.Get(argsBuffer);
        if (!args || !args->buffer) return;
        FlushPush();
        wgpuComputePassEncoderDispatchWorkgroupsIndirect(m_computePass, args->buffer.get(), offset);
    }

    // The values land in the shared ring immediately (queue-ordered: before this list's
    // submit), and the reserved group rebinds at the next draw / dispatch with the slot's offset.
    void WgpuCommandList::SetPushConstants(ShaderStage stages, std::span<const std::byte> data) {
        (void)stages; // WebGPU's reserved push-constants group covers the layout's whole declared
                      // stage range - the stage mask lives in the pipeline layout, not per write.
        if (data.empty()) return;
        if (m_pushGroupIndex == UINT32_MAX) {
            RHI_LOG_ERROR("WebGPU RHI: SetPushConstants but the bound pipeline's layout declares no push constants");
            return;
        }
        m_pushOffset = m_dev.WritePushSlot(data);
        m_pushDirty = true;
    }

    void WgpuCommandList::CopyBuffer(BufferHandle src, BufferHandle dst, uint64_t size, uint64_t srcOffset, uint64_t dstOffset) {
        const WgpuDevice::BufferRec* s = m_dev.m_buffers.Get(src);
        const WgpuDevice::BufferRec* d = m_dev.m_buffers.Get(dst);
        if (m_pass || m_computePass || !s || !d) return;
        wgpuCommandEncoderCopyBufferToBuffer(Encoder(), s->buffer.get(), srcOffset, d->buffer.get(), dstOffset, size);
    }

    void WgpuCommandList::CopyBufferToTexture(BufferHandle src, TextureHandle dst, const TextureCopy& c) {
        const WgpuDevice::BufferRec* s = m_dev.m_buffers.Get(src);
        const WgpuDevice::TextureRec* t = m_dev.m_textures.Get(dst);
        if (m_pass || m_computePass || !s || !t) return;

        WGPUTexelCopyBufferInfo source = {};
        source.buffer = s->buffer.get();
        source.layout.offset = c.bufferOffset;
        source.layout.bytesPerRow = c.bytesPerRow ? c.bytesPerRow : c.width * FormatBytes(t->desc.format);
        source.layout.rowsPerImage = c.height;
        WGPUTexelCopyTextureInfo destination = {};
        destination.texture = t->texture.get();
        destination.mipLevel = c.mipLevel;
        // origin.z is the base array layer (2D array / cube) or depth position (volume).
        destination.origin = {c.x, c.y, c.z};
        destination.aspect = WGPUTextureAspect_All;
        const WGPUExtent3D extent = {c.width, c.height, c.depthOrLayers};
        wgpuCommandEncoderCopyBufferToTexture(Encoder(), &source, &destination, &extent);
    }

    // The mirror (wgpuCommandEncoderCopyTextureToBuffer): the golden-image harness renders into
    // an offscreen target and reads it back through this + ReadBufferSync on a readback buffer.
    void WgpuCommandList::CopyTextureToBuffer(TextureHandle src, BufferHandle dst, const TextureCopy& c) {
        const WgpuDevice::TextureRec* t = m_dev.m_textures.Get(src);
        const WgpuDevice::BufferRec* b = m_dev.m_buffers.Get(dst);
        if (m_pass || m_computePass || !t || !b) return;

        WGPUTexelCopyTextureInfo source = {};
        source.texture = t->texture.get();
        source.mipLevel = c.mipLevel;
        source.origin = {c.x, c.y, c.z}; // Base array layer / depth position
        source.aspect = WGPUTextureAspect_All;
        WGPUTexelCopyBufferInfo destination = {};
        destination.buffer = b->buffer.get();
        destination.layout.offset = c.bufferOffset;
        destination.layout.bytesPerRow = c.bytesPerRow ? c.bytesPerRow : c.width * FormatBytes(t->desc.format);
        destination.layout.rowsPerImage = c.height;
        const WGPUExtent3D extent = {c.width, c.height, c.depthOrLayers};
        wgpuCommandEncoderCopyTextureToBuffer(Encoder(), &source, &destination, &extent);
    }

    void WgpuCommandList::CopyTextureToTexture(const TextureCopyRegion& region) {
        const WgpuDevice::TextureRec* s = m_dev.m_textures.Get(region.src);
        const WgpuDevice::TextureRec* d = m_dev.m_textures.Get(region.dst);
        if (m_pass || m_computePass || !s || !d) return;
        const uint32_t sw = std::max(1u, s->desc.width >> region.srcMip);
        const uint32_t sh = std::max(1u, s->desc.height >> region.srcMip);
        WGPUTexelCopyTextureInfo source = {};
        source.texture = s->texture.get();
        source.mipLevel = region.srcMip;
        source.origin = {region.srcX, region.srcY, 0};
        source.aspect = WGPUTextureAspect_All;
        WGPUTexelCopyTextureInfo destination = {};
        destination.texture = d->texture.get();
        destination.mipLevel = region.dstMip;
        destination.origin = {region.dstX, region.dstY, 0};
        destination.aspect = WGPUTextureAspect_All;
        const WGPUExtent3D extent = {region.width ? region.width : sw, region.height ? region.height : sh, 1};
        wgpuCommandEncoderCopyTextureToTexture(Encoder(), &source, &destination, &extent);
    }

    // Task 1: GenerateMipmaps as a GPU downsample chain. WebGPU has no blit / automatic
    // mips, so each level i is RENDERED from level i-1 by a tiny internal pipeline: a fullscreen
    // triangle that samples the source level with a LINEAR sampler (the GPU's bilinear filter is
    // the 2x2 box filter of the box downsample), one render pass per level, the pass's viewport
    // being the destination level's size. The texture needs RenderAttachment usage for the
    // destination views; the backend adds it at creation time when a mip chain is possible
    // (CreateTexture gives every RGBA8 texture with mips > 1 the extra usage, matching what the
    // legacy renderer did). sRGB formats round-trip correctly: the sampler's linear filtering
    // happens in linear space per the spec.
    void WgpuCommandList::GenerateMipmaps(TextureHandle texture) {
        const WgpuDevice::TextureRec* t = m_dev.m_textures.Get(texture);
        if (!t || t->external) return;
        const uint32_t levels = t->desc.mipLevels;
        if (levels < 2) return; // single level: nothing to generate
        if (t->cpuMipChain) { // the upload already wrote a full, correct chain (UploadTexture): keep it
            t->cpuMipChain = false; // later calls (the level 0 was re-rendered / re-uploaded) regenerate on the GPU
            return;
        }

        if (!IsRgba8(t->desc.format)) {
            // The internal pipeline samples as texture_2d<f32> and writes rgba8unorm — the
            // filterable-format subset used by the blit chain ("RGBA8 and sRGB").
            RHI_LOG_ERROR("WebGPU RHI: GenerateMipmaps supports RGBA8 / sRGB8 textures, not {} ('{}')",
                             ToString(t->desc.format), t->desc.name ? t->desc.name : "");
            return;
        }
        if (!m_dev.EnsureMipPipeline(t->desc.format)) {
            RHI_LOG_ERROR("WebGPU RHI: could not build the internal mipmap pipeline for {} ('{}')",
                             ToString(t->desc.format), t->desc.name ? t->desc.name : "");
            return;
        }
        if (m_pass || m_computePass) { RHI_LOG_ERROR("WebGPU RHI: GenerateMipmaps inside a pass"); return; }

        WGPUCommandEncoder encoder = Encoder();
        uint32_t w = t->desc.width, h = t->desc.height;
        for (uint32_t level = 1; level < levels; ++level) {
            w = std::max(1u, w / 2);
            h = std::max(1u, h / 2);

            // A view of exactly the SOURCE level (the pass samples it) ... The descriptor must
            // name EVERY defaulted field: a zero-initialised one has dimension = 1D and
            // arrayLayerCount = 0, which wgpu-native REJECTS ("invalid arrayLayerCount" panic /
            // validation error). One mip level, one array layer, 2D, same format as the texture.
            WGPUTextureViewDescriptor srcViewDesc = {};
            srcViewDesc.label = View("titan.mip.src");
            srcViewDesc.format = ToWgpu(t->desc.format);
            srcViewDesc.dimension = WGPUTextureViewDimension_2D;
            srcViewDesc.baseMipLevel = level - 1;
            srcViewDesc.mipLevelCount = 1;
            srcViewDesc.baseArrayLayer = 0;
            srcViewDesc.arrayLayerCount = 1;
            TextureViewRef sourceView(wgpuTextureCreateView(t->texture.get(), &srcViewDesc));
            // ... and one of the DESTINATION level (the pass renders into it).
            WGPUTextureViewDescriptor dstViewDesc = {};
            dstViewDesc.label = View("titan.mip.dst");
            dstViewDesc.format = ToWgpu(t->desc.format);
            dstViewDesc.dimension = WGPUTextureViewDimension_2D;
            dstViewDesc.baseMipLevel = level;
            dstViewDesc.mipLevelCount = 1;
            dstViewDesc.baseArrayLayer = 0;
            dstViewDesc.arrayLayerCount = 1;
            TextureViewRef destView(wgpuTextureCreateView(t->texture.get(), &dstViewDesc));

            // The bind group carries BOTH entries of the shared layout: this level's source
            // view (binding 0) and the shared linear sampler (binding 1) — the same layout the
            // pipeline was built from, so they are compatible at draw time.
            WGPUBindGroupEntry entries[2] = {};
            entries[0].binding = 0;
            entries[0].textureView = sourceView.get();
            entries[1].binding = 1;
            entries[1].sampler = m_dev.MipSampler();
            WGPUBindGroupDescriptor groupDesc = {};
            groupDesc.label = View("titan.mip.group");
            groupDesc.layout = m_dev.MipBindLayout();
            groupDesc.entryCount = 2;
            groupDesc.entries = entries;
            BindGroupRef group(wgpuDeviceCreateBindGroup(m_dev.Device(), &groupDesc));

            WGPURenderPassColorAttachment color = {};
            color.view = destView.get();
            color.depthSlice = WGPU_DEPTH_SLICE_UNDEFINED;
            color.loadOp = WGPULoadOp_Clear;      // the draw covers every pixel
            color.storeOp = WGPUStoreOp_Store;
            WGPURenderPassDescriptor passDesc = {};
            passDesc.label = View("titan.mip.pass");
            passDesc.colorAttachmentCount = 1;
            passDesc.colorAttachments = &color;
            WGPURenderPassEncoder pass = wgpuCommandEncoderBeginRenderPass(encoder, &passDesc);
            wgpuRenderPassEncoderSetPipeline(pass, m_dev.MipPipeline(t->desc.format));
            wgpuRenderPassEncoderSetBindGroup(pass, 0, group.get(), 0, nullptr);
            wgpuRenderPassEncoderDraw(pass, 3, 1, 0, 0); // the fullscreen triangle
            wgpuRenderPassEncoderEnd(pass);
            wgpuRenderPassEncoderRelease(pass);
        }
    }

    // The scaled blit. WebGPU has no blit API — this renders the source rect into the
    // destination rect through the device's internal blit pipeline (EnsureBlitPipeline), with
    // the rects in a dynamic-offset params uniform. loadOp Load keeps everything the draw does
    // not cover: a partial destination rect must not clear the rest of the target.
    void WgpuCommandList::BlitTexture(const BlitRegion& r) {
        const WgpuDevice::TextureRec* src = m_dev.m_textures.Get(r.src);
        const WgpuDevice::TextureRec* dst = m_dev.m_textures.Get(r.dst);
        if (!src || !dst || src->external || dst->external) return;
        if (m_pass || m_computePass) { RHI_LOG_ERROR("WebGPU RHI: BlitTexture inside a pass"); return; }
        if (!IsRgba8(dst->desc.format)) {
            // The internal pipeline samples as texture_2d<f32> and writes an 8-bit RGBA target —
            // the same filterable-format subset as GenerateMipmaps there.
            RHI_LOG_ERROR("WebGPU RHI: BlitTexture supports RGBA8 / sRGB8 textures, not {} ('{}')",
                             ToString(dst->desc.format), dst->desc.name ? dst->desc.name : "");
            return;
        }
        if (!m_dev.EnsureBlitPipeline(dst->desc.format)) {
            RHI_LOG_ERROR("WebGPU RHI: could not build the internal blit pipeline for {} ('{}')",
                             ToString(dst->desc.format), dst->desc.name ? dst->desc.name : "");
            return;
        }

        // The rects -> params. dst: NDC scale/offset of the destination rect (NDC y is up;
        // the rects are top-left-origin); src: UV scale/offset of the source rect. 0-size
        // rects mean the whole mip level (the raw-device path; the validation layer fills
        // the same defaults when it is in the loop).
        const uint32_t sw = std::max(1u, src->desc.width >> r.srcMip), sh = std::max(1u, src->desc.height >> r.srcMip);
        const uint32_t dw = std::max(1u, dst->desc.width >> r.dstMip), dh = std::max(1u, dst->desc.height >> r.dstMip);
        const Rect2D sr = r.srcRect.width && r.srcRect.height ? r.srcRect : Rect2D{0, 0, sw, sh};
        const Rect2D dr = r.dstRect.width && r.dstRect.height ? r.dstRect : Rect2D{0, 0, dw, dh};
        float params[8] = {
            static_cast<float>(dr.width) / static_cast<float>(dw),
            (2.0f * static_cast<float>(dr.x) + static_cast<float>(dr.width)) / static_cast<float>(dw) - 1.0f,
            static_cast<float>(dr.height) / static_cast<float>(dh),
            1.0f - (2.0f * static_cast<float>(dr.y) + static_cast<float>(dr.height)) / static_cast<float>(dh),
            static_cast<float>(sr.width) / static_cast<float>(sw),
            static_cast<float>(sr.x) / static_cast<float>(sw),
            static_cast<float>(sr.height) / static_cast<float>(sh),
            static_cast<float>(sr.y) / static_cast<float>(sh),
        };
        const uint64_t uniformOffset = m_dev.WriteBlitParams(params);
        const uint32_t dynamicOffset = static_cast<uint32_t>(uniformOffset); // dynamic offsets are u32

        // One view of exactly the source level (sampled) and the destination level (rendered).
        WGPUTextureViewDescriptor srcViewDesc = {};
        srcViewDesc.label = View("titan.blit.src");
        srcViewDesc.format = ToWgpu(src->desc.format);
        srcViewDesc.dimension = WGPUTextureViewDimension_2D;
        srcViewDesc.baseMipLevel = r.srcMip;
        srcViewDesc.mipLevelCount = 1;
        srcViewDesc.baseArrayLayer = 0;
        srcViewDesc.arrayLayerCount = 1;
        TextureViewRef sourceView(wgpuTextureCreateView(src->texture.get(), &srcViewDesc));
        WGPUTextureViewDescriptor dstViewDesc = {};
        dstViewDesc.label = View("titan.blit.dst");
        dstViewDesc.format = ToWgpu(dst->desc.format);
        dstViewDesc.dimension = WGPUTextureViewDimension_2D;
        dstViewDesc.baseMipLevel = r.dstMip;
        dstViewDesc.mipLevelCount = 1;
        dstViewDesc.baseArrayLayer = 0;
        dstViewDesc.arrayLayerCount = 1;
        TextureViewRef destView(wgpuTextureCreateView(dst->texture.get(), &dstViewDesc));

        // The bind group: the params slot (dynamic offset), the source view, the filter sampler.
        WGPUBindGroupEntry entries[3] = {};
        entries[0].binding = 0;
        entries[0].buffer = m_dev.BlitUniforms();
        entries[0].offset = 0;
        entries[0].size = 32;
        entries[1].binding = 1;
        entries[1].textureView = sourceView.get();
        entries[2].binding = 2;
        entries[2].sampler = m_dev.BlitSampler(r.filter == FilterMode::Nearest);
        WGPUBindGroupDescriptor groupDesc = {};
        groupDesc.label = View("titan.blit.group");
        groupDesc.layout = m_dev.BlitBindLayout();
        groupDesc.entryCount = 3;
        groupDesc.entries = entries;
        BindGroupRef group(wgpuDeviceCreateBindGroup(m_dev.Device(), &groupDesc));
        if (!group) return;

        WGPURenderPassColorAttachment color = {};
        color.view = destView.get();
        color.depthSlice = WGPU_DEPTH_SLICE_UNDEFINED;
        color.loadOp = WGPULoadOp_Load; // a partial destination rect must not clear the rest
        color.storeOp = WGPUStoreOp_Store;
        WGPURenderPassDescriptor passDesc = {};
        passDesc.label = View("titan.blit.pass");
        passDesc.colorAttachmentCount = 1;
        passDesc.colorAttachments = &color;
        WGPURenderPassEncoder pass = wgpuCommandEncoderBeginRenderPass(Encoder(), &passDesc);
        wgpuRenderPassEncoderSetPipeline(pass, m_dev.BlitPipeline(dst->desc.format));
        wgpuRenderPassEncoderSetBindGroup(pass, 0, group.get(), 1, &dynamicOffset);
        // The triangle overshoots the destination rect: cut it off there (clamped, as WebGPU requires).
        const auto clip = [](int64_t v, uint32_t limit) { return static_cast<uint32_t>(std::clamp<int64_t>(v, 0, limit)); };
        const uint32_t x0 = clip(dr.x, dw), x1 = clip(int64_t{dr.x} + dr.width, dw);
        const uint32_t y0 = clip(dr.y, dh), y1 = clip(int64_t{dr.y} + dr.height, dh);
        wgpuRenderPassEncoderSetScissorRect(pass, x0, y0, x1 - x0, y1 - y0);
        wgpuRenderPassEncoderDraw(pass, 3, 1, 0, 0); // the remapped fullscreen triangle
        wgpuRenderPassEncoderEnd(pass);
        wgpuRenderPassEncoderRelease(pass);
    }

    // queries. The timestamp lands at its exact place of the stream — the pass encoder while
    // a pass is open (Dawn's pass encoders carry writeTimestamp), the command encoder otherwise.
    void WgpuCommandList::WriteTimestamp(QueryPoolHandle pool, uint32_t index) {
        const WgpuDevice::QueryPoolRec* rec = m_dev.m_queryPools.Get(pool);
        if (!rec || !rec->querySet) return;
        const WGPUQuerySet querySet = rec->querySet.get();
#if defined(WEBGPU_BACKEND_WGPU)
        // wgpu-native has no in-pass timestamp writes (only the command-encoder one, the WebGPU
        // spec shape): buffer the request and write it when the pass ends - the closest point
        // that flavor offers to the requested stream position.
        if (m_pass || m_computePass) { m_pendingTimestamps.emplace_back(pool, index); return; }
        wgpuCommandEncoderWriteTimestamp(Encoder(), querySet, index);
#else
        if (m_pass) wgpuRenderPassEncoderWriteTimestamp(m_pass, querySet, index);
        else if (m_computePass) wgpuComputePassEncoderWriteTimestamp(m_computePass, querySet, index);
        else wgpuCommandEncoderWriteTimestamp(Encoder(), querySet, index);
#endif
    }

    // The wgpu-native flavor's pass-end timestamp writes (see WriteTimestamp). Dawn never
    // buffers any: this only runs the (empty) loop.
    void WgpuCommandList::FlushPendingTimestamps() {
        for (const auto& [pool, index] : m_pendingTimestamps) {
            const WgpuDevice::QueryPoolRec* rec = m_dev.m_queryPools.Get(pool);
            if (rec && rec->querySet)
                wgpuCommandEncoderWriteTimestamp(Encoder(), rec->querySet.get(), index);
        }
        m_pendingTimestamps.clear();
    }
    void WgpuCommandList::BeginQuery(QueryPoolHandle pool, uint32_t) {
        RHI_LOG_ERROR("WebGPU RHI: WebGPU has no pipeline-statistics queries (pool {})", pool.value);
    }
    void WgpuCommandList::EndQuery(QueryPoolHandle, uint32_t) {} // logged at Begin already

    void WgpuCommandList::RecordNative(std::function<void(const NativeCommandContext&)> fn) {
        if (!fn) return;
        NativeCommandContext ctx;
        ctx.api = GraphicsAPI::WebGPU;
        ctx.inRenderPass = m_pass != nullptr;
        ctx.encoder = m_pass ? static_cast<void*>(m_pass) : static_cast<void*>(Encoder());
        fn(ctx);
    }

    // Debug groups on whichever encoder is live — the pass encoder while a pass is open
    // (the label then scopes the pass's own commands in the capture), the command encoder otherwise.
    void WgpuCommandList::PushDebugGroup(const char* name) {
        if (!name) return;
        const WGPUStringView label = View(name);
        if (m_pass) wgpuRenderPassEncoderPushDebugGroup(m_pass, label);
        else if (m_computePass) wgpuComputePassEncoderPushDebugGroup(m_computePass, label);
        else wgpuCommandEncoderPushDebugGroup(Encoder(), label);
    }

    void WgpuCommandList::PopDebugGroup() {
        if (m_pass) wgpuRenderPassEncoderPopDebugGroup(m_pass);
        else if (m_computePass) wgpuComputePassEncoderPopDebugGroup(m_computePass);
        else if (m_encoder) wgpuCommandEncoderPopDebugGroup(m_encoder);
    }

    WGPUCommandBuffer WgpuCommandList::Finish() {
        EndRenderPass();
        EndComputePass();
        if (!m_encoder) return nullptr;
        WGPUCommandBuffer buffer = wgpuCommandEncoderFinish(m_encoder, nullptr);
        wgpuCommandEncoderRelease(m_encoder);
        m_encoder = nullptr;
        return buffer;
    }
}
