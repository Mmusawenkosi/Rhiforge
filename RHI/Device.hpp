// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "RHI/Export.hpp"
#include "RHI/Caps.hpp"
#include "RHI/CommandList.hpp"
#include "RHI/Descriptors.hpp"
#include "RHI/Swapchain.hpp"
#include "RHI/GpuInfo.hpp"
#include "RHI/GraphicsAPI.hpp"

#include "RHI/NativeWindow.hpp"

namespace rhi {
    // Packed API-version helper for DeviceConfig::requestedApiVersion (VK layout: major<<22 |
    // minor<<12 | patch), so a caller does not pack bits by hand. Vulkan only; every other
    // backend ignores the request.
    constexpr uint32_t MakeApiVersion(uint32_t major, uint32_t minor, uint32_t patch = 0) {
        return (major << 22u) | (minor << 12u) | patch;
    }

    struct DeviceConfig {
        bool enableValidation = false;        // wrap the backend in the ValidationDevice
        bool throwOnValidationError = false;  // tests / CI: turn the first error into an exception
        bool vsync = true;
        // RHI-V1: the explicit Vulkan API version request, packed (MakeApiVersion(1, 2)).
        // Valid requests: 1.0 - 1.4 (anything above the compiled headers clamps down). The
        // backend enables the highest feature set at or below the request the physical device
        // can grant; DeviceCaps::apiVersion reports the achieved version and Caps say which
        // features actually came up (the request degrades, it never lies). 0 = no explicit
        // request: the highest version the headers and the loader agree on.
        uint32_t requestedApiVersion = 0;
        // Vulkan: file the pipeline cache is loaded from at startup and saved to at shutdown (a
        // corrupt / foreign file is ignored). Empty = in-memory cache only. Other backends ignore it.
        std::string pipelineCachePath;
        // Optional: receives every validation message (only used when enableValidation is set). When empty, messages are
        // reported through the log sink (RHI_LOG_ERROR) so a standalone user sees them without any setup.
        std::function<void(const std::string&)> validationHandler;
    };

    // Rough resource counts for debug overlays / HUDs (what IDevice::GetStats returns). Backends
    // fill what they can count cheaply; everything is an instantaneous snapshot, not a frame metric.
    struct DeviceStats {
        size_t buffers = 0, textures = 0, samplers = 0, shaders = 0;
        size_t bindLayouts = 0, pipelineLayouts = 0, bindGroups = 0;
        size_t pipelines = 0, computePipelines = 0;
        uint64_t bufferBytes = 0;        // sum of every live buffer's size
        uint64_t textureBytes = 0;       // sum of every live texture's mip chain (width*height*bpp*mips estimate)
        uint64_t frameIndex = 0;         // the device's current frame counter
        uint64_t handleGenerationWraps = 0; // times any handle slot's generation wrapped (stale-handle aliasing becomes possible after the first)

        // ---- Phase 5: per-frame work counters (the stats overlay / benchmarks read these) ----
        // Reset at BeginFrame, filled while recording / submitting. Backends report what they
        // track; the overlay prints what is non-zero.
        struct Counters {
            uint32_t draws = 0;               // Draw / DrawIndexed / indirect calls recorded
            uint32_t barriersEmitted = 0;     // Vulkan image barriers issued
            uint32_t barriersSkipped = 0;     // barriers the tracked state made redundant
            uint32_t stateChangesSkipped = 0; // GL state-cache diffs that needed no GL call
            uint32_t debugGroups = 0;         // PushDebugGroup calls forwarded to the API
            uint64_t uploadBytes = 0;         // bytes the CPU sent to the GPU (staging + queue writes)
        };
        Counters counters;

        // ---- Phase 4: memory budgets (VK_EXT_memory_budget through VMA; 0 = not reported) ----
        uint64_t gpuMemoryUsed = 0;      // current allocation across device-local heaps
        uint64_t gpuMemoryBudget = 0;    // the driver's budget (crossing it risks an OOM kill)
    };

    // The raw API objects behind a device, for third-party code that needs them (the Dear ImGui backends).
    // Only the fields of the running backend are set:  WebGPU: instance / adapter / device / queue.
    //                                               Vulkan: instance / adapter (= VkPhysicalDevice) / device / queue + the two numbers below
    struct NativeDeviceHandles {
        GraphicsAPI api = GraphicsAPI::None;
        void* instance = nullptr;
        void* adapter = nullptr;
        void* device = nullptr;
        void* queue = nullptr;
        uint32_t queueFamily = 0;  // Vulkan: the graphics queue family index
        uint32_t imageCount = 0;   // Vulkan: swapchain image count (0 until a swapchain exists)

        // ---- Phase 0: explicit cross-queue sync handles ------------------------------------------------------------
        // The plan: "expose fence and semaphore handles in the RHI, so cross-queue sync is
        // explicit." Raw handle BITS (64-bit: a VkFence is a pointer on 64-bit targets, a plain
        // integer on 32-bit ones). Vulkan fills: timelineSemaphore (the device-wide timeline;
        // timelineValue is its current host-released payload), the last submitted frameFence
        // (per frame slot), the acquire / render-finished semaphores of the current frame, and
        // the transfer / compute queue handles + families when the device has the dedicated
        // families. Other backends leave them 0 (WebGPU's queue is the single timeline above).
        uint64_t timelineSemaphore = 0;   // VkSemaphore (timeline) — the cross-queue join point
        uint64_t timelineValue = 0;      // the value the next frame's submits signal
        uint64_t frameFence = 0;         // VkFence of the CURRENT frame slot
        uint64_t acquireSemaphore = 0;   // VkSemaphore the next submit waits on (swapchain)
        uint64_t renderFinishedSemaphore = 0; // VkSemaphore Present waits on (current image)
        uint64_t transferQueue = 0;      // VkQueue of the dedicated transfer family (0 = none)
        uint32_t transferQueueFamily = ~0u; // its family index (~0u = none)
        uint64_t computeQueue = 0;        // VkQueue of the dedicated compute family (0 = none)
        uint32_t computeQueueFamily = ~0u; // its family index (~0u = none)
    };

    // R4: per-resource native escape hatch, the per-texture counterpart of
    // GetNativeHandles(). Lets an API-aware subsystem (scene_renderer/ui's per-API Dear
    // ImGui backends) wrap an RHI texture in its own API idiom (a VkDescriptorSet, a GL
    // texture name, a WGPUTextureView) without the RHI having to know that idiom.
    // `view` is the samplable object where the API has one (VkImageView /
    // WGPUTextureView; GL reports the texture object as resource, view = null);
    // `layout` carries the image's current VkImageLayout raw value (Vulkan only, else 0).
    struct NativeTextureHandles {
        GraphicsAPI api = GraphicsAPI::None;
        // Raw handle BITS, always 64-bit: a non-dispatchable Vulkan handle (VkImage / VkImageView) is a
        // pointer on 64-bit targets but a plain uint64_t on 32-bit ones (Android armv7), so it cannot
        // ride in a void*. Pointer-like handles (WGPUTextureView) are stored as their address.
        uint64_t resource = 0;
        uint64_t view = 0;
        uint64_t layout = 0;
    };

    // One GPU device. Created per backend; everything above the RHI talks to this interface only.
    //
    // Creation failures never throw for bad *descriptors*: they return a null handle (and the
    // validation layer says why). Exceptions are reserved for "the API / GPU is not there".
    // Thread model: one render thread drives the device.
    class IDevice {
        public:
        virtual ~IDevice() = default;

        virtual GraphicsAPI GetAPI() const = 0;
        virtual const DeviceCaps& GetCaps() const = 0;
        virtual GpuInfo GetGpuInfo() const { return {}; } // keeps the F1 report working
        virtual NativeDeviceHandles GetNativeHandles() const { return {}; }
        // True when the device runs an ES-class GL context (GLES 3.x / WebGL2): the shader
        // dialect and the light-array cap follow it. Vulkan / WebGPU / desktop GL answer
        // false; the base serves every device that does not specialize it.
        virtual bool IsEsClass() const { return false; }
        // R4: the native view of one texture (NativeTextureHandles above). Returns {} for
        // unknown handles or textures that are not samplable - callers treat that as a
        // refused upload.
        virtual NativeTextureHandles GetTextureNative(TextureHandle /*texture*/) const { return {}; }

        // ---- resources ---------------------------------------------------------------------
        virtual BufferHandle CreateBuffer(const BufferDesc& desc, std::span<const std::byte> initialData = {}) = 0;
        // initialData: mip 0, rows tightly packed, top row first (UV origin is top-left everywhere).
        virtual TextureHandle CreateTexture(const TextureDesc& desc, std::span<const std::byte> initialData = {}) = 0;
        virtual SamplerHandle CreateSampler(const SamplerDesc& desc) = 0;
        virtual ShaderHandle CreateShader(const ShaderDesc& desc) = 0;
        virtual BindLayoutHandle CreateBindLayout(const BindLayoutDesc& desc) = 0;
        virtual PipelineLayoutHandle CreatePipelineLayout(const PipelineLayoutDesc& desc) = 0;
        virtual BindGroupHandle CreateBindGroup(const BindGroupDesc& desc) = 0;
        virtual PipelineHandle CreateRenderPipeline(const RenderPipelineDesc& desc) = 0;
        // caps.compute must be true (Null / Vulkan / WebGPU always, GL 4.3+ / ES 3.1+).
        virtual ComputePipelineHandle CreateComputePipeline(const ComputePipelineDesc& desc) = 0;

        // The handle is invalid immediately; the GPU object is released once the GPU is done with it.
        virtual void Destroy(BufferHandle) = 0;
        virtual void Destroy(TextureHandle) = 0;
        virtual void Destroy(SamplerHandle) = 0;
        virtual void Destroy(ShaderHandle) = 0;
        virtual void Destroy(BindLayoutHandle) = 0;
        virtual void Destroy(PipelineLayoutHandle) = 0;
        virtual void Destroy(BindGroupHandle) = 0;
        virtual void Destroy(PipelineHandle) = 0;
        virtual void Destroy(ComputePipelineHandle) = 0;

        // GpuOnly buffers: queue-ordered like WebGPU's queue.writeBuffer: the write lands after work already
        // submitted and before work submitted later (Vulkan: staging copy, blocking).
        // MemoryType::Upload buffers (per-frame data such as uniforms): CPU-visible memory written IMMEDIATELY
        // (Vulkan: a memcpy). The caller must not overwrite a range the GPU is still reading: use one buffer per
        // frame in flight (FramesInFlight()), as the scene renderer does. WebGPU / Null treat both the same.
        // `offset` must be a multiple of 4 (WebGPU / Vulkan), and the write must end on a 4-byte boundary OR at the
        // very end of the buffer (the backend pads the tail; padding mid-buffer would clobber its neighbour).
        // Upload ordering: a GpuOnly WriteBuffer / WriteTexture made before Submit(list) is visible to
        // every command in that list, including commands recorded before the write.
        virtual void WriteBuffer(BufferHandle buffer, uint64_t offset, std::span<const std::byte> data) = 0;
        virtual void WriteTexture(TextureHandle texture, std::span<const std::byte> data) = 0; // mip 0, whole image
        // Phase 3 (streaming): upload ONE mip level of a texture streamed in after creation
        // (texture streaming by mip level). Rides the staging ring + the one upload batch and
        // the Phase 0 per-subresource barriers: exactly the given mip window transitions, the
        // rest of the image is untouched. `data` must be
        // FormatBytesForExtent(format, max(1, width >> mip), max(1, height >> mip)).
        virtual void WriteTextureMip(TextureHandle texture, uint32_t mip, std::span<const std::byte> data) {
            (void)texture; (void)mip; (void)data;
        }
        // Phase 3 (VRAM budget): the device memory currently used and the budget the driver
        // reports (VMA + VK_EXT_memory_budget). Zeros when caps.memoryBudget is false. The
        // residency planner reads this once per frame.
        struct MemoryBudget {
            uint64_t usedBytes = 0;
            uint64_t budgetBytes = 0;
        };
        virtual MemoryBudget GetMemoryBudget() const { return {}; }
        // Phase 3 (transient memory aliasing): a texture allocated out of the CURRENT frame
        // slot's transient memory pool — its memory is reused by this slot's other transient
        // targets and reset when the slot recycles (frames-in-flight later). Valid for the
        // current frame only; using it in a later frame is invalid (validation flags it).
        // Backends without transient pools fall back to a normal texture.
        virtual TextureHandle CreateTransientTexture(const TextureDesc& desc) { return CreateTexture(desc); }

        // GPU -> CPU readback (caps.readback): copies the buffer's bytes out. The caller copies GPU
        // results into the buffer first (CopyBuffer into a MemoryType::Readback buffer, submitted and
        // finished before this call — the scene renderer's one-off submits already block). Vulkan / GL
        // / Null support it; WebGPU returns an empty vector (mapAsync is callback-based).
        // `size` 0 means "to the end of the buffer", as in BindGroupEntry.
        virtual std::vector<std::byte> ReadBufferSync(BufferHandle buffer, uint64_t offset = 0, uint64_t size = 0) = 0;

        // The callback road (caps.asyncReadback — WebGPU today): requests the buffer's bytes;
        // onReady runs once with them ({} if the request failed), on the thread that Pumps.
        // Call Pump() regularly (once per frame at least) until it has run. Not tied to
        // BeginFrame / EndFrame; the buffer must not be destroyed until then.
        virtual void ReadBufferAsync(BufferHandle buffer, uint64_t offset, uint64_t size,
                                      std::function<void(std::vector<std::byte>)> onReady) {
            (void)buffer; (void)offset; (void)size;
            if (onReady) onReady({}); // backends without the async road report "nothing to read"
        }
        // Pumps the backend's event loop so pending async callbacks (ReadBufferAsync, mapAsync)
        // can run. The WebGPU backend needs it; the others do nothing.
        virtual void Pump() {}

        // Snapshot of the live resource counts (debug HUDs / overlays).
        virtual DeviceStats GetStats() const { return {}; }

        // ---- queries (M0: GPU timestamps + pipeline statistics; caps.timestampQueries / .pipelineStatistics) ----
        // Creates a pool of `capacity` query slots. Timestamps pools take
        // ICommandList::WriteTimestamp per slot; pipeline-statistics pools BeginQuery/EndQuery
        // (caps.pipelineStatistics — Vulkan only). Returns a null handle when the caps say no
        // or the descriptor is invalid (validation says why).
        virtual QueryPoolHandle CreateQueryPool(const QueryPoolDesc& desc) { (void)desc; return {}; }
        virtual void Destroy(QueryPoolHandle) {}

        // Reads `count` slots (count 0 = every slot) back as raw uint64 values, nanoseconds for
        // a timestamps pool, the QueryKind's counters for a statistics pool (see ResolveStats).
        // Valid after the work that wrote them has finished (WaitIdle); returns {} otherwise.
        virtual std::vector<uint64_t> ResolveQueryPool(QueryPoolHandle, uint32_t firstQuery = 0, uint32_t count = 0) {
            (void)firstQuery; (void)count;
            return {};
        }
        // The pipeline-statistics view of ResolveQueryPool (a timestamps pool returns zeros).
        virtual PipelineStats ResolveStats(QueryPoolHandle) { return {}; }
        // Resets every slot of the pool between frames (a pool is reused without recreating it).
        virtual void ResetQueryPool(QueryPoolHandle) {}

        // ---- Phase 4: robustness ---------------------------------------------------------------------
        // Device loss: the GPU / driver died (Vulkan VK_ERROR_DEVICE_LOST, a WebGPU device-lost
        // callback, a GL context reset). Once lost, frames are skipped (Acquire returns nullopt,
        // Submit records nothing) instead of crashing on dead handles; the application tears the
        // renderer down and rebuilds it from the CPU-side asset cache (the full recreate path).
        virtual bool IsDeviceLost() const { return false; }
        // Fault injection for tests: flips the same flag a real loss would. No-op where a backend
        // cannot fake it (the Null and WebGPU devices can).
        virtual void InjectDeviceLossForTesting() {}
        // Every live resource as "kind 'name'" lines — the shutdown leak report. Empty when the
        // device is clean; wrapped in a ValidationDevice the names are the descriptors' own.
        virtual std::vector<std::string> DescribeLiveResources() const { return {}; }

        // ---- Phase 6: diagnostics --------------------------------------------------------------------
        // A readable one-command-per-line trace of the last submitted command lists (the recorded
        // CommandStream, formatted). Only the Null backend records streams; other backends return
        // {} (their debug story is debug groups + object names in RenderDoc / PIX / the browser).
        virtual std::vector<std::string> RecentFrameTraces() const { return {}; }

        // ---- work --------------------------------------------------------------------------
        virtual std::unique_ptr<ICommandList> CreateCommandList() = 0;
        // `window` may be null only for the Null backend and for the Vulkan backend (a surfaceless
    // headless device: tests and CI; CreateSwapchain throws there).
        virtual std::unique_ptr<ISwapchain> CreateSwapchain(NativeWindow* window, const SwapchainDesc& desc) = 0;

        virtual void BeginFrame() = 0;               // waits for this frame slot, recycles per-frame memory, runs deferred destroys
        // Allowed inside AND outside a BeginFrame / EndFrame pair: one-off work (uploads, mip generation)
        // is submitted outside; drawing into a swapchain image only makes sense inside. Executes in order.
        virtual void Submit(ICommandList& commands) = 0;
        virtual void EndFrame() = 0;
        // R1 (async compute): submits the list to the named queue. Graphics is the ordered frame
        // list every backend has; AsyncCompute needs caps.asyncCompute (the Vulkan dedicated
        // compute family). Backends without one (GL / WebGPU / Null) submit to the graphics
        // queue in order — the RenderGraph's queue-tagged passes serialize there.
        virtual void SubmitToQueue(ICommandList& commands, QueueType queue) { (void)queue; Submit(commands); }
        // R1: a command list recorded for a specific queue (AsyncCompute must allocate from a
        // family-compatible pool). Backends without a dedicated queue serialize into Submit.
        virtual std::unique_ptr<ICommandList> CreateCommandList(QueueType queue) { (void)queue; return CreateCommandList(); }
        // ---- Phase 1: parallel recording, deterministic submit order ---------------------------
        // Submits N lists as ONE queue submission whose command-buffer order is exactly the
        // vector's order. The lists are recorded in parallel (worker threads: per-thread
        // command pools, secondary command buffers), arrive as one batch: no other submit can
        // slip BETWEEN them. At most one list of the batch may render into the swapchain image
        // (one acquire wait + one present signal per frame, wherever it sits in the order).
        // Backends with a single queue (GL / WebGPU / Null) fall back to ordered Submit calls.
        // Returns false if the device was lost mid-batch.
        virtual bool SubmitBatch(std::vector<ICommandList*>& lists) {
            for (ICommandList* l : lists) Submit(*l);
            return true;
        }
        // ---- Phase 1: async pipeline compilation ------------------------------------------------
        // Starts pipeline creation on an internal worker and runs `done` with the finished
        // handle (or {} on failure) once it is ready. Use for hitches-free first use: create
        // early, use only after done(). DEFAULT: synchronous fallback (CreateRenderPipeline +
        // immediate callback) so every backend works before its own async path exists.
        virtual void CreateRenderPipelineAsync(const RenderPipelineDesc& desc,
                                               std::function<void(PipelineHandle)> done) {
            done(CreateRenderPipeline(desc));
        }

        // ---- RHI-V2: the device timeline, exposed ----------------------------------------------
        // ONE device-wide timeline semaphore is the cross-queue join point (Caps::timelineSemaphore).
        // These three calls are its public face: the payload the next frame's submits will signal,
        // a host-side wait until a past frame's value is fully retired (the WaitIdle that does not
        // waitIdle), and the raw VkSemaphore bits through GetNativeHandles() for integrations that
        // want to signal / wait it themselves. Backends without a timeline (Caps says so) return 0
        // and wait for nothing.
        virtual uint64_t TimelineValue() const { return 0; }
        virtual void WaitTimeline(uint64_t /*value*/) {}

        // ---- RHI-V2: buffer device address (optional path, Caps::bufferDeviceAddress) ----------
        // The raw VkBufferDeviceAddress (a VkDeviceAddress / uint64) of a buffer created with
        // BufferUsage::ShaderDeviceAddress. The compute / storage side embeds it in its shaders
        // (descriptor buffer / push-constant pointer designs). 0 when the caps say no, the
        // handle is unknown, or the buffer was not created with the usage.
        virtual uint64_t BufferDeviceAddress(BufferHandle /*buffer*/) const { return 0; }

        virtual void WaitIdle() = 0;

        virtual uint32_t FramesInFlight() const = 0;
        virtual uint64_t FrameIndex() const = 0;     // counts BeginFrame() calls

        // Decorators (validation) return the device they wrap; backends return themselves.
        virtual IDevice& Unwrap() { return *this; }
    };

    // Whether this build contains the backend (RHI_HAS_<API>, see RHI/Config.hpp). GraphicsAPI::None is the Null backend and
    // is always there. This says the code is present, not that the machine can run it: a missing driver or runtime still
    // surfaces as a rhi::Error from CreateDevice.
    RHI_API bool IsApiAvailable(GraphicsAPI api);

    // Every API compiled into this build, Null first. Handy for a "choose your renderer" menu or a fallback chain.
    RHI_API std::vector<GraphicsAPI> AvailableApis();

    // The one way to make a device. `window` may be null for GraphicsAPI::None and for a headless Vulkan device; every
    // other backend needs it (a GL context, a swapchain surface). With config.enableValidation the result is wrapped in
    // the ValidationDevice; IDevice::Unwrap() still reaches the backend.
    //
    // Throws rhi::Error (RHI/Error.hpp) when the API is not built in, no compatible device exists, a window is missing,
    // or the API fails to initialise; the code says which. rhi::Error is a std::runtime_error.
    RHI_API std::unique_ptr<IDevice> CreateDevice(GraphicsAPI api, const DeviceConfig& config, NativeWindow* window);

    // The pre-1.0 spelling of IsApiAvailable, kept so existing callers keep compiling.
    inline bool IsBackendAvailable(GraphicsAPI api) { return IsApiAvailable(api); }
}
