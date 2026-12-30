// SPDX-License-Identifier: Apache-2.0
#pragma once

// Phase 4: the D3D12 RHI backend (Windows-only — the platform branch lives in the .cpp files
// and the CMake gating; on other platforms the factory never calls it). The backend follows the
// repo's backend pattern (see RHI/vulkan, RHI/webgpu): IDevice on generational handle pools, an
// ISwapchain over the window's native surface, an ICommandList over the API's native encoder,
// and the pure RHI → API tables in D3D12Convert.hpp (unit-tested on every OS).
//
// The color regime is the as-is one shared with GL and WebGPU: B8G8R8A8_UNORM back buffers,
// sRGB textures sample AS-IS (D3D12Convert.hpp maps RGBA8Srgb/BGRA8Srgb onto their UNORM DXGI
// twins) and nothing encodes on output — IsSrgbEncoded() is false.
//
// Honest scope (the "written, never compiled on a real driver" contract the other backends
// started with too): device / swapchain / command list / pipelines (root signatures + PSOs,
// HLSL compiled with D3DCompile) / uploads / blits / mip generation / fences; the deferred
// slices are async compute queues (serialized through the direct queue, as WebGPU does),
// bindless tables, transient pools and the GPU-driven readback features.

#include "RHI/Caps.hpp"
#include "RHI/Device.hpp"
#include "RHI/Handle.hpp"
#include "RHI/HandlePool.hpp"
#include "RHI/Descriptors.hpp"

#include <array>
#include <cstdint>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <vector>

struct ID3D12Device;
struct ID3D12CommandQueue;
struct ID3D12Fence;
struct ID3D12DescriptorHeap;
struct ID3D12CommandAllocator;
struct ID3D12GraphicsCommandList;
struct ID3D12Resource;
struct ID3D12PipelineState;
struct ID3D12RootSignature;
struct ID3D12Query;
struct IDXGIFactory6;
struct IDXGIAdapter3;
struct ID3D12Debug;
typedef uint64_t D3D12_GPU_DESCRIPTOR_HANDLE_RAW; // ABI: a 64-bit GPU descriptor address

namespace rhi::Dx12 {

    class D3D12CommandList;
    struct DeviceImpl; // the D3D12-heavy state (defined in the .cpp, behind _WIN32)

    // The per-handle record of the device's pools. D3D12 objects are COM pointers; the D3D12
    // types leak only inside the .cpp files, so these records carry void* and the .cpp casts.
    struct BufferRec {
        void* resource = nullptr;         // ID3D12Resource*
        void* allocation = nullptr;       // D3D12MA::Allocation*
        uint64_t size = 0;
        BufferUsage usage = BufferUsage::None;
        MemoryType memory = MemoryType::GpuOnly;
        void* cpuAddress = nullptr;       // mapped for Upload / Readback
        uint64_t gpuAddress = 0;          // virtual address (root CBV binding)
        const char* name = "";
        uint64_t pendingWriteFrame = 0;   // GpuOnly WriteBuffer: the queue-ordered copy lands in this frame's list
        bool tracked = false;             // GPU-written (Storage, GpuOnly): explicit states, never promoted / decayed
        uint32_t state = 0;               // its state after the work submitted so far (COMMON)
        std::vector<std::byte> pendingData;
        bool alive = false;
    };

    struct TextureRec {
        void* resource = nullptr;         // ID3D12Resource*
        void* allocation = nullptr;       // D3D12MA::Allocation* (null for swapchain images)
        uint32_t width = 0, height = 0, mipLevels = 1, arrayLayers = 1, depth = 0;
        Format format = Format::Undefined;
        TextureUsage usage = TextureUsage::None;
        TextureViewDimension dimension = TextureViewDimension::D2;
        uint32_t samples = 1;
        const char* name = "";
        bool alive = false;
        // The untracked D3D12 resource state (the backend's barrier tracker keeps it up to date).
        uint32_t state = 0;
        // Heap offsets of the persistent SRV / RTV / DSV descriptors (the device's heaps).
        uint64_t srvOffset = 0, rtvOffset = 0, dsvOffset = 0;
        uint64_t uavOffset = 0;           // Storage textures: one UAV descriptor per mip, consecutive slots (0 = none)
        // Frame-upload bookkeeping: a texture whose mip 0 is still travelling through staging.
        uint32_t pendingUploadFrames = 0;
    };

    struct SamplerRec {
        // The opaque packed D3D12_SAMPLER_DESC (56 bytes) + the RHI identity for dedupe.
        std::array<uint8_t, 64> packed{};
        FilterMode minFilter = FilterMode::Linear, magFilter = FilterMode::Linear, mipFilter = FilterMode::Linear;
        AddressMode addressU = AddressMode::Repeat, addressV = AddressMode::Repeat;
        float maxAnisotropy = 1.0f;
        uint32_t heapIndex = 0; // slot in the shader-visible sampler heap
        const char* name = "";
        bool alive = false;
    };

    struct ShaderRec {
        ShaderStage stage = ShaderStage::None;
        ShaderLanguage language = ShaderLanguage::SPIRV;
        std::vector<std::byte> code;      // HLSL text (compiled at pipeline creation) or DXIL
        std::string entryPoint = "main";
        const char* name = "";
        bool alive = false;
    };

    struct BindLayoutRec {
        std::vector<BindingDesc> bindings; // the descriptor order = the root-signature parameter order
        const char* name = "";
        bool alive = false;
    };

    struct PipelineLayoutRec {
        std::vector<BindLayoutHandle> sets;
        std::vector<PipelineLayoutDesc::PushConstantRange> pushConstants;
        const char* name = "";
        bool alive = false;
    };

    struct BindGroupRec {
        BindLayoutHandle layout;
        std::vector<BindGroupEntry> entries;
        const char* name = "";
        bool alive = false;
    };

    struct PipelineRec {
        void* pso = nullptr;              // ID3D12PipelineState*
        void* rootSignature = nullptr;    // ID3D12RootSignature*
        bool compute = false;
        PrimitiveTopology topology = PrimitiveTopology::TriangleList;
        const char* name = "";
        bool alive = false;
    };

    struct QueryPoolRec {
        void* heap = nullptr;             // ID3D12QueryHeap*
        void* readback = nullptr;         // the ID3D12Resource the ResolveQueryPool reads
        void* readbackAllocation = nullptr;
        uint32_t capacity = 0;
        bool timestamps = false;
        bool alive = false;
    };

    // The factory entry the RHI / renderer factories call (throws when D3D12 is not there).
    std::unique_ptr<IDevice> CreateD3D12Device(const DeviceConfig& config, NativeWindow& window);

    class D3D12Device final : public IDevice {
        public:
        D3D12Device(const DeviceConfig& config, NativeWindow* window);
        ~D3D12Device() override;
        // Diagnostics for tests / CI: is the debug layer live (TITAN_D3D12_DEBUG), and how many
        // ERROR / CORRUPTION messages has it reported.
        bool HasDebugLayer() const;
        uint64_t DebugErrorCount();
        // Flags the device lost (once) if the driver removed it.
        void CheckDeviceRemoved();
        // Shader / PSO cache hits since the device was created (tests).
        uint64_t PipelineCacheHits() const;

        GraphicsAPI GetAPI() const override { return GraphicsAPI::D3D12; }
        const DeviceCaps& GetCaps() const override { return m_caps; }
        GpuInfo GetGpuInfo() const override;
        NativeDeviceHandles GetNativeHandles() const override;

        BufferHandle CreateBuffer(const BufferDesc& desc, std::span<const std::byte> initialData) override;
        TextureHandle CreateTexture(const TextureDesc& desc, std::span<const std::byte> initialData) override;
        SamplerHandle CreateSampler(const SamplerDesc& desc) override;
        ShaderHandle CreateShader(const ShaderDesc& desc) override;
        BindLayoutHandle CreateBindLayout(const BindLayoutDesc& desc) override;
        PipelineLayoutHandle CreatePipelineLayout(const PipelineLayoutDesc& desc) override;
        BindGroupHandle CreateBindGroup(const BindGroupDesc& desc) override;
        PipelineHandle CreateRenderPipeline(const RenderPipelineDesc& desc) override;
        ComputePipelineHandle CreateComputePipeline(const ComputePipelineDesc& desc) override;

        void Destroy(BufferHandle) override;
        void Destroy(TextureHandle) override;
        void Destroy(SamplerHandle) override;
        void Destroy(ShaderHandle) override;
        void Destroy(BindLayoutHandle) override;
        void Destroy(PipelineLayoutHandle) override;
        void Destroy(BindGroupHandle) override;
        void Destroy(PipelineHandle) override;
        void Destroy(ComputePipelineHandle) override;
        void Destroy(QueryPoolHandle) override;

        void WriteBuffer(BufferHandle buffer, uint64_t offset, std::span<const std::byte> data) override;
        void WriteTexture(TextureHandle texture, std::span<const std::byte> data) override;
        void WriteTextureMip(TextureHandle texture, uint32_t mip, std::span<const std::byte> data) override;

        std::vector<std::byte> ReadBufferSync(BufferHandle buffer, uint64_t offset = 0, uint64_t size = 0) override;

        IDevice::MemoryBudget GetMemoryBudget() const override; // D3D12GpuInfo.cpp (IDXGIAdapter3)

        DeviceStats GetStats() const override;
        std::vector<std::string> DescribeLiveResources() const override;
        bool IsDeviceLost() const override;
        void InjectDeviceLossForTesting() override;

        QueryPoolHandle CreateQueryPool(const QueryPoolDesc& desc) override;
        std::vector<uint64_t> ResolveQueryPool(QueryPoolHandle, uint32_t firstQuery = 0, uint32_t count = 0) override;
        PipelineStats ResolveStats(QueryPoolHandle) override;
        void ResetQueryPool(QueryPoolHandle) override;

        std::unique_ptr<ICommandList> CreateCommandList() override;
        std::unique_ptr<ICommandList> CreateCommandList(QueueType queue) override;
        std::unique_ptr<ISwapchain> CreateSwapchain(NativeWindow* window, const SwapchainDesc& desc) override;

        void BeginFrame() override;
        void Submit(ICommandList& commands) override;
        void SubmitToQueue(ICommandList& commands, QueueType queue) override;
        void EndFrame() override;
        bool SubmitBatch(std::vector<ICommandList*>& lists) override;
        void WaitIdle() override;

        uint32_t FramesInFlight() const override { return 3; }
        uint64_t FrameIndex() const override { return m_frameIndex; }

        // ---- backend-private surface (the .cpp files of this directory) ------------------------
        DeviceImpl& Impl() { return *m_impl; }
        BufferRec* Buffer(BufferHandle h) { return h.IsValid() && m_buffers.Contains(h) ? m_buffers.Get(h) : nullptr; }
        TextureRec* Texture(TextureHandle h) { return h.IsValid() && m_textures.Contains(h) ? m_textures.Get(h) : nullptr; }
        SamplerRec* Sampler(SamplerHandle h) { return h.IsValid() && m_samplers.Contains(h) ? m_samplers.Get(h) : nullptr; }
        ShaderRec* Shader(ShaderHandle h) { return h.IsValid() && m_shaders.Contains(h) ? m_shaders.Get(h) : nullptr; }
        BindLayoutRec* BindLayout(BindLayoutHandle h) { return h.IsValid() && m_bindLayouts.Contains(h) ? m_bindLayouts.Get(h) : nullptr; }
        PipelineLayoutRec* PipelineLayout(PipelineLayoutHandle h) { return h.IsValid() && m_pipelineLayouts.Contains(h) ? m_pipelineLayouts.Get(h) : nullptr; }
        BindGroupRec* BindGroup(BindGroupHandle h) { return h.IsValid() && m_bindGroups.Contains(h) ? m_bindGroups.Get(h) : nullptr; }
        PipelineRec* Pipeline(PipelineHandle h) { return h.IsValid() && m_pipelines.Contains(h) ? m_pipelines.Get(h) : nullptr; }
        PipelineRec* ComputePipeline(ComputePipelineHandle h) { return h.IsValid() && m_computePipelines.Contains(h) ? m_computePipelines.Get(h) : nullptr; }
        QueryPoolRec* QueryPool(QueryPoolHandle h) { return h.IsValid() && m_queryPools.Contains(h) ? m_queryPools.Get(h) : nullptr; }

        // Registers a swapchain image as an RHI texture (render-target only) — the swapchain owns
        // the resource; Destroy on these handles is a no-op.
        TextureHandle RegisterSwapchainImage(void* resource, uint32_t width, uint32_t height, Format format);
        void UnregisterSwapchainImage(TextureHandle image);

        private:
        // Blocks until both queues are idle. Unlike WaitIdle it releases nothing.
        void WaitForGpu();
        // Closes the lists, adds the barriers their first uses need, and executes them in order.
        bool Execute(std::span<D3D12CommandList* const> lists, QueueType queue = QueueType::Graphics);

        DeviceCaps m_caps;
        std::unique_ptr<DeviceImpl> m_impl;
        uint64_t m_frameIndex = 0;
        bool m_deviceLost = false;

        // Generational pools (the HandlePool pattern the other backends use).
        HandlePool<BufferTag, BufferRec> m_buffers;
        HandlePool<TextureTag, TextureRec> m_textures;
        HandlePool<SamplerTag, SamplerRec> m_samplers;
        HandlePool<ShaderTag, ShaderRec> m_shaders;
        HandlePool<BindLayoutTag, BindLayoutRec> m_bindLayouts;
        HandlePool<PipelineLayoutTag, PipelineLayoutRec> m_pipelineLayouts;
        HandlePool<BindGroupTag, BindGroupRec> m_bindGroups;
        HandlePool<PipelineTag, PipelineRec> m_pipelines;
        HandlePool<ComputePipelineTag, PipelineRec> m_computePipelines;
        HandlePool<QueryPoolTag, QueryPoolRec> m_queryPools;
        // Swapchain images sit outside the pool's recycling: a fixed side table keyed by handle.
        std::vector<TextureHandle> m_swapchainImages;
    };
}
