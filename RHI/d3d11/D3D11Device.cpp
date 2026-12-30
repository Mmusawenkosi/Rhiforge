// SPDX-License-Identifier: Apache-2.0
// The D3D11 RHI backend: device creation, caps, frame loop, submit, uploads, readback, queries.
// Resources live in D3D11Resources.cpp, shaders / pipelines in D3D11Pipelines.cpp, command
// recording / replay in D3D11CommandList.cpp, the swapchain in D3D11Swapchain.cpp.
// Windows-only (see D3D11Device.hpp for the backend's design notes).
#include "RHI/Error.hpp"
#include "RHI/Env.hpp"

#include "RHI/d3d11/D3D11CommandList.hpp"
#include "RHI/d3d11/D3D11Shared.hpp"
#include "RHI/d3d11/D3D11Swapchain.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>

#include "RHI/Log.hpp"

// The D3D11Convert.hpp constants are the ABI numbers of the headers this file includes: pin them
// so a drift fails HERE, loudly, instead of corrupting the backend silently.
namespace {
    namespace A = rhi::D3D11Abi;
    static_assert(A::kFormatR32G32B32A32Float == DXGI_FORMAT_R32G32B32A32_FLOAT);
    static_assert(A::kFormatR32G32B32Float == DXGI_FORMAT_R32G32B32_FLOAT);
    static_assert(A::kFormatR16G16B16A16Float == DXGI_FORMAT_R16G16B16A16_FLOAT);
    static_assert(A::kFormatR32G32Float == DXGI_FORMAT_R32G32_FLOAT);
    static_assert(A::kFormatR11G11B10Float == DXGI_FORMAT_R11G11B10_FLOAT);
    static_assert(A::kFormatR8G8B8A8Unorm == DXGI_FORMAT_R8G8B8A8_UNORM);
    static_assert(A::kFormatR16G16Float == DXGI_FORMAT_R16G16_FLOAT);
    static_assert(A::kFormatR32Typeless == DXGI_FORMAT_R32_TYPELESS);
    static_assert(A::kFormatD32Float == DXGI_FORMAT_D32_FLOAT);
    static_assert(A::kFormatR32Float == DXGI_FORMAT_R32_FLOAT);
    static_assert(A::kFormatR32Uint == DXGI_FORMAT_R32_UINT);
    static_assert(A::kFormatR24G8Typeless == DXGI_FORMAT_R24G8_TYPELESS);
    static_assert(A::kFormatD24UnormS8Uint == DXGI_FORMAT_D24_UNORM_S8_UINT);
    static_assert(A::kFormatR24UnormX8Typeless == DXGI_FORMAT_R24_UNORM_X8_TYPELESS);
    static_assert(A::kFormatR8G8Unorm == DXGI_FORMAT_R8G8_UNORM);
    static_assert(A::kFormatR16Uint == DXGI_FORMAT_R16_UINT);
    static_assert(A::kFormatR8Unorm == DXGI_FORMAT_R8_UNORM);
    static_assert(A::kFormatBC1Unorm == DXGI_FORMAT_BC1_UNORM);
    static_assert(A::kFormatBC3Unorm == DXGI_FORMAT_BC3_UNORM);
    static_assert(A::kFormatBC5Unorm == DXGI_FORMAT_BC5_UNORM);
    static_assert(A::kFormatB8G8R8A8Unorm == DXGI_FORMAT_B8G8R8A8_UNORM);
    static_assert(A::kFormatBC7Unorm == DXGI_FORMAT_BC7_UNORM);
    static_assert(A::kCmpNever == D3D11_COMPARISON_NEVER && A::kCmpAlways == D3D11_COMPARISON_ALWAYS && A::kCmpLess == D3D11_COMPARISON_LESS);
    static_assert(A::kStencilKeep == D3D11_STENCIL_OP_KEEP && A::kStencilIncrSat == D3D11_STENCIL_OP_INCR_SAT && A::kStencilDecr == D3D11_STENCIL_OP_DECR);
    static_assert(A::kBlendZero == D3D11_BLEND_ZERO && A::kBlendSrcAlpha == D3D11_BLEND_SRC_ALPHA && A::kBlendInvDestColor == D3D11_BLEND_INV_DEST_COLOR);
    static_assert(A::kBlendDestAlpha == D3D11_BLEND_DEST_ALPHA && A::kBlendDestColor == D3D11_BLEND_DEST_COLOR);
    static_assert(A::kBlendOpAdd == D3D11_BLEND_OP_ADD && A::kBlendOpMax == D3D11_BLEND_OP_MAX);
    static_assert(A::kAddressWrap == D3D11_TEXTURE_ADDRESS_WRAP && A::kAddressClamp == D3D11_TEXTURE_ADDRESS_CLAMP);
    static_assert(A::kFilterAnisotropic == D3D11_FILTER_ANISOTROPIC);
    static_assert(A::kCullNone == D3D11_CULL_NONE && A::kCullBack == D3D11_CULL_BACK && A::kFillSolid == D3D11_FILL_SOLID);
    static_assert(A::kTopoTriangleStrip == D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP && A::kTopoLineList == D3D_PRIMITIVE_TOPOLOGY_LINELIST);
    static_assert(A::kInputPerInstance == D3D11_INPUT_PER_INSTANCE_DATA);
    static_assert(A::kUsageStaging == D3D11_USAGE_STAGING && A::kUsageDynamic == D3D11_USAGE_DYNAMIC);
    static_assert(A::kBindVertex == D3D11_BIND_VERTEX_BUFFER && A::kBindConstant == D3D11_BIND_CONSTANT_BUFFER &&
                  A::kBindShaderResource == D3D11_BIND_SHADER_RESOURCE && A::kBindRenderTarget == D3D11_BIND_RENDER_TARGET &&
                  A::kBindDepthStencil == D3D11_BIND_DEPTH_STENCIL && A::kBindUnordered == D3D11_BIND_UNORDERED_ACCESS);
    static_assert(A::kCpuWrite == D3D11_CPU_ACCESS_WRITE && A::kCpuRead == D3D11_CPU_ACCESS_READ);
    static_assert(A::kMiscTextureCube == D3D11_RESOURCE_MISC_TEXTURECUBE && A::kMiscDrawIndirectArgs == D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS &&
                  A::kMiscBufferAllowRaw == D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS && A::kMiscBufferStructured == D3D11_RESOURCE_MISC_BUFFER_STRUCTURED);
    static_assert(A::kFeatureLevel11_0 == D3D_FEATURE_LEVEL_11_0 && A::kFeatureLevel10_1 == D3D_FEATURE_LEVEL_10_1);
    static_assert(A::kMaxConstantBufferSlots == D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT);
    static_assert(A::kMaxSamplerSlots == D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT);
    static_assert(A::kMaxSrvSlots == D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT);
}

namespace rhi::Dx11 {
    namespace {
        std::string HrMessage(const char* what, HRESULT hr) {
            char buf[16];
            snprintf(buf, sizeof(buf), "%08lx", static_cast<unsigned long>(hr));
            return std::string("D3D11: ") + what + " failed (HRESULT 0x" + buf + ")";
        }

        std::string Narrow(const wchar_t* wide) {
            const int n = WideCharToMultiByte(CP_UTF8, 0, wide, -1, nullptr, 0, nullptr, nullptr);
            if (n <= 1) return {};
            std::string out(static_cast<size_t>(n - 1), '\0');
            WideCharToMultiByte(CP_UTF8, 0, wide, -1, out.data(), n, nullptr, nullptr);
            return out;
        }

        const char* VendorName(UINT id) {
            switch (id) {
                case 0x10DE: return "NVIDIA";
                case 0x1002: case 0x1022: return "AMD";
                case 0x8086: return "Intel";
                case 0x1414: return "Microsoft";
                case 0x5143: return "Qualcomm";
                default: return "Unknown";
            }
        }

        bool EnvOn(const char* name) {
            return rhi::detail::EnvOn(name);
        }

        const char* FeatureLevelName(uint32_t fl) {
            switch (fl) {
                case D3D_FEATURE_LEVEL_11_1: return "11_1";
                case D3D_FEATURE_LEVEL_11_0: return "11_0";
                case D3D_FEATURE_LEVEL_10_1: return "10_1";
                case D3D_FEATURE_LEVEL_10_0: return "10_0";
                default: return "?";
            }
        }
    }

    // ---- DeviceImpl helpers ----------------------------------------------------------------------
    void DeviceImpl::SetName(ID3D11DeviceChild* object, const char* name) {
        if (object && name && name[0]) object->SetPrivateData(kDebugObjectName, static_cast<UINT>(strlen(name)), name);
    }
    void DeviceImpl::SetName(ID3D11Resource* object, const char* name) {
        if (object && name && name[0]) object->SetPrivateData(kDebugObjectName, static_cast<UINT>(strlen(name)), name);
    }

    void DeviceImpl::DrainDebugMessages(uint32_t maxMessages) {
        if (!infoQueue) return;
        const UINT64 stored = infoQueue->GetNumStoredMessages();
        uint32_t logged = 0;
        for (UINT64 i = 0; i < stored && i < 512; ++i) {
            SIZE_T length = 0;
            if (FAILED(infoQueue->GetMessageA(i, nullptr, &length)) || length == 0) continue;
            std::vector<char> storage(length);
            auto* message = reinterpret_cast<D3D11_MESSAGE*>(storage.data());
            if (FAILED(infoQueue->GetMessageA(i, message, &length))) continue;
            const bool error = message->Severity == D3D11_MESSAGE_SEVERITY_CORRUPTION || message->Severity == D3D11_MESSAGE_SEVERITY_ERROR;
            if (error) ++debugErrorCount;
            if (logged >= maxMessages || message->Severity == D3D11_MESSAGE_SEVERITY_INFO || message->Severity == D3D11_MESSAGE_SEVERITY_MESSAGE) continue;
            ++logged;
            if (error) RHI_LOG_ERROR("D3D11 debug layer: {}", message->pDescription);
            else RHI_LOG_WARN("D3D11 debug layer: {}", message->pDescription);
        }
        infoQueue->ClearStoredMessages();
    }

    void DeviceImpl::WaitIdleLocked() {
        if (!idleQuery) { ctx->Flush(); return; }
        ctx->End(idleQuery.Get());
        ctx->Flush();
        BOOL done = FALSE;
        const ULONGLONG start = GetTickCount64();
        HRESULT hr;
        while ((hr = ctx->GetData(idleQuery.Get(), &done, sizeof(done), 0)) == S_FALSE) {
            if (GetTickCount64() - start > 30000) { RHI_LOG_ERROR("D3D11: WaitIdle timed out after 30 s"); break; }
            Sleep(0);
        }
    }

    // ---- construction ----------------------------------------------------------------------------
    D3D11Device::D3D11Device(const DeviceConfig& config, NativeWindow* window) : m_impl(std::make_unique<DeviceImpl>()) {
        (void)window; // matters only for the swapchain (created later)
        DeviceImpl& impl = *m_impl;

        // The debug layer is opt-in (TITAN_D3D11_DEBUG=1, --d3d11-debug) or follows the validation
        // switch; a machine without the Graphics Tools feature falls back to a plain device.
        const bool wantDebug = config.enableValidation || EnvOn("TITAN_D3D11_DEBUG");
        const bool forceCbCopy = EnvOn("TITAN_D3D11_CB_COPY");

        ComPtr<IDXGIFactory2> enumFactory;
        if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&enumFactory))))
            throw rhi::Error(rhi::ErrorCode::NoCompatibleDevice, "D3D11: CreateDXGIFactory1 failed - no DXGI on this system");

        const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};
        D3D_FEATURE_LEVEL achieved = D3D_FEATURE_LEVEL_10_0;
        const auto tryCreate = [&](IDXGIAdapter* adapter, D3D_DRIVER_TYPE type, bool debug) -> HRESULT {
            UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | (debug ? D3D11_CREATE_DEVICE_DEBUG : 0u);
            impl.device.Reset();
            impl.ctx.Reset();
            HRESULT hr = D3D11CreateDevice(adapter, type, nullptr, flags, levels, ARRAYSIZE(levels), D3D11_SDK_VERSION,
                                           &impl.device, &achieved, &impl.ctx);
            if (hr == E_INVALIDARG) // a runtime without 11.1 rejects that level in the list
                hr = D3D11CreateDevice(adapter, type, nullptr, flags, levels + 1, ARRAYSIZE(levels) - 1, D3D11_SDK_VERSION,
                                       &impl.device, &achieved, &impl.ctx);
            return hr;
        };
        const auto createOnAdapter = [&](IDXGIAdapter* adapter, D3D_DRIVER_TYPE type) -> HRESULT {
            HRESULT hr = tryCreate(adapter, type, wantDebug);
            if (FAILED(hr) && wantDebug) { // DXGI_ERROR_SDK_COMPONENT_MISSING: no Graphics Tools
                hr = tryCreate(adapter, type, false);
                if (SUCCEEDED(hr)) RHI_LOG_WARN("D3D11: the debug layer is requested but not installed (Graphics Tools optional feature)");
            } else if (SUCCEEDED(hr) && wantDebug) {
                impl.debugLayer = true;
            }
            return hr;
        };

        // A rebuild right after a GPU hang fails transiently while the driver resets: back off a few times.
        constexpr int kAttempts = 5;
        constexpr DWORD kDelaysMs[kAttempts] = {0, 250, 500, 1000, 2000};
        HRESULT lastError = S_OK;
        for (int attempt = 0; attempt < kAttempts && !impl.device; ++attempt) {
            if (attempt > 0) {
                RHI_LOG_WARN("D3D11: device creation attempt {} failed ({}) - retrying in {} ms", attempt,
                                HrMessage("D3D11CreateDevice", lastError), kDelaysMs[attempt]);
                Sleep(kDelaysMs[attempt]);
                enumFactory.Reset();
                if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&enumFactory)))) continue;
            }
            ComPtr<IDXGIFactory6> factory6;
            ComPtr<IDXGIAdapter1> adapter1;
            enumFactory.As(&factory6);
            for (UINT i = 0;; ++i) {
                const HRESULT found = factory6
                    ? factory6->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(adapter1.ReleaseAndGetAddressOf()))
                    : enumFactory->EnumAdapters1(i, adapter1.ReleaseAndGetAddressOf());
                if (found == DXGI_ERROR_NOT_FOUND) break;
                if (FAILED(found)) continue;
                DXGI_ADAPTER_DESC1 desc{};
                adapter1->GetDesc1(&desc);
                if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) continue;
                lastError = createOnAdapter(adapter1.Get(), D3D_DRIVER_TYPE_UNKNOWN);
                if (SUCCEEDED(lastError)) break;
            }
            if (!impl.device && lastError != DXGI_ERROR_DEVICE_HUNG && lastError != DXGI_ERROR_DEVICE_REMOVED
                && lastError != DXGI_ERROR_DEVICE_RESET && lastError != DXGI_ERROR_DRIVER_INTERNAL_ERROR && lastError != S_OK)
                break; // not a transient post-TDR failure: do not wait for nothing
        }
        if (!impl.device && EnvOn("TITAN_D3D11_ALLOW_WARP")) {
            RHI_LOG_WARN("D3D11: no hardware device ({}) - using the WARP software adapter (TITAN_D3D11_ALLOW_WARP)", HrMessage("D3D11CreateDevice", lastError));
            lastError = createOnAdapter(nullptr, D3D_DRIVER_TYPE_WARP);
        }
        if (!impl.device)
            throw rhi::Error(rhi::ErrorCode::NoCompatibleDevice, "D3D11: no usable adapter (feature level 10.0 is required) - last error " + HrMessage("D3D11CreateDevice", lastError)
                                     + "; TITAN_D3D11_ALLOW_WARP=1 falls back to the software adapter");
        impl.featureLevel = static_cast<uint32_t>(achieved);

        // The swapchain factory must be the one that owns the device's adapter.
        {
            ComPtr<IDXGIDevice> dxgiDevice;
            ComPtr<IDXGIAdapter> adapter0;
            if (FAILED(impl.device.As(&dxgiDevice)) || FAILED(dxgiDevice->GetAdapter(&adapter0)) || FAILED(adapter0.As(&impl.adapter))
                || FAILED(impl.adapter->GetParent(IID_PPV_ARGS(&impl.factory))))
                throw rhi::Error(rhi::ErrorCode::NoCompatibleDevice, "D3D11: cannot reach the DXGI adapter / factory behind the device");
            dxgiDevice->SetGPUThreadPriority(0);
        }
        impl.device.As(&impl.device1);
        impl.ctx.As(&impl.ctx1);
        impl.ctx.As(&impl.annotation);
        if (impl.debugLayer && SUCCEEDED(impl.device.As(&impl.infoQueue)))
            RHI_LOG_INFO("D3D11 debug layer enabled");

        const bool fl11 = impl.featureLevel >= D3D_FEATURE_LEVEL_11_0;

        // ---- driver options of the 11.1 runtime ---------------------------------------------------
        D3D11_FEATURE_DATA_D3D11_OPTIONS options{};
        const bool haveOptions = impl.ctx1 && SUCCEEDED(impl.device->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS, &options, sizeof(options)));
        impl.cbDirect = haveOptions && options.ConstantBufferOffsetting && options.ConstantBufferPartialUpdate && !forceCbCopy;

        // ---- caps -----------------------------------------------------------------------------------
        m_caps = DeviceCaps{};
        m_caps.api = GraphicsAPI::D3D11;
        m_caps.clipDepthZeroToOne = true;   // D3D depth range is 0..1
        m_caps.clipYDown = false;           // NDC +Y is up (WebGPU / GL / D3D12 convention)
        m_caps.minUniformOffsetAlignment = 256;
        m_caps.maxTexture2D = fl11 ? 16384 : 8192;
        m_caps.maxColorAttachments = 8;
        m_caps.maxBindGroups = 4;
        m_caps.depthResolve = true;         // sample-zero resolve by a depth-only draw
        m_caps.copyRowPitchAlignment = 1;
        m_caps.compute = fl11;
        m_caps.sampledDepth = true;
        m_caps.storageBuffers = fl11;
        m_caps.instancing = true;
        m_caps.anisotropy = true;
        m_caps.maxPushConstantsSize = 128;
        m_caps.indirectDraw = fl11;
        m_caps.indirectFirstInstance = fl11; // StartInstanceLocation rides the args buffer
        m_caps.dispatchIndirect = fl11;
        m_caps.readback = true;
        m_caps.maxComputeWorkGroupCount = D3D11_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION;
        m_caps.textureCompressionBC = true; // BC1-5 are mandatory on every feature level, BC6H / 7 on 11_0
        m_caps.textureCompressionASTC = false;
        m_caps.asyncCompute = false;
        m_caps.timelineSemaphore = false;
        m_caps.bindless = false;            // no descriptor indexing in SM5.0
        m_caps.pipelineStatistics = false;
        m_caps.asyncReadback = false;
        {
            ComPtr<IDXGIAdapter3> adapter3; // QueryVideoMemoryInfo (Windows 10+)
            m_caps.memoryBudget = SUCCEEDED(impl.adapter.As(&adapter3));
        }
        {
            UINT mask = 1;
            for (const UINT count : {2u, 4u, 8u}) {
                UINT colorQuality = 0, depthQuality = 0;
                if (SUCCEEDED(impl.device->CheckMultisampleQualityLevels(DXGI_FORMAT_R8G8B8A8_UNORM, count, &colorQuality)) && colorQuality > 0 &&
                    SUCCEEDED(impl.device->CheckMultisampleQualityLevels(DXGI_FORMAT_D32_FLOAT, count, &depthQuality)) && depthQuality > 0)
                    mask |= count;
            }
            m_caps.msaaMask = mask;
        }
        if (fl11) { // typed UAV stores for the three storage-texture formats the RHI allows
            bool allStores = true;
            for (const DXGI_FORMAT f : {DXGI_FORMAT_R8G8B8A8_UNORM, DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R32G32B32A32_FLOAT}) {
                D3D11_FEATURE_DATA_FORMAT_SUPPORT2 support{f, 0};
                if (FAILED(impl.device->CheckFeatureSupport(D3D11_FEATURE_FORMAT_SUPPORT2, &support, sizeof(support))) ||
                    !(support.OutFormatSupport2 & D3D11_FORMAT_SUPPORT2_UAV_TYPED_STORE)) allStores = false;
            }
            m_caps.storageTextures = allStores;
        }

        // ---- GPU timestamps: calibrate the tick frequency once with one disjoint bracket -----------
        {
            D3D11_QUERY_DESC qd{};
            qd.Query = D3D11_QUERY_TIMESTAMP_DISJOINT;
            ComPtr<ID3D11Query> disjointQuery, stamp;
            D3D11_QUERY_DESC sd{};
            sd.Query = D3D11_QUERY_TIMESTAMP;
            if (SUCCEEDED(impl.device->CreateQuery(&qd, &disjointQuery)) && SUCCEEDED(impl.device->CreateQuery(&sd, &stamp))) {
                impl.ctx->Begin(disjointQuery.Get());
                impl.ctx->End(stamp.Get());
                impl.ctx->End(disjointQuery.Get());
                impl.ctx->Flush();
                D3D11_QUERY_DATA_TIMESTAMP_DISJOINT data{};
                const ULONGLONG start = GetTickCount64();
                while (impl.ctx->GetData(disjointQuery.Get(), &data, sizeof(data), 0) == S_FALSE && GetTickCount64() - start < 2000) Sleep(0);
                if (data.Frequency && !data.Disjoint) impl.tsFrequency = data.Frequency;
            }
            m_caps.timestampQueries = impl.tsFrequency != 0;
            for (auto& q : impl.disjoint) {
                D3D11_QUERY_DESC d{};
                d.Query = D3D11_QUERY_TIMESTAMP_DISJOINT;
                impl.device->CreateQuery(&d, &q);
            }
            D3D11_QUERY_DESC ev{};
            ev.Query = D3D11_QUERY_EVENT;
            impl.device->CreateQuery(&ev, &impl.idleQuery);
        }

        // ---- identity, shader cache -----------------------------------------------------------------
        DXGI_ADAPTER_DESC1 adapterDesc{};
        impl.adapter->GetDesc1(&adapterDesc);
        LARGE_INTEGER driverVersion{};
        const bool haveDriver = SUCCEEDED(impl.adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &driverVersion));
        if (!config.pipelineCachePath.empty()) {
            const uint64_t words[] = {adapterDesc.VendorId, adapterDesc.DeviceId, adapterDesc.SubSysId, adapterDesc.Revision,
                                      static_cast<uint64_t>(driverVersion.QuadPart), D3D_COMPILER_VERSION, impl.featureLevel};
            impl.cacheIdentity = HashBytes(words, sizeof(words));
            impl.cachePath = config.pipelineCachePath + ".d3d11";
            impl.cache.Load(impl.cachePath, impl.cacheIdentity);
        }

        // ---- the F1 report ---------------------------------------------------------------------------
        impl.gpuInfo.api = GraphicsAPI::D3D11;
        impl.gpuInfo.deviceName = Narrow(adapterDesc.Description);
        impl.gpuInfo.vendor = VendorName(adapterDesc.VendorId);
        impl.gpuInfo.apiVersion = std::string("Direct3D 11") + (impl.device1 ? ".1" : ".0") + " (feature level " + FeatureLevelName(impl.featureLevel) + ")";
        impl.gpuInfo.deviceType = (adapterDesc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) ? "software" : adapterDesc.DedicatedVideoMemory > (512ull << 20) ? "discrete" : "integrated";
        impl.gpuInfo.driver = "unknown";
        if (haveDriver)
            impl.gpuInfo.driver = std::to_string((driverVersion.HighPart >> 16) & 0xFFFF) + '.' + std::to_string(driverVersion.HighPart & 0xFFFF) + '.'
                                + std::to_string((driverVersion.LowPart >> 16) & 0xFFFF) + '.' + std::to_string(driverVersion.LowPart & 0xFFFF);

        ComPtr<IDXGIFactory5> factory5;
        if (SUCCEEDED(impl.factory.As(&factory5))) {
            BOOL tearing = FALSE;
            if (SUCCEEDED(factory5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tearing, sizeof(tearing))) && tearing) impl.tearingAllowed = true;
        }
        {
            const auto mib = [](SIZE_T bytes) { return std::to_string(static_cast<unsigned>(bytes >> 20)) + " MiB"; };
            impl.gpuInfo.propertyGroups.push_back({"Device", {
                {"feature level (device created)", FeatureLevelName(impl.featureLevel)},
                {"dedicated video memory", mib(adapterDesc.DedicatedVideoMemory)},
                {"dedicated system memory", mib(adapterDesc.DedicatedSystemMemory)},
                {"shared system memory", mib(adapterDesc.SharedSystemMemory)},
                {"shader profile", ShaderProfile11(ShaderStage::Fragment, impl.featureLevel)},
            }});
            GpuFeatureGroup engine{"Engine (this build)", {}};
            const auto add = [&](const char* name, bool supported, bool enabled) { engine.features.push_back({name, supported, enabled}); };
            add("Compute shaders", m_caps.compute, m_caps.compute);
            add("Storage buffers", m_caps.storageBuffers, m_caps.storageBuffers);
            add("Storage textures (typed UAV stores)", m_caps.storageTextures, m_caps.storageTextures);
            add("GPU-driven indirect draws", m_caps.indirectDraw, m_caps.indirectDraw);
            add("Timestamp queries", m_caps.timestampQueries, m_caps.timestampQueries);
            add("BC texture compression", m_caps.textureCompressionBC, m_caps.textureCompressionBC);
            add("Depth resolve", m_caps.depthResolve, m_caps.depthResolve);
            add("MSAA x4", (m_caps.msaaMask & 4) != 0, (m_caps.msaaMask & 4) != 0);
            add("MSAA x8", (m_caps.msaaMask & 8) != 0, (m_caps.msaaMask & 8) != 0);
            add("Present tearing (DXGI_FEATURE_PRESENT_ALLOW_TEARING)", impl.tearingAllowed, impl.tearingAllowed);
            add("Constant-buffer offsets (11.1 runtime)", haveOptions && options.ConstantBufferOffsetting, impl.cbDirect);
            add("Constant-buffer partial update (11.1 runtime)", haveOptions && options.ConstantBufferPartialUpdate, impl.cbDirect);
            add("Debug layer", impl.debugLayer, impl.debugLayer);
            impl.gpuInfo.featureGroups.push_back(std::move(engine));
        }
        RHI_LOG_INFO("D3D11 device ready: {} (feature level {}, {})", impl.gpuInfo.deviceName, FeatureLevelName(impl.featureLevel),
                        impl.cbDirect ? "direct constant-buffer offsets" : "copied constant-buffer ranges");
    }

    D3D11Device::~D3D11Device() {
        if (!m_impl || !m_impl->ctx) return;
        {
            std::lock_guard lock(m_impl->ctxMutex);
            m_impl->WaitIdleLocked();
            m_impl->cache.SaveIfDirty(m_impl->cachePath, m_impl->cacheIdentity);
            m_impl->ctx->ClearState(); // nothing stays bound to resources the pools are about to release
            m_impl->ctx->Flush();
        }
        m_impl->DrainDebugMessages();
    }

    std::unique_ptr<IDevice> CreateD3D11Device(const DeviceConfig& config, NativeWindow& window) {
        return std::make_unique<D3D11Device>(config, &window);
    }

    bool D3D11Device::HasDebugLayer() const { return m_impl->infoQueue != nullptr; }
    uint64_t D3D11Device::DebugErrorCount() {
        std::lock_guard lock(m_impl->ctxMutex);
        m_impl->DrainDebugMessages(UINT32_MAX);
        return m_impl->debugErrorCount;
    }
    uint64_t D3D11Device::ShaderCacheHits() const { return m_impl->cache.Hits(); }
    GpuInfo D3D11Device::GetGpuInfo() const { return m_impl->gpuInfo; }

    NativeDeviceHandles D3D11Device::GetNativeHandles() const {
        NativeDeviceHandles h;
        h.api = GraphicsAPI::D3D11;
        h.instance = m_impl->factory.Get();
        h.adapter = m_impl->adapter.Get();
        h.device = m_impl->device.Get();
        h.queue = m_impl->ctx.Get(); // D3D11 has no queue: the immediate context is the submission point
        return h;
    }

    NativeTextureHandles D3D11Device::GetTextureNative(TextureHandle texture) const {
        const TextureRec* rec = texture.IsValid() ? m_impl->textures.Get(texture) : nullptr;
        if (!rec || !rec->srv) return {};
        NativeTextureHandles n;
        n.api = GraphicsAPI::D3D11;
        n.resource = reinterpret_cast<uint64_t>(rec->resource.Get());
        n.view = reinterpret_cast<uint64_t>(rec->srv.Get());
        return n;
    }

    IDevice::MemoryBudget D3D11Device::GetMemoryBudget() const {
        ComPtr<IDXGIAdapter3> adapter3;
        if (!m_impl->adapter || FAILED(m_impl->adapter.As(&adapter3))) return {};
        DXGI_QUERY_VIDEO_MEMORY_INFO info{};
        if (FAILED(adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info))) return {};
        MemoryBudget budget;
        budget.usedBytes = info.CurrentUsage;
        budget.budgetBytes = info.Budget;
        return budget;
    }

    bool D3D11Device::IsDeviceLost() const { return m_deviceLost; }
    void D3D11Device::InjectDeviceLossForTesting() { m_deviceLost = true; }

    void D3D11Device::CheckDeviceRemoved() {
        if (m_deviceLost) return;
        const HRESULT removed = m_impl->device->GetDeviceRemovedReason();
        if (FAILED(removed)) {
            m_deviceLost = true;
            RHI_LOG_ERROR("D3D11: device removed - GetDeviceRemovedReason 0x{:08X} ({})", static_cast<unsigned>(removed), HrText(removed));
            m_impl->DrainDebugMessages();
        }
    }

    // ---- frame loop ------------------------------------------------------------------------------
    // D3D11 has no fences: the driver's own frame queue paces Present. BeginFrame / EndFrame bracket the
    // GPU timestamps (one TIMESTAMP_DISJOINT per frame) and poll for removal.
    void D3D11Device::BeginFrame() {
        std::lock_guard lock(m_impl->ctxMutex);
        DeviceImpl& impl = *m_impl;
        ++m_frameIndex;
        if (impl.bracketOpen) { // BeginFrame twice without EndFrame: close the previous bracket first
            impl.ctx->End(impl.disjoint[impl.disjointIndex].Get());
            impl.disjointPending[impl.disjointIndex] = true;
            impl.bracketOpen = false;
        }
        if (m_caps.timestampQueries) {
            impl.disjointIndex = (impl.disjointIndex + 1) % impl.disjoint.size();
            ID3D11Query* q = impl.disjoint[impl.disjointIndex].Get();
            if (q && !impl.disjointPending[impl.disjointIndex]) {
                impl.ctx->Begin(q);
                impl.bracketOpen = true;
            } else if (q) { // that slot's data was never collected: drain it (non-blocking) before reusing it
                D3D11_QUERY_DATA_TIMESTAMP_DISJOINT data{};
                if (impl.ctx->GetData(q, &data, sizeof(data), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK) {
                    impl.disjointPending[impl.disjointIndex] = false;
                    if (!data.Disjoint && data.Frequency) impl.tsFrequency = data.Frequency;
                    impl.ctx->Begin(q);
                    impl.bracketOpen = true;
                }
            }
        }
    }

    void D3D11Device::EndFrame() {
        std::lock_guard lock(m_impl->ctxMutex);
        DeviceImpl& impl = *m_impl;
        if (impl.bracketOpen) {
            impl.ctx->End(impl.disjoint[impl.disjointIndex].Get());
            impl.disjointPending[impl.disjointIndex] = true;
            impl.bracketOpen = false;
        }
        for (size_t i = 0; i < impl.disjoint.size(); ++i) { // refresh the frequency from finished brackets
            if (!impl.disjointPending[i] || !impl.disjoint[i]) continue;
            D3D11_QUERY_DATA_TIMESTAMP_DISJOINT data{};
            if (impl.ctx->GetData(impl.disjoint[i].Get(), &data, sizeof(data), D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK) {
                impl.disjointPending[i] = false;
                if (!data.Disjoint && data.Frequency) impl.tsFrequency = data.Frequency;
            }
        }
        CheckDeviceRemoved();
        impl.DrainDebugMessages();
    }

    void D3D11Device::Submit(ICommandList& commands) {
        auto* list = dynamic_cast<D3D11CommandList*>(&commands);
        if (!list || m_deviceLost) return;
        std::lock_guard lock(m_impl->ctxMutex);
        list->Replay();
    }

    bool D3D11Device::SubmitBatch(std::vector<ICommandList*>& lists) {
        if (m_deviceLost) return false;
        std::lock_guard lock(m_impl->ctxMutex); // one batch = no other submit can slip between its lists
        for (ICommandList* l : lists)
            if (auto* list = dynamic_cast<D3D11CommandList*>(l)) list->Replay();
        return !m_deviceLost;
    }

    void D3D11Device::WaitIdle() {
        std::lock_guard lock(m_impl->ctxMutex);
        m_impl->WaitIdleLocked();
    }

    std::unique_ptr<ICommandList> D3D11Device::CreateCommandList() { return std::make_unique<D3D11CommandList>(*this); }

    std::unique_ptr<ISwapchain> D3D11Device::CreateSwapchain(NativeWindow* window, const SwapchainDesc& desc) {
        return std::make_unique<D3D11Swapchain>(*this, window, desc);
    }

    // ---- writes / readback -----------------------------------------------------------------------
    // Every write runs on the immediate context in command order, so it lands after the work already
    // submitted and before work submitted later - the GpuOnly queue-ordered contract - and is visible
    // to every command of a list submitted afterwards, including ones recorded before the write.
    void D3D11Device::WriteBuffer(BufferHandle buffer, uint64_t offset, std::span<const std::byte> data) {
        if (data.empty() || m_deviceLost) return;
        std::lock_guard lock(m_impl->ctxMutex);
        DeviceImpl& impl = *m_impl;
        BufferRec* rec = impl.Buffer(buffer);
        if (!rec || !rec->buffer || offset > rec->size || data.size() > rec->size - offset) return;

        if (rec->memory == MemoryType::Readback) { // a STAGING buffer: map it for writing
            D3D11_MAPPED_SUBRESOURCE mapped{};
            if (FAILED(impl.ctx->Map(rec->buffer.Get(), 0, D3D11_MAP_READ_WRITE, 0, &mapped))) return;
            std::memcpy(static_cast<std::byte*>(mapped.pData) + offset, data.data(), data.size());
            impl.ctx->Unmap(rec->buffer.Get(), 0);
            return;
        }
        if (rec->constantDirect) {
            // A constant buffer cannot take a partial UpdateSubresource1 unless CopyFlags is NO_OVERWRITE /
            // DISCARD (and the driver reports ConstantBufferPartialUpdate); neither is safe for these
            // queue-ordered writes (DISCARD drops the other bytes, NO_OVERWRITE promises the GPU is not reading
            // them). So: patch the CPU shadow, then re-upload the WHOLE buffer (pDstBox = NULL, always legal).
            std::memcpy(rec->shadow.data() + offset, data.data(), data.size());
            impl.ctx1->UpdateSubresource1(rec->buffer.Get(), 0, nullptr, rec->shadow.data(), 0, 0, 0);
            return;
        }
        if (offset == 0 && data.size() == rec->allocSize) {
            impl.ctx->UpdateSubresource(rec->buffer.Get(), 0, nullptr, data.data(), 0, 0);
        } else {
            D3D11_BOX box{static_cast<UINT>(offset), 0, 0, static_cast<UINT>(offset + data.size()), 1, 1};
            impl.ctx->UpdateSubresource(rec->buffer.Get(), 0, &box, data.data(), 0, 0);
        }
    }

    void D3D11Device::WriteTexture(TextureHandle texture, std::span<const std::byte> data) { WriteTextureMip(texture, 0, data); }

    void D3D11Device::WriteTextureMip(TextureHandle texture, uint32_t mip, std::span<const std::byte> data) {
        if (data.empty() || m_deviceLost) return;
        std::lock_guard lock(m_impl->ctxMutex);
        TextureRec* rec = m_impl->Texture(texture);
        if (!rec || !rec->resource || mip >= rec->mipLevels) return;
        m_impl->UploadTextureMip(*rec, mip, data, "WriteTextureMip");
    }

    std::vector<std::byte> D3D11Device::ReadBufferSync(BufferHandle buffer, uint64_t offset, uint64_t size) {
        std::lock_guard lock(m_impl->ctxMutex);
        BufferRec* rec = m_impl->Buffer(buffer);
        if (!rec || rec->memory != MemoryType::Readback || !rec->buffer || offset > rec->size) return {};
        if (size == 0) size = rec->size - offset;
        if (size > rec->size - offset) return {};
        D3D11_MAPPED_SUBRESOURCE mapped{}; // Map(READ) on a STAGING buffer waits for the GPU writes to it
        if (FAILED(m_impl->ctx->Map(rec->buffer.Get(), 0, D3D11_MAP_READ, 0, &mapped))) return {};
        const auto* begin = static_cast<const std::byte*>(mapped.pData) + offset;
        std::vector<std::byte> out(begin, begin + size);
        m_impl->ctx->Unmap(rec->buffer.Get(), 0);
        return out;
    }

    // ---- misc ------------------------------------------------------------------------------------
    DeviceStats D3D11Device::GetStats() const {
        DeviceImpl& impl = *m_impl;
        DeviceStats stats;
        stats.frameIndex = m_frameIndex;
        stats.buffers = impl.buffers.Size();
        stats.textures = impl.textures.Size();
        stats.samplers = impl.samplers.Size();
        stats.shaders = impl.shaders.Size();
        stats.bindLayouts = impl.bindLayouts.Size();
        stats.pipelineLayouts = impl.pipelineLayouts.Size();
        stats.bindGroups = impl.bindGroups.Size();
        stats.pipelines = impl.pipelines.Size();
        stats.computePipelines = impl.computePipelines.Size();
        impl.buffers.ForEach([&](BufferHandle, const BufferRec& r) { stats.bufferBytes += r.size; });
        impl.textures.ForEach([&](TextureHandle, const TextureRec& r) {
            uint64_t bytes = 0;
            for (uint32_t m = 0; m < r.mipLevels; ++m)
                bytes += FormatBytesForExtent(r.format, (std::max)(1u, r.width >> m), (std::max)(1u, r.height >> m));
            const uint64_t slices = r.dimension == TextureViewDimension::D3 ? (std::max)(1u, r.depth) : (std::max)(1u, r.arrayLayers);
            stats.textureBytes += bytes * slices * (std::max)(1u, r.samples);
        });
        stats.handleGenerationWraps = impl.buffers.GenerationWraps() + impl.textures.GenerationWraps();
        return stats;
    }

    std::vector<std::string> D3D11Device::DescribeLiveResources() const {
        DeviceImpl& impl = *m_impl;
        std::vector<std::string> out;
        impl.buffers.ForEach([&](BufferHandle, const BufferRec& r) { out.push_back("buffer '" + r.name + "'"); });
        impl.textures.ForEach([&](TextureHandle, const TextureRec& r) { if (!r.swapchainImage) out.push_back("texture '" + r.name + "'"); });
        impl.samplers.ForEach([&](SamplerHandle, const SamplerRec& r) { out.push_back("sampler '" + r.name + "'"); });
        impl.shaders.ForEach([&](ShaderHandle, const ShaderRec& r) { out.push_back("shader '" + r.name + "'"); });
        impl.pipelines.ForEach([&](PipelineHandle, const PipelineRec& r) { out.push_back("pipeline '" + r.name + "'"); });
        impl.computePipelines.ForEach([&](ComputePipelineHandle, const PipelineRec& r) { out.push_back("compute pipeline '" + r.name + "'"); });
        return out;
    }

    // ---- timestamp query pools ---------------------------------------------------------------------
    QueryPoolHandle D3D11Device::CreateQueryPool(const QueryPoolDesc& desc) {
        if (desc.capacity == 0 || desc.kind != QueryKind::Timestamps || !m_caps.timestampQueries) return {}; // statistics pools: Vulkan only
        std::lock_guard lock(m_impl->ctxMutex);
        QueryPoolRec rec;
        rec.kind = desc.kind;
        rec.capacity = desc.capacity;
        rec.name = desc.name ? desc.name : "";
        rec.writtenFrame.assign(desc.capacity, 0);
        for (uint32_t i = 0; i < desc.capacity; ++i) {
            D3D11_QUERY_DESC qd{};
            qd.Query = D3D11_QUERY_TIMESTAMP;
            ComPtr<ID3D11Query> q;
            if (FAILED(m_impl->device->CreateQuery(&qd, &q))) return {};
            rec.queries.push_back(std::move(q));
        }
        return m_impl->queryPools.Allocate(std::move(rec));
    }

    void D3D11Device::Destroy(QueryPoolHandle h) { m_impl->queryPools.Free(h); }

    void D3D11Device::ResetQueryPool(QueryPoolHandle h) {
        QueryPoolRec* rec = m_impl->QueryPool(h);
        if (rec) std::fill(rec->writtenFrame.begin(), rec->writtenFrame.end(), 0ull); // unwritten slots read back as 0
    }

    std::vector<uint64_t> D3D11Device::ResolveQueryPool(QueryPoolHandle pool, uint32_t firstQuery, uint32_t count) {
        std::lock_guard lock(m_impl->ctxMutex);
        DeviceImpl& impl = *m_impl;
        QueryPoolRec* rec = impl.QueryPool(pool);
        if (!rec || firstQuery >= rec->capacity) return {};
        const uint32_t n = count ? (std::min)(count, rec->capacity - firstQuery) : rec->capacity - firstQuery;
        std::vector<uint64_t> out(n, 0);
        impl.ctx->Flush();
        const uint64_t frequency = impl.tsFrequency ? impl.tsFrequency : 1;
        for (uint32_t i = 0; i < n; ++i) {
            const uint32_t slot = firstQuery + i;
            if (rec->writtenFrame[slot] == 0) continue; // never written since the last reset: GetData would never complete
            UINT64 ticks = 0;
            const ULONGLONG start = GetTickCount64();
            HRESULT hr;
            while ((hr = impl.ctx->GetData(rec->queries[slot].Get(), &ticks, sizeof(ticks), 0)) == S_FALSE) {
                if (GetTickCount64() - start > 5000) break;
                Sleep(0);
            }
            if (hr != S_OK) continue;
            // ticks -> nanoseconds without overflowing 64 bits
            out[i] = (ticks / frequency) * 1000000000ull + (ticks % frequency) * 1000000000ull / frequency;
        }
        return out;
    }
}
