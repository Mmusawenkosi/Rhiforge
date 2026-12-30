// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <mutex>

// Phase 4: the D3D12 backend's internal state, shared by the backend's .cpp files. Windows-only
// compiled (the SDK types leak here by design); D3D12Convert.hpp stays OS-independent for the
// unit tests, this header does not.

#include "RHI/BlobCache.hpp"
#include "RHI/RetireQueue.hpp"
#include "RHI/d3d12/D3D12Descriptors.hpp"
#include "RHI/d3d12/D3D12Device.hpp"

#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <D3D12MemAlloc.h>

#include <atomic>
#include <map>
#include <tuple>
#include <unordered_map>
#include <vector>

namespace rhi::Dx12 {
    class D3D12CommandList; // EnsureBlitPipeline compiles through a list's encoder
    using Microsoft::WRL::ComPtr;

    // ---- the shared constants (the tracked resource states + heap sizes) ------------------------
    constexpr uint32_t kStateRenderTarget = D3D12_RESOURCE_STATE_RENDER_TARGET;
    constexpr uint32_t kStateDepthWrite = D3D12_RESOURCE_STATE_DEPTH_WRITE;
    constexpr uint32_t kStatePixelShaderResource = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    constexpr uint32_t kStateAllShaderResource = D3D12_RESOURCE_STATE_ALL_SHADER_RESOURCE;
    constexpr uint32_t kStateCopyDest = D3D12_RESOURCE_STATE_COPY_DEST;
    constexpr uint32_t kStateCopySource = D3D12_RESOURCE_STATE_COPY_SOURCE;
    constexpr uint32_t kStatePresent = D3D12_RESOURCE_STATE_PRESENT;

    constexpr uint32_t kShaderVisibleCbvSrvUavPerFrame = 65536; // bind groups copy into this per frame
    constexpr uint32_t kSamplerHeapSize = 2048; // the D3D12 maximum; identical samplers share a slot
    constexpr uint32_t kRtvHeapSize = 256;
    constexpr uint32_t kDsvHeapSize = 256;
    constexpr uint32_t kStagingHeapSize = 4096;
    constexpr uint64_t kStagingUploadSize = 32ull * 1024 * 1024; // the WriteBuffer / WriteTexture ring

    // A GPU object plus, for resources, the D3D12MA allocation backing it. Members are destroyed in
    // reverse order, so the object is released before its memory goes back to the allocator.
    struct GpuObject {
        ComPtr<D3D12MA::Allocation> allocation; // empty for PSOs, heaps and swapchain images
        ComPtr<IUnknown> object;
    };
    struct GpuMemory {
        ComPtr<D3D12MA::Allocation> allocation;
        ComPtr<ID3D12Resource> resource;
    };

    // The indirect-draw command signatures (created once at device init, one per arg shape).
    struct CommandSignaturePair {
        ComPtr<ID3D12CommandSignature> draw;
        ComPtr<ID3D12CommandSignature> drawIndexed;
        ComPtr<ID3D12CommandSignature> dispatch; // DispatchIndirectArgs: three uint32 group counts
    };

    // One root-signature parameter as the backend binds it: the (set, binding) → root parameter
    // mapping built at pipeline creation and consumed at SetBindGroup / SetPushConstants time.
    struct RootParam {
        enum class Kind { Cbv, Srv, Uav, Table, Sampler, PushConstants } kind = Kind::Cbv;
        uint32_t paramIndex = 0;
        ShaderStage stages = ShaderStage::Vertex | ShaderStage::Fragment;
    };


    // The per-D3D12Device native state (the D3D12-heavy part of the backend).
    struct DeviceImpl {
        ComPtr<IDXGIFactory6> factory;
        ComPtr<IDXGIAdapter3> adapter;
        ComPtr<ID3D12Device> device;
        // Declared early so it is destroyed after every allocation held by the members below.
        ComPtr<D3D12MA::Allocator> allocator;
        RetireQueue<GpuObject> retired;
        ComPtr<ID3D12CommandQueue> graphicsQueue;
        ComPtr<ID3D12CommandQueue> computeQueue; // serialized through graphics when absent
        ComPtr<ID3D12CommandQueue> copyQueue;

        // Frames in flight: one fence + event per slot; BeginFrame waits the slot's fence.
        ComPtr<ID3D12Fence> frameFence;
        HANDLE fenceEvent = nullptr;
        uint64_t fenceValues[3] = {};
        uint64_t fenceSignalValue = 0;
        uint32_t currentSlot = 0;

        // Descriptor heaps. RTV / DSV are persistent (one per texture, stable offsets); the
        // CBV_SRV_UAV heap is the per-frame shader-visible ring bind groups copy into; the
        // staging heap is CPU-visible SRV storage the SRVs are created in.
        ComPtr<ID3D12DescriptorHeap> rtvHeap, dsvHeap, samplerHeap, stagingHeap;
        std::array<ComPtr<ID3D12DescriptorHeap>, 3> frameHeaps;
        uint32_t descriptorSizeRtv = 0, descriptorSizeDsv = 0, descriptorSizeCbvSrvUav = 0, descriptorSizeSampler = 0;
        // Slot 0 of each is reserved, so a zero offset in a record means "no view".
        DescriptorAllocator rtvSlots{1, kRtvHeapSize - 1}; // the last slot is the blit's transient RTV
        DescriptorAllocator dsvSlots{1, kDsvHeapSize};
        DescriptorAllocator stagingSlots{1, kStagingHeapSize};
        // Sampler slots are never freed: identical descriptions share one (filter, U, V, anisotropy).
        std::map<std::tuple<uint32_t, uint32_t, uint32_t, uint32_t>, uint32_t> samplerSlots;
        std::mutex samplerMutex;
        std::array<DescriptorRing, 3> frameRings;
        // Command lists still recording: their descriptors and resources are not submitted yet.
        std::atomic<uint32_t> openLists{0};
        // The current frame slot's next shader-visible descriptor; empty (and logged) when full.
        std::optional<uint32_t> AllocateFrameDescriptor();

        // The command allocators: one per outstanding command list (the MT recording contract:
        // any thread may record its own list; each list owns its allocator).
        std::vector<ComPtr<ID3D12CommandAllocator>> listAllocators;
        std::mutex listAllocatorsMutex; // lists may be recorded on several threads

        // Small lists carrying the submit-time barriers. Reused once the fence passes their value.
        struct FixupList {
            ComPtr<ID3D12CommandAllocator> allocator;
            ComPtr<ID3D12GraphicsCommandList> list;
            uint64_t fence = 0;
        };
        std::vector<FixupList> fixupLists;

        // Compiled shaders + driver PSO blobs, persisted beside DeviceConfig::pipelineCachePath.
        BlobCache cache;
        std::string cachePath;
        uint64_t cacheIdentity = 0;

        // The one staging upload buffer, recycled as a bump ring (sized for texture + buffer writes).
        GpuMemory stagingUpload;
        uint64_t stagingUsed = 0;
        uint64_t stagingSize = 0;
        std::byte* stagingMapped = nullptr;
        // Oversized (> ring) writes get their own buffer; a superseded one moves to retiredStaging (below) and
        // is only released once the frame slot that recorded its copy has retired.
        GpuMemory dedicatedStaging;
        // Superseded dedicated buffers stay alive until the frame slot that last recorded a copy from
        // them has retired (BeginFrame clears the slot after waiting its fence). Releasing one while
        // a queued copy still reads it is "object deleted while still in use": a device removal.
        std::array<std::vector<GpuMemory>, 3> retiredStaging;

        // Asynchronous uploads. WriteBuffer (GpuOnly) / WriteTextureMip used to build a list, execute it and block
        // the CPU until the GPU finished - one full pipeline stall per write. The direct queue already runs lists in
        // submission order, so a copy executed now still lands before every draw submitted later; the wait only
        // protected the list / allocator / staging lifetimes. Inside a frame (frameOpen) the uploads therefore
        // return immediately: lists are pooled and reused once their fence passed, and the staging bytes live in the
        // frame slot's region, which BeginFrame only recycles after that slot's fence (signalled by EndFrame, i.e.
        // after every upload of the frame). Outside a frame (asset preload, between frames) the upload still blocks.
        bool frameOpen = false;
        struct UploadList {
            ComPtr<ID3D12CommandAllocator> allocator;
            ComPtr<ID3D12GraphicsCommandList> list;
            uint64_t fence = 0; // the frame-fence value that retires this list
        };
        std::vector<UploadList> uploadLists;
        UploadList* AcquireUploadList();                          // an open (recording) list, or null
        void SubmitUpload(UploadList& upload, bool block);        // close + execute + signal; block = wait for the GPU
        void DrainGraphicsQueue();                                // signal + wait on the frame fence

        // Every buffer and texture goes through here. `committed` asks for a dedicated heap.
        HRESULT CreateMemory(D3D12_HEAP_TYPE heap, const D3D12_RESOURCE_DESC& desc, D3D12_RESOURCE_STATES state,
                             const D3D12_CLEAR_VALUE* clear, bool committed, GpuMemory& out);

        // One staging placement: the resource AND the offset the data was written at — the ring
        // carves 512-aligned (D3D12_TEXTURE_DATA_PLACEMENT_ALIGNMENT for footprint offsets).
        struct StagingSlice {
            ID3D12Resource* resource = nullptr;
            uint64_t offset = 0;
        };

        // Pipeline side tables (keyed by the pipeline handle's raw value):
        std::unordered_map<uint32_t, std::vector<RootParam>> pipelineParamMaps;   // (set, binding) → root param
        std::unordered_map<uint32_t, std::vector<BindLayoutHandle>> pipelineSetLayouts; // per pipeline
        // Compute pipelines have their own handle space, so their root-signature facts live apart.
        std::unordered_map<uint32_t, std::vector<RootParam>> computeParamMaps;
        std::unordered_map<uint32_t, std::vector<BindLayoutHandle>> computeSetLayouts;
        std::unordered_map<uint32_t, PipelineLayoutHandle> computeLayouts;
        // The async compute queue: its own fence. `computePending` is the newest value the next
        // graphics submit must wait for; `computeWaited` the newest it already waits for.
        ComPtr<ID3D12Fence> computeFence;
        uint64_t computeValue = 0, computePending = 0, computeWaited = 0;
        std::unordered_map<uint32_t, PipelineLayoutHandle> pipelineLayouts;       // the layout a pipeline was built with
        std::unordered_map<uint32_t, std::array<uint32_t, kMaxVertexBuffers>> pipelineVertexStrides;

        // The internal blit / mipmap pipeline pair (compiled from the embedded HLSL on demand).
        std::unordered_map<uint32_t, PipelineRec*> blitPipelines; // key: (nearest ? 1 : 0) | (rtvFormat << 1)

        CommandSignaturePair signatures; // DrawIndirect / DrawIndexedIndirect

        GpuInfo gpuInfo;
        bool tearingAllowed = false;
        bool hdrCapable = false; // DXGI 1.6 present: an HDR10 swapchain can be requested
        bool debugLayer = false;
        // DRED (Device Removed Extended Data): forced on with TITAN_D3D12_DRED=1 or the debug
        // layer, configured BEFORE device creation. On removal, DumpDred reads the breadcrumbs
        // (which command list died at which op) and the page-fault VA + owning allocations.
        bool dredEnabled = false;

        // The debug layer's message queue (only with the layer on). Its output goes to the debugger's
        // output window by default - invisible when the exe runs from a console - so the device drains
        // it into the engine log (DrainDebugMessages): "device removed" finally comes with its reason.
        ComPtr<ID3D12InfoQueue> infoQueue;
        uint64_t debugErrorCount = 0; // ERROR + CORRUPTION messages drained so far (tests assert 0)
        void DrainDebugMessages(uint32_t maxMessages = 24);
        void DumpDred();

        // Root-parameter position of one (set, binding): the map is built in layout order.
        size_t ParamPosition(uint32_t set, uint32_t binding, const BindLayoutRec* layout) const;

        // The staging ring: returns a placement for `bytes` (copying them in), wrapped into a
        // fresh suballocation when the ring is exhausted. A write larger than the whole ring
        // gets a dedicated buffer — carving it would run past the ring's end (the device
        // removal on the clustered-lighting buffers). srcPitch/dstPitch: when dstPitch exceeds
        // srcPitch the data is re-staged row by row with D3D12's 256-byte row alignment
        // (D3D12_TEXTURE_DATA_PITCH_ALIGNMENT — a tight RowPitch is an invalid footprint).
        StagingSlice EnsureStagingBytes(uint64_t bytes, const std::byte* data, uint64_t srcPitch = 0, uint64_t dstPitch = 0);

        // The internal blit pipeline (embedded fullscreen-triangle HLSL; filter 0 = Linear, 1 = Nearest).
        PipelineRec* EnsureDepthResolvePipeline(uint32_t dsvFormat);
        PipelineRec* EnsureBlitPipeline(D3D12CommandList& list, bool nearest, uint32_t rtvFormat,
                                        const char* vsSource, const char* psSource);
    };
}
