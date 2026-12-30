// SPDX-License-Identifier: Apache-2.0
// Phase 4: the D3D12 RHI backend — the IDevice implementation. Windows-only: the whole file is
// behind _WIN32 (the factory never constructs it elsewhere; the CMake gating keeps it out of
// non-Windows builds). See D3D12Device.hpp for the backend's scope notes.
// HLSL generated from RHI/shaders/internal, one string per entry point.
#include "kInternalDepthResolve_vsMain.hpp"
#include "kInternalDepthResolve_psMain.hpp"
#include "RHI/Error.hpp"
#include "RHI/Env.hpp"

#include <atomic>

#include "RHI/d3d12/D3D12Shared.hpp"
#include "RHI/d3d12/D3D12CommandList.hpp"
#include "RHI/d3d12/D3D12Swapchain.hpp" // CreateSwapchain constructs the concrete swapchain

#include <d3dcompiler.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>

#include "RHI/Log.hpp"

// The D3D12Convert.hpp constants are the ABI numbers of the headers this file includes: pin
// them so a drift fails HERE, loudly, instead of corrupting the backend silently.
static_assert(rhi::D3D12Abi::kFormatR8Unorm == DXGI_FORMAT_R8_UNORM);
static_assert(rhi::D3D12Abi::kFormatRG8Unorm == DXGI_FORMAT_R8G8_UNORM);
static_assert(rhi::D3D12Abi::kFormatRGBA8Unorm == DXGI_FORMAT_R8G8B8A8_UNORM);
static_assert(rhi::D3D12Abi::kFormatB8G8R8A8Unorm == DXGI_FORMAT_B8G8R8A8_UNORM);
static_assert(rhi::D3D12Abi::kFormatBC1Unorm == DXGI_FORMAT_BC1_UNORM);
static_assert(rhi::D3D12Abi::kFormatBC3Unorm == DXGI_FORMAT_BC3_UNORM);
static_assert(rhi::D3D12Abi::kFormatBC5Unorm == DXGI_FORMAT_BC5_UNORM);
static_assert(rhi::D3D12Abi::kFormatBC7Unorm == DXGI_FORMAT_BC7_UNORM);
static_assert(rhi::D3D12Abi::kFormatR16G16Float == DXGI_FORMAT_R16G16_FLOAT);
static_assert(rhi::D3D12Abi::kFormatR11G11B10Float == DXGI_FORMAT_R11G11B10_FLOAT);
static_assert(rhi::D3D12Abi::kFormatR16G16B16A16Float == DXGI_FORMAT_R16G16B16A16_FLOAT);
static_assert(rhi::D3D12Abi::kFormatR32G32B32A32Float == DXGI_FORMAT_R32G32B32A32_FLOAT);
static_assert(rhi::D3D12Abi::kFormatD32Float == DXGI_FORMAT_D32_FLOAT);
static_assert(rhi::D3D12Abi::kFormatD24UnormS8Uint == DXGI_FORMAT_D24_UNORM_S8_UINT);
static_assert(rhi::D3D12Abi::kCmpLess == D3D12_COMPARISON_FUNC_LESS);
static_assert(rhi::D3D12Abi::kBlendSrcAlpha == D3D12_BLEND_SRC_ALPHA);
static_assert(rhi::D3D12Abi::kBlendOpRevSubtract == D3D12_BLEND_OP_REV_SUBTRACT);
static_assert(rhi::D3D12Abi::kBlendDstAlpha == D3D12_BLEND_DEST_ALPHA);
static_assert(rhi::D3D12Abi::kBlendInvDstAlpha == D3D12_BLEND_INV_DEST_ALPHA);
static_assert(rhi::D3D12Abi::kBlendDstColor == D3D12_BLEND_DEST_COLOR);
static_assert(rhi::D3D12Abi::kBlendInvDstColor == D3D12_BLEND_INV_DEST_COLOR);
static_assert(rhi::D3D12Abi::kFormatR32G32B32Float == DXGI_FORMAT_R32G32B32_FLOAT);
static_assert(rhi::D3D12Abi::kFormatR32G32Float == DXGI_FORMAT_R32G32_FLOAT);
static_assert(rhi::D3D12Abi::kFormatR32Float == DXGI_FORMAT_R32_FLOAT);
static_assert(rhi::D3D12Abi::kFormatR32Uint == DXGI_FORMAT_R32_UINT);
static_assert(rhi::D3D12Abi::kFilterMinMagLinearMipPoint == D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT);
static_assert(rhi::D3D12Abi::kFilterMinMagMipLinear == D3D12_FILTER_MIN_MAG_MIP_LINEAR);
static_assert(rhi::D3D12Abi::kAddressClamp == D3D12_TEXTURE_ADDRESS_MODE_CLAMP);
static_assert(rhi::D3D12Abi::kFilterAnisotropic == D3D12_FILTER_ANISOTROPIC);
static_assert(rhi::D3D12Abi::kTopoTriangleStrip == D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP); // the IASetPrimitiveTopology values live in d3dcommon.h (no D3D12_-prefixed aliases)
static_assert(rhi::D3D12Abi::kSwapFlagAllowTearing == DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING);
static_assert(rhi::D3D12Abi::kPresentAllowTearing == DXGI_PRESENT_ALLOW_TEARING);
static_assert(rhi::D3D12Abi::kSwapEffectFlipDiscard == DXGI_SWAP_EFFECT_FLIP_DISCARD);

namespace rhi::Dx12 {
    namespace {
        std::string HrMessage(const char* what, HRESULT hr) {
            char buf[16];
            snprintf(buf, sizeof(buf), "%08lx", static_cast<unsigned long>(hr));
            return std::string("D3D12: ") + what + " failed (HRESULT 0x" + buf + ")";
        }
        // The removal reasons GetDeviceRemovedReason can return (the SDK's device-lost guidance):
        // print the WHY next to the hex code, not just the number.
        const char* RemovedReasonText(HRESULT hr) {
            switch (hr) {
                case DXGI_ERROR_DEVICE_HUNG:           return "device hung (an invalid command combination or a TDR timeout)";
                case DXGI_ERROR_DEVICE_REMOVED:        return "adapter physically removed or the driver was upgraded";
                case DXGI_ERROR_DEVICE_RESET:          return "device reset (a badly formed command)";
                case DXGI_ERROR_DRIVER_INTERNAL_ERROR: return "driver internal error (the driver reset itself)";
                case DXGI_ERROR_INVALID_CALL:          return "invalid call (the application submitted invalid data - debug this)";
                case S_OK:                             return "no removal (the adapter was enabled / disabled / reset)";
                default:                               return "unknown removal reason";
            }
        }
    }

    // ---- construction ---------------------------------------------------------------------------
    namespace {
        // D3DCompile through the cache: the compile is the expensive half of pipeline creation.
        bool CompileCached(DeviceImpl& impl, const void* code, size_t size, const char* name, const char* entry,
                           const char* target, ComPtr<ID3DBlob>& blob, ComPtr<ID3DBlob>& errors) {
            const uint64_t key = HashText(target, HashText(entry, HashText({static_cast<const char*>(code), size})));
            const std::vector<std::byte> hit = impl.cache.Find(key);
            if (!hit.empty() && SUCCEEDED(D3DCreateBlob(hit.size(), &blob))) {
                memcpy(blob->GetBufferPointer(), hit.data(), hit.size());
                return true;
            }
            if (FAILED(D3DCompile(code, size, name, nullptr, nullptr, entry, target, 0, 0, &blob, &errors))) return false;
            impl.cache.Store(key, blob->GetBufferPointer(), blob->GetBufferSize());
            return true;
        }

        // Creates a PSO, seeding it with the driver blob from last run. The runtime rejects a blob
        // that does not match the description, so a stale entry costs one retry and is replaced.
        template <typename Desc, typename Create>
        HRESULT CreateCachedPso(DeviceImpl& impl, uint64_t key, Desc& desc, ComPtr<ID3D12PipelineState>& pso, Create&& create) {
            const std::vector<std::byte> hit = impl.cache.Find(key);
            if (!hit.empty()) {
                desc.CachedPSO = {hit.data(), hit.size()};
                if (SUCCEEDED(create(desc, pso))) return S_OK;
                desc.CachedPSO = {};
            }
            const HRESULT hr = create(desc, pso);
            ComPtr<ID3DBlob> cached;
            if (SUCCEEDED(hr) && SUCCEEDED(pso->GetCachedBlob(&cached)))
                impl.cache.Store(key, cached->GetBufferPointer(), cached->GetBufferSize());
            return hr;
        }
    }

    uint64_t D3D12Device::PipelineCacheHits() const { return m_impl->cache.Hits(); }

    D3D12Device::D3D12Device(const DeviceConfig& config, NativeWindow* window) : m_impl(std::make_unique<DeviceImpl>()) {
        (void)window; // the window matters only for the swapchain (created later)

        m_caps = DeviceCaps{};
        m_caps.api = GraphicsAPI::D3D12;
        m_caps.clipDepthZeroToOne = true;  // D3D12's depth range is 0..1
        m_caps.clipYDown = false;          // D3D12 NDC Y points up (WebGPU / GL convention)
        m_caps.minUniformOffsetAlignment = 256; // D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT
        m_caps.maxTexture2D = 16384;
        m_caps.maxBindGroups = 4;
        m_caps.msaaMask = 1 | 2 | 4 | 8;
        m_caps.depthResolve = true;        // sample-zero resolve by a depth-only draw
        m_caps.copyRowPitchAlignment = 256; // D3D12_TEXTURE_DATA_PITCH_ALIGNMENT
        m_caps.compute = true;
        m_caps.storageBuffers = true;
        m_caps.dispatchIndirect = true; // ExecuteIndirect with a dispatch command signature
        m_caps.storageTextures = true; // RWTexture2D: RGBA8Unorm / RGBA16Float / RGBA32Float, write-only
        m_caps.instancing = true;
        m_caps.anisotropy = true;
        m_caps.timestampQueries = true;
        m_caps.pipelineStatistics = false;
        m_caps.asyncReadback = false;
        m_caps.maxPushConstantsSize = 128;
        m_caps.indirectDraw = true;
        m_caps.indirectFirstInstance = true;
        m_caps.readback = true;

        // The debug layer follows DeviceConfig::enableValidation (TITAN_D3D12_DEBUG=1 also forces it on).
        // EnableDebugLayer() is process-wide and REMOVES any D3D12 device that already exists, so call it
        // only once. A validating device should therefore be the first D3D12 device in the process.
        if (config.enableValidation || rhi::detail::EnvOn("TITAN_D3D12_DEBUG")) {
            static std::atomic<bool> layerEnabled{false};
            ComPtr<ID3D12Debug> debug;
            if (layerEnabled) {
                m_impl->debugLayer = true;
            } else if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) {
                debug->EnableDebugLayer();
                layerEnabled = true;
                m_impl->debugLayer = true;
                RHI_LOG_INFO("D3D12 debug layer enabled");
            } else {
                RHI_LOG_WARN("D3D12: the debug layer is requested but not installed (Graphics Tools optional feature)");
            }
        }

        // DRED (Device Removed Extended Data): auto-breadcrumbs + GPU page-fault reporting. The
        // settings must be configured BEFORE any device exists; the results are read on the next
        // removal (DumpDred) and name the command list + op where the GPU died, or the VA and
        // owning allocation that faulted. Off by default: breadcrumbs cost 2-5% GPU time on busy
        // frames. TITAN_D3D12_DRED=1 forces it on; the debug layer enables it
        // too - a diagnostics session either way.
        const bool dredWanted = m_impl->debugLayer || rhi::detail::EnvOn("TITAN_D3D12_DRED");
        if (dredWanted) {
            ComPtr<ID3D12DeviceRemovedExtendedDataSettings> dredSettings;
            if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&dredSettings)))) {
                dredSettings->SetAutoBreadcrumbsEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
                dredSettings->SetPageFaultEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
                m_impl->dredEnabled = true;
                RHI_LOG_INFO("D3D12 DRED diagnostics enabled (auto-breadcrumbs + page-fault reporting)");
            } else {
                RHI_LOG_WARN("D3D12 DRED requested but this Windows runtime does not expose the settings interface");
            }
        }

        RHI_LOG_INFO("D3D12: debug layer {}, DRED {}",
                        m_impl->debugLayer ? "ON" : "off", m_impl->dredEnabled ? "ON" : "off");

        const UINT factoryFlags = m_impl->debugLayer ? DXGI_CREATE_FACTORY_DEBUG : 0;
        if (FAILED(CreateDXGIFactory2(factoryFlags, IID_PPV_ARGS(&m_impl->factory))))
            throw rhi::Error(rhi::ErrorCode::NoCompatibleDevice, "D3D12: CreateDXGIFactory2 failed — no DirectX 12 runtime on this system");

        // A rebuild right after a GPU hang (DXGI_ERROR_DEVICE_HUNG) fails transiently: the
        // driver is still resetting, so D3D12CreateDevice errors on every adapter for a while.
        // The reset commonly needs SECONDS (Windows tears the driver down, restarts it, shows
        // "display driver stopped responding and has recovered", and only then accepts new
        // devices), so the retries back off exponentially and cover ~30 s instead of the fixed
        // 2 s window that gave up while the driver was still wedged.
        constexpr int kCreateAttempts = 8;
        constexpr UINT kRetryDelaysMs[kCreateAttempts] = {250, 500, 1000, 2000, 4000, 8000, 8000, 8000};
        HRESULT lastCreateError = S_OK;
        ComPtr<IDXGIAdapter1> adapter1;
        // TITAN_D3D12_WARP=1 forces Microsoft's software device (CI, or to rule out the driver). No
        // fallback: a run that asked for WARP must not quietly end up on the GPU.
        if (rhi::detail::EnvOn("TITAN_D3D12_WARP")) {
            ComPtr<IDXGIFactory4> factory4;
            if (FAILED(m_impl->factory.As(&factory4)) || FAILED(factory4->EnumWarpAdapter(IID_PPV_ARGS(&adapter1)))
                || FAILED(lastCreateError = D3D12CreateDevice(adapter1.Get(), D3D_FEATURE_LEVEL_11_1, IID_PPV_ARGS(&m_impl->device))))
                throw rhi::Error(rhi::ErrorCode::NoCompatibleDevice, "D3D12: TITAN_D3D12_WARP is set but WARP could not be created");
        }
        for (int attempt = 0; attempt < kCreateAttempts && !m_impl->device; ++attempt) {
            if (attempt > 0) {
                RHI_LOG_WARN("D3D12: device creation attempt {} failed ({}) - retrying in {} ms",
                                attempt, HrMessage("D3D12CreateDevice", lastCreateError), kRetryDelaysMs[attempt]);
                Sleep(kRetryDelaysMs[attempt]);
                m_impl->factory.Reset(); // re-enumerate: the adapter list can change across a TDR
                if (FAILED(CreateDXGIFactory2(factoryFlags, IID_PPV_ARGS(&m_impl->factory)))) continue;
            }
            for (UINT i = 0; m_impl->factory->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter1)) != DXGI_ERROR_NOT_FOUND; ++i) {
                DXGI_ADAPTER_DESC1 desc{};
                adapter1->GetDesc1(&desc);
                if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) continue;
                lastCreateError = D3D12CreateDevice(adapter1.Get(), D3D_FEATURE_LEVEL_11_1, IID_PPV_ARGS(&m_impl->device));
                if (SUCCEEDED(lastCreateError)) break;
                m_impl->device.Reset();
            }
            if (!m_impl->device) {
                // Last resort: the first adapter (the software rasterizer on validation machines).
                if (SUCCEEDED(m_impl->factory->EnumAdapters1(0, &adapter1))) {
                    lastCreateError = D3D12CreateDevice(adapter1.Get(), D3D_FEATURE_LEVEL_11_1, IID_PPV_ARGS(&m_impl->device));
                    if (FAILED(lastCreateError)) m_impl->device.Reset();
                }
            }
        }
        if (!m_impl->device) {
            // Opt-in last resort: render on WARP (software) so a wedged driver does not end the
            // session. Explicitly opt-in - silently switching a game to CPU rendering would be
            // a surprise; the env var documents the intent (TITAN_D3D12_ALLOW_WARP=1).
            if (rhi::detail::EnvOn("TITAN_D3D12_ALLOW_WARP")) {
                RHI_LOG_WARN("D3D12: hardware retries exhausted ({}) - trying the WARP software adapter (TITAN_D3D12_ALLOW_WARP)",
                                HrMessage("D3D12CreateDevice", lastCreateError));
                ComPtr<IDXGIFactory4> factory4;
                ComPtr<IDXGIAdapter1> warp;
                if (SUCCEEDED(m_impl->factory.As(&factory4)) && SUCCEEDED(factory4->EnumWarpAdapter(IID_PPV_ARGS(&warp)))
                    && SUCCEEDED(D3D12CreateDevice(warp.Get(), D3D_FEATURE_LEVEL_11_1, IID_PPV_ARGS(&m_impl->device))))
                    adapter1 = warp; // the swapchain is created against this adapter below
                else
                    lastCreateError = DXGI_ERROR_NOT_FOUND;
            }
        }
        if (!m_impl->device)
            throw rhi::Error(rhi::ErrorCode::NoCompatibleDevice, "D3D12: no usable adapter (feature level 11.1 is required) - last error " + HrMessage("D3D12CreateDevice", lastCreateError)
                + "; a device-hung driver needs a few seconds (sometimes a reboot) before new devices succeed, and TITAN_D3D12_ALLOW_WARP=1 falls back to the software adapter");
        adapter1.As(&m_impl->adapter);
        if (!config.pipelineCachePath.empty()) {
            DXGI_ADAPTER_DESC1 id{};
            adapter1->GetDesc1(&id);
            LARGE_INTEGER driver{};
            (void)adapter1->CheckInterfaceSupport(__uuidof(IDXGIDevice), &driver);
            const uint64_t words[] = {id.VendorId, id.DeviceId, id.SubSysId, id.Revision,
                                      static_cast<uint64_t>(driver.QuadPart), D3D_COMPILER_VERSION};
            m_impl->cacheIdentity = HashBytes(words, sizeof(words));
            m_impl->cachePath = config.pipelineCachePath + ".d3d12";
            m_impl->cache.Load(m_impl->cachePath, m_impl->cacheIdentity);
        }

        if (m_impl->debugLayer && SUCCEEDED(m_impl->device.As(&m_impl->infoQueue))) {
            // Warnings and errors are drained into the engine log; corruption / error messages are
            // never filtered out. (No break-on-severity: a debugger is not required to read them.)
            m_impl->infoQueue->SetMuteDebugOutput(FALSE);
        }

        D3D12MA::ALLOCATOR_DESC allocatorDesc{};
        allocatorDesc.pDevice = m_impl->device.Get();
        allocatorDesc.pAdapter = adapter1.Get();
        // Not D3D12MA_RECOMMENDED_ALLOCATOR_FLAGS: that also turns off zeroing of new heaps.
        allocatorDesc.Flags = D3D12MA::ALLOCATOR_FLAG_MSAA_TEXTURES_ALWAYS_COMMITTED;
        if (FAILED(D3D12MA::CreateAllocator(&allocatorDesc, &m_impl->allocator)))
            throw rhi::Error(rhi::ErrorCode::DeviceCreationFailed, "D3D12: D3D12MA::CreateAllocator failed");

        D3D12_COMMAND_QUEUE_DESC queueDesc{};
        queueDesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        if (FAILED(m_impl->device->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&m_impl->graphicsQueue))))
            throw rhi::Error(rhi::ErrorCode::DeviceCreationFailed, "D3D12: CreateCommandQueue (direct) failed");
        queueDesc.Type = D3D12_COMMAND_LIST_TYPE_COMPUTE;
        m_impl->device->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&m_impl->computeQueue)); // optional
        if (m_impl->computeQueue && FAILED(m_impl->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&m_impl->computeFence))))
            m_impl->computeQueue.Reset(); // no fence, no async queue: compute serializes through graphics
        m_caps.asyncCompute = m_impl->computeQueue && m_impl->computeFence; // a dedicated compute queue (after it exists)
        queueDesc.Type = D3D12_COMMAND_LIST_TYPE_COPY;
        m_impl->device->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&m_impl->copyQueue));    // optional

        if (FAILED(m_impl->device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&m_impl->frameFence))))
            throw rhi::Error(rhi::ErrorCode::DeviceCreationFailed, "D3D12: CreateFence failed");
        m_impl->fenceEvent = CreateEventExW(nullptr, nullptr, 0, EVENT_ALL_ACCESS);
        if (!m_impl->fenceEvent) throw rhi::Error(rhi::ErrorCode::DeviceCreationFailed, "D3D12: CreateEventExW failed");

        auto makeHeap = [&](D3D12_DESCRIPTOR_HEAP_TYPE type, uint32_t count, bool shaderVisible) -> ComPtr<ID3D12DescriptorHeap> {
            D3D12_DESCRIPTOR_HEAP_DESC heapDesc{};
            heapDesc.NumDescriptors = count;
            heapDesc.Type = type;
            heapDesc.Flags = shaderVisible ? D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE : D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
            ComPtr<ID3D12DescriptorHeap> heap;
            if (FAILED(m_impl->device->CreateDescriptorHeap(&heapDesc, IID_PPV_ARGS(&heap))))
                throw rhi::Error(rhi::ErrorCode::DeviceCreationFailed, "D3D12: CreateDescriptorHeap failed");
            return heap;
        };
        m_impl->rtvHeap = makeHeap(D3D12_DESCRIPTOR_HEAP_TYPE_RTV, kRtvHeapSize, false);
        m_impl->dsvHeap = makeHeap(D3D12_DESCRIPTOR_HEAP_TYPE_DSV, kDsvHeapSize, false);
        m_impl->samplerHeap = makeHeap(D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, kSamplerHeapSize, true);
        m_impl->stagingHeap = makeHeap(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kStagingHeapSize, false);
        for (auto& ring : m_impl->frameRings) ring.Init(kShaderVisibleCbvSrvUavPerFrame);
        for (auto& heap : m_impl->frameHeaps) heap = makeHeap(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, kShaderVisibleCbvSrvUavPerFrame, true);

        m_impl->descriptorSizeRtv = m_impl->device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
        m_impl->descriptorSizeDsv = m_impl->device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
        m_impl->descriptorSizeCbvSrvUav = m_impl->device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        m_impl->descriptorSizeSampler = m_impl->device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);

        // The indirect-draw command signatures (the two arg shapes the RHI pins in Descriptors.hpp).
        {
            D3D12_INDIRECT_ARGUMENT_DESC drawArg{};
            drawArg.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DRAW;
            D3D12_COMMAND_SIGNATURE_DESC sigDesc{};
            sigDesc.ByteStride = sizeof(DrawIndirectArgs);
            sigDesc.NumArgumentDescs = 1;
            sigDesc.pArgumentDescs = &drawArg;
            m_impl->device->CreateCommandSignature(&sigDesc, nullptr, IID_PPV_ARGS(&m_impl->signatures.draw));
            D3D12_INDIRECT_ARGUMENT_DESC indexedArg{};
            indexedArg.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED;
            D3D12_COMMAND_SIGNATURE_DESC indexedDesc{};
            indexedDesc.ByteStride = sizeof(DrawIndexedIndirectArgs);
            indexedDesc.NumArgumentDescs = 1;
            indexedDesc.pArgumentDescs = &indexedArg;
            m_impl->device->CreateCommandSignature(&indexedDesc, nullptr, IID_PPV_ARGS(&m_impl->signatures.drawIndexed));
            D3D12_INDIRECT_ARGUMENT_DESC dispatchArg{};
            dispatchArg.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH;
            D3D12_COMMAND_SIGNATURE_DESC dispatchDesc{};
            dispatchDesc.ByteStride = sizeof(DispatchIndirectArgs);
            dispatchDesc.NumArgumentDescs = 1;
            dispatchDesc.pArgumentDescs = &dispatchArg;
            m_impl->device->CreateCommandSignature(&dispatchDesc, nullptr, IID_PPV_ARGS(&m_impl->signatures.dispatch));
        }

        DXGI_ADAPTER_DESC1 desc{};
        m_impl->adapter->GetDesc1(&desc);
        std::wstring name(desc.Description);
        m_impl->gpuInfo.deviceName.assign(name.begin(), name.end());
        m_impl->gpuInfo.vendor = "Microsoft";
        m_impl->gpuInfo.api = GraphicsAPI::D3D12;
        m_impl->gpuInfo.apiVersion = "Direct3D 12 (feature level 11.1)";
        // desc.Revision is the PCIe hardware revision (it printed "Driver: 2"), not the driver.
        // The actual WDDM version comes from CheckInterfaceSupport (the only DXGI-level query);
        // its LARGE_INTEGER decodes a.b.c.d as HIWORD(High).LOWORD(High).HIWORD(Low).LOWORD(Low),
        // e.g. 27.20.100.9704. Fails on some drivers: "unknown" beats a wrong number.
        m_impl->gpuInfo.driver = "unknown";
        LARGE_INTEGER driverVersion{};
        if (SUCCEEDED(m_impl->adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &driverVersion)))
            m_impl->gpuInfo.driver = std::to_string((driverVersion.HighPart >> 16) & 0xFFFF) + '.'
                + std::to_string(driverVersion.HighPart & 0xFFFF) + '.'
                + std::to_string((driverVersion.LowPart >> 16) & 0xFFFF) + '.'
                + std::to_string(driverVersion.LowPart & 0xFFFF);

        {   // DXGI 1.6 can present HDR10; the swapchain still falls back when the display is not in HDR mode
            ComPtr<IDXGIFactory6> factory6;
            m_impl->hdrCapable = SUCCEEDED(m_impl->factory.As(&factory6));
            m_caps.hdr10Output = m_impl->hdrCapable;
        }
        ComPtr<IDXGIFactory5> factory5;
        if (m_impl->factory.As(&factory5) == S_OK) {
            BOOL tearing = FALSE;
            if (SUCCEEDED(factory5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tearing, sizeof(tearing))) && tearing)
                m_impl->tearingAllowed = true;
        }
        // ---- the F1 feature table: every D3D12 feature flag, supported or not -----------------------
        // One CheckFeatureSupport query per OPTIONS struct; a query an old runtime rejects leaves its
        // rows "not supported". Tiers print numerically (the ramp is 0 = not supported) so no exotic
        // enum names are pinned. SDK-gated with D3D12_SDK_VERSION: OPTIONS6-9 need the 20348 SDK.
        {
            const DeviceCaps& caps = m_caps;
            auto newGroup = [&](const char* title) { m_impl->gpuInfo.featureGroups.push_back({title, {}}); return &m_impl->gpuInfo.featureGroups.back(); };
            auto newProps = [&](const char* title) { m_impl->gpuInfo.propertyGroups.push_back({title, {}}); return &m_impl->gpuInfo.propertyGroups.back(); };
            auto addF = [&](GpuFeatureGroup* g, bool supported, bool enabled, const std::string& name) { g->features.push_back({name, supported, enabled}); };
            auto addP = [&](GpuPropertyGroup* g, const char* k, const std::string& v) { g->items.emplace_back(k, v); };
            auto yes = [](BOOL b) { return b != FALSE; };
            auto tier = [](unsigned v) { return v ? "tier " + std::to_string(v) : "not supported"; };
            auto mib = [](UINT64 b) { char buf[32]; snprintf(buf, sizeof(buf), "%u MiB", static_cast<unsigned>(b >> 20)); return std::string(buf); };

            // identity details the generic header lacks: feature level + adapter memory
            {
                D3D12_FEATURE_DATA_FEATURE_LEVELS fls{};
                const D3D_FEATURE_LEVEL requested[] = {D3D_FEATURE_LEVEL_12_1, D3D_FEATURE_LEVEL_12_0, D3D_FEATURE_LEVEL_11_1,
                                                       D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};
                fls.pFeatureLevelsRequested = requested;
                fls.NumFeatureLevels = 6;
                char flName[16] = "?";
                if (SUCCEEDED(m_impl->device->CheckFeatureSupport(D3D12_FEATURE_FEATURE_LEVELS, &fls, sizeof(fls))))
                    snprintf(flName, sizeof(flName), "%u.%u", fls.MaxSupportedFeatureLevel >> 12, (fls.MaxSupportedFeatureLevel >> 8) & 0xF);
                DXGI_ADAPTER_DESC1 desc1{};
                m_impl->adapter->GetDesc1(&desc1);
                GpuPropertyGroup* g = newProps("Device");
                addP(g, "max feature level (driver)", flName);
                addP(g, "feature level (device created)", "11.1");
                addP(g, "dedicated video memory", mib(desc1.DedicatedVideoMemory));
                addP(g, "dedicated system memory", mib(desc1.DedicatedSystemMemory));
                addP(g, "shared system memory", mib(desc1.SharedSystemMemory));
            }

            // what THIS build turns on (mirrors the caps set at construction)
            {
                GpuFeatureGroup* g = newGroup("Engine (this build)");
                addF(g, caps.compute, caps.compute, "Compute shaders");
                addF(g, caps.storageBuffers, caps.storageBuffers, "Storage buffers");
                addF(g, caps.storageTextures, caps.storageTextures, "Storage textures");
                addF(g, caps.instancing, caps.instancing, "Instanced draws");
                addF(g, caps.indirectDraw && caps.indirectFirstInstance, caps.indirectDraw && caps.indirectFirstInstance, "GPU-driven indirect draws");
                addF(g, caps.anisotropy, caps.anisotropy, "Anisotropic filtering");
                addF(g, caps.timestampQueries, caps.timestampQueries, "Timestamp queries");
                addF(g, caps.asyncReadback, caps.asyncReadback, "Async readback");
                addF(g, caps.depthResolve, caps.depthResolve, "Depth resolve");
                addF(g, (caps.msaaMask & 4) != 0, (caps.msaaMask & 4) != 0, "MSAA x4");
                addF(g, (caps.msaaMask & 8) != 0, (caps.msaaMask & 8) != 0, "MSAA x8");
                addF(g, m_impl->tearingAllowed, m_impl->tearingAllowed, "Present tearing (DXGI_FEATURE_PRESENT_ALLOW_TEARING)");
                addF(g, true, true, "Shader cache (driver-managed)");
                addF(g, m_impl->dredEnabled, m_impl->dredEnabled, "DRED device-removal diagnostics");
            }

            D3D12_FEATURE_DATA_D3D12_OPTIONS opt{};
            const bool haveOptions = SUCCEEDED(m_impl->device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &opt, sizeof(opt)));
            if (haveOptions) {
                GpuFeatureGroup* g = newGroup("D3D12 core");
                addF(g, yes(opt.DoublePrecisionFloatShaderOps), false, "Double-precision float shader ops");
                addF(g, yes(opt.OutputMergerLogicOp), false, "Output-merger logic ops");
                addF(g, (opt.MinPrecisionSupport & D3D12_SHADER_MIN_PRECISION_SUPPORT_16_BIT) != 0, false, "16-bit shader min-precision");
                addF(g, (opt.MinPrecisionSupport & D3D12_SHADER_MIN_PRECISION_SUPPORT_10_BIT) != 0, false, "10-bit shader min-precision");
                addF(g, static_cast<unsigned>(opt.TiledResourcesTier) != 0, false, "Tiled resources (" + tier(static_cast<unsigned>(opt.TiledResourcesTier)) + ")");
                addF(g, yes(opt.PSSpecifiedStencilRefSupported), false, "Pixel-shader specified stencil reference");
                addF(g, yes(opt.TypedUAVLoadAdditionalFormats), false, "Typed UAV load, additional formats");
                addF(g, yes(opt.ROVsSupported), false, "Rasterizer-ordered views (ROV)");
                addF(g, static_cast<unsigned>(opt.ConservativeRasterizationTier) != 0, false, "Conservative rasterization (" + tier(static_cast<unsigned>(opt.ConservativeRasterizationTier)) + ")");
                addF(g, yes(opt.StandardSwizzle64KBSupported), false, "64KB standard swizzle");
                addF(g, yes(opt.CrossAdapterRowMajorTextureSupported), false, "Cross-adapter row-major textures");
                addF(g, yes(opt.VPAndRTArrayIndexFromAnyShaderFeedingRasterizerSupportedWithoutGSEmulation), false, "VP/RT array index from any rasterizer-feeding shader");
            }

            {
                GpuFeatureGroup* g = newGroup("Shaders");
                // SHADER_MODEL: the runtime rejects models it does not know (E_INVALIDARG), so walk
                // down from the newest this SDK understands; numeric decode avoids pinning enum names.
                D3D_SHADER_MODEL models[] = {D3D_SHADER_MODEL_6_6, D3D_SHADER_MODEL_6_5, D3D_SHADER_MODEL_6_4,
                                             D3D_SHADER_MODEL_6_3, D3D_SHADER_MODEL_6_2, D3D_SHADER_MODEL_6_1,
                                             D3D_SHADER_MODEL_6_0, D3D_SHADER_MODEL_5_1};
                unsigned highest = 0;
                for (const D3D_SHADER_MODEL model : models) {
                    D3D12_FEATURE_DATA_SHADER_MODEL sm{model};
                    if (SUCCEEDED(m_impl->device->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &sm, sizeof(sm)))) {
                        highest = static_cast<unsigned>(sm.HighestShaderModel);
                        break;
                    }
                }
                for (const unsigned m : {0x66u, 0x65u, 0x64u, 0x63u, 0x62u, 0x61u, 0x60u, 0x51u})
                    addF(g, highest >= m, false, std::string("Shader model ") + std::to_string(m >> 4) + "." + std::to_string(m & 0xF));

                D3D12_FEATURE_DATA_D3D12_OPTIONS1 o1{};
                if (SUCCEEDED(m_impl->device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS1, &o1, sizeof(o1)))) {
                    addF(g, yes(o1.WaveOps), false, "Wave operations (HLSL 6.0)");
                    addF(g, yes(o1.Int64ShaderOps), false, "64-bit integer shader ops");
                    GpuPropertyGroup* lp = newProps("Limits");
                    addP(lp, "wave lanes (min/max)", std::to_string(o1.WaveLaneCountMin) + " / " + std::to_string(o1.WaveLaneCountMax));
                    addP(lp, "total SIMD lanes", std::to_string(o1.TotalLaneCount));
                }
            }

            D3D12_FEATURE_DATA_D3D12_OPTIONS3 o3{};
            const bool haveOptions3 = SUCCEEDED(m_impl->device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS3, &o3, sizeof(o3)));
            {
                GpuFeatureGroup* g = newGroup("Advanced");
                D3D12_FEATURE_DATA_D3D12_OPTIONS2 o2{};
                if (SUCCEEDED(m_impl->device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS2, &o2, sizeof(o2)))) {
                    addF(g, yes(o2.DepthBoundsTestSupported), false, "Depth-bounds test");
                    addF(g, static_cast<unsigned>(o2.ProgrammableSamplePositionsTier) != 0, false,
                         "Programmable sample positions (" + tier(static_cast<unsigned>(o2.ProgrammableSamplePositionsTier)) + ")");
                }
                if (haveOptions3) {
                    addF(g, yes(o3.BarycentricsSupported), false, "Barycentrics (SV_Barycentrics)");
                    addF(g, yes(o3.CopyQueueTimestampQueriesSupported), false, "Copy-queue timestamp queries");
                    addF(g, yes(o3.CastingFullyTypedFormatSupported), false, "Fully-typed format casting");
                    addF(g, static_cast<unsigned>(o3.ViewInstancingTier) != 0, false, "View instancing (" + tier(static_cast<unsigned>(o3.ViewInstancingTier)) + ")");
                }
                D3D12_FEATURE_DATA_D3D12_OPTIONS5 o5{};
                if (SUCCEEDED(m_impl->device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS5, &o5, sizeof(o5)))) {
                    const unsigned rp = static_cast<unsigned>(o5.RenderPassesTier);
                    addF(g, rp != 0, false, rp ? "Render passes (tier " + std::to_string(rp - 1) + ")" : "Render passes");
                    const unsigned rt = static_cast<unsigned>(o5.RaytracingTier);
                    addF(g, rt >= 0x10, false, rt >= 0x20 ? "DXR raytracing 1.1" : rt >= 0x10 ? "DXR raytracing 1.0" : "DXR raytracing");
                }
#if defined(D3D12_SDK_VERSION) && D3D12_SDK_VERSION >= 5
                D3D12_FEATURE_DATA_D3D12_OPTIONS6 o6{};
                if (SUCCEEDED(m_impl->device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS6, &o6, sizeof(o6)))) {
                    addF(g, static_cast<unsigned>(o6.VariableShadingRateTier) != 0, false, "Variable-rate shading (" + tier(static_cast<unsigned>(o6.VariableShadingRateTier)) + ")");
                    addF(g, yes(o6.AdditionalShadingRatesSupported), false, "Additional (2x4 / 4x2 / 4x4) shading rates");
                    addF(g, yes(o6.PerPrimitiveShadingRateSupportedWithViewportIndexing), false, "Per-primitive shading rate with viewport indexing");
                    addF(g, yes(o6.BackgroundProcessingSupported), false, "Background processing");
                }
                D3D12_FEATURE_DATA_D3D12_OPTIONS7 o7{};
                if (SUCCEEDED(m_impl->device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS7, &o7, sizeof(o7)))) {
                    addF(g, static_cast<unsigned>(o7.MeshShaderTier) != 0, false, "Mesh + amplification shaders (" + tier(static_cast<unsigned>(o7.MeshShaderTier)) + ")");
                    addF(g, static_cast<unsigned>(o7.SamplerFeedbackTier) != 0, false, "Sampler feedback (" + tier(static_cast<unsigned>(o7.SamplerFeedbackTier)) + ")");
                }
                D3D12_FEATURE_DATA_D3D12_OPTIONS8 o8{};
                if (SUCCEEDED(m_impl->device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS8, &o8, sizeof(o8))))
                    addF(g, yes(o8.UnalignedBlockTexturesSupported), false, "Unaligned block-compressed textures");
                D3D12_FEATURE_DATA_D3D12_OPTIONS9 o9{};
                if (SUCCEEDED(m_impl->device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS9, &o9, sizeof(o9)))) {
                    addF(g, yes(o9.MeshShaderPipelineStatsSupported), false, "Mesh-shader pipeline statistics");
                    addF(g, yes(o9.MeshShaderSupportsFullRangeRenderTargetArrayIndex), false, "Mesh shaders: full-range RT array index");
                    addF(g, yes(o9.AtomicInt64OnTypedResourceSupported), false, "Typed-resource 64-bit integer atomics");
                    addF(g, yes(o9.AtomicInt64OnGroupSharedSupported), false, "groupshared 64-bit integer atomics");
                    addF(g, yes(o9.DerivativesInMeshAndAmplificationShadersSupported), false, "Derivatives in mesh/amplification shaders");
                }
#endif
            }

            {
                D3D12_FEATURE_DATA_ARCHITECTURE1 arch{};
                arch.NodeIndex = 0;
                if (SUCCEEDED(m_impl->device->CheckFeatureSupport(D3D12_FEATURE_ARCHITECTURE1, &arch, sizeof(arch)))) {
                    GpuPropertyGroup* g = newProps("Architecture");
                    addP(g, "tile-based renderer", yes(arch.TileBasedRenderer) ? "yes" : "no");
                    addP(g, "UMA", yes(arch.UMA) ? "yes" : "no");
                    addP(g, "cache-coherent UMA", yes(arch.CacheCoherentUMA) ? "yes" : "no");
                    addP(g, "isolated MMU", yes(arch.IsolatedMMU) ? "yes" : "no");
                }
            }
            if (haveOptions) {
                D3D12_FEATURE_DATA_GPU_VIRTUAL_ADDRESS_SUPPORT va{};
                GpuPropertyGroup* g = newProps("Limits");
                if (SUCCEEDED(m_impl->device->CheckFeatureSupport(D3D12_FEATURE_GPU_VIRTUAL_ADDRESS_SUPPORT, &va, sizeof(va)))) {
                    addP(g, "max GPU VA bits / resource", std::to_string(va.MaxGPUVirtualAddressBitsPerResource));
                    addP(g, "max GPU VA bits / process", std::to_string(va.MaxGPUVirtualAddressBitsPerProcess));
                }
                addP(g, "resource binding tier", tier(static_cast<unsigned>(opt.ResourceBindingTier)));
                addP(g, "resource heap tier", tier(static_cast<unsigned>(opt.ResourceHeapTier)));
                if (haveOptions3) addP(g, "write-buffer-immediate support flags", std::to_string(static_cast<unsigned>(o3.WriteBufferImmediateSupportFlags)));
            }
        }
        RHI_LOG_INFO("D3D12 device ready: {} ({})", m_impl->gpuInfo.deviceName,
                        m_impl->tearingAllowed ? "tearing allowed" : "no tearing");
    }

    // The DRED output of the last removal: breadcrumbs say which command list died at which op
    // (the driver's progress ring over the recorded command stream); the page-fault output says
    // which GPU VA faulted and which live allocations own it. Both are empty without
    // TITAN_D3D12_DRED / the debug layer, or on drivers without DRED support.
    void DeviceImpl::DumpDred() {
        if (!dredEnabled || !device) return;
        ComPtr<ID3D12DeviceRemovedExtendedData> dred;
        if (FAILED(device.As(&dred))) return;
        D3D12_DRED_AUTO_BREADCRUMBS_OUTPUT breadcrumbs{};
        if (SUCCEEDED(dred->GetAutoBreadcrumbsOutput(&breadcrumbs))) {
            for (auto* node = breadcrumbs.pHeadAutoBreadcrumbNode; node; node = node->pNext) {
                const UINT64 done = node->pLastBreadcrumbValue ? *node->pLastBreadcrumbValue : 0;
                const UINT count = node->BreadcrumbCount;
                const UINT lastOp = done && node->pCommandHistory ? static_cast<UINT>(node->pCommandHistory[(done - 1) % count]) : 0;
                const std::string died = done ? std::string(", died at op index ") + std::to_string((done - 1) % count)
                                                        + " (op code " + std::to_string(lastOp) + ")"
                                              : std::string(" (no ops recorded)");
                RHI_LOG_ERROR("D3D12 DRED: list '{}' on queue '{}': {} of {} ops completed{}",
                                 node->pCommandListDebugNameA ? node->pCommandListDebugNameA : "(unnamed)",
                                 node->pCommandQueueDebugNameA ? node->pCommandQueueDebugNameA : "(unnamed)",
                                 done, count, died);
            }
        }
        D3D12_DRED_PAGE_FAULT_OUTPUT fault{};
        if (SUCCEEDED(dred->GetPageFaultAllocationOutput(&fault))) {
            RHI_LOG_ERROR("D3D12 DRED: page-fault GPU VA 0x{:016X} ({})", fault.PageFaultVA,
                             fault.PageFaultVA ? "an access violation - the allocation list names the owner"
                                               : "no VA - the GPU hung rather than faulted");
            int named = 0;
            for (auto* node = fault.pHeadExistingAllocationNode; node && named < 8; node = node->pNext, ++named)
                RHI_LOG_ERROR("D3D12 DRED: live allocation at/near the fault: '{}' (type {})",
                                 node->ObjectNameA ? node->ObjectNameA : "(unnamed)",
                                 static_cast<unsigned>(node->AllocationType));
        }
    }

    void DeviceImpl::DrainDebugMessages(uint32_t maxMessages) {
        if (!infoQueue) return;
        const UINT64 stored = infoQueue->GetNumStoredMessagesAllowedByRetrievalFilter();
        const UINT64 count = std::min<UINT64>(stored, maxMessages);
        for (UINT64 i = 0; i < count; ++i) {
            SIZE_T length = 0;
            if (FAILED(infoQueue->GetMessage(i, nullptr, &length)) || length == 0) continue;
            std::vector<char> raw(length);
            auto* message = reinterpret_cast<D3D12_MESSAGE*>(raw.data());
            if (FAILED(infoQueue->GetMessage(i, message, &length))) continue;
            switch (message->Severity) {
                case D3D12_MESSAGE_SEVERITY_CORRUPTION:
                case D3D12_MESSAGE_SEVERITY_ERROR:
                    ++debugErrorCount;
                    RHI_LOG_ERROR("D3D12 debug layer [id {}]: {}", static_cast<int>(message->ID), message->pDescription);
                    break;
                case D3D12_MESSAGE_SEVERITY_WARNING:
                    // 820: a clear colour differs from the resource's optimised one, or it has none. TextureDesc
                    // has no preferred clear colour, so this is expected: the clear is correct, only slower.
                    if (message->ID == D3D12_MESSAGE_ID_CLEARRENDERTARGETVIEW_MISMATCHINGCLEARVALUE) break;
                    RHI_LOG_WARN("D3D12 debug layer [id {}]: {}", static_cast<int>(message->ID), message->pDescription);
                    break;
                default: break; // info / message severities are noise
            }
        }
        infoQueue->ClearStoredMessages();
        if (stored > count) RHI_LOG_WARN("D3D12 debug layer: {} more messages dropped this frame", static_cast<unsigned long long>(stored - count));
    }

    bool D3D12Device::HasDebugLayer() const { return m_impl->infoQueue != nullptr; }

    uint64_t D3D12Device::DebugErrorCount() {
        m_impl->DrainDebugMessages(UINT32_MAX);
        return m_impl->debugErrorCount;
    }

    D3D12Device::~D3D12Device() {
        if (m_impl) {
            WaitIdle();
            m_impl->cache.SaveIfDirty(m_impl->cachePath, m_impl->cacheIdentity);
            // Release whatever the application did not Destroy. D3D12 keeps a device alive while any
            // child is, and then hands that same (possibly removed) device to the next CreateDevice.
            const auto release = [](void*& object) {
                if (object) static_cast<IUnknown*>(object)->Release();
                object = nullptr;
            };
            const auto releaseMemory = [&](void*& resource, void*& allocation) {
                release(resource); // the resource first, then its memory
                release(allocation);
            };
            m_buffers.ForEach([&](auto, BufferRec& r) { releaseMemory(r.resource, r.allocation); });
            m_textures.ForEach([&](auto, TextureRec& r) { releaseMemory(r.resource, r.allocation); });
            m_pipelines.ForEach([&](auto, PipelineRec& r) { release(r.pso); release(r.rootSignature); });
            m_computePipelines.ForEach([&](auto, PipelineRec& r) { release(r.pso); release(r.rootSignature); });
            m_queryPools.ForEach([&](auto, QueryPoolRec& r) { release(r.heap); releaseMemory(r.readback, r.readbackAllocation); });
            for (auto& [key, blit] : m_impl->blitPipelines) {
                release(blit->pso);
                release(blit->rootSignature);
                delete blit;
            }
            m_impl->blitPipelines.clear();
            if (m_impl->fenceEvent) CloseHandle(m_impl->fenceEvent);
        }
    }

    std::unique_ptr<IDevice> CreateD3D12Device(const DeviceConfig& config, NativeWindow& window) {
        return std::make_unique<D3D12Device>(config, &window);
    }

    GpuInfo D3D12Device::GetGpuInfo() const { return m_impl->gpuInfo; }

    NativeDeviceHandles D3D12Device::GetNativeHandles() const {
        NativeDeviceHandles h;
        h.api = GraphicsAPI::D3D12;
        h.device = m_impl->device.Get();
        h.queue = m_impl->graphicsQueue.Get();
        return h;
    }

    bool D3D12Device::IsDeviceLost() const { return m_deviceLost; }
    void D3D12Device::InjectDeviceLossForTesting() { m_deviceLost = true; }

    // ---- DeviceImpl helpers ---------------------------------------------------------------------
    namespace {
        // Copy `bytes` of `data` into the staging mapping at `at`: flat when no pitch pair is
        // given, otherwise row by row with the destination pitch D3D12 mandates (256-aligned
        // RowPitch — a tight pitch is an invalid placed footprint).
        void StageRows(void* base, uint64_t at, uint64_t bytes, const std::byte* data, uint64_t srcPitch, uint64_t dstPitch) {
            auto* dst = static_cast<uint8_t*>(base) + at;
            if (srcPitch == 0 || dstPitch <= srcPitch) { std::memcpy(dst, data, bytes); return; }
            const uint64_t rows = bytes / srcPitch;
            for (uint64_t r = 0; r < rows; ++r)
                std::memcpy(dst + r * dstPitch, data + r * srcPitch, srcPitch);
            std::memcpy(dst + rows * dstPitch, data + rows * srcPitch, bytes % srcPitch);
        }
    }

    void DeviceImpl::DrainGraphicsQueue() {
        const uint64_t value = ++fenceSignalValue;
        graphicsQueue->Signal(frameFence.Get(), value);
        frameFence->SetEventOnCompletion(value, fenceEvent);
        WaitForSingleObject(fenceEvent, INFINITE);
    }

    std::optional<uint32_t> DeviceImpl::AllocateFrameDescriptor() {
        DescriptorRing& ring = frameRings[currentSlot];
        const std::optional<uint32_t> slot = ring.Allocate();
        if (!slot && ring.ShouldReport())
            RHI_LOG_ERROR("D3D12: more than {} descriptors in one frame; the rest of its bindings are dropped",
                          kShaderVisibleCbvSrvUavPerFrame - 1);
        return slot;
    }

    HRESULT DeviceImpl::CreateMemory(D3D12_HEAP_TYPE heap, const D3D12_RESOURCE_DESC& desc, D3D12_RESOURCE_STATES state,
                                     const D3D12_CLEAR_VALUE* clear, bool committed, GpuMemory& out) {
        D3D12MA::ALLOCATION_DESC allocationDesc{};
        allocationDesc.HeapType = heap;
        if (committed) allocationDesc.Flags = D3D12MA::ALLOCATION_FLAG_COMMITTED;
        GpuMemory made;
        const HRESULT hr = allocator->CreateResource(&allocationDesc, &desc, state, clear, &made.allocation,
                                                     IID_PPV_ARGS(&made.resource));
        if (SUCCEEDED(hr)) out = std::move(made);
        return hr;
    }

    DeviceImpl::UploadList* DeviceImpl::AcquireUploadList() {
        const uint64_t completed = frameFence->GetCompletedValue();
        for (UploadList& upload : uploadLists) {
            if (upload.fence > completed) continue; // the GPU may still be executing it
            if (FAILED(upload.allocator->Reset()) || FAILED(upload.list->Reset(upload.allocator.Get(), nullptr))) continue;
            return &upload;
        }
        UploadList made;
        if (FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&made.allocator)))) return nullptr;
        if (FAILED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, made.allocator.Get(), nullptr, IID_PPV_ARGS(&made.list)))) return nullptr;
        uploadLists.push_back(std::move(made)); // a new list starts open (recording)
        return &uploadLists.back();
    }

    void DeviceImpl::SubmitUpload(UploadList& upload, bool block) {
        upload.list->Close();
        ID3D12CommandList* lists[] = {upload.list.Get()};
        graphicsQueue->ExecuteCommandLists(1, lists);
        const uint64_t signal = ++fenceSignalValue;
        graphicsQueue->Signal(frameFence.Get(), signal);
        upload.fence = signal; // the pooled list is reusable once the frame fence reaches this value
        if (block) {
            frameFence->SetEventOnCompletion(signal, fenceEvent);
            WaitForSingleObject(fenceEvent, INFINITE);
        }
    }

    DeviceImpl::StagingSlice DeviceImpl::EnsureStagingBytes(uint64_t bytes, const std::byte* data, uint64_t srcPitch, uint64_t dstPitch) {
        // A write larger than the whole ring gets a DEDICATED buffer: carving it into the ring
        // would memcpy and copy OUT OF BOUNDS (this was the DXGI_ERROR_DEVICE_REMOVED the
        // clustered-lighting buffers tripped over — scene.lightClusters exceeds 32 MiB). The
        // previous dedicated buffer is parked in retiredStaging until its frame slot retires (uploads inside a
        // frame no longer wait for the GPU one by one), so replacing it is safe.
        // The ring is split into one region per frame slot: frame N must not overwrite the staging bytes
        // of frame N-1, whose copies are still executing (BeginFrame only waits the slot's OWN fence).
        constexpr uint64_t kSlotRegion = kStagingUploadSize / 3 / D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT * D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT;
        if (bytes > kSlotRegion) {
            if (dedicatedStaging.resource) retiredStaging[currentSlot].push_back(std::move(dedicatedStaging));
            dedicatedStaging = {};
            D3D12_RESOURCE_DESC rd{};
            rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
            rd.Width = bytes;
            rd.Height = 1; rd.DepthOrArraySize = 1; rd.MipLevels = 1; rd.Format = DXGI_FORMAT_UNKNOWN;
            rd.SampleDesc.Count = 1; rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
            if (FAILED(CreateMemory(D3D12_HEAP_TYPE_UPLOAD, rd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, false, dedicatedStaging))) return {};
            D3D12_RANGE noRead{0, 0};
            void* mapped = nullptr;
            if (FAILED(dedicatedStaging.resource->Map(0, &noRead, &mapped))) return {};
            StageRows(mapped, 0, bytes, data, srcPitch, dstPitch);
            return {dedicatedStaging.resource.Get(), 0};
        }
        if (!stagingUpload.resource) {
            D3D12_RESOURCE_DESC rd{};
            rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
            rd.Width = kStagingUploadSize;
            rd.Height = 1; rd.DepthOrArraySize = 1; rd.MipLevels = 1; rd.Format = DXGI_FORMAT_UNKNOWN;
            rd.SampleDesc.Count = 1; rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
            if (FAILED(CreateMemory(D3D12_HEAP_TYPE_UPLOAD, rd, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, false, stagingUpload))) return {};
            D3D12_RANGE noRead{0, 0};
            if (FAILED(stagingUpload.resource->Map(0, &noRead, reinterpret_cast<void**>(&stagingMapped)))) return {};
            stagingSize = kStagingUploadSize;
        }
        // Carves align to 512 (D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT — the footprint Offset
        // requirement); a carve that would overrun the ring wraps. bytes <= ring size here.
        const uint64_t regionBase = currentSlot * kSlotRegion;
        const uint64_t aligned = (stagingUsed + D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT - 1) / D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT * D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT;
        const bool wraps = aligned + bytes > kSlotRegion;
        // Uploads no longer wait one by one: copies already queued from this region may still be pending, so a
        // wrap (which rewrites the region from its start) first lets the GPU finish them. Rare: 10 MiB per frame slot.
        if (wraps && stagingUsed > 0) DrainGraphicsQueue();
        const uint64_t local = wraps ? 0 : aligned; // wraps inside the slot's own region
        stagingUsed = local + bytes;
        const uint64_t at = regionBase + local;
        StageRows(stagingMapped, at, bytes, data, srcPitch, dstPitch);
        return {stagingUpload.resource.Get(), at};
    }

    PipelineRec* DeviceImpl::EnsureBlitPipeline(D3D12CommandList& list, bool nearest, uint32_t rtvFormat,
                                                const char* vsSource, const char* psSource) {
        (void)list;
        // One PSO per (filter, destination format): a PSO's RTV format must equal the bound RTV's.
        const uint32_t key = (nearest ? 1u : 0u) | (rtvFormat << 1);
        auto it = blitPipelines.find(key);
        if (it != blitPipelines.end()) return it->second;

        ComPtr<ID3DBlob> vs, ps, errors;
        if (FAILED(D3DCompile(vsSource, strlen(vsSource), "TitanBlit", nullptr, nullptr, "vsMain", "vs_5_1", 0, 0, &vs, &errors)) ||
            FAILED(D3DCompile(psSource, strlen(psSource), "TitanBlit", nullptr, nullptr, "psMain", "ps_5_1", 0, 0, &ps, &errors))) {
            return nullptr;
        }
        // One root signature: [0] the source mip (one 32-bit word) + [1] the source SRV table,
        // and a Linear/Point static sampler (the registers the embedded blit HLSL declares).
        D3D12_ROOT_PARAMETER params[2];
        params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[0].Constants.Num32BitValues = 5; // float4 uvRect, uint srcMip
        params[0].Constants.ShaderRegister = 0;
        params[0].Constants.RegisterSpace = 0;
        params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        D3D12_DESCRIPTOR_RANGE range{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND};
        params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[1].DescriptorTable.NumDescriptorRanges = 1;
        params[1].DescriptorTable.pDescriptorRanges = &range;
        params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        D3D12_STATIC_SAMPLER_DESC sampler{};
        sampler.Filter = nearest ? D3D12_FILTER_MIN_MAG_MIP_POINT : D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        sampler.MaxAnisotropy = 1;
        sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
        sampler.MinLOD = 0.0f;
        sampler.MaxLOD = D3D12_FLOAT32_MAX; // MaxLOD 0 would clamp SampleLevel(srcMip) to mip 0: every generated mip a copy of mip 0
        sampler.ShaderRegister = 0;
        D3D12_ROOT_SIGNATURE_DESC rsDesc{};
        rsDesc.NumParameters = 2;
        rsDesc.pParameters = params;
        rsDesc.NumStaticSamplers = 1;
        rsDesc.pStaticSamplers = &sampler;
        ComPtr<ID3DBlob> sig;
        if (FAILED(D3D12SerializeRootSignature(&rsDesc, D3D_ROOT_SIGNATURE_VERSION_1_0, &sig, nullptr))) return nullptr;
        ComPtr<ID3D12RootSignature> rootSignature;
        if (FAILED(device->CreateRootSignature(0, sig->GetBufferPointer(), sig->GetBufferSize(), IID_PPV_ARGS(&rootSignature)))) return nullptr;

        D3D12_GRAPHICS_PIPELINE_STATE_DESC psoDesc{};
        psoDesc.pRootSignature = rootSignature.Get();
        psoDesc.VS = {vs->GetBufferPointer(), vs->GetBufferSize()};
        psoDesc.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
        psoDesc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        psoDesc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        psoDesc.RasterizerState.DepthClipEnable = TRUE;
        psoDesc.DepthStencilState.DepthEnable = FALSE;
        {
            // Fully specified (no zero-valued enums): opaque copy, stencil ops keep/always.
            D3D12_RENDER_TARGET_BLEND_DESC& rt = psoDesc.BlendState.RenderTarget[0];
            rt.SrcBlend = D3D12_BLEND_ONE; rt.DestBlend = D3D12_BLEND_ZERO; rt.BlendOp = D3D12_BLEND_OP_ADD;
            rt.SrcBlendAlpha = D3D12_BLEND_ONE; rt.DestBlendAlpha = D3D12_BLEND_ZERO; rt.BlendOpAlpha = D3D12_BLEND_OP_ADD;
            rt.LogicOp = D3D12_LOGIC_OP_NOOP;
            rt.RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
            const D3D12_DEPTH_STENCILOP_DESC keep{D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP, D3D12_COMPARISON_FUNC_ALWAYS};
            psoDesc.DepthStencilState.FrontFace = keep;
            psoDesc.DepthStencilState.BackFace = keep;
            psoDesc.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
        }
        psoDesc.SampleMask = UINT_MAX; // a zero sample mask discards EVERY pixel: the blit would draw nothing
        psoDesc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        psoDesc.NumRenderTargets = 1;
        psoDesc.RTVFormats[0] = static_cast<DXGI_FORMAT>(rtvFormat);
        psoDesc.SampleDesc.Count = 1;
        ComPtr<ID3D12PipelineState> pso;
        if (FAILED(device->CreateGraphicsPipelineState(&psoDesc, IID_PPV_ARGS(&pso)))) return nullptr;

        // The blit PSO lives outside the handle pools (device-lifetime).
        auto* rec = new PipelineRec();
        rec->pso = pso.Detach();
        rec->rootSignature = rootSignature.Detach();
        rec->topology = PrimitiveTopology::TriangleList;
        rec->name = nearest ? "d3d12.blit.nearest" : "d3d12.blit.linear";
        rec->alive = true;
        blitPipelines[key] = rec;
        return rec;
    }

    PipelineRec* DeviceImpl::EnsureDepthResolvePipeline(uint32_t dsvFormat) {
        const uint32_t key = 0x80000000u | dsvFormat; // shares blitPipelines: released with them
        if (const auto it = blitPipelines.find(key); it != blitPipelines.end()) return it->second;
        const char* vsSource = reinterpret_cast<const char*>(kInternalDepthResolve_vsMain);
        const char* psSource = reinterpret_cast<const char*>(kInternalDepthResolve_psMain);
        ComPtr<ID3DBlob> vs, ps, sig, errors;
        if (FAILED(D3DCompile(vsSource, strlen(vsSource), "TitanDepthResolve", nullptr, nullptr, "vsMain", "vs_5_1", 0, 0, &vs, &errors)) ||
            FAILED(D3DCompile(psSource, strlen(psSource), "TitanDepthResolve", nullptr, nullptr, "psMain", "ps_5_1", 0, 0, &ps, &errors))) return nullptr;
        D3D12_DESCRIPTOR_RANGE range{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 0, D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND};
        D3D12_ROOT_PARAMETER param{};
        param.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        param.DescriptorTable = {1, &range};
        param.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
        D3D12_ROOT_SIGNATURE_DESC rs{};
        rs.NumParameters = 1;
        rs.pParameters = &param;
        ComPtr<ID3D12RootSignature> rootSignature;
        if (FAILED(D3D12SerializeRootSignature(&rs, D3D_ROOT_SIGNATURE_VERSION_1_0, &sig, &errors)) ||
            FAILED(device->CreateRootSignature(0, sig->GetBufferPointer(), sig->GetBufferSize(), IID_PPV_ARGS(&rootSignature)))) return nullptr;
        D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
        desc.pRootSignature = rootSignature.Get();
        desc.VS = {vs->GetBufferPointer(), vs->GetBufferSize()};
        desc.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
        desc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        desc.RasterizerState.DepthClipEnable = TRUE;
        desc.DepthStencilState.DepthEnable = TRUE;
        desc.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
        desc.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
        const D3D12_DEPTH_STENCILOP_DESC keep{D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP, D3D12_STENCIL_OP_KEEP, D3D12_COMPARISON_FUNC_ALWAYS};
        desc.DepthStencilState.FrontFace = keep;
        desc.DepthStencilState.BackFace = keep;
        desc.SampleMask = UINT_MAX;
        desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        desc.DSVFormat = static_cast<DXGI_FORMAT>(dsvFormat);
        desc.SampleDesc.Count = 1;
        ComPtr<ID3D12PipelineState> pso;
        if (FAILED(device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&pso)))) return nullptr;
        auto* rec = new PipelineRec();
        rec->pso = pso.Detach();
        rec->rootSignature = rootSignature.Detach();
        rec->alive = true;
        blitPipelines[key] = rec;
        return rec;
    }

    // ---- resources ------------------------------------------------------------------------------
    BufferHandle D3D12Device::CreateBuffer(const BufferDesc& desc, std::span<const std::byte> initialData) {
        if (desc.size == 0) return {};
        const D3D12_HEAP_TYPE heapType = desc.memory == MemoryType::Upload ? D3D12_HEAP_TYPE_UPLOAD
            : desc.memory == MemoryType::Readback ? D3D12_HEAP_TYPE_READBACK : D3D12_HEAP_TYPE_DEFAULT;

        D3D12_RESOURCE_DESC rd{};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        rd.Width = desc.size;
        rd.Height = 1; rd.DepthOrArraySize = 1; rd.MipLevels = 1;
        rd.Format = DXGI_FORMAT_UNKNOWN;
        rd.SampleDesc.Count = 1;
        rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        // GPU-written buffers (compute output) need the UAV flag; only a default-heap buffer can have it.
        const bool tracked = heapType == D3D12_HEAP_TYPE_DEFAULT && HasFlag(desc.usage, BufferUsage::Storage);
        rd.Flags = tracked ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS : D3D12_RESOURCE_FLAG_NONE;

        const D3D12_RESOURCE_STATES initialState = heapType == D3D12_HEAP_TYPE_UPLOAD ? D3D12_RESOURCE_STATE_GENERIC_READ
            : heapType == D3D12_HEAP_TYPE_READBACK ? D3D12_RESOURCE_STATE_COPY_DEST
            : D3D12_RESOURCE_STATE_COMMON;

        // GPU-written buffers stay committed: they keep the zero-filled start that shaders may rely on.
        GpuMemory memory;
        const HRESULT hr = m_impl->CreateMemory(heapType, rd, initialState, nullptr, tracked, memory);
        ComPtr<ID3D12Resource>& resource = memory.resource;
        if (FAILED(hr)) {
            if (hr == DXGI_ERROR_DEVICE_REMOVED && m_impl->device) { // the removal reason IS the diagnosis
                const HRESULT reason = m_impl->device->GetDeviceRemovedReason();
                RHI_LOG_ERROR("D3D12: device was removed - GetDeviceRemovedReason 0x{:08X} ({})", static_cast<unsigned>(reason), RemovedReasonText(reason));
                m_impl->DumpDred();
                m_impl->DrainDebugMessages();
            }
            RHI_LOG_WARN("D3D12: buffer '{}' failed ({})", desc.name, HrMessage("CreateResource", hr));
            return {};
        }

        const BufferHandle handle = m_buffers.Allocate({});
        auto* rec = m_buffers.Get(handle);
        *rec = BufferRec{};
        rec->size = desc.size;
        rec->usage = desc.usage;
        rec->memory = desc.memory;
        rec->name = desc.name;
        rec->tracked = tracked;
        rec->state = static_cast<uint32_t>(D3D12_RESOURCE_STATE_COMMON);
        rec->alive = true;
        // The local ComPtr stays owning for now: Map / GetGPUVirtualAddress / the initial-upload
        // CopyBufferRegion below all use it. The record takes ownership LAST — this was the
        // W32/0xC0000005 at the Map (Detach() nulled the ComPtr mid-setup).

        if (heapType != D3D12_HEAP_TYPE_DEFAULT) {
            D3D12_RANGE noRead{0, 0};
            if (FAILED(resource->Map(0, heapType == D3D12_HEAP_TYPE_READBACK ? nullptr : &noRead, &rec->cpuAddress))) {
                m_buffers.Free(handle);
                return {};
            }
            // Reused heap space holds old bytes; committed resources used to start at zero.
            std::memset(rec->cpuAddress, 0, static_cast<size_t>(desc.size));
        }
        rec->gpuAddress = resource->GetGPUVirtualAddress();

        if (!initialData.empty()) {
            const uint64_t bytes = std::min<uint64_t>(initialData.size(), desc.size);
            if (desc.memory == MemoryType::Upload) {
                std::memcpy(rec->cpuAddress, initialData.data(), bytes);
            } else if (desc.memory == MemoryType::GpuOnly) {
                // Queue-ordered initial upload: a one-off list + a blocking submit (the
                // CreateBuffer contract: the data is visible before the handle is used).
                ComPtr<ID3D12CommandAllocator> allocator;
                m_impl->device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator));
                ComPtr<ID3D12GraphicsCommandList> list;
                m_impl->device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocator.Get(), nullptr, IID_PPV_ARGS(&list));
                const DeviceImpl::StagingSlice staging = m_impl->EnsureStagingBytes(bytes, initialData.data());
                if (staging.resource) {
                    list->CopyBufferRegion(resource.Get(), 0, staging.resource, staging.offset, bytes);
                    list->Close();
                    ID3D12CommandList* lists[] = {list.Get()};
                    m_impl->graphicsQueue->ExecuteCommandLists(1, lists);
                    const uint64_t signal = ++m_impl->fenceSignalValue;
                    m_impl->graphicsQueue->Signal(m_impl->frameFence.Get(), signal);
                    m_impl->frameFence->SetEventOnCompletion(signal, m_impl->fenceEvent);
                    WaitForSingleObject(m_impl->fenceEvent, INFINITE);
                }
            } else {
                std::memcpy(rec->cpuAddress, initialData.data(), bytes);
            }
        }
        rec->resource = resource.Detach(); // the record owns the resource from here on (see NOTE above)
        rec->allocation = memory.allocation.Detach();
        return handle;
    }

    TextureHandle D3D12Device::CreateTexture(const TextureDesc& desc, std::span<const std::byte> initialData) {
        if (desc.width == 0 || desc.height == 0) return {};
        DXGI_FORMAT format = static_cast<DXGI_FORMAT>(ToDxgiFormat(desc.format));
        if (format == DXGI_FORMAT_UNKNOWN) return {};

        D3D12_RESOURCE_FLAGS flags = D3D12_RESOURCE_FLAG_NONE;
        if (HasFlag(desc.usage, TextureUsage::RenderTarget)) flags |= D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        if (HasFlag(desc.usage, TextureUsage::DepthStencil)) flags |= D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
        if (HasFlag(desc.usage, TextureUsage::Storage)) flags |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        // GenerateMipmaps renders level N-1 into level N (the blit): the resource needs ALLOW_RENDER_TARGET
        // even though the caller only asked for Sampled. (Block-compressed and depth formats cannot be
        // render targets; those never go through the blit.)
        if (desc.mipLevels > 1 && HasFlag(desc.usage, TextureUsage::Sampled) && !HasFlag(desc.usage, TextureUsage::DepthStencil)
            && FormatBlockHeight(desc.format) == 1)
            flags |= D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;

        // A depth texture that is also SAMPLED (the shadow maps, the 1x1 shadow fallback) needs three
        // different formats in D3D12: the resource must be TYPELESS, the DSV uses the depth format and
        // the SRV a colour-compatible one. Creating the SRV with DXGI_FORMAT_D32_FLOAT is an invalid
        // call: the runtime removes the device (DXGI_ERROR_INVALID_CALL) and every later
        // CreateCommittedResource reports DEVICE_REMOVED - the failure at 'scene.lights'.
        const DXGI_FORMAT dsvFormat = format;
        DXGI_FORMAT srvFormat = format;
        D3D12_CLEAR_VALUE depthClear{}; // the typed depth format, taken before it becomes typeless
        depthClear.Format = format;
        depthClear.DepthStencil.Depth = 1.0f;
        if (HasFlag(desc.usage, TextureUsage::DepthStencil)) {
            switch (format) {
                case DXGI_FORMAT_D32_FLOAT:         format = DXGI_FORMAT_R32_TYPELESS; srvFormat = DXGI_FORMAT_R32_FLOAT; break;
                case DXGI_FORMAT_D24_UNORM_S8_UINT: format = DXGI_FORMAT_R24G8_TYPELESS; srvFormat = DXGI_FORMAT_R24_UNORM_X8_TYPELESS; break;
                case DXGI_FORMAT_D16_UNORM:         format = DXGI_FORMAT_R16_TYPELESS; srvFormat = DXGI_FORMAT_R16_UNORM; break;
                default: break;
            }
        }

        D3D12_RESOURCE_DIMENSION dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        uint16_t depthOrLayers = static_cast<uint16_t>(desc.arrayLayers ? desc.arrayLayers : 1);
        if (desc.dimension == TextureViewDimension::D3) {
            dimension = D3D12_RESOURCE_DIMENSION_TEXTURE3D;
            depthOrLayers = static_cast<uint16_t>(desc.depth ? desc.depth : 1);
        }

        D3D12_RESOURCE_DESC rd{};
        rd.Dimension = dimension;
        rd.Width = desc.width;
        rd.Height = desc.height;
        rd.DepthOrArraySize = depthOrLayers;
        rd.MipLevels = static_cast<uint16_t>(desc.mipLevels ? desc.mipLevels : 1);
        rd.Format = format;
        rd.SampleDesc.Count = desc.samples ? desc.samples : 1;
        rd.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
        rd.Flags = flags;

        // Render, depth and storage targets get their own heap: a placed one must be initialised before
        // first use. Textures flagged RENDER_TARGET only for mip generation are discarded there instead.
        const bool committed = HasFlag(desc.usage, TextureUsage::RenderTarget)
            || HasFlag(desc.usage, TextureUsage::DepthStencil) || HasFlag(desc.usage, TextureUsage::Storage);
        GpuMemory memory;
        const HRESULT hr = m_impl->CreateMemory(D3D12_HEAP_TYPE_DEFAULT, rd, D3D12_RESOURCE_STATE_COMMON,
            HasFlag(desc.usage, TextureUsage::DepthStencil) ? &depthClear : nullptr, committed, memory);
        if (FAILED(hr)) {
            if (hr == DXGI_ERROR_DEVICE_REMOVED && m_impl->device) { // the removal reason IS the diagnosis
                const HRESULT reason = m_impl->device->GetDeviceRemovedReason();
                RHI_LOG_ERROR("D3D12: device was removed - GetDeviceRemovedReason 0x{:08X} ({})", static_cast<unsigned>(reason), RemovedReasonText(reason));
                m_impl->DumpDred();
                m_impl->DrainDebugMessages();
            }
            RHI_LOG_WARN("D3D12: texture '{}' failed ({})", desc.name, HrMessage("CreateResource", hr));
            return {};
        }

        const TextureHandle handle = m_textures.Allocate({});
        auto* rec = m_textures.Get(handle);
        *rec = TextureRec{};
        rec->resource = memory.resource.Detach();
        rec->allocation = memory.allocation.Detach();
        rec->width = desc.width;
        rec->height = desc.height;
        rec->mipLevels = rd.MipLevels;
        rec->arrayLayers = desc.arrayLayers ? desc.arrayLayers : 1;
        rec->depth = desc.depth;
        rec->format = desc.format;
        rec->usage = desc.usage;
        rec->dimension = desc.dimension;
        rec->samples = desc.samples ? desc.samples : 1;
        rec->name = desc.name;
        rec->alive = true;

        // A full heap fails the whole texture; Destroy returns whatever slots it already got.
        const auto full = [&](const char* heap) {
            RHI_LOG_ERROR("D3D12: the {} descriptor heap is full; texture '{}' was not created", heap, desc.name ? desc.name : "");
            Destroy(handle);
            return TextureHandle{};
        };

        // Persistent SRV in the CPU-visible staging heap (bind groups copy it per frame).
        if (HasFlag(rec->usage, TextureUsage::Sampled) || HasFlag(rec->usage, TextureUsage::CopySrc)
            || (rec->samples > 1 && HasFlag(rec->usage, TextureUsage::DepthStencil))) {
            D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
            srv.Format = srvFormat;
            srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            switch (rec->dimension) {
                case TextureViewDimension::D2:
                    srv.ViewDimension = rec->samples > 1 ? D3D12_SRV_DIMENSION_TEXTURE2DMS : D3D12_SRV_DIMENSION_TEXTURE2D;
                    if (rec->samples == 1) srv.Texture2D.MipLevels = rec->mipLevels;
                    break;
                case TextureViewDimension::D2Array:
                    srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
                    srv.Texture2DArray.MipLevels = rec->mipLevels;
                    srv.Texture2DArray.ArraySize = rec->arrayLayers;
                    break;
                case TextureViewDimension::Cube:
                    srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURECUBE;
                    srv.TextureCube.MipLevels = rec->mipLevels;
                    break;
                case TextureViewDimension::D3:
                    srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
                    srv.Texture3D.MipLevels = rec->mipLevels;
                    break;
            }
            const std::optional<uint32_t> slot = m_impl->stagingSlots.Allocate();
            if (!slot) return full("shader-resource");
            rec->srvOffset = static_cast<uint64_t>(*slot) * m_impl->descriptorSizeCbvSrvUav;
            D3D12_CPU_DESCRIPTOR_HANDLE cpu = m_impl->stagingHeap->GetCPUDescriptorHandleForHeapStart();
            cpu.ptr += static_cast<SIZE_T>(rec->srvOffset);
            m_impl->device->CreateShaderResourceView(static_cast<ID3D12Resource*>(rec->resource), &srv, cpu);
        }
        // Storage textures: a typed UAV per mip level (the bind group picks the level).
        if (HasFlag(rec->usage, TextureUsage::Storage) && rec->dimension == TextureViewDimension::D2 && rec->samples == 1
            && !IsDepthFormat(rec->format)) {
            const std::optional<uint32_t> first = m_impl->stagingSlots.Allocate(rec->mipLevels);
            if (!first) return full("shader-resource");
            rec->uavOffset = static_cast<uint64_t>(*first) * m_impl->descriptorSizeCbvSrvUav;
            for (uint32_t mip = 0; mip < rec->mipLevels; ++mip) {
                D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};
                uav.Format = static_cast<DXGI_FORMAT>(ToDxgiFormat(rec->format));
                uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
                uav.Texture2D.MipSlice = mip;
                D3D12_CPU_DESCRIPTOR_HANDLE cpu = m_impl->stagingHeap->GetCPUDescriptorHandleForHeapStart();
                cpu.ptr += static_cast<SIZE_T>(*first + mip) * m_impl->descriptorSizeCbvSrvUav;
                m_impl->device->CreateUnorderedAccessView(static_cast<ID3D12Resource*>(rec->resource), nullptr, &uav, cpu);
            }
        }
        if (HasFlag(rec->usage, TextureUsage::RenderTarget)) {
            D3D12_RENDER_TARGET_VIEW_DESC rtv{};
            rtv.Format = format;
            rtv.ViewDimension = rec->samples > 1 ? D3D12_RTV_DIMENSION_TEXTURE2DMS : D3D12_RTV_DIMENSION_TEXTURE2D;
            const std::optional<uint32_t> slot = m_impl->rtvSlots.Allocate();
            if (!slot) return full("render-target");
            rec->rtvOffset = static_cast<uint64_t>(*slot) * m_impl->descriptorSizeRtv;
            D3D12_CPU_DESCRIPTOR_HANDLE cpu = m_impl->rtvHeap->GetCPUDescriptorHandleForHeapStart();
            cpu.ptr += static_cast<SIZE_T>(rec->rtvOffset);
            m_impl->device->CreateRenderTargetView(static_cast<ID3D12Resource*>(rec->resource), &rtv, cpu);
        }
        if (HasFlag(rec->usage, TextureUsage::DepthStencil)) {
            D3D12_DEPTH_STENCIL_VIEW_DESC dsv{};
            dsv.Format = dsvFormat;
            dsv.ViewDimension = rec->samples > 1 ? D3D12_DSV_DIMENSION_TEXTURE2DMS : D3D12_DSV_DIMENSION_TEXTURE2D;
            const std::optional<uint32_t> slot = m_impl->dsvSlots.Allocate();
            if (!slot) return full("depth-stencil");
            rec->dsvOffset = static_cast<uint64_t>(*slot) * m_impl->descriptorSizeDsv;
            D3D12_CPU_DESCRIPTOR_HANDLE cpu = m_impl->dsvHeap->GetCPUDescriptorHandleForHeapStart();
            cpu.ptr += static_cast<SIZE_T>(rec->dsvOffset);
            m_impl->device->CreateDepthStencilView(static_cast<ID3D12Resource*>(rec->resource), &dsv, cpu);
        }

        rec->state = D3D12_RESOURCE_STATE_COMMON;
        if (!initialData.empty()) WriteTexture(handle, initialData);
        return handle;
    }

    SamplerHandle D3D12Device::CreateSampler(const SamplerDesc& desc) {
        const float anisotropy = (std::min)(desc.maxAnisotropy, 16.0f);
        const SamplerHandle handle = m_samplers.Allocate({});
        auto* rec = m_samplers.Get(handle);
        *rec = SamplerRec{};
        rec->minFilter = desc.minFilter;
        rec->magFilter = desc.magFilter;
        rec->mipFilter = desc.mipFilter;
        rec->addressU = desc.addressU;
        rec->addressV = desc.addressV;
        rec->maxAnisotropy = desc.maxAnisotropy;
        rec->name = desc.name;
        rec->alive = true;

        D3D12_SAMPLER_DESC sd{};
        sd.Filter = static_cast<D3D12_FILTER>(ToD3D12Filter(desc.minFilter, desc.magFilter, desc.mipFilter, anisotropy > 1.0f));
        sd.AddressU = static_cast<D3D12_TEXTURE_ADDRESS_MODE>(ToD3D12Address(desc.addressU));
        sd.AddressV = static_cast<D3D12_TEXTURE_ADDRESS_MODE>(ToD3D12Address(desc.addressV));
        sd.AddressW = sd.AddressV;
        sd.MipLODBias = 0.0f;
        sd.MaxAnisotropy = anisotropy > 1.0f ? static_cast<UINT>(anisotropy) : 16;
        sd.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
        sd.BorderColor[0] = sd.BorderColor[1] = sd.BorderColor[2] = sd.BorderColor[3] = 0.0f;
        sd.MinLOD = 0.0f;
        sd.MaxLOD = D3D12_FLOAT32_MAX;

        const auto key = std::make_tuple(static_cast<uint32_t>(sd.Filter), static_cast<uint32_t>(sd.AddressU),
                                         static_cast<uint32_t>(sd.AddressV), static_cast<uint32_t>(sd.MaxAnisotropy));
        std::lock_guard lock(m_impl->samplerMutex);
        const auto found = m_impl->samplerSlots.find(key);
        if (found != m_impl->samplerSlots.end()) {
            rec->heapIndex = found->second;
            return handle;
        }
        const uint32_t slot = static_cast<uint32_t>(m_impl->samplerSlots.size());
        if (slot >= kSamplerHeapSize) {
            RHI_LOG_ERROR("D3D12: the sampler descriptor heap is full");
            m_samplers.Free(handle);
            return {};
        }
        D3D12_CPU_DESCRIPTOR_HANDLE cpu = m_impl->samplerHeap->GetCPUDescriptorHandleForHeapStart();
        cpu.ptr += static_cast<SIZE_T>(slot) * m_impl->descriptorSizeSampler;
        m_impl->device->CreateSampler(&sd, cpu);
        m_impl->samplerSlots.emplace(key, slot);
        rec->heapIndex = slot;
        return handle;
    }

    ShaderHandle D3D12Device::CreateShader(const ShaderDesc& desc) {
        const ShaderHandle handle = m_shaders.Allocate({});
        auto* rec = m_shaders.Get(handle);
        *rec = ShaderRec{};
        rec->stage = desc.stage;
        rec->language = desc.language;
        rec->code.assign(desc.code.begin(), desc.code.end());
        rec->entryPoint = desc.entryPoint ? desc.entryPoint : "main";
        rec->name = desc.name;
        rec->alive = true;
        return handle;
    }

    BindLayoutHandle D3D12Device::CreateBindLayout(const BindLayoutDesc& desc) {
        const BindLayoutHandle handle = m_bindLayouts.Allocate({});
        auto* rec = m_bindLayouts.Get(handle);
        *rec = BindLayoutRec{};
        rec->bindings = desc.bindings;
        rec->name = desc.name;
        rec->alive = true;
        return handle;
    }

    PipelineLayoutHandle D3D12Device::CreatePipelineLayout(const PipelineLayoutDesc& desc) {
        const PipelineLayoutHandle handle = m_pipelineLayouts.Allocate({});
        auto* rec = m_pipelineLayouts.Get(handle);
        *rec = PipelineLayoutRec{};
        rec->sets = desc.sets;
        rec->pushConstants = desc.pushConstants;
        rec->name = desc.name;
        rec->alive = true;
        return handle;
    }

    BindGroupHandle D3D12Device::CreateBindGroup(const BindGroupDesc& desc) {
        const BindGroupHandle handle = m_bindGroups.Allocate({});
        auto* rec = m_bindGroups.Get(handle);
        *rec = BindGroupRec{};
        rec->layout = desc.layout;
        rec->entries = desc.entries;
        rec->name = desc.name;
        rec->alive = true;
        return handle;
    }

    // ---- pipelines ------------------------------------------------------------------------------
    namespace {
        // One root signature builder for graphics AND compute. A compute-visible storage buffer is a UAV.
        bool BuildRootSignature(D3D12Device& self, DeviceImpl& impl, const PipelineLayoutRec& layout, bool compute, const char* name,
                                ComPtr<ID3D12RootSignature>& rootSignatureOut, std::vector<RootParam>& paramMapOut) {
        // ---- the root signature: two passes so no param holds a pointer into a growing vector ----
        struct ParamPlan { RootParam param; D3D12_ROOT_PARAMETER desc; };
        std::vector<D3D12_DESCRIPTOR_RANGE> ranges;
        std::vector<D3D12_STATIC_SAMPLER_DESC> staticSamplers;
        std::vector<ParamPlan> plans;
        std::vector<RootParam> paramMap; // flat (set, binding) order, EXCLUDING static samplers

        // Pass 1: count the ranges so `ranges` never reallocates while params point into it.
        size_t rangeCount = 0, paramCount = 0;
        for (auto set : layout.sets) {
            auto* bl = self.BindLayout(set);
            if (!bl) continue;
            for (const BindingDesc& b : bl->bindings) {
                if (b.type == BindingType::SampledTexture || b.type == BindingType::StorageTexture || (b.type == BindingType::Sampler && !b.staticSampler.IsValid())) ++rangeCount;
                if (b.type == BindingType::Sampler && b.staticSampler.IsValid()) continue;
                ++paramCount;
            }
        }
        rangeCount += layout.pushConstants.size(); // placeholder, push constants ride root constants (no ranges)
        ranges.reserve(rangeCount);
        plans.reserve(paramCount + layout.pushConstants.size());
        paramMap.reserve(paramCount + layout.pushConstants.size());

        // Pass 2: build.
        for (size_t set = 0; set < layout.sets.size(); ++set) {
            auto* bl = self.BindLayout(layout.sets[set]);
            if (!bl) continue;
            for (const BindingDesc& binding : bl->bindings) {
                const D3D12_SHADER_VISIBILITY visibility = binding.visibility == ShaderStage::Vertex ? D3D12_SHADER_VISIBILITY_VERTEX
                    : binding.visibility == ShaderStage::Fragment ? D3D12_SHADER_VISIBILITY_PIXEL : D3D12_SHADER_VISIBILITY_ALL;
                ParamPlan plan;
                switch (binding.type) {
                    case BindingType::UniformBuffer: {
                        D3D12_ROOT_PARAMETER p{};
                        p.ParameterType = D3D12_ROOT_PARAMETER_TYPE_CBV;
                        p.Descriptor.ShaderRegister = binding.binding;
                        p.Descriptor.RegisterSpace = static_cast<UINT>(set);
                        p.ShaderVisibility = visibility;
                        plan.param.kind = RootParam::Kind::Cbv;
                        plan.desc = p;
                        break;
                    }
                    case BindingType::StorageBuffer: {
                        // Compute-visible storage is read-WRITE (a UAV, register u#); anything else is
                        // read-only for a graphics stage (an SRV, register t#).
                        const bool writable = Any(binding.visibility & ShaderStage::Compute);
                        D3D12_ROOT_PARAMETER p{};
                        p.ParameterType = writable ? D3D12_ROOT_PARAMETER_TYPE_UAV : D3D12_ROOT_PARAMETER_TYPE_SRV;
                        p.Descriptor.ShaderRegister = binding.binding;
                        p.Descriptor.RegisterSpace = static_cast<UINT>(set);
                        p.ShaderVisibility = visibility;
                        plan.param.kind = writable ? RootParam::Kind::Uav : RootParam::Kind::Srv;
                        plan.desc = p;
                        break;
                    }
                    case BindingType::SampledTexture: {
                        ranges.push_back({D3D12_DESCRIPTOR_RANGE_TYPE_SRV, binding.count, binding.binding,
                                          static_cast<UINT>(set), D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND});
                        D3D12_ROOT_PARAMETER p{};
                        p.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
                        p.DescriptorTable.NumDescriptorRanges = 1;
                        p.DescriptorTable.pDescriptorRanges = &ranges.back();
                        p.ShaderVisibility = visibility;
                        plan.param.kind = RootParam::Kind::Table;
                        plan.desc = p;
                        break;
                    }
                    case BindingType::StorageTexture: {
                        ranges.push_back({D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, binding.binding,
                                          static_cast<UINT>(set), D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND});
                        D3D12_ROOT_PARAMETER p{};
                        p.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
                        p.DescriptorTable.NumDescriptorRanges = 1;
                        p.DescriptorTable.pDescriptorRanges = &ranges.back();
                        p.ShaderVisibility = visibility;
                        plan.param.kind = RootParam::Kind::Table;
                        plan.desc = p;
                        break;
                    }
                    case BindingType::Sampler: {
                        if (binding.staticSampler.IsValid()) {
                            auto* sampler = self.Sampler(binding.staticSampler);
                            D3D12_STATIC_SAMPLER_DESC s{};
                            s.Filter = sampler ? static_cast<D3D12_FILTER>(ToD3D12Filter(sampler->minFilter, sampler->magFilter, sampler->mipFilter, sampler->maxAnisotropy > 1.0f)) : D3D12_FILTER_MIN_MAG_MIP_LINEAR;
                            s.AddressU = sampler ? static_cast<D3D12_TEXTURE_ADDRESS_MODE>(ToD3D12Address(sampler->addressU)) : D3D12_TEXTURE_ADDRESS_MODE_WRAP;
                            s.AddressV = s.AddressU;
                            s.AddressW = s.AddressU;
                            s.MaxAnisotropy = 16;
                            s.ComparisonFunc = D3D12_COMPARISON_FUNC_NEVER;
                            s.MinLOD = 0.0f;
                            s.MaxLOD = D3D12_FLOAT32_MAX; // a zero-initialised MaxLOD clamps sampling to mip 0
                            s.ShaderRegister = binding.binding;
                            s.RegisterSpace = static_cast<UINT>(set);
                            s.ShaderVisibility = visibility;
                            staticSamplers.push_back(s);
                            continue; // statics are not root parameters and not in the bind map
                        }
                        ranges.push_back({D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER, 1, binding.binding,
                                          static_cast<UINT>(set), D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND});
                        D3D12_ROOT_PARAMETER p{};
                        p.ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
                        p.DescriptorTable.NumDescriptorRanges = 1;
                        p.DescriptorTable.pDescriptorRanges = &ranges.back();
                        p.ShaderVisibility = visibility;
                        plan.param.kind = RootParam::Kind::Table;
                        plan.desc = p;
                        break;
                    }
                    default:
                        continue;
                }
                plan.param.paramIndex = static_cast<uint32_t>(plans.size());
                plan.param.stages = binding.visibility;
                plans.push_back(plan);
                paramMap.push_back(plan.param);
            }
        }
        for (size_t i = 0; i < layout.pushConstants.size(); ++i) {
            const auto& range = layout.pushConstants[i];
            D3D12_ROOT_PARAMETER p{};
            p.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
            p.Constants.Num32BitValues = range.size / 4;
            p.Constants.ShaderRegister = static_cast<UINT>(i);
            p.Constants.RegisterSpace = static_cast<UINT>(layout.sets.size());
            p.ShaderVisibility = range.stages == ShaderStage::Vertex ? D3D12_SHADER_VISIBILITY_VERTEX
                : range.stages == ShaderStage::Fragment ? D3D12_SHADER_VISIBILITY_PIXEL : D3D12_SHADER_VISIBILITY_ALL;
            ParamPlan plan;
            plan.param.kind = RootParam::Kind::PushConstants;
            plan.param.paramIndex = static_cast<uint32_t>(plans.size());
            plan.param.stages = range.stages;
            plan.desc = p;
            plans.push_back(plan);
            paramMap.push_back(plan.param);
        }

        std::vector<D3D12_ROOT_PARAMETER> params;
        params.reserve(plans.size());
        for (auto& plan : plans) params.push_back(plan.desc);

        D3D12_ROOT_SIGNATURE_DESC rsDesc{};
        rsDesc.NumParameters = static_cast<UINT>(params.size());
        rsDesc.pParameters = params.data();
        rsDesc.NumStaticSamplers = static_cast<UINT>(staticSamplers.size());
        rsDesc.pStaticSamplers = staticSamplers.data();
        rsDesc.Flags = compute ? D3D12_ROOT_SIGNATURE_FLAG_NONE : D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT;

        ComPtr<ID3DBlob> signature, error;
        if (FAILED(D3D12SerializeRootSignature(&rsDesc, D3D_ROOT_SIGNATURE_VERSION_1_0, &signature, &error))) {
            RHI_LOG_WARN("D3D12: root signature serialize failed: {}",
                            error ? static_cast<const char*>(error->GetBufferPointer()) : "(no log)");
            return false;
        }
        ComPtr<ID3D12RootSignature> rootSignature;
        if (const HRESULT rsHr = impl.device->CreateRootSignature(0, signature->GetBufferPointer(), signature->GetBufferSize(), IID_PPV_ARGS(&rootSignature)); FAILED(rsHr)) {
            RHI_LOG_WARN("D3D12: CreateRootSignature for '{}' failed ({})", name, HrMessage("CreateRootSignature", rsHr));
            impl.DrainDebugMessages();
            return false;
        }
        rootSignatureOut = rootSignature;
        paramMapOut = std::move(paramMap);
        return true;
        }
    }

    PipelineHandle D3D12Device::CreateRenderPipeline(const RenderPipelineDesc& desc) {
        auto* vs = Shader(desc.vertex);
        auto* ps = Shader(desc.fragment);
        auto* layout = PipelineLayout(desc.layout);
        if (!vs || !ps || !layout) { RHI_LOG_WARN("D3D12: pipeline '{}': missing shader or layout", desc.name); return {}; }

        // HLSL compiles here (D3DCompiler ships with Windows); DXIL blobs ride the SPIRV tag.
        ComPtr<ID3DBlob> vsBlob, psBlob;
        auto compile = [&](const ShaderRec* s, ComPtr<ID3DBlob>& blob) -> bool {
            if (s->language == ShaderLanguage::SPIRV) {
                D3DCreateBlob(s->code.size(), &blob);
                memcpy(blob->GetBufferPointer(), s->code.data(), s->code.size());
                return true;
            }
            ComPtr<ID3DBlob> errors;
            const char* target = s->stage == ShaderStage::Vertex ? "vs_5_1" : "ps_5_1";
            if (!CompileCached(*m_impl, s->code.data(), s->code.size(), s->name, s->entryPoint.c_str(), target, blob, errors)) {
                RHI_LOG_WARN("D3D12: shader '{}' compile failed: {}",
                                s->name, errors ? static_cast<const char*>(errors->GetBufferPointer()) : "(no log)");
                return false;
            }
            return true;
        };
        if (!compile(vs, vsBlob) || !compile(ps, psBlob)) return {};

        ComPtr<ID3D12RootSignature> rootSignature;
        std::vector<RootParam> paramMap;
        if (!BuildRootSignature(*this, *m_impl, *layout, false, desc.name, rootSignature, paramMap)) return {};

        // Input layout + fixed state.
        std::vector<D3D12_INPUT_ELEMENT_DESC> inputs;
        std::array<uint32_t, kMaxVertexBuffers> strides{};
        for (uint32_t slot = 0; slot < desc.vertexBuffers.size() && slot < kMaxVertexBuffers; ++slot) {
            const VertexLayout& vl = desc.vertexBuffers[slot];
            strides[slot] = vl.stride;
            for (const VertexAttribute& attr : vl.attributes) {
                D3D12_INPUT_ELEMENT_DESC e{};
                e.SemanticName = "TEXCOORD";
                e.SemanticIndex = attr.location;
                e.InputSlot = slot;
                e.AlignedByteOffset = attr.offset;
                e.InputSlotClass = static_cast<D3D12_INPUT_CLASSIFICATION>(ToD3D12InputStep(vl.step));
                if (e.InputSlotClass == D3D12_INPUT_CLASSIFICATION_PER_INSTANCE_DATA) e.InstanceDataStepRate = 1;
                e.Format = static_cast<DXGI_FORMAT>(ToDxgiVertexFormat(attr.format));
                inputs.push_back(e);
            }
        }

        D3D12_GRAPHICS_PIPELINE_STATE_DESC psoDesc{};
        psoDesc.InputLayout = {inputs.data(), static_cast<UINT>(inputs.size())};
        psoDesc.pRootSignature = rootSignature.Get();
        psoDesc.VS = {vsBlob->GetBufferPointer(), vsBlob->GetBufferSize()};
        psoDesc.PS = {psBlob->GetBufferPointer(), psBlob->GetBufferSize()};
        psoDesc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
        psoDesc.RasterizerState.CullMode = desc.primitive.cull == CullMode::None ? D3D12_CULL_MODE_NONE
            : desc.primitive.cull == CullMode::Front ? D3D12_CULL_MODE_FRONT : D3D12_CULL_MODE_BACK;
        // No projection flip (clipYDown is false), so the RHI winding maps straight through.
        psoDesc.RasterizerState.FrontCounterClockwise = desc.primitive.frontFace == FrontFace::CCW;
        psoDesc.RasterizerState.DepthBias = 0;
        psoDesc.RasterizerState.DepthClipEnable = TRUE;
        psoDesc.RasterizerState.MultisampleEnable = desc.samples > 1;
        psoDesc.DepthStencilState.DepthEnable = desc.depthStencil.format != Format::Undefined;
        psoDesc.DepthStencilState.DepthWriteMask = desc.depthStencil.depthWrite ? D3D12_DEPTH_WRITE_MASK_ALL : D3D12_DEPTH_WRITE_MASK_ZERO;
        psoDesc.DepthStencilState.DepthFunc = static_cast<D3D12_COMPARISON_FUNC>(ToD3D12Compare(desc.depthStencil.depthCompare));
        if (desc.depthStencil.stencilTest) {
            auto face = [](const StencilFaceState& f) {
                D3D12_DEPTH_STENCILOP_DESC d{};
                d.StencilFailOp = static_cast<D3D12_STENCIL_OP>(ToD3D12StencilOp(f.failOp));
                d.StencilDepthFailOp = static_cast<D3D12_STENCIL_OP>(ToD3D12StencilOp(f.depthFailOp));
                d.StencilPassOp = static_cast<D3D12_STENCIL_OP>(ToD3D12StencilOp(f.passOp));
                d.StencilFunc = static_cast<D3D12_COMPARISON_FUNC>(ToD3D12Compare(f.compare));
                return d;
            };
            psoDesc.DepthStencilState.FrontFace = face(desc.depthStencil.stencilFront);
            psoDesc.DepthStencilState.BackFace = face(desc.depthStencil.stencilBack);
            psoDesc.DepthStencilState.StencilEnable = TRUE;
            psoDesc.DepthStencilState.StencilReadMask = desc.depthStencil.stencilReadMask;
            psoDesc.DepthStencilState.StencilWriteMask = desc.depthStencil.stencilWriteMask;
        }
        for (UINT i = 0; i < desc.colorTargets.size() && i < 8; ++i) {
            const ColorTargetState& t = desc.colorTargets[i];
            D3D12_RENDER_TARGET_BLEND_DESC b{};
            b.BlendEnable = t.blendEnable;
            b.SrcBlend = static_cast<D3D12_BLEND>(ToD3D12Blend(t.srcColor));
            b.DestBlend = static_cast<D3D12_BLEND>(ToD3D12Blend(t.dstColor));
            b.BlendOp = static_cast<D3D12_BLEND_OP>(ToD3D12BlendOp(t.colorOp));
            b.SrcBlendAlpha = static_cast<D3D12_BLEND>(ToD3D12Blend(t.srcAlpha));
            b.DestBlendAlpha = static_cast<D3D12_BLEND>(ToD3D12Blend(t.dstAlpha));
            b.BlendOpAlpha = static_cast<D3D12_BLEND_OP>(ToD3D12BlendOp(t.alphaOp));
            b.RenderTargetWriteMask = static_cast<UINT8>(static_cast<uint8_t>(t.writeMask));
            psoDesc.BlendState.RenderTarget[i] = b;
        }
        psoDesc.SampleMask = UINT_MAX;
        psoDesc.PrimitiveTopologyType = static_cast<D3D12_PRIMITIVE_TOPOLOGY_TYPE>(ToD3D12TopologyType(desc.primitive.topology));
        psoDesc.NumRenderTargets = static_cast<UINT>(desc.colorTargets.size());
        for (size_t i = 0; i < desc.colorTargets.size() && i < 8; ++i)
            psoDesc.RTVFormats[i] = static_cast<DXGI_FORMAT>(ToDxgiFormat(desc.colorTargets[i].format));
        psoDesc.DSVFormat = desc.depthStencil.format != Format::Undefined ? static_cast<DXGI_FORMAT>(ToDxgiFormat(desc.depthStencil.format)) : DXGI_FORMAT_UNKNOWN;
        psoDesc.SampleDesc.Count = desc.samples ? desc.samples : 1;

        ComPtr<ID3D12PipelineState> pso;
        uint64_t key = HashBytes(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize());
        key = HashBytes(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), key);
        key = HashText(desc.name ? desc.name : "", key);
        key = HashBytes(&psoDesc.RasterizerState, sizeof(psoDesc.RasterizerState), key);
        key = HashBytes(&psoDesc.BlendState, sizeof(psoDesc.BlendState), key);
        key = HashBytes(&psoDesc.DepthStencilState, sizeof(psoDesc.DepthStencilState), key);
        key = HashBytes(psoDesc.RTVFormats, sizeof(psoDesc.RTVFormats), key);
        const uint32_t shape[] = {static_cast<uint32_t>(psoDesc.DSVFormat), psoDesc.SampleDesc.Count,
                                  static_cast<uint32_t>(psoDesc.PrimitiveTopologyType), psoDesc.InputLayout.NumElements};
        key = HashBytes(shape, sizeof(shape), key);
        const HRESULT psoHr = CreateCachedPso(*m_impl, key, psoDesc, pso, [this](const auto& d, auto& out) {
            return m_impl->device->CreateGraphicsPipelineState(&d, IID_PPV_ARGS(&out));
        });
        if (FAILED(psoHr)) {
            RHI_LOG_WARN("D3D12: CreateGraphicsPipelineState '{}' failed ({})", desc.name, HrMessage("CreateGraphicsPipelineState", psoHr));
            m_impl->DrainDebugMessages(); // with --d3d12-debug the layer says exactly which field is invalid
            return {};
        }

        const PipelineHandle handle = m_pipelines.Allocate({});
        auto* rec = m_pipelines.Get(handle);
        *rec = PipelineRec{};
        rec->pso = pso.Detach();
        rec->rootSignature = rootSignature.Detach();
        rec->topology = desc.primitive.topology;
        rec->name = desc.name;
        rec->alive = true;
        m_impl->pipelineParamMaps[handle.value] = paramMap;
        m_impl->pipelineSetLayouts[handle.value] = layout->sets;
        m_impl->pipelineLayouts[handle.value] = desc.layout;
        m_impl->pipelineVertexStrides[handle.value] = strides;
        return handle;
    }

    ComputePipelineHandle D3D12Device::CreateComputePipeline(const ComputePipelineDesc& desc) {
        auto* cs = Shader(desc.shader);
        if (!cs) return {};
        ComPtr<ID3DBlob> blob, errors;
        if (cs->language == ShaderLanguage::SPIRV) {
            // DXIL blobs ride the SPIRV tag (the same contract the graphics path uses): use as-is.
            if (FAILED(D3DCreateBlob(cs->code.size(), &blob))) return {};
            memcpy(blob->GetBufferPointer(), cs->code.data(), cs->code.size());
        } else if (!CompileCached(*m_impl, cs->code.data(), cs->code.size(), cs->name, cs->entryPoint.c_str(), "cs_5_1", blob, errors)) {
            RHI_LOG_WARN("D3D12: compute shader '{}' failed: {}", cs->name,
                            errors ? static_cast<const char*>(errors->GetBufferPointer()) : "(no log)");
            return {};
        }
        ComPtr<ID3D12PipelineState> pso;
        D3D12_COMPUTE_PIPELINE_STATE_DESC psoDesc{};
        auto* layout = PipelineLayout(desc.layout);
        ComPtr<ID3D12RootSignature> rootSignature;
        std::vector<RootParam> paramMap;
        if (layout && !BuildRootSignature(*this, *m_impl, *layout, true, desc.name, rootSignature, paramMap)) return {};
        psoDesc.pRootSignature = rootSignature.Get();
        psoDesc.CS = {blob->GetBufferPointer(), blob->GetBufferSize()};
        uint64_t key = HashText("compute", HashBytes(blob->GetBufferPointer(), blob->GetBufferSize()));
        if (layout)
            for (const auto& range : layout->pushConstants) key = HashBytes(&range.size, sizeof(range.size), key);
        if (FAILED(CreateCachedPso(*m_impl, key, psoDesc, pso, [this](const auto& d, auto& out) {
                return m_impl->device->CreateComputePipelineState(&d, IID_PPV_ARGS(&out));
            }))) return {};
        const ComputePipelineHandle handle = m_computePipelines.Allocate({});
        auto* rec = m_computePipelines.Get(handle);
        *rec = PipelineRec{};
        rec->pso = pso.Detach();
        rec->rootSignature = rootSignature.Detach();
        rec->compute = true;
        rec->name = desc.name;
        rec->alive = true;
        if (layout) {
            m_impl->computeParamMaps[handle.value] = std::move(paramMap);
            m_impl->computeSetLayouts[handle.value] = layout->sets;
            m_impl->computeLayouts[handle.value] = desc.layout;
        }
        return handle;
    }

    // ---- destroys --------------------------------------------------------------------------------
    namespace {
        // Moves a record's references into the retire queue and clears the record.
        void Retire(DeviceImpl& impl, void*& object, void* allocation = nullptr) {
            GpuObject item;
            item.allocation.Attach(static_cast<D3D12MA::Allocation*>(allocation));
            item.object.Attach(static_cast<IUnknown*>(object));
            object = nullptr;
            if (item.object || item.allocation) impl.retired.Retire(std::move(item));
        }
    }

    void D3D12Device::Destroy(BufferHandle h) {
        auto* rec = m_buffers.Get(h);
        if (!rec || !rec->alive) return;
        rec->alive = false;
        Retire(*m_impl, rec->resource, rec->allocation);
        rec->allocation = nullptr;
        m_buffers.Free(h);
    }
    void D3D12Device::Destroy(TextureHandle h) {
        auto* rec = m_textures.Get(h);
        if (!rec || !rec->alive) return;
        rec->alive = false;
        Retire(*m_impl, rec->resource, rec->allocation);
        rec->allocation = nullptr;
        // CPU-only heaps: reusable immediately (see DescriptorAllocator).
        const auto freeSlots = [](DescriptorAllocator& slots, uint64_t offset, uint32_t size, uint32_t count = 1) {
            if (offset) slots.Free(static_cast<uint32_t>(offset / size), count);
        };
        freeSlots(m_impl->stagingSlots, rec->srvOffset, m_impl->descriptorSizeCbvSrvUav);
        freeSlots(m_impl->stagingSlots, rec->uavOffset, m_impl->descriptorSizeCbvSrvUav, rec->mipLevels);
        freeSlots(m_impl->rtvSlots, rec->rtvOffset, m_impl->descriptorSizeRtv);
        freeSlots(m_impl->dsvSlots, rec->dsvOffset, m_impl->descriptorSizeDsv);
        m_textures.Free(h);
    }
    void D3D12Device::Destroy(SamplerHandle h) { auto* rec = m_samplers.Get(h); if (rec) rec->alive = false; m_samplers.Free(h); }
    void D3D12Device::Destroy(ShaderHandle h) { auto* rec = m_shaders.Get(h); if (rec) rec->alive = false; m_shaders.Free(h); }
    void D3D12Device::Destroy(BindLayoutHandle h) { auto* rec = m_bindLayouts.Get(h); if (rec) rec->alive = false; m_bindLayouts.Free(h); }
    void D3D12Device::Destroy(PipelineLayoutHandle h) { auto* rec = m_pipelineLayouts.Get(h); if (rec) rec->alive = false; m_pipelineLayouts.Free(h); }
    void D3D12Device::Destroy(BindGroupHandle h) { auto* rec = m_bindGroups.Get(h); if (rec) rec->alive = false; m_bindGroups.Free(h); }
    void D3D12Device::Destroy(PipelineHandle h) {
        auto* rec = m_pipelines.Get(h);
        if (!rec || !rec->alive) return;
        rec->alive = false;
        Retire(*m_impl, rec->pso);
        Retire(*m_impl, rec->rootSignature);
        rec->pso = rec->rootSignature = nullptr;
        m_impl->pipelineParamMaps.erase(h.value);
        m_impl->pipelineSetLayouts.erase(h.value);
        m_impl->pipelineLayouts.erase(h.value);
        m_impl->pipelineVertexStrides.erase(h.value);
        m_pipelines.Free(h);
    }
    void D3D12Device::Destroy(ComputePipelineHandle h) {
        auto* rec = m_computePipelines.Get(h);
        if (!rec || !rec->alive) return;
        rec->alive = false;
        Retire(*m_impl, rec->pso);
        Retire(*m_impl, rec->rootSignature);
        rec->pso = rec->rootSignature = nullptr;
        m_impl->computeParamMaps.erase(h.value);
        m_impl->computeSetLayouts.erase(h.value);
        m_impl->computeLayouts.erase(h.value);
        m_computePipelines.Free(h);
    }
    void D3D12Device::Destroy(QueryPoolHandle h) {
        auto* rec = m_queryPools.Get(h);
        if (!rec || !rec->alive) return;
        rec->alive = false;
        Retire(*m_impl, rec->heap);
        Retire(*m_impl, rec->readback, rec->readbackAllocation);
        rec->readbackAllocation = nullptr;
        m_queryPools.Free(h);
    }

    // ---- frame lifecycle --------------------------------------------------------------------------
    void D3D12Device::BeginFrame() {
        ++m_frameIndex;
        m_impl->currentSlot = static_cast<uint32_t>(m_frameIndex % FramesInFlight());
        const uint64_t value = m_impl->fenceValues[m_impl->currentSlot];
        if (value > m_impl->frameFence->GetCompletedValue()) {
            m_impl->frameFence->SetEventOnCompletion(value, m_impl->fenceEvent);
            WaitForSingleObject(m_impl->fenceEvent, INFINITE);
        }
        m_impl->frameRings[m_impl->currentSlot].Reset();
        m_impl->stagingUsed = 0; // this slot's staging region is free again: its fence was just waited
        m_impl->retiredStaging[m_impl->currentSlot].clear(); // the dedicated buffers its copies read are done
        m_impl->retired.Collect(m_impl->frameFence->GetCompletedValue());
        m_impl->allocator->SetCurrentFrameIndex(static_cast<UINT>(m_frameIndex));
        m_impl->frameOpen = true; // uploads from here to EndFrame are asynchronous (see DeviceImpl::frameOpen)
    }

    void D3D12Device::EndFrame() {
        // The frame fence must not pass until compute work of this frame finished: its per-frame
        // descriptors are recycled when the slot comes round.
        if (m_impl->computePending > m_impl->computeWaited) {
            m_impl->graphicsQueue->Wait(m_impl->computeFence.Get(), m_impl->computePending);
            m_impl->computeWaited = m_impl->computePending;
        }
        m_impl->fenceValues[m_impl->currentSlot] = ++m_impl->fenceSignalValue;
        m_impl->graphicsQueue->Signal(m_impl->frameFence.Get(), m_impl->fenceSignalValue);
        m_impl->frameOpen = false; // the slot fence above covers every upload of this frame
        m_impl->retired.Seal(m_impl->fenceSignalValue);
        CheckDeviceRemoved();
        m_impl->DrainDebugMessages();
    }

    // Device removal is only ever discovered by asking: log the reason once.
    void D3D12Device::CheckDeviceRemoved() {
        if (m_deviceLost) return;
        const HRESULT removed = m_impl->device->GetDeviceRemovedReason();
        if (FAILED(removed)) {
            m_deviceLost = true;
            RHI_LOG_ERROR("D3D12: device removed - GetDeviceRemovedReason 0x{:08X} ({})", static_cast<unsigned>(removed), RemovedReasonText(removed));
            m_impl->DumpDred();
        }
    }

    void D3D12Device::WaitIdle() {
        WaitForGpu();
        // A list still recording may name destroyed resources and holds ring slots: keep both.
        if (m_impl->openLists == 0) {
            m_impl->retired.DrainAll();
            m_impl->frameRings[m_impl->currentSlot].Reset();
        }
    }

    void D3D12Device::WaitForGpu() {
        const uint64_t value = ++m_impl->fenceSignalValue;
        m_impl->graphicsQueue->Signal(m_impl->frameFence.Get(), value);
        m_impl->frameFence->SetEventOnCompletion(value, m_impl->fenceEvent);
        WaitForSingleObject(m_impl->fenceEvent, INFINITE);
        if (m_impl->computeFence) {
            const uint64_t compute = ++m_impl->computeValue;
            m_impl->computeQueue->Signal(m_impl->computeFence.Get(), compute);
            m_impl->computeFence->SetEventOnCompletion(compute, m_impl->fenceEvent);
            WaitForSingleObject(m_impl->fenceEvent, INFINITE);
        }
    }

    bool D3D12Device::Execute(std::span<D3D12CommandList* const> lists, QueueType queue) {
        const bool onCompute = queue == QueueType::AsyncCompute && m_impl->computeQueue && m_impl->computeFence;
        std::vector<ID3D12CommandList*> batch;     // what runs on the target queue
        std::vector<ID3D12CommandList*> prologue;  // compute only: barriers, which need the DIRECT queue
        std::vector<size_t> used;
        const uint64_t completed = m_impl->frameFence->GetCompletedValue();
        const auto globalTexture = [this](TextureHandle h) -> uint32_t* {
            auto* rec = Texture(h);
            return rec && rec->alive ? &rec->state : nullptr;
        };
        const auto globalBuffer = [this](BufferHandle h) -> uint32_t* {
            auto* rec = Buffer(h);
            return rec && rec->alive && rec->tracked ? &rec->state : nullptr;
        };
        for (D3D12CommandList* list : lists) {
            if (!list->CloseForSubmit()) continue;
            const std::vector<StateBarrier> neededTextures = list->States().Resolve(globalTexture);
            const std::vector<BufferStateBarrier> neededBuffers = list->BufferStates().Resolve(globalBuffer);
            if (!neededTextures.empty() || !neededBuffers.empty()) {
                size_t i = 0;
                while (i < m_impl->fixupLists.size() && m_impl->fixupLists[i].fence > completed) ++i;
                if (i == m_impl->fixupLists.size()) {
                    DeviceImpl::FixupList made;
                    if (FAILED(m_impl->device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&made.allocator)))
                        || FAILED(m_impl->device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, made.allocator.Get(), nullptr, IID_PPV_ARGS(&made.list)))) {
                        CheckDeviceRemoved();
                        return false;
                    }
                    made.list->Close();
                    m_impl->fixupLists.push_back(std::move(made));
                }
                auto& fixup = m_impl->fixupLists[i];
                fixup.fence = UINT64_MAX; // taken: not reusable within this batch
                fixup.allocator->Reset();
                fixup.list->Reset(fixup.allocator.Get(), nullptr);
                std::vector<D3D12_RESOURCE_BARRIER> barriers;
                const auto add = [&](void* resource, uint32_t before, uint32_t after) {
                    D3D12_RESOURCE_BARRIER b{};
                    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                    b.Transition.pResource = static_cast<ID3D12Resource*>(resource);
                    b.Transition.StateBefore = static_cast<D3D12_RESOURCE_STATES>(before);
                    b.Transition.StateAfter = static_cast<D3D12_RESOURCE_STATES>(after);
                    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                    barriers.push_back(b);
                };
                for (const StateBarrier& n : neededTextures) add(Texture(n.handle)->resource, n.before, n.after);
                for (const BufferStateBarrier& n : neededBuffers) add(Buffer(n.handle)->resource, n.before, n.after);
                fixup.list->ResourceBarrier(static_cast<UINT>(barriers.size()), barriers.data());
                fixup.list->Close();
                // A compute list cannot run barriers into graphics-only states, so they run on the
                // direct queue first and the compute queue waits for them.
                (onCompute ? prologue : batch).push_back(fixup.list.Get());
                used.push_back(i);
            }
            batch.push_back(list->Native());
        }
        if (batch.empty() && prologue.empty()) return true;

        if (onCompute) {
            if (!prologue.empty()) {
                m_impl->graphicsQueue->ExecuteCommandLists(static_cast<UINT>(prologue.size()), prologue.data());
                const uint64_t signal = ++m_impl->fenceSignalValue;
                m_impl->graphicsQueue->Signal(m_impl->frameFence.Get(), signal);
                m_impl->computeQueue->Wait(m_impl->frameFence.Get(), signal);
                for (size_t i : used) m_impl->fixupLists[i].fence = signal;
            }
            m_impl->computeQueue->ExecuteCommandLists(static_cast<UINT>(batch.size()), batch.data());
            m_impl->computePending = ++m_impl->computeValue;
            m_impl->computeQueue->Signal(m_impl->computeFence.Get(), m_impl->computePending);
            for (D3D12CommandList* list : lists) list->MarkSubmitted(m_impl->computeFence.Get(), m_impl->computePending);
            return true;
        }

        // The next graphics work starts after every compute submit so far (the Vulkan contract).
        if (m_impl->computePending > m_impl->computeWaited) {
            m_impl->graphicsQueue->Wait(m_impl->computeFence.Get(), m_impl->computePending);
            m_impl->computeWaited = m_impl->computePending;
        }
        m_impl->graphicsQueue->ExecuteCommandLists(static_cast<UINT>(batch.size()), batch.data());
        const uint64_t signal = ++m_impl->fenceSignalValue;
        m_impl->graphicsQueue->Signal(m_impl->frameFence.Get(), signal);
        for (size_t i : used) m_impl->fixupLists[i].fence = signal;
        for (D3D12CommandList* list : lists) list->MarkSubmitted(m_impl->frameFence.Get(), signal);
        return true;
    }

    // Compute work runs on its own queue and does NOT wait for graphics work already submitted
    // (pass data across with a frame boundary or a fixup). The next Submit / SubmitBatch / EndFrame
    // waits for it on the GPU. Without a compute queue it runs in order on the graphics queue.
    void D3D12Device::SubmitToQueue(ICommandList& commands, QueueType queue) {
        auto* d3dList = dynamic_cast<D3D12CommandList*>(&commands);
        if (!d3dList || m_deviceLost) return;
        if (queue != QueueType::AsyncCompute || !d3dList->IsCompute()) {
            Submit(commands);
            return;
        }
        D3D12CommandList* one[] = {d3dList};
        Execute(one, QueueType::AsyncCompute);
    }

    bool D3D12Device::SubmitBatch(std::vector<ICommandList*>& lists) {
        if (m_deviceLost) return false;
        std::vector<D3D12CommandList*> d3dLists;
        for (ICommandList* l : lists)
            if (auto* d3dList = dynamic_cast<D3D12CommandList*>(l)) d3dLists.push_back(d3dList);
        return Execute(d3dLists);
    }

    void D3D12Device::Submit(ICommandList& commands) {
        auto* d3dList = dynamic_cast<D3D12CommandList*>(&commands);
        if (!d3dList || m_deviceLost) return;
        D3D12CommandList* one[] = {d3dList};
        Execute(one);
    }

    // ---- writes / readback ----------------------------------------------------------------------
    void D3D12Device::WriteBuffer(BufferHandle buffer, uint64_t offset, std::span<const std::byte> data) {
        auto* rec = Buffer(buffer);
        if (!rec || !rec->alive || data.empty() || offset > rec->size || data.size() > rec->size - offset) return;
        if (rec->memory == MemoryType::Upload) {
            std::memcpy(static_cast<std::byte*>(rec->cpuAddress) + offset, data.data(), data.size());
            return;
        }
        if (rec->memory == MemoryType::Readback) {
            std::memcpy(static_cast<std::byte*>(rec->cpuAddress) + offset, data.data(), data.size());
            return;
        }
        // GpuOnly: an immediate, queue-ordered copy (the same contract as WriteTextureMip). Queuing it until Submit
        // appended the copy AFTER the draws that read the buffer; executing it now keeps it ahead of every later
        // draw, because the direct queue runs lists in order. Inside a frame the CPU does not wait for it (see
        // DeviceImpl::frameOpen); outside a frame it blocks, as before. No barriers: buffers decay to COMMON after
        // ExecuteCommandLists and are implicitly promoted to COPY_DEST.
        if (m_deviceLost) return;
        const DeviceImpl::StagingSlice staging = m_impl->EnsureStagingBytes(data.size(), data.data());
        if (!staging.resource) return;
        DeviceImpl::UploadList* upload = m_impl->AcquireUploadList();
        if (!upload) return;
        auto& list = upload->list;
        // A tracked buffer sits in an explicit state: bring it to COPY_DEST and back.
        const auto move = [&](uint32_t from, uint32_t to) {
            if (!rec->tracked || from == to) return;
            D3D12_RESOURCE_BARRIER b{};
            b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            b.Transition.pResource = static_cast<ID3D12Resource*>(rec->resource);
            b.Transition.StateBefore = static_cast<D3D12_RESOURCE_STATES>(from);
            b.Transition.StateAfter = static_cast<D3D12_RESOURCE_STATES>(to);
            b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            list->ResourceBarrier(1, &b);
        };
        move(rec->state, static_cast<uint32_t>(D3D12_RESOURCE_STATE_COPY_DEST));
        list->CopyBufferRegion(static_cast<ID3D12Resource*>(rec->resource), offset, staging.resource, staging.offset, data.size());
        move(static_cast<uint32_t>(D3D12_RESOURCE_STATE_COPY_DEST), rec->state);
        m_impl->SubmitUpload(*upload, false);
        if (!m_impl->frameOpen) WaitForGpu(); // not WaitIdle: unsubmitted lists may use retired objects
    }

    void D3D12Device::WriteTexture(TextureHandle texture, std::span<const std::byte> data) { WriteTextureMip(texture, 0, data); }

    void D3D12Device::WriteTextureMip(TextureHandle texture, uint32_t mip, std::span<const std::byte> data) {
        auto* rec = Texture(texture);
        if (!rec || !rec->alive || data.empty()) return;

        // Immediate, queue-ordered upload (same contract as CreateBuffer's GpuOnly initial data):
        // the bytes are visible on the GPU before this call returns. Recording the copy into the
        // caller's later command list at Submit time put the copy AFTER the draws that sample the
        // texture (UI glyph pages / ImGui atlas), so text was blank on D3D12. A one-off list +
        // fence wait matches the buffer path and guarantees the content is ready before any
        // subsequent draw records a sample of this texture.
        const uint32_t mipWidth = (std::max)(1u, rec->width >> mip);
        const uint32_t mipHeight = (std::max)(1u, rec->height >> mip);
        const uint64_t tightPitch = FormatRowPitch(rec->format, mipWidth);
        const uint64_t pitch = (tightPitch + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1) / D3D12_TEXTURE_DATA_PITCH_ALIGNMENT * D3D12_TEXTURE_DATA_PITCH_ALIGNMENT;
        const uint32_t blockRows = (mipHeight + FormatBlockHeight(rec->format) - 1) / FormatBlockHeight(rec->format);
        if (data.size() != blockRows * tightPitch) {
            RHI_LOG_WARN("D3D12: WriteTextureMip size mismatch for '{}' mip {} (got {}, expected {})",
                            rec->name, mip, data.size(), blockRows * tightPitch);
            return;
        }

        const DeviceImpl::StagingSlice staging = m_impl->EnsureStagingBytes(data.size(), data.data(), tightPitch, pitch);
        if (!staging.resource) return;
        DeviceImpl::UploadList* upload = m_impl->AcquireUploadList();
        if (!upload) return;
        auto& list = upload->list;

        D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
        footprint.Offset = staging.offset;
        footprint.Footprint.Format = static_cast<DXGI_FORMAT>(ToDxgiFormat(rec->format));
        footprint.Footprint.Width = mipWidth;
        footprint.Footprint.Height = mipHeight;
        footprint.Footprint.Depth = 1;
        footprint.Footprint.RowPitch = static_cast<UINT>(pitch);

        // Transition to COPY_DEST, copy, transition back to a state safe for sampling.
        const D3D12_RESOURCE_STATES before = static_cast<D3D12_RESOURCE_STATES>(rec->state);
        if (before != D3D12_RESOURCE_STATE_COPY_DEST) {
            D3D12_RESOURCE_BARRIER barrier{};
            barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            barrier.Transition.pResource = static_cast<ID3D12Resource*>(rec->resource);
            barrier.Transition.StateBefore = before;
            barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST;
            barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            list->ResourceBarrier(1, &barrier);
        }
        D3D12_TEXTURE_COPY_LOCATION srcLoc{staging.resource, D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT, {footprint}};
        D3D12_TEXTURE_COPY_LOCATION dstLoc{};
        dstLoc.pResource = static_cast<ID3D12Resource*>(rec->resource);
        dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        dstLoc.SubresourceIndex = mip;
        list->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);
        {
            D3D12_RESOURCE_BARRIER barrier{};
            barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            barrier.Transition.pResource = static_cast<ID3D12Resource*>(rec->resource);
            barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
            barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_COPY_SOURCE;
            barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
            list->ResourceBarrier(1, &barrier);
        }
        rec->state = kStatePixelShaderResource | kStateCopySource;

        // Inside a frame the copy is only queued (the direct queue keeps it ahead of every later draw); outside a
        // frame (asset preload) it still blocks until the bytes are on the GPU.
        m_impl->SubmitUpload(*upload, !m_impl->frameOpen);
    }

    std::vector<std::byte> D3D12Device::ReadBufferSync(BufferHandle buffer, uint64_t offset, uint64_t size) {
        auto* rec = Buffer(buffer);
        if (!rec || !rec->alive || rec->memory != MemoryType::Readback) return {};
        if (size == 0) size = rec->size > offset ? rec->size - offset : 0;
        const auto* begin = static_cast<const std::byte*>(rec->cpuAddress) + offset;
        return std::vector<std::byte>(begin, begin + size);
    }

    // ---- misc ------------------------------------------------------------------------------------
    DeviceStats D3D12Device::GetStats() const {
        DeviceStats stats;
        stats.frameIndex = m_frameIndex;
        stats.buffers = m_buffers.Size();
        stats.textures = m_textures.Size();
        stats.samplers = m_samplers.Size();
        stats.shaders = m_shaders.Size();
        stats.bindLayouts = m_bindLayouts.Size();
        stats.pipelineLayouts = m_pipelineLayouts.Size();
        stats.bindGroups = m_bindGroups.Size();
        stats.pipelines = m_pipelines.Size();
        stats.computePipelines = m_computePipelines.Size();
        return stats;
    }

    std::vector<std::string> D3D12Device::DescribeLiveResources() const { return {}; }

    QueryPoolHandle D3D12Device::CreateQueryPool(const QueryPoolDesc& desc) {
        if (desc.capacity == 0 || desc.kind != QueryKind::Timestamps) return {}; // statistics pools: Vulkan only
        D3D12_QUERY_HEAP_DESC heapDesc{};
        heapDesc.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
        heapDesc.Count = desc.capacity;
        ComPtr<ID3D12QueryHeap> heap;
        if (FAILED(m_impl->device->CreateQueryHeap(&heapDesc, IID_PPV_ARGS(&heap)))) return {};
        D3D12_RESOURCE_DESC rd{};
        rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        rd.Width = sizeof(uint64_t) * desc.capacity;
        rd.Height = 1; rd.DepthOrArraySize = 1; rd.MipLevels = 1; rd.Format = DXGI_FORMAT_UNKNOWN;
        rd.SampleDesc.Count = 1; rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        GpuMemory readback;
        if (FAILED(m_impl->CreateMemory(D3D12_HEAP_TYPE_READBACK, rd, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, false, readback))) return {};
        const QueryPoolHandle handle = m_queryPools.Allocate({});
        auto* rec = m_queryPools.Get(handle);
        *rec = QueryPoolRec{};
        rec->heap = heap.Detach();
        rec->readback = readback.resource.Detach(); // the record owns them now
        rec->readbackAllocation = readback.allocation.Detach();
        rec->capacity = desc.capacity;
        rec->timestamps = true;
        rec->alive = true;
        return handle;
    }

    void D3D12Device::ResetQueryPool(QueryPoolHandle) {} // timestamps are overwritten every use

    std::vector<uint64_t> D3D12Device::ResolveQueryPool(QueryPoolHandle pool, uint32_t firstQuery, uint32_t count) {
        auto* rec = QueryPool(pool);
        if (!rec || !rec->alive) return {};
        if (count == 0) count = rec->capacity;
        std::vector<uint64_t> out(count, 0);
        void* mapped = nullptr; // Map hands back a void** (a const void* would not bind)
        const D3D12_RANGE readRange{sizeof(uint64_t) * firstQuery, sizeof(uint64_t) * (firstQuery + count)};
        if (FAILED(static_cast<ID3D12Resource*>(rec->readback)->Map(0, &readRange, &mapped))) return {};
        memcpy(out.data(), static_cast<const uint8_t*>(mapped) + firstQuery * sizeof(uint64_t), count * sizeof(uint64_t));
        static_cast<ID3D12Resource*>(rec->readback)->Unmap(0, nullptr);
        // Ticks -> nanoseconds (the QueryKind::Timestamps contract).
        UINT64 frequency = 0;
        if (SUCCEEDED(m_impl->graphicsQueue->GetTimestampFrequency(&frequency)) && frequency) {
            for (uint64_t& value : out)
                value = static_cast<uint64_t>(static_cast<double>(value) * 1e9 / static_cast<double>(frequency));
        }
        return out;
    }

    PipelineStats D3D12Device::ResolveStats(QueryPoolHandle) { return {}; } // statistics pools: Vulkan only

    std::unique_ptr<ICommandList> D3D12Device::CreateCommandList() { return CreateCommandList(QueueType::Graphics); }

    std::unique_ptr<ICommandList> D3D12Device::CreateCommandList(QueueType queue) {
        return std::make_unique<D3D12CommandList>(*this, queue);
    }

    TextureHandle D3D12Device::RegisterSwapchainImage(void* resource, uint32_t width, uint32_t height, Format format) {
        const std::optional<uint32_t> slot = m_impl->rtvSlots.Allocate();
        if (!slot) {
            RHI_LOG_ERROR("D3D12: the render-target descriptor heap is full; no view for a swapchain image");
            static_cast<ID3D12Resource*>(resource)->Release(); // this call owns the reference
            return {};
        }
        const TextureHandle handle = m_textures.Allocate({});
        auto* rec = m_textures.Get(handle);
        *rec = TextureRec{};
        rec->resource = resource;
        rec->width = width;
        rec->height = height;
        rec->format = format;
        rec->usage = TextureUsage::RenderTarget;
        rec->name = "swapchain";
        rec->alive = true;
        rec->state = kStatePresent;
        D3D12_CPU_DESCRIPTOR_HANDLE cpu = m_impl->rtvHeap->GetCPUDescriptorHandleForHeapStart();
        rec->rtvOffset = static_cast<uint64_t>(*slot) * m_impl->descriptorSizeRtv;
        cpu.ptr += static_cast<SIZE_T>(rec->rtvOffset);
        m_impl->device->CreateRenderTargetView(static_cast<ID3D12Resource*>(resource), nullptr, cpu);
        m_swapchainImages.push_back(handle);
        return handle;
    }

    void D3D12Device::UnregisterSwapchainImage(TextureHandle image) {
        auto* rec = m_textures.Get(image);
        if (rec) {
            // RegisterSwapchainImage took ownership of one COM reference (backBuffer.Detach()). Nobody
            // else ever released it, so every swapchain build leaked its back buffers and
            // IDXGISwapChain::ResizeBuffers then failed with DXGI_ERROR_INVALID_CALL (outstanding
            // buffer references). The swapchain waits for the GPU before it gets here.
            if (rec->resource) static_cast<ID3D12Resource*>(rec->resource)->Release();
            rec->resource = nullptr;
            if (rec->alive && rec->rtvOffset)
                m_impl->rtvSlots.Free(static_cast<uint32_t>(rec->rtvOffset / m_impl->descriptorSizeRtv));
            rec->alive = false;
        }
        std::erase(m_swapchainImages, image);
        m_textures.Free(image);
    }

    // The swapchain factory (the same shape the Vulkan / WebGPU / GL devices use). The window is
    // validated in the D3D12Swapchain ctor — a headless device cannot present.
    std::unique_ptr<ISwapchain> D3D12Device::CreateSwapchain(NativeWindow* window, const SwapchainDesc& desc) {
        return std::make_unique<D3D12Swapchain>(*this, window, desc);
    }
}
