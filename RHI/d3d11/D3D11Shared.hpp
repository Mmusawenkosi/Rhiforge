// SPDX-License-Identifier: Apache-2.0
#pragma once

// The D3D11 backend's internal state, shared by the backend's .cpp files. Windows-only compiled
// (the SDK types live here by design); D3D11Device.hpp stays SDK-free for the factories, and
// D3D11Convert.hpp / D3D11BindingPlan.hpp stay OS-independent for the unit tests.

#ifndef NOMINMAX
    #define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
    #define WIN32_LEAN_AND_MEAN
#endif

#include "RHI/BlobCache.hpp"
#include "RHI/HandlePool.hpp"
#include "RHI/d3d11/D3D11BindingPlan.hpp"
#include "RHI/d3d11/D3D11Convert.hpp"
#include "RHI/d3d11/D3D11Device.hpp"

#include <d3d11_1.h>
#include <d3d11sdklayers.h> // ID3D11InfoQueue (the debug layer's message queue)
#include <d3dcompiler.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

// NOTE: ID3D11InfoQueue declares its method as GetMessageA (windows.h's GetMessage macro maps onto it), so the
// code calls GetMessageA directly - do NOT #undef GetMessage here, that makes the plain name unresolvable.

#include <array>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace rhi::Dx11 {
    using Microsoft::WRL::ComPtr;

    constexpr uint32_t kMaxPushRanges = 8;       // one dynamic constant buffer each
    constexpr uint32_t kPushBufferBytes = 256;   // >= caps.maxPushConstantsSize (128), 16-aligned

    // ---- the per-handle records of the device's pools ------------------------------------------
    struct BufferRec {
        ComPtr<ID3D11Buffer> buffer;
        uint64_t size = 0;                 // the RHI size
        uint64_t allocSize = 0;            // the ByteWidth created (>= size; 256-aligned for uniform buffers)
        BufferUsage usage = BufferUsage::None;
        MemoryType memory = MemoryType::GpuOnly;
        bool structuredView = false;       // Storage: StructuredBuffer<uint> / RWStructuredBuffer (stride 4)
        bool rawView = false;              // Storage + Indirect: ByteAddressBuffer / RWByteAddressBuffer
        bool constantDirect = false;       // carries BIND_CONSTANT_BUFFER and is bound with an offset
        std::vector<std::byte> shadow;     // constantDirect only: the CPU copy partial updates are aligned against
        std::string name;
        // Views over a (first element, element count) window; cached because bind groups can name a range.
        std::unordered_map<uint64_t, ComPtr<ID3D11ShaderResourceView>> srvs;
        std::unordered_map<uint64_t, ComPtr<ID3D11UnorderedAccessView>> uavs;
    };

    struct TextureRec {
        ComPtr<ID3D11Resource> resource;   // ID3D11Texture2D or ID3D11Texture3D
        uint32_t width = 0, height = 0, mipLevels = 1, arrayLayers = 1, depth = 0;
        Format format = Format::Undefined;
        TextureUsage usage = TextureUsage::None;
        TextureViewDimension dimension = TextureViewDimension::D2;
        uint32_t samples = 1;
        std::string name;
        bool swapchainImage = false;
        ComPtr<ID3D11ShaderResourceView> srv;                     // the whole-texture view (null if never sampled)
        ComPtr<ID3D11RenderTargetView> rtv;                        // mip 0, array slice 0
        std::vector<ComPtr<ID3D11DepthStencilView>> dsvs;          // per array layer, created on first use
        std::vector<ComPtr<ID3D11UnorderedAccessView>> uavs;       // per mip (storage textures)
        std::vector<ComPtr<ID3D11ShaderResourceView>> srvMips;     // single-mip views (blits / mip generation)
        std::vector<ComPtr<ID3D11RenderTargetView>> rtvMips;       // per-mip render targets (same)
    };

    struct SamplerRec {
        ComPtr<ID3D11SamplerState> state;
        std::string name;
    };

    struct ShaderRec {
        ShaderStage stage = ShaderStage::None;
        ShaderLanguage language = ShaderLanguage::SPIRV;
        std::vector<std::byte> code;       // HLSL text (compiled at pipeline creation) or DXBC (SPIRV tag, used as-is)
        std::string entryPoint = "main";
        std::string name;
    };

    struct BindLayoutRec {
        std::vector<BindingDesc> bindings;
        std::string name;
    };

    struct PipelineLayoutRec {
        std::vector<BindLayoutHandle> sets;
        std::vector<PipelineLayoutDesc::PushConstantRange> pushConstants;
        std::string name;
    };

    struct BindGroupRec {
        BindLayoutHandle layout;
        std::vector<BindGroupEntry> entries;
        std::string name;
    };

    struct StaticSamplerBinding {
        ShaderStage stages = ShaderStage::Fragment;
        uint32_t slot = 0;
        ComPtr<ID3D11SamplerState> state;
    };

    // Graphics and compute pipelines share one record (they live in separate pools, as in D3D12).
    struct PipelineRec {
        bool compute = false;
        ComPtr<ID3D11VertexShader> vs;
        ComPtr<ID3D11PixelShader> ps;
        ComPtr<ID3D11ComputeShader> cs;
        ComPtr<ID3D11InputLayout> inputLayout;
        ComPtr<ID3D11RasterizerState> raster;
        ComPtr<ID3D11DepthStencilState> depthStencil;
        ComPtr<ID3D11BlendState> blend;
        uint32_t topology = D3D11Abi::kTopoTriangleList;
        std::array<uint32_t, kMaxVertexBuffers> strides{};
        uint32_t stencilReference = 0;
        BindingPlan plan;                                   // (set, binding) -> flat slots
        PipelineLayoutHandle layout;
        std::vector<BindLayoutHandle> sets;                 // layout identity checks at bind time
        std::vector<StaticSamplerBinding> staticSamplers;
        std::string name;
    };

    struct QueryPoolRec {
        QueryKind kind = QueryKind::Timestamps;
        uint32_t capacity = 0;
        std::vector<ComPtr<ID3D11Query>> queries;           // one TIMESTAMP query per slot
        std::vector<uint64_t> writtenFrame;                 // the frame each slot was last written in
        std::string name;
    };

    // The internal fullscreen pipeline the blits / mip generation / depth resolve ride (compiled on first use).
    struct InternalGfx {
        bool ready = false;
        ComPtr<ID3D11VertexShader> fullscreenVs;
        ComPtr<ID3D11PixelShader> blitPs, blitDepthPs, resolveDepthPs;
        ComPtr<ID3D11RasterizerState> raster;               // no cull, scissor on
        ComPtr<ID3D11BlendState> noBlend;
        ComPtr<ID3D11DepthStencilState> depthOff, depthAlways;
        ComPtr<ID3D11SamplerState> linearClamp, pointClamp;
        ComPtr<ID3D11Buffer> paramsCb;                      // dynamic 16-byte {uvOffset.xy, uvScale.zw}
    };

    struct DeviceImpl {
        ComPtr<IDXGIFactory2> factory;
        ComPtr<IDXGIAdapter1> adapter;
        ComPtr<ID3D11Device> device;
        ComPtr<ID3D11DeviceContext> ctx;
        ComPtr<ID3D11Device1> device1;                      // null on a pre-11.1 runtime
        ComPtr<ID3D11DeviceContext1> ctx1;
        ComPtr<ID3DUserDefinedAnnotation> annotation;       // debug groups (PIX / RenderDoc markers)
        ComPtr<ID3D11InfoQueue> infoQueue;                  // only with the debug layer
        uint32_t featureLevel = 0;
        bool debugLayer = false;
        bool tearingAllowed = false;
        bool cbDirect = false;                              // constant-buffer offsetting + partial update
        uint64_t debugErrorCount = 0;
        uint64_t tsFrequency = 0;                           // GPU timestamp ticks per second (calibrated at creation)
        GpuInfo gpuInfo;

        // The immediate context is single-threaded: every public entry that touches it (uploads from
        // worker threads, Submit, Present, WaitIdle ...) takes this mutex. Private helpers assume it.
        // Recursive: a RecordNative callback runs inside Submit and may legitimately call Destroy / Write*.
        std::recursive_mutex ctxMutex;

        BlobCache cache;
        std::string cachePath;
        uint64_t cacheIdentity = 0;

        HandlePool<BufferTag, BufferRec> buffers;
        HandlePool<TextureTag, TextureRec> textures;
        HandlePool<SamplerTag, SamplerRec> samplers;
        HandlePool<ShaderTag, ShaderRec> shaders;
        HandlePool<BindLayoutTag, BindLayoutRec> bindLayouts;
        HandlePool<PipelineLayoutTag, PipelineLayoutRec> pipelineLayouts;
        HandlePool<BindGroupTag, BindGroupRec> bindGroups;
        HandlePool<PipelineTag, PipelineRec> pipelines;
        HandlePool<ComputePipelineTag, PipelineRec> computePipelines;
        HandlePool<QueryPoolTag, QueryPoolRec> queryPools;

        InternalGfx internal;
        std::array<ComPtr<ID3D11Buffer>, kMaxPushRanges> pushBuffers;       // dynamic, discarded per SetPushConstants
        std::array<ComPtr<ID3D11Buffer>, D3D11Abi::kMaxConstantBufferSlots> scratchCbs; // legacy dynamic-offset path
        std::array<uint32_t, D3D11Abi::kMaxConstantBufferSlots> scratchCbBytes{};
        ComPtr<ID3D11Query> idleQuery;                      // D3D11_QUERY_EVENT for WaitIdle
        // Timestamp validity: D3D11 wants TIMESTAMP queries inside a TIMESTAMP_DISJOINT bracket. One
        // bracket per BeginFrame / EndFrame; the finished ones refresh tsFrequency (never blocking).
        std::array<ComPtr<ID3D11Query>, 3> disjoint;
        std::array<bool, 3> disjointPending{};
        uint32_t disjointIndex = 0;
        bool bracketOpen = false;

        // ---- lookups (null for a stale / null handle) -----------------------------------------
        BufferRec* Buffer(BufferHandle h) { return h.IsValid() ? buffers.Get(h) : nullptr; }
        TextureRec* Texture(TextureHandle h) { return h.IsValid() ? textures.Get(h) : nullptr; }
        SamplerRec* Sampler(SamplerHandle h) { return h.IsValid() ? samplers.Get(h) : nullptr; }
        ShaderRec* Shader(ShaderHandle h) { return h.IsValid() ? shaders.Get(h) : nullptr; }
        BindLayoutRec* BindLayout(BindLayoutHandle h) { return h.IsValid() ? bindLayouts.Get(h) : nullptr; }
        PipelineLayoutRec* PipelineLayout(PipelineLayoutHandle h) { return h.IsValid() ? pipelineLayouts.Get(h) : nullptr; }
        BindGroupRec* BindGroup(BindGroupHandle h) { return h.IsValid() ? bindGroups.Get(h) : nullptr; }
        PipelineRec* Pipeline(PipelineHandle h) { return h.IsValid() ? pipelines.Get(h) : nullptr; }
        PipelineRec* ComputePipeline(ComputePipelineHandle h) { return h.IsValid() ? computePipelines.Get(h) : nullptr; }
        QueryPoolRec* QueryPool(QueryPoolHandle h) { return h.IsValid() ? queryPools.Get(h) : nullptr; }

        // ---- helpers (D3D11Device.cpp); all assume ctxMutex is held where they use the context ----
        void SetName(ID3D11DeviceChild* object, const char* name);
        void SetName(ID3D11Resource* object, const char* name);
        void DrainDebugMessages(uint32_t maxMessages = 24);
        bool EnsureInternal();
        ID3D11Buffer* PushBuffer(uint32_t index);
        // The scratch constant buffer for a legacy (copy) dynamic-offset bind of `bytes` bytes at cb slot `slot`.
        ID3D11Buffer* ScratchCb(uint32_t slot, uint32_t bytes);

        // View windows over buffers / textures (created on first use, cached on the record).
        ID3D11ShaderResourceView* BufferSrv(BufferRec& rec, uint64_t offset, uint64_t size);
        ID3D11UnorderedAccessView* BufferUav(BufferRec& rec, uint64_t offset, uint64_t size);
        ID3D11DepthStencilView* TextureDsv(TextureRec& rec, uint32_t layer);
        ID3D11ShaderResourceView* TextureSrvMip(TextureRec& rec, uint32_t mip);
        ID3D11RenderTargetView* TextureRtvMip(TextureRec& rec, uint32_t mip);

        // HLSL -> DXBC through the cache. `remapped` is the text after RemapHlslRegisters.
        bool CompileHlsl(const std::string& text, const char* name, const char* entry, const char* profile,
                         ComPtr<ID3DBlob>& blob, std::string& errors);

        // Writes `data` (rows tightly packed, all slices of `mip`) into one texture mip. Context use.
        bool UploadTextureMip(TextureRec& rec, uint32_t mip, std::span<const std::byte> data, const char* what);

        // Blocks until the GPU has finished everything submitted so far (an event query, no fences in D3D11).
        void WaitIdleLocked();

        // Registers the swapchain's back buffer as an RHI texture (render-target only). The swapchain owns
        // the resource; Unregister drops the record's references so ResizeBuffers can succeed.
        TextureHandle RegisterSwapchainImage(ID3D11Texture2D* backBuffer, uint32_t width, uint32_t height, Format format);
        void UnregisterSwapchainImage(TextureHandle image);
    };

    // The WKPDID_D3DDebugObjectName GUID, spelled locally so dxguid.lib is not needed.
    inline const GUID kDebugObjectName = {0x429b8c22, 0x9188, 0x4b0c, {0x87, 0x42, 0xac, 0xb0, 0xbf, 0x85, 0xc2, 0x00}};

    inline const char* HrText(HRESULT hr) {
        switch (hr) {
            case DXGI_ERROR_DEVICE_HUNG: return "device hung (an invalid command combination or a TDR timeout)";
            case DXGI_ERROR_DEVICE_REMOVED: return "adapter removed or the driver was upgraded";
            case DXGI_ERROR_DEVICE_RESET: return "device reset (a badly formed command)";
            case DXGI_ERROR_DRIVER_INTERNAL_ERROR: return "driver internal error (the driver reset itself)";
            case DXGI_ERROR_INVALID_CALL: return "invalid call (the application submitted invalid data)";
            case S_OK: return "no removal";
            default: return "unknown reason";
        }
    }
}
