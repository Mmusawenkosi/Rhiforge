# RHI Architecture — Phase 0 additions (see git history for the full doc)

## Phase 0 (correctness fixes) — what changed in the Vulkan backend

* **Staging ring + upload batch (no waitIdle in upload paths).** `VulkanDevice::StageWrite`
  carves a persistent ring of 1 MiB host-mapped VMA blocks; every upload path
  (`CreateBuffer` initial data, `WriteBuffer` GpuOnly, `UploadTextureLevel0`) records its copy
  into ONE command buffer per frame (`UploadCommand()`), submitted at the next `BeginFrame`
  by `FlushUploadBatch()` — one submit per frame, fence-tracked. Ring space is retired by the
  per-batch fences (`RetiredBatch`), never `vkQueueWaitIdle`. `WaitIdle` waits exactly the
  submitted batches' fences. `ReadBufferSync`/`ResolveQueryPool` flush the batch first so they
  observe their own writes.
* **Dedicated transfer queue.** `VulkanContext::FindTransferOnlyQueue` joins every device
  creation path; uploads submit to it when present. Queue-family ownership transfers ride the
  upload's own barriers: a RELEASE half (graphics -> transfer) before the copy and an ACQUIRE
  half (transfer -> graphics) after, through `MakeOwnershipBarrier` + `FamiliesOf`
  (`QueueTransfer` in VkSyncLogic).
* **Timeline semaphore.** A device-wide `vk::SemaphoreType::eTimeline` (core 1.2 feature,
  enabled in the device chains; `CreateTimelineSemaphore`). `ReleaseTimeline()` advances the
  payload per frame; `WaitTimeline(value)` is the host join. The RHI exposes it (with the frame
  fence, acquire/render-finished semaphores, and the transfer/compute queues+families) through
  `NativeDeviceHandles` (`GetNativeHandles()`), so cross-queue sync is explicit.
* **Per-subresource state.** `TextureRec::subresources` (`VkSyncLogic::SubresourceState`)
  tracks one `Usage` per (mip, layer) with a compressed whole-image form. `GenerateMipmaps`
  and the windowed transitions (`TransitionWindow`) emit barriers for exactly the touched
  (mip-window x layer-window); the whole-image fast path is unchanged.
* **New usage states + real buffer barriers.** `Usage` gained `DepthRead`, `StorageRead`,
  `StorageWrite`, `VertexShaderRead`, `ComputeShaderRead`; `Layout` gained
  `DepthStencilReadOnly` and `General`. `BufferState` + `MakeBufferBarrier` /
  `CmdBufferBarrier` emit scoped `vk::BufferMemoryBarrier2`s (vertex/index/uniform/storage/
  indirect/host scopes) from the command list's per-buffer tracking — `CopyBuffer`'s global
  memory barrier is gone, and SetVertexBuffer/SetIndexBuffer/DrawIndirect/DrawIndexedIndirect
  transition the buffers they touch.
* **Thread-safe HandlePool** (mutex on every mutation; resources can be created from worker
  threads), **limits raised** (`kMaxColorAttachments` 4 -> 8; `caps.maxBindGroups` filled from
  `maxBoundDescriptorSets`; push-constant size was already caps-driven), and the graphics
  command pool lost `eResetCommandBuffer` in favour of the per-frame pool reset.

Unit tests: `tests/VulkanLogicTests.cpp` covers the new states, buffer-barrier scoping, queue
transfer family math, the `SubresourceState` window logic, and the staging-ring carve/retire
math (`StagingRingPlan`, `RetireStagingCursor`) — all pure C++, no GPU needed.

## Phase 1 (CPU parallelism) — parallel recording, deterministic order, async everything

* **Parallel command recording.** Command lists already allocate from per-thread pools
  (`VulkanContext::GetCommandPool()`); Phase 1 adds the *pieces*: secondary command buffers
  (`ICommandList::BeginSecondary/EndSecondary/ExecuteSecondaries`) allocated from the calling
  thread's pool so workers record concurrently, executed into the primary in the given order.
  They are validated to run OUTSIDE passes (dynamic rendering secondaries inside a pass would
  need the attachment formats in their inheritance info). Every backend inherits safe defaults;
  the Vulkan backend implements them, and `Finish()` carries the executed secondaries so they
  stay alive until the frame fence retires them.
* **Deterministic submit order.** `IDevice::SubmitBatch(vector<ICommandList*>)` — N lists as ONE
  queue submission in the vector's order (one `vk::SubmitInfo2`/`SubmitInfo` with N command
  buffers), the pure plan in `VkSyncLogic::PlanSubmitBatch` (empty batch, presentable wait/signal
  rules, ONE frame fence for the whole batch, all unit-tested). GL/WebGPU/Null fall back to
  ordered `Submit` calls from the base class.
* **Thread-safe resource creation.** The staging ring + upload batch serialize on
  `VulkanDevice::m_uploadMutex` (`StageWrite/UploadCommand/FlushUploadBatch/RetireStaging`), so
  worker threads can `CreateBuffer`/`CreateTexture` with initial data concurrently (the handle
  pools have been mutex-safe since Phase 0; there is a new 8-thread Allocate/Get race test).
* **Async compute via the timeline.** `SubmitToQueue(..., AsyncCompute)` signals the device
  timeline at a unique value (`vk::SubmitInfo2` on the compute queue); the frame-path submits
  (`Submit`, `SubmitBatch`, `SubmitEmpty`) wait every pending value and signal the frame's
  `ReleaseTimeline()` value — cross-queue ordering by VALUE with a host join
  (`VulkanContext::WaitTimeline`). Binary-semaphore fallback preserved for 1.1-class devices.
* **Async pipeline compilation.** `IDevice::CreateRenderPipelineAsync(desc, done)` — one
  dedicated compile worker (the only second thread to touch the pipeline cache; main-thread
  creations take `m_pipelineCacheMutex`), job queue drained at destruction, synchronous
  fallback in every backend and whenever `std::thread` cannot spawn.
  `caps.pipelineLibraries` probes `VK_EXT_graphics_pipeline_library` (fast-link strategy can key
  off it later); `caps.timelineSemaphore` exposes the cross-queue sync capability.
* **Specialization constants.** `ShaderDesc::constants` (`SpecializationConstant`: bool/int/uint/
  float, one packed 32-bit slot each) — the Vulkan backend builds `vk::SpecializationMapEntry`s
  at CreateShader and attaches `vk::SpecializationInfo` to every stage of the pipelines the
  module feeds (graphics + compute). WebGPU/GL/Null ignore them (a pipeline variant per constant
  set stays the portable alternative there).

Unit tests: `PlanSubmitBatch` rules (empty/presentable/offscreen/order-contract) in
VulkanLogicTests; the HandlePool 8-thread concurrency test in RHITests. GPU-path coverage rides
the conformance suites on the lab runners (submit shape is exercised by the existing
present/submit logic tests without a device).

## Phase 2 (GPU-driven features) — bindless, device-side counts, capability probes

* **Bindless (descriptor indexing).** `BindingDesc` gained `updateAfterBind` / `partiallyBound` /
  `variableCount` plus a declared `count` (array size; 1 keeps every existing binding unchanged),
  and `BindGroupEntry` gained `arrayElement` (kept LAST so positional initializations stay
  valid). `BindGroupDesc::variableCountEntries` is the real array length of the layout's
  variable-count binding. The Vulkan backend enables the full feature group on the 1.2+ device
  tiers (`caps.bindless`), builds `DescriptorSetLayoutBindingFlags` at layout creation, allocates
  update-after-bind sets from a dedicated non-freeable UAB pool (such sets cannot be freed
  individually — that matches the tables' lifetime: created once, rewritten every frame) with
  `VkDescriptorSetVariableDescriptorCountAllocateInfo` attached, and writes at the entry's
  `dstArrayElement`. `caps.maxBindlessResources` sizes the tables from
  `maxPerStageDescriptorUpdateAfterBindSampledImages`. Validation refuses every bindless flag
  without the caps, enforces "variableCount = an array and the LAST binding", array-element
  bounds, "each element written once", and "the variable binding's entry count equals
  `variableCountEntries`" (all unit-tested on the Null device).
  *Global tables / materials-as-index* are the documented renderer pattern on top: a big
  `SampledTexture` array (updateAfterBind + partiallyBound) as set 0, materials as indices into a
  storage buffer. GL/WebGPU keep `caps.bindless = false` and fall back to fixed-size texture
  ARRAYS (the renderer picks by caps — that is the plan's "texture-array fallback").
* **Device-side counts.** `ICommandList::DrawIndirectCount / DrawIndexedIndirectCount`
  (`caps.indirectCount`, the Vulkan 1.2 `drawIndirectCount` feature; the count buffer is read by
  the GPU so a compute cull writes the draw count directly) and `DispatchIndirect`
  (`caps.dispatchIndirect`, core). Null records the commands; Validation checks the caps, the
  args capacity (`sizeof(args) * maxDraws`), the count buffer, and the pass state; Vulkan
  transitions args AND count buffers to the Phase 0 `IndirectRead` scope. The GPU-culling
  COMPUTE PASSES that produce those counts are renderer work that needs a real GPU to validate —
  deliberately not faked here (see the honest-scope note below).
* **Probed, not yet consumed** (renderers gate on them; driver-dependent): `caps.fragmentShadingRate`
  (VK_KHR_fragment_shading_rate), `caps.rayTracing` (acceleration structure + ray query/pipeline),
  `caps.meshShaders` (VK_EXT_mesh_shader).

## Phase 3 (memory and streaming) — budget, mip streaming, transient pools, HDR

* **VRAM budget.** The VMA allocator is created with `VMA_ALLOCATOR_CREATE_EXT_MEMORY_BUDGET_BIT`
  whenever the device has VK_EXT_memory_budget (`caps.memoryBudget`);
  `IDevice::GetMemoryBudget()` returns `{usedBytes, budgetBytes}` summed over the heaps.
* **Texture streaming by mip level.** `IDevice::WriteTextureMip(texture, mip, data)` uploads one
  level through the Phase 0 staging ring + upload batch, transitioning EXACTLY the mip window
  (every layer) with the per-subresource barriers — the rest of the image is untouched, so an
  already-sampled texture gains detail with no re-upload and no stall. Validation enforces the
  mip's own extent size rule (`FormatBytesForExtent` at the mip).
* **Residency planning.** `RHI/Residency.{hpp,cpp}`: a pure, deterministic planner over tracked
  textures + the budget — LRU demotion one level per step (never below one level), promotion of
  textures the renderer used THIS frame (cheapest next level first), `maxSteps` bounding the
  transfers per frame. Evicted levels are simply not uploaded; the renderer clamps sampling to
  the smallest resident mip. Five unit tests pin the policy.
* **Transient memory (aliasing by reuse).** `IDevice::CreateTransientTexture(desc)`: each frame
  slot has a bump-allocated VMA pool (LINEAR algorithm, 32 MiB blocks, 256 MiB ceiling); when the
  slot's fence is waited on, the slot's transient textures die and the pool is destroyed — the
  same memory serves the next cycle. Exhaustion falls back to a normal allocation with a warning.
  Validation refuses a transient texture as an attachment of a LATER frame.
* **Sparse textures.** `caps.sparseResidency` probed (`sparseResidencyImage2D` feature + a >1 GiB
  virtual address space). Probe only — a virtual-texture system rides on it later.
* **Compressed formats (BC/ASTC)** were already end-to-end (R1: block math, caps-gated creation,
  KTX2 transcode targets) — no new work, verified against the plan text.
* **Swapchain resize without WaitIdle.** `VulkanDevice::WaitFramesIdle()` waits the frame-slot
  fences and clears the in-flight command buffers — exactly the retirement condition for the old
  swapchain — while upload batches and deferred destroys keep their schedules. `Recreate()` uses
  it instead of the device-wide `WaitIdle()`: a window drag no longer stalls every queue.
* **Frame pacing** already exists (`core/FramePacing.hpp` FrameLimiter, `--fps-limit`); nothing
  was duplicated.
* **HDR10 output.** `SwapchainDesc::colorSpace = Hdr10` prefers ST2084 surface formats
  (`caps.hdr10Output` requires the instance-level VK_EXT_swapchain_colorspace). The pick is the
  pure `PickSwapchainColorFormat` (VkConvert, three unit tests) and silently degrades to the
  classic SRGB order when the surface offers no HDR10 format.

**Honest scope note.** GPU culling in compute (Hi-Z occlusion), meshlets, per-region VRS and ray
tracing are NOT implemented beyond the capability probes above: they are renderer+shader systems
whose behaviour can only be validated on real GPUs, and shipping them unverified would be worse
than gating them behind the probed caps. The RHI surface they need (bindless tables, device-side
indirect counts, transient targets, subresource barriers) is in place.

## Platform expansion (Phase 4 slice)

Linux and Apple are first-class natives now: the renderer set enables Vulkan+GL+WebGPU on
every desktop UNIX; Linux gets a header-only Vulkan fallback (`cmake/FindVulkan.cmake` +
`external/Vulkan-Headers` + the system loader); Apple runs Vulkan through MoltenVK (the SDK's
ICD — `VK_KHR_portability_subset` auto-enabled), native WebGPU through the same
external/webgpu distribution, and WebGPU-in-the-web through the unchanged Emscripten preset.
`docs/PLATFORM_LAYER.md` has the full matrix.

---

# TitanForge RHI: architecture and implementation plan

Status: **Phases 1-5 implemented** (RHI core, Null backend, validation layer, scene renderer, WebGPU backend, Vulkan backend, **OpenGL / GLES backend**, all with UI). WebGPU is confirmed working on real hardware; Vulkan and OpenGL are written and logic-tested but have **never been compiled or run on a real driver** (see §13, Phases 3 and 5). Every backend now has an RHI path: `--renderer=vulkan|opengl|webgpu --rhi` (or `?rhi` in the browser). Where §4's sketch and the headers in `RHI/` differ, the headers win and §13 lists why.

![RHI architecture](rhi_architecture.png)

## 1. Why an RHI, and why now

`docs/RENDERING_ARCHITECTURE.md` already gets the hard part right: the game, scene and assets are API-free, and a renderer is a plug-in that draws a `RenderFrame`. The remaining duplication sits *inside* the three backends. Reading `vulkan_renderer/`, `opengl_renderer/` and `webgpu_renderer/`, each one re-implements the same renderer logic against a different API:

| Logic that exists 3 times today | Vulkan | OpenGL | WebGPU |
|---|---|---|---|
| handle.id → GPU mesh / texture cache, lazy upload | `m_meshes`, `m_textures` | `m_meshes`, `m_textures` | `m_meshes`, `m_textures` |
| Per-draw matrix slice with dynamic offset | `m_uboBuffer`, 2048 draws | loose `uniform mat4` | `m_objectBuffer`, 256 B slices |
| Projection for that clip space | `perspectiveRH_ZO` + Y flip | `perspectiveRH_NO` | ZO, Y up |
| sRGB vs linear clear colour | converts | as given | as given |
| Surface lost / created, resize, device lost | yes | partial | yes |
| ImGui hook | yes | yes | yes |

Every new feature (lights, instancing, shadows, post-processing) would be written three times. The RHI removes that: **one** renderer above a thin hardware interface, **N** small backends below it. The Vulkan-only `RenderGraph`, `GeometryPass`, `LightingPass`, `PostProcessPass` and `CullingSystem` files are the early form of this idea. They are currently welded to `vk::raii` and become portable once they sit on the RHI.

### Goals

- Same frame, same pixels on Vulkan, WebGPU and OpenGL/GLES (parity rules from `RENDERING_ARCHITECTURE.md` stay the contract).
- No graphics-API header above the RHI.
- Renderer logic testable **without a GPU** (a Null backend; today nothing GPU-side is covered by tests).
- Room to grow: lit/PBR, instancing, shadows, post-processing, compute where the API has it.

### Non-goals (for now)

Ray tracing, bindless, mesh shaders, multi-GPU, user-visible multi-queue, multithreaded command recording (the design allows it, v1 doesn't do it).

## 2. Layering and rules

1. Dependencies point down only: Game → `IRenderer` → Scene Renderer → RHI → Backend → Platform.
2. Nothing above the RHI includes `vulkan.h`, `glad.h` or `webgpu.h`.
3. RHI objects are **typed handles** (index + generation), never raw pointers. A stale handle is caught, not a crash.
4. Backends never see `AssetManager`, `RenderFrame` or scene types. They only know buffers, textures, pipelines and commands.
5. The RHI contains only what the renderer actually uses. Features are added when a pass needs them, not speculatively.

`IRenderer`, `RenderFrame`, `AssetManager`, `IGame`, `Window` and `FileSystem` are **unchanged** (one small addition to `Window`, see §8).

## 3. The RHI model: WebGPU-shaped, deliberately

The interface follows the model of the most restrictive modern API. WebGPU has immutable pipelines, explicit bind groups, no raw memory, and command encoders. Vulkan can express all of that cheaply; OpenGL can emulate it with a state cache. Going the other way (a Vulkan-shaped RHI emulated on WebGPU) is the painful direction.

| RHI concept | Vulkan | WebGPU | OpenGL 3.3 / GLES 3.0 |
|---|---|---|---|
| `IDevice` | `VkDevice` + queue + VMA | `WGPUDevice` + queue | the GL context |
| `Buffer` | `VkBuffer` (VMA) | `WGPUBuffer` | buffer object |
| `Texture` (+ views) | `VkImage` + `VkImageView` | `WGPUTexture` + view | texture object (view = same object) |
| `Sampler` | `VkSampler` | `WGPUSampler` | sampler object |
| `ShaderModule` | SPIR-V module | WGSL module | GLSL stage (linked at pipeline creation) |
| `BindGroupLayout` / `BindGroup` | descriptor set layout / set | same name | table of slots: UBO ranges + texture units |
| `PipelineLayout` | pipeline layout | pipeline layout | slot remap table from reflection |
| `RenderPipeline` | `VkPipeline` (dynamic rendering) | `WGPURenderPipeline` | program + VAO layout + state block |
| `ICommandList` | `VkCommandBuffer` | encoder + render pass | recorded command stream, replayed on submit |
| `ISwapchain` | `VkSwapchainKHR` | `WGPUSurface` | default framebuffer + swap |
| Barriers / layouts | tracked automatically (§6) | implicit | implicit |
| Frame sync | fences + semaphores | queue ordering | `glFenceSync` / `glFinish` |

### Binding model

Three bind groups, the same on every backend, in exactly the order `shaders/webgpu/unlit.wgsl` already declares (so the WebGPU shader needs no change):

| Set | Contents | Changes |
|---|---|---|
| 0 FRAME | binding 0: `viewProj` UBO; binding 1: **static sampler** | once per frame |
| 1 OBJECT | binding 0: `model` UBO, **dynamic offset** | once per draw |
| 2 MATERIAL | binding 0: base-colour texture | once per material |

The per-draw ring buffer becomes a shared `ObjectRing` instead of two private copies (Vulkan's fixed 2048-draw UBO, WebGPU's 256-byte slices). Samplers are declared as **static samplers in the layout**. That avoids the one real impedance mismatch (GLSL's combined `sampler2D` vs separate texture + sampler in WGSL/SPIR-V) because the GL backend pairs the sampler object with the texture unit at layout creation.

## 4. Public API sketch (C++20, `namespace rhi`)

Illustrative, not final. It fits your existing conventions (`uint32_t` ids, `Extent2D`, `GraphicsAPI`).

```cpp
template <class Tag> struct Handle {            // 20-bit index | 12-bit generation, 0 = null
    uint32_t value = 0;
    explicit operator bool() const { return value != 0; }
    bool operator==(const Handle&) const = default;
};
using BufferHandle   = Handle<struct BufferTag>;
using TextureHandle  = Handle<struct TextureTag>;     // RHI-level, not the AssetManager's TextureHandle
using SamplerHandle  = Handle<struct SamplerTag>;
using ShaderHandle   = Handle<struct ShaderTag>;
using BindLayoutHandle = Handle<struct BindLayoutTag>;
using BindGroupHandle  = Handle<struct BindGroupTag>;
using PipelineHandle   = Handle<struct PipelineTag>;

enum class Format : uint8_t { Undefined, R8Unorm, RGBA8Unorm, RGBA8Srgb, BGRA8Unorm, BGRA8Srgb,
                              RGBA16Float, Depth32Float, Depth24Stencil8 };
enum class BufferUsage : uint32_t { Vertex = 1, Index = 2, Uniform = 4, Storage = 8, CopySrc = 16, CopyDst = 32 };
enum class MemoryType : uint8_t { GpuOnly, Upload, Readback };

struct BufferDesc  { uint64_t size; BufferUsage usage; MemoryType memory = MemoryType::GpuOnly; const char* name = ""; };
struct TextureDesc { uint32_t width, height, mipLevels = 1; Format format; TextureUsage usage; uint8_t samples = 1; const char* name = ""; };

struct VertexLayout {                           // describes core/assets/MeshData.hpp's Vertex once, for everyone
    struct Attribute { uint32_t location; VertexFormat format; uint32_t offset; };
    uint32_t stride = 0;
    std::vector<Attribute> attributes;
};

struct RenderPipelineDesc {
    ShaderHandle vertex, fragment;
    PipelineLayoutHandle layout;
    VertexLayout vertexLayout;
    PrimitiveState primitive;                   // topology, cull mode, front face (CCW, RH)
    DepthStencilState depth;                    // format, write, compare
    BlendState blend;                           // per colour target
    std::span<const Format> colorFormats;
    uint8_t samples = 1;
    const char* name = "";
};

struct ColorAttachment { TextureHandle target; LoadOp load; StoreOp store; glm::vec4 clear; };
struct RenderPassDesc  { std::span<const ColorAttachment> colors; DepthAttachment depth; const char* name = ""; };

class ICommandList {
  public:
    virtual ~ICommandList() = default;
    virtual void BeginRenderPass(const RenderPassDesc&) = 0;
    virtual void SetPipeline(PipelineHandle) = 0;
    virtual void SetBindGroup(uint32_t set, BindGroupHandle, std::span<const uint32_t> dynamicOffsets = {}) = 0;
    virtual void SetVertexBuffer(uint32_t slot, BufferHandle, uint64_t offset = 0) = 0;
    virtual void SetIndexBuffer(BufferHandle, IndexType, uint64_t offset = 0) = 0;
    virtual void SetViewport(const Viewport&) = 0;
    virtual void SetScissor(const Rect2D&) = 0;
    virtual void DrawIndexed(uint32_t indexCount, uint32_t instanceCount = 1, uint32_t firstIndex = 0,
                             int32_t baseVertex = 0, uint32_t firstInstance = 0) = 0;
    virtual void EndRenderPass() = 0;
    virtual void CopyBuffer(BufferHandle src, BufferHandle dst, uint64_t size, uint64_t srcOff = 0, uint64_t dstOff = 0) = 0;
    virtual void CopyBufferToTexture(BufferHandle src, TextureHandle dst, const TextureCopy&) = 0;
    virtual void PushDebugGroup(const char*) = 0;
    virtual void PopDebugGroup() = 0;
    // Escape hatch (ImGui backends need the real encoder). Runs now on Vulkan/WebGPU, queued on GL.
    virtual void RecordNative(std::function<void(const NativeCommandContext&)>) = 0;
};

class IDevice {
  public:
    virtual ~IDevice() = default;
    virtual GraphicsAPI GetAPI() const = 0;
    virtual const DeviceCaps& GetCaps() const = 0;
    virtual GpuInfo GetGpuInfo() const = 0;      // keeps today's F1 report working

    virtual BufferHandle  CreateBuffer(const BufferDesc&, std::span<const std::byte> initial = {}) = 0;
    virtual TextureHandle CreateTexture(const TextureDesc&, std::span<const std::byte> initial = {}) = 0;
    virtual SamplerHandle CreateSampler(const SamplerDesc&) = 0;
    virtual ShaderHandle  CreateShader(const ShaderDesc&) = 0;
    virtual BindLayoutHandle CreateBindLayout(const BindLayoutDesc&) = 0;
    virtual BindGroupHandle  CreateBindGroup(const BindGroupDesc&) = 0;
    virtual PipelineHandle   CreateRenderPipeline(const RenderPipelineDesc&) = 0;
    virtual void Destroy(BufferHandle) = 0;     // + one overload per handle type; deferred internally
    virtual void WriteBuffer(BufferHandle, uint64_t offset, std::span<const std::byte>) = 0;

    virtual std::unique_ptr<ICommandList> CreateCommandList() = 0;
    virtual void BeginFrame() = 0;               // wait for this frame slot, recycle ring + deferred deletes
    virtual void Submit(ICommandList&) = 0;
    virtual void EndFrame() = 0;
    virtual void WaitIdle() = 0;
};

class ISwapchain {
  public:
    virtual ~ISwapchain() = default;
    virtual std::optional<BackBuffer> Acquire() = 0;   // nullopt: minimized / surface lost, skip the frame
    virtual void Present() = 0;
    virtual void Resize(uint32_t w, uint32_t h) = 0;
    virtual void OnSurfaceLost() = 0;
    virtual void OnSurfaceCreated() = 0;               // may throw, caller retries (same contract as IRenderer)
    virtual bool HasSurface() const = 0;
    virtual Format GetFormat() const = 0;
    virtual bool IsSrgbEncoded() const = 0;
};

std::unique_ptr<IDevice>    CreateDevice(GraphicsAPI, const DeviceConfig&, Window&, FileSystem&);
std::unique_ptr<ISwapchain> CreateSwapchain(IDevice&, Window&, const SwapchainDesc&);
```

### Caps replace the three projection builders

```cpp
struct DeviceCaps {
    GraphicsAPI api;
    bool clipDepthZeroToOne;    // Vulkan, WebGPU: true.  OpenGL: false (unless glClipControl)
    bool clipYDown;             // Vulkan: true.          WebGPU, OpenGL: false
    uint32_t minUniformOffsetAlignment;  // 256 on WebGPU, queried on Vulkan / GL
    uint32_t maxTexture2D, maxColorAttachments, msaaMask;
    bool compute, storageBuffers, instancing, anisotropy, timestampQueries;
};
glm::mat4 MakeProjection(const DeviceCaps&, float fovY, float aspect, float nearZ, float farZ);
```

`RenderFrame` keeps carrying `fovYRadians / nearZ / farZ`, and the "never define `GLM_FORCE_DEPTH_ZERO_TO_ONE` globally" rule stays. There is now exactly one place that knows the clip-space table.

## 5. Scene renderer (above the RHI)

`RHIRenderer : IRenderer` is the only new class `Application` ever sees. It owns an `IDevice` and an `ISwapchain` and contains everything that is duplicated today:

- **`GpuResourceCache`**: `AssetManager` handle id → `{vertex buffer, index buffer}` / `{texture, material bind group}`. `PreloadAssets` and lazy upload on first mention, exactly the contract in `RENDERING_ARCHITECTURE.md`. Invalid handles are skipped, never fatal. On device loss the cache is dropped and rebuilt from the AssetManager, which is why CPU data stays there.
- **`ShaderLibrary` + `PipelineCache`**: key `(shader, vertexLayout, blend, depth, cull, colour/depth formats, samples)` → `PipelineHandle`. No pipeline is created in the frame loop after warm-up.
- **`FrameUniforms` + `ObjectRing`**: per-frame UBO and a per-frame linear upload ring with dynamic-offset slices (replaces `kMaxDrawsPerFrame = 2048` and the 256-byte WebGPU slices). The ring grows instead of warning and dropping draws.
- **Passes**: `ForwardUnlitPass` (parity), `UIPass` (ImGui), then later `DepthPrepass`, `ShadowPass`, `LightingPass`, `PostProcessPass`.
- **`RenderGraph`** (later phase): passes declare reads and writes; the graph orders them, allocates transient targets and emits barrier hints. Barriers are no-ops on WebGPU and GL, so it costs nothing there.

Frame loop:

```cpp
void RHIRenderer::DrawFrame(const RenderFrame& frame) {
    m_device->BeginFrame();                        // fence wait, recycle ring, run deferred deletes
    m_cache.Sync(*frame.assets);                   // upload anything new, by handle
    auto bb = m_swapchain->Acquire();
    if (!bb) return;                               // minimized or surface gone: skip, not fatal
    auto cmd = m_device->CreateCommandList();
    m_frameUniforms.Update(frame, m_device->GetCaps(), bb->size);   // MakeProjection + sRGB-aware clear
    m_forward.Record(*cmd, *bb, frame, m_cache, m_objectRing);
    m_ui.Record(*cmd, *bb);
    m_device->Submit(*cmd);
    m_swapchain->Present();
    m_device->EndFrame();
}
```

## 6. Backend notes

### Vulkan (`RHI/vulkan/`)
- Port `VulkanContext`, `VulkanSwapchain`, `VulkanPipeline`. You already use `vk::raii`, sync2 and dynamic rendering, so no render-pass or framebuffer objects are needed.
- Memory via **VMA** (`VulkanMemoryAllocator.hpp` is currently an empty placeholder, a natural place to start).
- **Automatic barriers for v1.** Each texture tracks `{layout, lastStage, lastAccess}`; `ICommandList` inserts the transition at `BeginRenderPass` / copy / present. This is the hardest part of the Vulkan backend; the `RenderGraph` can take it over later via barrier hints.
- `BindGroup` allocates from a growing descriptor allocator (you already do pools of 64 sets). Dynamic UBO offsets map to `UNIFORM_BUFFER_DYNAMIC`.
- Two frames in flight, per-slot command pool and fence, per-image render-finished semaphores (keep what `Renderer.hpp` already does).

### WebGPU (`RHI/webgpu/`)
- Closest to the RHI model, so mostly a rename of `WebGPURenderer.cpp` (37 KB) into device + swapchain + command list. Reuse `WebGPUHandles.hpp` (`Ref<>` RAII).
- Keep the blocking adapter/device acquisition (Asyncify/JSPI) inside `CreateDevice`, so a missing WebGPU throws and `Application` can fall back.
- Device lost → callback into `RHIRenderer`, which rebuilds the cache.

### OpenGL / GLES (`RHI/opengl/`)
- `RenderPipeline` = linked program + VAO layout + raster/depth/blend block. `SetPipeline` diffs against a **state cache** so redundant GL calls vanish.
- `ICommandList` records a small command vector that is replayed on `Submit`. It keeps the same semantics as the other backends, and makes recording off-thread possible later even though GL itself can't.
- `BindGroup` = list of `{slot, UBO range | texture + sampler}`. `SetBindGroup` applies `glBindBufferRange` (with the dynamic offset) and texture-unit/sampler bindings.
- **Shaders must change here.** Today's GL shaders use loose `uniform mat4 model/view/projection`. The RHI needs UBO blocks (std140), supported by GL 3.3 and ES 3.0. Neither has `layout(binding=)`, so slot assignment is applied after link from the `.tshader` reflection (`glUniformBlockBinding`, `glUniform1i`).
- Depth range: use `glClipControl` where available (GL 4.5), otherwise report `clipDepthZeroToOne = false` and let `MakeProjection` handle it.
- No compute on ES 3.0: `caps.compute = false`; passes that need it must have a fallback or be skipped.

### Null / Recording (`RHI/null/`)
Validates descriptors, tracks handle lifetimes and records the command stream. It enables **GPU-less tests of the whole renderer layer**: "this `RenderFrame` produces exactly these pipeline binds and draws", "invalid handle is skipped", "surface loss then recreate rebuilds the cache". It also becomes the CI backend.

## 7. Shaders

Target end state (already named as the long-term goal in `RENDERING_ARCHITECTURE.md`): one Slang source → SPIR-V, GLSL 330 / ES 300, WGSL, packed into a `.tshader` with per-backend blobs and binding reflection. `ShaderLibrary` loads the blob for the running backend.

Migration is complete on the Slang-only model: **the shaders/ tree holds only `.slang` sources**; every per-backend artifact (SPIR-V, WGSL, HLSL, GLSL, `.rshader` packs, `.tshader` manifests) is generated at build time from them (docs/SHADERS.md).

## 8. Integration with existing code

- `CreateRenderer(api, config, window, fs)` keeps its signature and builds `RHIRenderer` for every API — the legacy renderers are removed (Phase 8). F2 cycles over the RHI backends; the in-API "fallback to legacy" became the cross-API fallback (Vulkan -> OpenGL ES, WebGPU -> WebGL2). The old `--rhi` flag is accepted as a no-op so existing scripts keep working.
- `GraphicsAPI` and `IsRendererAvailable` stay; `RendererFactory.cpp` remains the only file that knows which backends exist.
- `Window` gains nothing new for Vulkan/GL/WebGPU surfaces (the hooks already exist). The RHI backends call the same `CreateVulkanSurface` / `CreateGLContext` / `GetCanvasSelector`.
- CMake: new static target `titan_rhi` (core) plus `titan_rhi_vulkan`, `titan_rhi_opengl`, `titan_rhi_webgpu`, `titan_rhi_null`, each behind the existing `TITAN_ENABLE_*` options.
- Legacy code is deleted only after the RHI path reaches parity on all three backends.

### Where today's code goes

| Today | Becomes |
|---|---|
| `VulkanContext`, `VulkanSwapchain`, `VulkanPipeline`, `Mesh`, `Texture` | `RHI/vulkan/*` |
| `GLMesh`, `OpenGLTexture`, `Shader`, `VAO/VBO/EBO` | internals of `RHI/opengl/*` |
| `WebGPU*` + `WebGPUHandles.hpp` | `RHI/webgpu/*` |
| UBO / object buffer in each `Renderer.cpp` | `ObjectRing` |
| 3× projection + clear-colour code | `MakeProjection(caps)` + `FrameUniforms` |
| `BuildGpuInfo` per backend | `IDevice::GetGpuInfo()` (F1 report unchanged) |
| `RenderGragh` (sic), `GeometryPass`, `LightingPass`, `PostProcessPass`, `CullingSystem` | `RenderGraph` + passes (Phase 7) |

## 9. Proposed layout

```
RHI/                           (the folder already exists and is empty)
  Types.hpp  Handle.hpp  Format.hpp  Descriptors.hpp
  Device.hpp  CommandList.hpp  Swapchain.hpp  Caps.hpp
  HandlePool.hpp  DeferredDeletion.hpp  UploadRing.hpp  Validation.hpp
  DeviceFactory.cpp
  vulkan/  VulkanDevice.*  VulkanCommandList.*  VulkanSwapchainImpl.*  VkConvert.*  VkSyncLogic.*  VkBarrierUtil.hpp
  opengl/  GLDevice.*  GLCommandList.*  GLSwapchain.*  GLConvert.*  GLStateCache.*
  webgpu/  WgpuDevice.*  WgpuCommandList.*  WgpuSwapchain.*
  null/    NullDevice.*  CommandRecorder.*
scene_renderer/                (name open)
  RHIRenderer.*  GpuResourceCache.*  PipelineCache.*  ShaderLibrary.*
  FrameUniforms.*  ObjectRing.*  MakeProjection.*
  passes/  ForwardUnlitPass.*  UIPass.*  (later: Shadow, Lighting, Post)
  RenderGraph.*
tests/  RHITests.cpp  SceneRendererTests.cpp     (no GPU)
```

Namespaces: `rhi` with `Vk`, `Gl`, `Wgpu`, `Null` sub-namespaces (it avoided colliding with the removed legacy `Titan::VK` / `Titan::GL` / `Titan::WebGPU` renderers, and avoids `WGPU*` macro clashes).

## 10. Phases and exit criteria

| # | Phase | Exit criteria |
|---|---|---|
| 0 | This design reviewed | Open decisions in §12 settled (defaults assumed, see §13) |
| 1 | **DONE.** RHI core headers, `HandlePool`, deferred deletion, **Null backend**, validation layer, CMake `titan_rhi`, `RHITests` | 36 tests pass with no GPU; zero change to runtime behaviour |
| 2 | **DONE.** `RHIRenderer` + `ForwardUnlitPass` + `GpuResourceCache` + `PipelineCache` + `ShaderLibrary` + `ObjectRing` + `MakeProjection`, running on Null | 37 `SceneRendererTests`: a `RenderFrame` yields the expected command stream, validation clean |
| 3 | **WIRED.** Vulkan RHI backend on the legacy `VulkanContext` / `VulkanSwapchain`, `rhi/unlit.slang`, UI; `rhi/unlit.spv` ships prebuilt (recompile with slangc via `compile.sh` / `compile.bat`) | Run `--renderer=vulkan --rhi`; 12 logic tests + conversion tests; first real GPU run pending |
| 4 | **DONE (not yet run on a real GPU).** WebGPU RHI backend + ImGui, wired in with `--rhi` | 14 backend tests against a fake WebGPU API; needs your first real run on Dawn and in the browser |
| 5 | **DONE (fake-tested, not run on a real GPU).** OpenGL / GLES RHI backend (UBO shaders, state cache, command replay, VAO / FBO caches) | 18 `GLBackendTests` against a fake GL API; first real run pending (desktop GL 3.3 + Android GLES / WebGL2) |
| 6 | **STARTED (core done).** `UIPass`: the RHI-native UI renderer is in (one pipeline, dynamic buffers, scissor rects, `UIBackendRHI` adapter); the three ImGui backends stay selectable until the adapter runs on all APIs | Editor/UI identical on all three |
| 7 | **DONE (fake-tested; the real-GPU parity checklist is the next run).** The frame is a RenderGraph (shadow → depth prepass → forward → post) with all features opt-in per `RenderFrame` (default frames stay byte-identical): lights (directional + point + ambient, set 3), shadows (ortho light camera, depth map sampled by the lit shader), depth prepass, GPU instancing (InstanceRing + `*_instanced` pipelines), post (fullscreen blit with exposure / Reinhard / vignette), and the shader pipeline: `.tshader` manifests (generated at install time) + the Slang-only pipeline (slangc → SPIR-V / WGSL / HLSL, SPIRV-Cross → GLSL, rhi_shaderc → packs; docs/SHADERS.md) | Per-feature parity checklist |
| 8 | **DONE.** Legacy renderers deleted: `opengl_renderer/`, `vulkan_renderer/`, `webgpu_renderer/`; their shared plumbing (`VulkanContext`, `VulkanSwapchain`, `WebGPUHandles`, the GpuInfo reporters, `GLLoader`) moved into `RHI/<api>/`; `RendererConfig::useRHI` and the in-API fallback removed; one browser build prefers WebGPU and falls back to WebGL2 | Every renderer is an RHI renderer; suites green; real-device run of every backend |

Each phase ends with something runnable and tested. Phases 1 and 2 touch no GPU code, so they carry the least risk and settle the API before any backend commits to it.

## 11. Testing

- **Unit (no GPU):** handle generation and reuse, deferred deletion timing, descriptor validation, `MakeProjection` per caps table, cache rebuild after surface loss, "invalid handle never fatal".
- **Command-stream golden tests** on the Null backend for `ForwardUnlitPass`.
- **Cross-backend image tests** (later): render a fixed scene to an offscreen texture, read back, compare within a tolerance. Needs `MemoryType::Readback` and a headless/offscreen path.
- Existing `ApplicationTests` keep working through `IRenderer`; add a fake `IDevice` through the same style of fakes.

## 12. Risks and open decisions

| Risk | Mitigation |
|---|---|
| OpenGL emulation of bind groups and pipelines gets slow or leaky | State cache plus Null-backend tests; GL stays the lowest-priority backend |
| Automatic Vulkan barriers are subtle | Start with a conservative tracker (per-pass transitions), tighten via `RenderGraph` later |
| Binding mismatch between shader languages | `.tshader` carries reflection; backends build layouts from it, never from convention alone |
| Over-abstraction | Rule 5: add to the RHI only when a pass needs it |
| ImGui needs native encoders | `RecordNative` escape hatch now, RHI-native ImGui later |
| Async WebGPU init, Android surface loss | Same contracts as `IRenderer` today (`OnSurfaceLost/Created`, throw-and-retry) |

**Decisions to confirm before Phase 1** (my defaults in bold):

1. Handle-based resources behind virtual `IDevice` / `ICommandList`: **yes** (vs. fully virtual resource objects).
2. Backend order after Null: **Vulkan first** (your primary target, hardest semantics, so the API is shaped by the demanding case), then WebGPU, then OpenGL. Alternative: WebGPU first, since it matches the model most directly.
3. Automatic barriers in v1: **yes**.
4. Keep hand-written shaders until Phase 7: **yes**.
5. Legacy renderers stay selectable until parity: **yes**.
6. Folder name for the high-level layer: **`scene_renderer/`** (alternatives: `rendering/`, `render/`).

## 13. Implementation log

### Phase 1 (done)

| File | Purpose |
|---|---|
| `RHI/Handle.hpp`, `HandlePool.hpp` | typed generational handles (20-bit index / 12-bit generation, 0 = null); slot pool with stale-handle detection and pointer-stable storage |
| `RHI/DeferredDeletion.hpp` | releases GPU objects N frames after `Destroy` (N = frames in flight; 0 = immediate for WebGPU / GL) |
| `RHI/Types.hpp`, `Caps.hpp`, `Descriptors.hpp` | formats, enums and flag types, `DeviceCaps`, every `*Desc` |
| `RHI/CommandList.hpp`, `CommandStream.hpp` | `ICommandList` and the recorded-command data model (also the future GL replay format) |
| `RHI/Swapchain.hpp`, `Device.hpp` | `ISwapchain`, `IDevice`, `CreateDevice`, `IsBackendAvailable` |
| `RHI/null/NullDevice.*` | GPU-less backend: real resource tables, deferred destroy, records submitted command streams, simulated swapchain (resize, minimize, surface loss) |
| `RHI/Validation.*` | `ValidationDevice` decorator, see below |
| `RHI/DeviceFactory.cpp` | `GraphicsAPI::None` → Null; the other backends are rejected with a clear error until their phase |
| `tests/RHITests.cpp` | 36 tests |
| `CMakeLists.txt` | `titan_rhi` static library (not linked into the engine yet) and the `RHITests` target |

Verification: built with `g++ 13 -std=c++20 -Wall -Wextra -Wpedantic` (zero warnings) and run against a minimal gtest shim, since this environment has no CMake / googletest. I also mutation-tested the suite (dropping the offset-alignment check, freezing generations, firing deferred deletes a frame early): each mutation is caught. It has **not** been built with MSVC / your CMake yet.

### Deviations from the §4 sketch (and why)

1. **Validation is a decorator (`ValidationDevice`), not code inside each backend.** Vulkan, WebGPU and GL get identical checks for free, and a bad call is reported and *not forwarded*, so the real backend never sees it. Enable with `DeviceConfig::enableValidation`; `throwOnValidationError` makes the first error an exception (tests, CI). Checks include: descriptor sanity, stale / wrong-kind handles, usage flags, write bounds, bind groups vs their layout, dynamic-offset alignment and range, draw-time state completeness, pipeline-vs-pass format compatibility, frame and pass lifecycle.
2. `CreateSwapchain` moved onto `IDevice` (a swapchain needs backend internals, and the validation layer must register its back buffers).
3. `CreateDevice` takes `Window*` / `FileSystem*` (null allowed for the Null backend) instead of references.
4. Added `PipelineLayoutHandle` / `CreatePipelineLayout` (the diagram listed it; the sketch forgot it) and a non-indexed `Draw`.
5. The RHI has **no glm / spdlog dependency**: clear colours are `std::array<float, 4>`, so it builds and tests standalone.
6. `UploadRing` is postponed to Phase 2, where the renderer's real usage will shape it. The RHI already provides the primitives it needs (`WriteBuffer`, dynamic-offset bind groups with range validation).
7. Naming: `RHI::TextureHandle` is not `Titan::TextureHandle` (AssetManager). Write the `RHI::` prefix outside the namespace and never `using namespace rhi`.

### Assumed decisions (§12), change any of them cheaply now

Handle-based resources behind virtual `IDevice` / `ICommandList`; Vulkan was the first real backend; automatic barriers in v1; hand-written shaders until Phase 7; the legacy renderers stayed selectable until parity, then were removed (Phase 8); high-level layer named `scene_renderer/`.

### Phase 2 (done): `scene_renderer/`

| File | Purpose |
|---|---|
| `MakeProjection.*` | the single projection builder, from `DeviceCaps` (depth 0..1 / -1..1, Y flip), plus `ClearColorFor` (sRGB → linear only for sRGB-encoded targets) |
| `SceneLayouts.*` | the 3 bind layouts + pipeline layout + static sampler (§3) |
| `ShaderLibrary.*` | `(name, stage)` → `ShaderHandle`, via a `ShaderProvider`; `MakeFileShaderProvider` follows the repo layout (WebGPU: `shaders/webgpu/<name>.wgsl`; Vulkan: `shaders/vulkan/rhi/<name>.spv`, Phase 3); a placeholder provider for the Null backend |
| `PipelineCache.*` | identical `RenderPipelineDesc` → one pipeline |
| `GpuResourceCache.*` | `MeshHandle` / `TextureHandle` id → GPU buffers / texture + material bind group; lazy upload, `Preload`, invalid handles yield `nullptr`; drops and rebuilds from the AssetManager (low memory, format change, another AssetManager) |
| `FrameUniforms.*`, `ObjectRing.*` | per-frame-slot uniform buffers; the ring **grows** (1024 → 65536 slices) instead of dropping draws |
| `passes/ForwardUnlitPass.*` | one render pass: clear colour + depth, per draw bind mesh / model slice / material only when changed |
| `RHIRenderer.*` | `IRenderer` over any `IDevice`: frame loop, resize, surface loss, low memory, depth buffer, texture-format policy |

Verification (as in Phase 1: `g++ -std=c++20 -Wall -Wextra -Wpedantic`, zero warnings, minimal gtest shim, plus tiny local stand-ins for glm and the spdlog logger since the repo's `external/` is not in the upload). `AssetManager.cpp` is the real one; only the stb / tinyobj leaf functions were stubbed. Six mutations were injected (no Y flip, no sRGB clear conversion, no mip generation, ring that cannot grow, culling on, material rebound every draw): all are caught. The first round missed "culling on", so a test now pins the whole pipeline description. Every end-to-end test runs on a `ValidationDevice` in throw mode, which proves the renderer only issues valid RHI calls.

**Parity findings from reading the legacy renderers** (these decided the Phase 2 behaviour):
1. Vulkan and WebGPU draw with **no culling** (CCW). The pipeline uses `CullMode::None`.
2. Vulkan builds a **full mip chain** with sRGB textures. The RHI therefore gained `ICommandList::GenerateMipmaps` and `MipLevelCount()`; textures need Sampled | CopySrc | CopyDst.
3. Texture format rule: `RGBA8Srgb` on an sRGB-encoded target (decode on sample + encode on write round-trips), `RGBA8Unorm` otherwise ("sampled as-is").
4. ~~The sampler is trilinear + repeat with 16x anisotropy.~~ **Corrected in Phase 4** after your updated renderers: all three backends use a pixel-art sampler: **Nearest magnification, Linear minification and mip filter, Repeat, no anisotropy**. `SceneLayouts` now matches, and the validation layer rejects anisotropy > 1 together with a Nearest filter (WebGPU forbids it; some Vulkan drivers silently override Nearest).
5. ~~Opaque pipeline.~~ **Corrected in Phase 4:** all three legacy backends enable **alpha blending** (SrcAlpha / OneMinusSrcAlpha; alpha One / OneMinusSrcAlpha as the WebGPU renderer), sprites are drawn back to front with the depth test on. `ForwardUnlitPass` now blends. A test pins the full blend state.
6. `FrontFace` is defined as winding **on screen** after `MakeProjection`. ~~The Vulkan backend must map it to the opposite native front face.~~ **Corrected in Phase 3:** the projection already flips Y for Vulkan, so a world-CCW triangle is CCW on screen and native `eCounterClockwise` means the same thing: the mapping is direct (pinned in `VkConvertTests`). Harmless today (culling is off) but it will matter as soon as a material culls.

**RHI contract changes made for Phase 2:** `Submit` is now legal outside `BeginFrame/EndFrame` (one-off uploads and mip generation before the first frame); `WriteBuffer` is documented as queue-ordered like WebGPU's `queue.writeBuffer`.

**Not in Phase 2 on purpose:** nothing is linked into `titan_engine` or `RendererFactory` yet, so there is still zero runtime change. The switch (`--rhi`) arrives with the first real backend.

### What Phase 3 (Vulkan RHI backend) needs

- `RHI/vulkan/*` as in §6, plus `shaders/slang/unlit.slang` using explicit `[[vk::binding(b, set)]]` for the §3 model (viewProj in set 0, model in set 1, texture in set 2; entry points `vertMain` / `fragMain`). The SPIR-V blob is generated from it at build time (`slangc` + `titan_spvfix`); there is no committed blob (docs/SHADERS.md).
- `RendererFactory` gets the `--rhi` switch that wraps `CreateDevice(Vulkan)` in `RHIRenderer`.

### Phase 4 (done, unverified on real hardware): the WebGPU RHI backend

Run it with `--renderer=webgpu` (desktop Dawn / Android) or just open the page in the browser — every backend is the RHI now, no flag needed. In the browser the single build prefers WebGPU and falls back to WebGL2 when the device request fails. With validation on (debug builds) every RHI call is checked and problems are logged, never sent to the GPU.

| File | Purpose |
|---|---|
| `RHI/webgpu/WgpuDevice.*` | `IDevice` for WebGPU. Instance / surface / adapter / device setup is the legacy code (Android Vulkan-then-GL adapter loop, device-lost and error callbacks, Asyncify / JSPI waits), resources, WGSL shaders, layouts / groups / pipelines, queue writes, CPU mip chain |
| `RHI/webgpu/WgpuCommandList.*` | one encoder + render pass encoder; `RecordNative` hands out the open `WGPURenderPassEncoder` |
| `RHI/webgpu/WgpuSwapchain.*` | surface configuration and format choice (never sRGB-encoded), window size polled every frame, Outdated / Lost texture handling, Android surface loss and recreation |
| `RHI/webgpu/WgpuConvert.*` | RHI to WebGPU enum / flag tables |
| `scene_renderer/ui/UIBackend*.{hpp,cpp}` | `IUIBackend` + `imgui_impl_wgpu` through `GetNativeHandles()` and `RecordNative`; the HUD / text of the platformer goes through it |
| `core/renderer/RendererFactory.cpp`, `Application`, `Main.cpp` | `RendererConfig::useRHI`, `--rhi`, `?rhi` |
| `CMakeLists.txt` | RHI + scene renderer sources compiled into `titan_engine`; backend files added to the existing WebGPU block (same Dawn / emdawnwebgpu setup) |

How it differs from the legacy WebGPU renderer, on purpose:
- WebGPU has no static samplers, so the backend adds a layout's baked-in sampler to every bind group made for that layout (`scene.frame` group = uniform buffer + sampler).
- Mips: WebGPU cannot generate them, so `CreateTexture` / `WriteTexture` build the whole chain on the CPU for the 8-bit RGBA family (a box filter, exactly the legacy code) and `GenerateMipmaps` is then a no-op. Other formats get level 0 only and a warning. A GPU downsample pass (needed for render-to-texture) is not written yet.
- `FramesInFlight() == 1`, `Destroy` releases at once (WebGPU keeps objects used by submitted work alive); `WaitIdle` only pumps events because WebGPU has no blocking wait.
- Not forwarded or not supported yet: debug groups, readback buffers, compute, MSAA resolve.

**Verification, honestly.** Nothing here has run against a real Dawn or browser. What was done:
1. All backend code type-checks with `g++ -Wall -Wextra -Wpedantic` against a local stand-in `webgpu.h` (also `RendererFactory.cpp`, with the WebGPU path enabled).
2. `tests/WgpuBackendTests.cpp` runs the **real** `WgpuDevice` / `WgpuCommandList` / `WgpuSwapchain` and the real `RHIRenderer` against `tests/support/FakeWebGPU.*`, a recording fake of the WebGPU C API with reference counting. 14 tests pass: the exact WebGPU call sequence of a frame (dynamic offsets 0 / 256 / 512), pipeline state (cull none, blend, depth, vertex layout, `vs_main` / `fs_main`), layouts and the emulated static sampler, the pixel-art sampler, the 7-level mip upload, matrices in the uniform buffers, resize and minimize, an Outdated surface texture, device loss, ImGui receiving the open pass encoder, **no leaks and no use-after-release across 100 frames and at teardown**. The suite found a real bug (a minimized window kept drawing at its old size), now fixed. Six injected bugs (no emulated sampler, no mips, dropped dynamic offsets, unreleased surface texture, dropped blend, unpadded queue write) are all caught.
3. `tests/WgpuConvertTests.cpp` (in the default test set when WebGPU is on, native only) compiles the translation tables against **your real `webgpu.h`**, so a constant that does not exist in your header version is a compile error.

The fake test is opt-in (`-DTITAN_BUILD_WGPU_FAKE_TESTS=ON`, Windows): it needs your header's include path and the fake linked instead of Dawn.

**The WebGPU surface your toolchain has never compiled** (everything else the backend calls is already used by the legacy renderer, which I checked mechanically): the 5 calls `wgpuCommandEncoderCopyBufferToBuffer`, `wgpuCommandEncoderCopyBufferToTexture`, `wgpuRenderPassEncoderSetViewport`, `wgpuRenderPassEncoderSetScissorRect`, `wgpuRenderPassEncoderDraw`; the type `WGPUTexelCopyBufferInfo`; the constants `WGPUBufferBindingType_ReadOnlyStorage`, `WGPUOptionalBool_False`, `WGPUStoreOp_Discard`; the field `WGPULimits::minUniformBufferOffsetAlignment`; and the enum constants in `WgpuConvert.cpp` (covered by `WgpuConvertTests`). If your build fails, it will be on one of these lines, and each is a one-line fix.

**RHI rule changes in this phase:** `maxAnisotropy > 1` requires Linear min / mag / mip filters; `WriteBuffer` offset must be a multiple of 4 and the write must end on a 4-byte boundary or at the end of the buffer; `CopyBuffer` offsets and size multiples of 4; `CopyBufferToTexture` rows follow `DeviceCaps::copyRowPitchAlignment` (WebGPU: 256, a single row is exempt); `IDevice::GetNativeHandles()` and `NativeCommandContext::inRenderPass` for the UI.

### What comes next
Your first real run is the most valuable test: `--renderer=webgpu --rhi` on Windows, then the browser with `?rhi`. If the platformer looks different from the legacy WebGPU path, tell me what differs and I will add it as a test. After that, Phase 3 (Vulkan) can reuse everything above the backend unchanged.

### Phase 3 (written, never compiled or run): the Vulkan RHI backend

Run it with `--renderer=vulkan`. A device error (no dynamic rendering / synchronization2, a missing driver) makes `CreateRenderer` throw and `Application` falls back to its next candidate API (OpenGL ES) instead of failing startup — the cross-API fallback replaced the old in-API "fall back to legacy" one.

**The shader is generated at build time:** `vulkan/rhi/unlit.spv` in the runtime tree (one blob, both stages, entry points `vertMain` / `fragMain`, bindings set0: viewProj UBO + immutable sampler, set1: model UBO dynamic, set2: base colour sampled image), from `shaders/vulkan/rhi/unlit.slang` via `slangc` + `titan_spvfix`. Nothing per-backend is committed; the pack and the per-API files all derive from the same Slang source (docs/SHADERS.md).

| File | Purpose |
|---|---|
| `RHI/vulkan/VulkanDevice.*` | `IDevice` on `RHI/vulkan/VulkanContext` (instance, device, queue, surface, memory helpers, one-shot commands; moved out of the deleted legacy renderer). Resources in generational pools, destroyed through a deferred queue (2 frames in flight); persistently mapped `Upload` buffers, device-local `GpuOnly` buffers filled by staging; descriptor pools; pipelines with dynamic rendering; frame fences, acquire / render-finished semaphores |
| `RHI/vulkan/VulkanCommandList.*` | lazily allocated command buffer; **automatic image-layout tracking and barriers**; descriptor sets bound lazily before a draw; mip generation by blits; `RecordNative` hands out the `VkCommandBuffer` |
| `RHI/vulkan/VulkanSwapchainImpl.*` | `ISwapchain` on `RHI/vulkan/VulkanSwapchain`: every image registered once as an external texture; window / surface size polling; OutOfDate / SurfaceLost handled inside; Android surface loss and recreation |
| `RHI/vulkan/VkSyncLogic.*` | **no Vulkan in it, fully tested:** layout / barrier rules, which semaphores a submit waits on and signals, when Present needs an empty submit, mip geometry |
| `RHI/vulkan/VkConvert.*`, `VkBarrierUtil.hpp` | RHI to Vulkan tables (tested against your real headers), barrier helpers using the same sync2 structures as the original `TransitionImageLayout` |
| `scene_renderer/ui/UIBackendVulkan.*` | `imgui_impl_vulkan` with dynamic rendering (colour + depth formats as the original init) and the same sRGB vertex-colour conversion |
| `shaders/slang/unlit.slang` | the shared bind-group model with explicit `[[vk::binding(b, set)]]`: set 0 viewProj + immutable sampler, set 1 model (dynamic), set 2 texture; same vertex format and matrix convention as `shader.slang` |

Design decisions worth knowing:
- **Static samplers are native here**: the layout's sampler becomes an immutable sampler in the descriptor set layout (no descriptor write).
- **Memory contract:** `MemoryType::Upload` buffers are written immediately by `memcpy`, so the caller must not overwrite what the GPU reads: the scene renderer's frame uniforms and object ring are `Upload` memory with one buffer per frame in flight (a test pins this). `GpuOnly` writes are queue-ordered (staging copy, blocking).
- **Submits:** a list that renders into the swapchain image waits for the acquire semaphore, signals render-finished and the frame fence, and does not block. Everything else (uploads, mip generation, even in the middle of a frame) is a **blocking** one-shot, like the legacy single-time commands. Exactly one list per frame may draw into the back buffer.
- **Barriers:** attachments always get a barrier (frame N+1 must wait for frame N's writes to the same image); read-only to read-only gets none. A `Clear` / `DontCare` load transitions from `Undefined` (contents discarded), `Load` from the tracked layout. Swapchain images end in `PRESENT_SRC`.
- **Depth format:** `Depth32Float` resolves to the first supported of D32, D32S8, D24S8 (the depth-only view is used, as in the legacy swapchain); the UI pipeline gets the same resolved format.
- **Mips** use linear blits; a format that cannot blit gets a single level (as the legacy renderer), so nothing samples undefined levels.
- **Limits, by design for now:** the legacy "Basic" tier (render pass, no dynamic rendering) stays on the legacy renderer; one allocation per resource (no sub-allocation yet: the same 4096-allocation ceiling as the legacy renderer); a render target cannot be sampled yet; debug groups, readback buffers and compute are not forwarded; the legacy swapchain also allocates a depth image the RHI does not use.

**Verification, honestly.** Unlike WebGPU there is no way for me to type-check this code here (no Vulkan headers), so the first compile on your machine may report errors. What was done instead:
1. Everything that can be Vulkan-free is: `VkSyncLogic` has 12 tests (7 barrier tests, submit / present plans, slot rotation, mip geometry) and five injected bugs (no write-after-write barrier, uploads grabbing the acquire semaphore, no empty submit before Present, wrong colour-to-present source scope, mip sizes reaching 0) are all caught. The review of the submit flow found and fixed a double-signal hazard.
2. `tests/VkConvertTests.cpp` compiles the translation tables against **your real Vulkan headers** (built when Vulkan is on), so a wrong or missing `vk::` name there is a compile error pointing at one line.
3. Mechanical cross-checks against the legacy code: every `VulkanContext` / `VulkanSwapchain` function the backend calls exists with that exact signature (this caught two wrong accessor names, now fixed); every `ImGui_ImplVulkan_InitInfo` field and call is already used by the legacy renderer; your build defines no `VULKAN_HPP_NO_STRUCT_CONSTRUCTORS`, and the positional `vk::Foo{a, b}` constructors I use are the ones the legacy code uses.
4. The `vk::` names the backend uses that the legacy renderer never does (all standard Vulkan-Hpp): `ArrayProxy`, `MemoryBarrier2`, `Offset2D`, `PipelineStageFlagBits2::eAllTransfer`, `FormatFeatureFlagBits::eBlitSrc / eBlitDst`, `DescriptorType::eSampledImage / eSampler / eStorageBuffer / eStorageBufferDynamic`, `Result::eSuboptimalKHR`. If the build fails, it will be on a line using one of these, or on a plain typo of mine, and each is a one-line fix.

**First-run checklist:** build (the Shaders target generates every per-backend artifact from `shaders/slang/*.slang` — slangc required, docs/SHADERS.md); `TitanForge.exe --renderer=vulkan --rhi`; look for `RHIRenderer ready on Vulkan` (and no `--rhi: ... failed` line); run once with validation on (a debug build, or without `--no-validation`) and tell me the first `RHI validation:` or Vulkan validation-layer message. Compare with the legacy Vulkan path (run without `--rhi`): resize, minimize, F2 renderer switch, the HUD text (sRGB conversion).


### Phase 6 (core done, fake-tested; adapter compiles with ImGui on your machine): the RHI-native UI pass

The plan's "later an RHI-native ImGui renderer (one pipeline, dynamic buffers, scissor) which removes three ImGui backends" is in place; the `RecordNative` escape hatch remains for the APIs the native pass hasn't run on yet (Vulkan / WebGPU need their `imgui` shader stages first).

| File | Purpose |
|---|---|
| `scene_renderer/passes/UIPass.*` | the ImGui-agnostic core: one pipeline (ImDrawVert layout: float2 pos, float2 uv, unorm8x4 colour — ImGui's vertices stream in with zero geometry conversion), dynamic vertex/index buffers that grow on demand (one set per frame in flight), one draw per UI command with its scissor rect and texture; pixel-space → clip-space mapping honours `DeviceCaps::clipYDown`; GL's bottom-left scissor origin is flipped inside the pass |
| `shaders/opengl/rhi/imgui{,_es}.{vert,frag}` | the UI shader pair (330 + ES 300): FrameData UBO {scale, translate} + `fontTex`, same §3 slot convention as the scene shader |
| `scene_renderer/ui/UIBackendRHI.*` | the ONE ImGui backend for every RHI API: `Init` uploads the font atlas (RGBA32) and sets `io.Fonts->SetTexID` to the texture handle; `RenderRHI` converts `ImDrawData` (streams vertices, sRGB-converts vertex colours on sRGB targets, folds per-list index offsets into global ones) and records through the UIPass. Compiled with ImGui via `__has_include(<imgui.h>)` |
| `scene_renderer/ui/UIBackend.hpp` | `IUIBackend::UsesRHIPass()` + `RenderRHI(drawData, cmd, pass, targetHeight)`; `RHIRenderer` owns a `UIPass` when the backend opts in and records it inside the main pass after the scene |

Tests (GLBackendTests, 22 total now): the recorded stream of a two-command UI frame (buffers written, 16-bit indices, both scissor rects flipped to GL space, the UI's own linear/clamp sampler bound to the sampled unit), buffer reuse after a smaller frame + one-shot growth, degenerate frames recorded as nothing, and `RHIRenderer` routing `DrawFrameWithUI` through `RenderRHI` instead of `RecordNative`.

### Phase 7 (done, fake-tested): lights, shadows, depth prepass, instancing, post, and the shader pipeline

Everything is opt-in per `RenderFrame` (a frame that sets none of the fields draws byte-identically to Phase 6 — the parity contract); the renderer degrades per feature: a missing or rejected shader fails only that feature for that frame (logged), never the plain path.

| File | Purpose |
|---|---|
| `core/render/RenderFrame.hpp` | `DrawItem::instanceCount` + `instanceModels` (per-instance world matrices, frame-scoped), `SceneLights` (directional + point + ambient + shadows: extent / bias / map-size hint), `PostParams` (exposure / Reinhard / vignette), `depthPrepass`; `GraphActive()` decides the path |
| `scene_renderer/RenderGraph.*` | Load attachments are read-modify-write edges now (the prepass writes the depth the forward pass loads; the second writer's own Load orders a clear+load pair); Kahn's sort is a QUEUE — declaration order wins among passes freed in the same step; passes live in stable `unique_ptr`s (the recorded streams keep `desc.name` past the frame) |
| `scene_renderer/Lights.*` | the set-3 Lights block (std140, 160 bytes, test-pinned `PackLights`) + `LightUniforms` (per-frame buffer + bind group with the shadow map, rebuilt when the texture changes; a 1x1 fallback depth texture stands in when shadows are off, cleared by a free graph pass) + `LightViewProj` (ortho light camera, per-API clip conventions so the lit shader re-derives exactly the stored depth) |
| `scene_renderer/InstanceRing.*` | per-frame upload vertex buffer of composed instance matrices (slot 1, `PerInstance`, attributes 3..6) |
| `scene_renderer/DrawList.*` | `CollectDraws`: the ONE per-frame resolution (invalid handles skipped, both rings grown before any command) every scene pass shares; instanced items also get per-instance ObjectRing slices for the depth-only passes |
| `scene_renderer/passes/DepthPrepass.*` | the depth-only pipeline (no colour target) for the shadow map AND the depth prepass; instanced items decompose into per-instance draws there (v1) |
| `scene_renderer/passes/ForwardLitPass.*` | the lit pipeline pair (plain + instanced) on the 4-set layout; the material: base * (ambient + Lambert directional + wrapped point) * shadow, flat normals from screen-space derivatives (the mesh format has no normals) |
| `scene_renderer/passes/PostProcessPass.*` | one fullscreen triangle (no vertex buffers, `gl_VertexID` / `SV_VertexID` / `@builtin(vertex_index)`) presenting the offscreen scene target; identity grade by default |
| `scene_renderer/passes/ForwardUnlitPass.*` | split into `Record` (opens its own pass, unchanged) and `RecordDraws` (the graph path); the instanced variant is optional — without it, instanced items decompose |
| `scene_renderer/RHIRenderer.*` | `DrawFrameImpl` builds the graph per frame: shadow? → prepass? → forward (lit or unlit, Load depth after a prepass) → post? → back buffer, with the UI inside the last back-buffer pass; owns the shadow map (hint-size, clamp 64..4096) and the RGBA8-linear scene target; `RHIRendererOptions.glslES` |
| `scene_renderer/TShaderPack.*` | `MakeDefaultShaderProvider`: the seven `.tshader` manifests first, the Phase 5 path table as fallback |
| `RHI/vulkan/VulkanCommandList.cpp` | `EndRenderPass` moves the pass's SAMPLED attachments to `ShaderRead` (render-target-then-sample: the post pass and the shadow map — the barrier slice §13 promised) |
| `RHI/null/NullDevice.cpp` | the recorder copies pass names (the recorded streams outlive the graph's strings) |
| `shaders/` | only `.slang` sources, all in `shaders/slang/` (one per shader, UI MSDF included). Every per-backend artifact is generated at build time: SPIR-V (slangc + spvfix), WGSL (slangc), HLSL 5.1 (slangc, D3DCompile at pipeline creation), GLSL 330 + ES 300 (SPIRV-Cross), `.rshader` packs (RHI/tools/rhi_shaderc.py), `.tshader` manifests (install step) — docs/SHADERS.md |
| `shaders/rhi/*.tshader` | generated at install time from the .slang sources (one manifest per material, into the runtime tree) |

Tests: 13 `Phase7Tests` (graph Load edges + FIFO order, the pinned Lights block, `LightViewProj` per-API depth conventions, the InstanceRing, the default provider + fallback), `SceneRendererTests` 52 (the graph frame's pass order shadow→prepass→forward→post on Null, the parity frame staying one pass, the lights blocks written per frame, instanced draws through the ring, post params, `CollectDraws`), `GLBackendTests` 25 (divisors + `glDrawElementsInstanced`, the shadow pass + 160-byte lights UBO on the fake GL, offscreen + attribute-less post blit into the default framebuffer). All green in the sandbox; the first real-GPU run of every backend is the parity checklist.

### Phase 5 (done, fake-tested, never run on a real GPU): the OpenGL / GLES RHI backend

Run it with `--renderer=opengl --rhi` (desktop GL 3.3, Android GLES 3.x, browser WebGL2 through the
webgl2 build). Same fallback contract as the other APIs: if anything fails (no 3.3 context, shaders
missing, a link error), `RendererFactory` logs `--rhi: the RHI renderer for OpenGL failed (...)` and
starts the legacy GL renderer instead.

| File | Purpose |
|---|---|
| `RHI/opengl/GLDevice.*` | `IDevice` on the window's GL context (the legacy renderer's context loop: ES 3.2→3.0 on mobile / browser, 3.3 core on desktop). Resources in generational pools; **pipelines = linked programs**: both stages compile + link at pipeline creation, then the bind-group slots are assigned by parsing the GLSL sources (uniform blocks and samplers in declaration order = the layout's binding order, the §3 model) and fixed with `glUniformBlockBinding` / `glUniform1i`; a **VAO cache** (one configured VAO per pipeline + vertex/index buffer set) and an **FBO cache** (one framebuffer per attachment set); `Destroy` deletes immediately (GL itself retires in-use objects) |
| `RHI/opengl/GLCommandList.*` | the recorded command vector replayed on `Submit`: `BeginRenderPass` binds FBO 0 for the swapchain (an offscreen set gets a cached FBO) and clears, `SetBindGroup` stores {slot → UBO range / texture + sampler} state, dynamic offsets are re-applied with `glBindBufferRange` before every draw, `RecordNative` runs the callback on the GL thread at its place in the stream |
| `RHI/opengl/GLStateCache.*` | the state diff: `SetPipeline` compares the pipeline's raster / depth / blend / program block against the cache and issues only the changed GL calls; `OnRecordNative` forgets exactly what an ImGui callback may have touched (program, bindings, viewport / scissor) |
| `RHI/opengl/GLSwapchain.*` | the window's default framebuffer as an external back buffer: `Acquire` polls the drawable size (minimized → skip), `Present` calls `GLSwapBuffers`, `IsSrgbEncoded` is false (clear colours as given, like the legacy renderer and the WebGPU canvas) |
| `RHI/opengl/GLConvert.*` | RHI → GL tables (pure; the fake tests pin them) |
| `shaders/opengl/rhi/unlit*.{vert,frag}` | the UBO rewrite: `layout(std140) uniform FrameData/ObjectData` + `sampler2D baseColor`, desktop GLSL 330 and ES 300 variants (`_es`), replacing the legacy loose uniforms |
| `scene_renderer/ui/UIBackendOpenGL.*` | `imgui_impl_opengl3` through `RecordNative` (no encoder needed: GL calls run on the thread) |
| `tests/GLBackendTests.cpp`, `tests/support/FakeGL.*` | a recording fake of the GL C API (tokens + the ~70 functions the backend calls): 18 tests run the REAL backend + REAL RHIRenderer with no GPU |

Design decisions worth knowing:
- **FramesInFlight() == 1**: GL deletes in-use objects itself (the spec defers actual destruction), so `Destroy` needs no deferred queue, and the scene renderer's per-frame buffers get one slot each.
- **The GLSL slot convention**: GL 3.3 / ES 3.0 have no `layout(binding=)`, so the uniform blocks / samplers are declared in the order the pipeline layout's bindings appear and the backend assigns slots after link. This is exactly the reflection the `.tshader` pack will formalize in Phase 7.
- **No multisample, no readback, no CopyBufferToTexture yet** (the scene renderer never needs them: uploads go through `CreateTexture` / `WriteTexture`); `CopyBuffer` goes through `GL_COPY_READ/WRITE_BUFFER` binding points so it never disturbs VAO or UBO state.
- `caps.compute = false` at the GL 3.3 / ES 3.0 baseline; `clipDepthZeroToOne = false` (glClipControl not assumed), so `MakeProjection` builds the classic -1..1 projection, exactly like the legacy GL renderer.

**Verification, honestly.** Like Vulkan there is no GPU here, but unlike Vulkan the whole backend could be type-checked and run: it compiles with `g++ 13/14 -std=c++20 -Wall -Wextra -Wpedantic` (zero warnings) against the fake GL, and 18 `GLBackendTests` pass: the exact GL call sequence of a frame (clear, FBO 0, depth + blend on, 3 indexed draws, swap), the state cache's diffs (a second frame issues no `glUseProgram` / blend / depth calls; GL-default states are never set at all), the UBO slot assignment after link (2 `glUniformBlockBinding` + the sampler unit), the pixel-art sampler state, matrices landing in the 256-byte frame UBO and the object ring, resize / minimize / invalid handles, the UI's `RecordNative` running inside the pass, and no leaks at teardown. The suite found and fixed two real bugs during development (a broken buffer-binding model in the fake, and a too-aggressive state invalidation that re-issued `glUseProgram` every frame). **Not run on a real driver, window or GLES context yet**: the first `--renderer=opengl --rhi` on your machine is the next test; parity with the legacy GL renderer (resize, minimize, F2 switch, the HUD) is what to compare.

**Real-GPU parity pass (done, Phase 7 §11 made real):** the sandbox has no vendor GPU but does have Mesa llvmpipe, so the parity test from §11 ran for real: a one-shot harness (sandbox tooling, removed with the `scripts/` folder in the Phase 8 cleanup) opened a REAL OpenGL 3.3 core context (Xvfb + GLX pbuffer, `LIBGL_ALWAYS_SOFTWARE=1`), renders one fixed scene (textured quads with REPEAT + mipmaps, semi-transparent texels, back-to-front alpha blending, a rotated nearest draw) through (a) the legacy renderer path exactly as shipped — `shaders/opengl/unlit.*`, loose uniforms, `glTexParameteri` pixel-art sampler — and (b) the full RHI path (GLDevice + ShaderLibrary + PipelineCache + GpuResourceCache + FrameUniforms/ObjectRing + ForwardUnlitPass into an offscreen RGBA8 target), reads both back with `glReadPixels` and compares. Result: **0 / 129,600 RGB mismatches, maxDiff = 0** (byte-identical output), both with the legacy matrix association and with the RHI's; the two mip chains are bit-identical (checked per level through `glGetTexImage`). The only difference is the framebuffer ALPHA channel on the opaque offscreen target (the RHI blend state uses the WebGPU/Vulkan `One / OneMinusSrcAlpha` alpha convention, the legacy GL applies `SRC_ALPHA` to alpha too) — invisible on screen and pinned by the pipeline tests.

The pass caught a REAL backend bug the fake GL could never see: the layout's static sampler was bound to its own texture unit while the shader's `sampler2D` read another unit, so every texture sampled through the GL DEFAULTS (`GL_LINEAR` magnification) instead of the pixel-art sampler — the mip-blend speckle was the tell. `GLDevice::CreateRenderPipeline` now carries the layout's static sampler to every `SampledTexture` slot (`SlotEntry::staticSampler`) and `GLCommandList::ApplyBindGroup` binds it on the sampled unit. Also added: `glGetSamplerParameteriv`-verifiable plain `GL_LINEAR` (min=Linear + mip=Nearest) for no-mip atlases, `GLDevice::GetNativeTextureHandle` (interop / readback), and `AssetManager::RegisterImageData`.


## 14. Phase 9: GPU-driven primitives, compute, copies / readback, stats (done, fake-tested; Vulkan / WebGPU need their SDKs to compile — see below)

Everything opt-in; the default frame is unchanged (parity contract). New caps flags gate each feature, the validation layer checks every new call, and the Null backend records all of it (tests assert on `CmdDrawIndexedIndirect` / `CmdDispatch` / `CmdCopyTextureToTexture`).

| Area | RHI surface | Vulkan | OpenGL / GLES | WebGPU | Null |
|---|---|---|---|---|---|
| Indirect draws | `ICommandList::DrawIndirect / DrawIndexedIndirect`, `BufferUsage::Indirect`, packed `DrawIndirectArgs` (16 B) / `DrawIndexedIndirectArgs` (20 B — identical to `VkDrawIndexedIndirectCommand` and WebGPU's buffer layout), `caps.indirectDraw`, `caps.indirectFirstInstance` | `vkCmdDrawIndirect` / `vkCmdDrawIndexedIndirect`, `eIndirectBuffer`; `shaderDrawParameters` enabled + queried (new in `VulkanContext`, Standard + Legacy tiers, Modern reports the queried truth) | `glDrawArraysIndirect` / `glDrawElementsIndirect` via dynamically loaded entry points (GLCommon.hpp `Fn_*`), args on `GL_DRAW_INDIRECT_BUFFER`; GL 4.0+ → caps true, ES 3.x false | `wgpuRenderPassEncoderDrawIndirect` / `DrawIndexedIndirect`, `WGPUBufferUsage_Indirect`; `caps.indirectFirstInstance` from `wgpuDeviceHasFeature(IndirectFirstInstance)` | records `CmdDrawIndirect` / `CmdDrawIndexedIndirect` |
| Compute | `IDevice::CreateComputePipeline / Destroy(ComputePipelineHandle)` (distinct handle type), `BeginComputePass / EndComputePass`, `SetComputePipeline`, `Dispatch(x,y,z)`; `caps.compute`, `caps.storageBuffers`, `caps.maxComputeWorkGroupCount` | `vk::raii::Pipeline` at `eCompute` bind point; FlushBindGroups picks the bind point from the open pass kind; every dispatch emits a global ComputeShader/ShaderWrite → AllCommands barrier | GL 4.3+ / ES 3.1+ (`glDispatchCompute` + `glMemoryBarrier(SHADER_STORAGE \| COMMAND)`); compute pipelines link one `GL_COMPUTE_SHADER` stage and assign UBO **and SSBO** slots (`glGetProgramResourceIndex(GL_SHADER_STORAGE_BLOCK)` + `glShaderStorageBlockBinding`, state cache gained `BindStorageRange`) | compute pass encoder (`wgpuCommandEncoderBeginComputePass`…), `SetBindGroup` routes to the compute encoder while one is open | records the pass + dispatches |
| Texture copies | `ICommandList::CopyTextureToTexture(TextureCopyRegion)` — same-format / same-sample / both-colour-or-both-depth (validation) | `vkCmdCopyImage` with the tracked-layout barriers (colour AND depth aspects) | `glBlitFramebuffer` through the cached FBOs (colour or depth mask); mip-level > 0 copies are refused (blit FBOs attach mip 0) | `wgpuCommandEncoderCopyTextureToTexture` | records `CmdCopyTextureToTexture` |
| Readback | `MemoryType::Readback` buffers real (Vulkan/GL/Null) + `IDevice::ReadBufferSync(buffer, offset, size=0→end)`, `caps.readback`. WebGPU: still the documented stub (mapAsync is callback-based) — `caps.readback == false` | host-visible + mapped at creation; `ReadBufferSync` memcpys | `glMapBufferRange(GL_MAP_READ_BIT)` (core 3.0 / ES 3.0 / WebGL2) | empty vector | returns the recorded bytes |
| Debug stats | `IDevice::GetStats() -> DeviceStats` (live counts + buffer/texture byte estimates + frame index) | pools | pools | pools | pools |

**GPU-driven scene path** (`scene_renderer/GpuBatcher.*`, opt-in per frame via `RenderFrame::gpuBatching`, plain unlit path only): `PlanGpuBatches` stages every item's composed matrices into both rings and groups consecutive draws by (mesh, material); `RecordGpuBatches` binds the frame/object/instance state ONCE and emits one instanced draw per batch — `DrawIndexedIndirect` when `caps.indirectDraw && caps.indirectFirstInstance`, otherwise a plain `DrawIndexed(..., firstInstance)` (batching still collapses the state changes). The args buffer (`IndirectArgsBuffer`: per-frame-slot `Storage | Indirect | CopyDst` Upload memory, grows per frame slot) is laid out exactly like the native indirect args, so the CPU `PlanGpuBatches` today is drop-in replaceable by a compute cull pass tomorrow — the compute dispatch writes the same structs and the recording code does not change. This works with zero shader changes because the instanced pipelines already read the world matrix from the InstanceRing vertex stream (ObjectData is declared for slot parity only).

**Tests.** `RHITests` gained the `RHIPhase9` suite (6 tests: indirect record + validation-clean submit, args-usage rejection, compute record + submit, compute/draw state separation, readback + stats round trip, copy validation). `GLBackendTests` gained `GLBackendPhase9` (caps tiers via the new `capsMajor/capsMinor` fake knobs — 3.3 default keeps every legacy expectation, 4.6 flips compute/SSBO/indirect on; a compute dispatch asserting `glDispatchCompute` + the barrier bits; an indirect draw asserting `glDrawElementsIndirect` + the args buffer on `GL_DRAW_INDIRECT_BUFFER`; readback through `glMapBufferRange`). `FakeGL` grew the Phase 9 entry points + SSBO/indirect recording; `FakeWebGPU` grew the compute-pass / compute-pipeline / indirect / copy / `wgpuDeviceHasFeature` entries.

**Honest verification status.** Sandbox = g++ 14, `-Wall -Wextra -Wpedantic`, zero-warning builds of RHI core + Null + Validation + the whole scene renderer + the OpenGL backend against the fake GL (this re-validates the pre-Phase-9 suites too: 41 RHI + 20 Phase 7 + 12 Vulkan-logic pass, including the 8 new tests). The Vulkan backend code (compute pipelines, indirect, `vkCmdCopyImage`, readback, the `VulkanContext` feature-chain change) has NO Vulkan headers here — it must first compile on a machine with the SDK (the legacy-KHR and core-1.3 feature chains now also enable `vk::PhysicalDeviceVulkan11Features::shaderDrawParameters`; the Modern-profile path reports the queried feature). The WebGPU backend (compute pass encoder, `CreateComputePipeline` with `WGPUComputeStage`, indirect draws, `CopyTextureToTexture`) has no webgpu.h here — `WgpuBackendTests` against `FakeWebGPU` on Windows is its first compile (if the header version names the compute stage `WGPUProgrammableStage`, that is a one-line rename in `WgpuDevice.cpp`). `SceneRendererTests` / `GLBackendTests` extensions for the GpuBatcher path and `RenderFrame::gpuBatching` are the natural next step (the GpuBatcher sources compile; no dedicated suite was added yet).

**WebGPU header-version watchlist** (each a one-line fix if a build fails): `wgpuDeviceHasFeature`, `WGPUFeatureName_IndirectFirstInstance`, `wgpuDeviceCreateComputePipeline`, `wgpuCommandEncoderBeginComputePass`, `wgpuComputePassEncoderDispatchWorkgroups`, `wgpuRenderPassEncoderDrawIndirect` / `DrawIndexedIndirect`, `wgpuCommandEncoderCopyTextureToTexture`, `WGPUBufferUsage_Indirect`, `WGPUComputeStage` (vs `WGPUProgrammableStage`), `WGPULimits::maxComputeWorkgroupsPerDimension`.


## 14.1 First real-hardware round (Windows / Intel HD 620, Vulkan 1.3 + Dawn + wgpu-native): fixes

Three reports from the user's machine, three fixes:

1. **Build error** `WgpuDevice.cpp: unknown type name 'WGPUComputeStage'` — the native WebGPU
   header here is wgpu-native, whose webgpu.h names the compute-pipeline stage struct
   `WGPUProgrammableStage` (Dawn's C header v2+ renamed it). WgpuDevice.cpp now picks the name
   via `DAWN_C_HEADER_VERSION >= 2`, with `-DTITAN_WGPU_NEW_COMPUTE_STAGE` as the manual override.
2. **Runtime validation error** "fragment has a declared Input at Location 1 but the previous
   stage has no Output declared there" + the "Vertex attribute at location 1 not consumed"
   warning. The committed rhi/*.spv blobs were re-checked instruction-by-instruction (VS Output
   locations vs FS Input locations per OpEntryPoint interface): ALL consistent. The failing blob
   on the machine is an older slangc output whose vertex stage STRIPPED the varying entirely —
   Repair 2 had no candidate to relocate. The sanitizer gained **Repair 3**: when an FS input
   location has no matching vertex output candidate at all, it fabricates an Output variable of
   the fragment input's pointee type (reusing an existing Output pointer type), decorates it with
   the location, lists it on the vertex entry's interface and bumps the id bound. Nothing writes
   the fabricated varying (undefined value), but the stage-interface check needs the declaration
   only — the pipeline loads. Repair 1 keeps located-but-unreferenced Outputs (the fabricated
   ones) and interface-listed Outputs count as covered, so the pass is idempotent. Verified: all
   six shipped blobs still pass through unchanged (clean), and a hand-built stripped-varying blob
   is repaired (new Phase7Tests case `FabricatesAMissingVertexOutput`).
   The "attribute at location 1 not consumed" WARNING is the same old-slangc shape (it stripped
   the unused `aColor` input while the pipeline's MeshLayout still declares it) — informational,
   driver-side, and gone once the runtime shaders are the current committed blobs (rebuild /
   delete build/bin/shaders so CMake re-copies them).
3. **The "Unsupported extension: VK_KHR_*" / "Unsupported feature condition" startup spam** — the
   Vulkan Profiles library prints one line per missing roadmap item straight to stdout when
   probing profile support. VulkanContext now pre-checks the roadmap extension set and skips the
   Modern-profile path silently when any is missing (this driver: all 11 missing) — the same
   fallback to the core-1.3 tier happens, without the wall of text.

There is no embedded WGSL copy any more: the WebGPU renderer loads `shaders/webgpu/*.wgsl` from the
runtime dir only. The `TitanForgeShaders` CMake target re-copies `shaders/` next to the exe on every
build, so a missing file means the build step did not run — rebuild.

### The color-space fix (2026-12-11): GL and WebGPU sampled sRGB textures with decode-on-sample

The three backends run two self-consistent color regimes: Vulkan decodes sRGB textures on
sample and encodes at the sRGB swapchain write (the round trip is identity on image data);
GL and WebGPU keep every value in display space end-to-end ("as-is": an Unorm canvas, no
decode, no encode). The GL and WebGPU converters VIOLATED their own regime — they mapped
RGBA8Srgb/BGRA8Srgb onto GL_SRGB8_ALPHA8 / WGPUTextureFormat_*UnormSrgb, which DECODES on
sample while nothing re-encodes on output: every GL and WebGPU frame rendered darker than
Vulkan's. Both converters now map the Srgb formats onto their UNORM twins (sampled as-is,
matching IsSrgbEncoded() == false), and three tests that pinned the broken mapping were
updated to pin the regime instead (GL 39/39, WgpuConvert 8/8, D3D12Convert 6/6). The stale
GL sampler test was aligned with the deliberate SceneLayouts sampler (Linear mag/min/mip —
nearest magnification looked blocky up close).

## 16. Phase 4 slice (2026-12-11): the D3D12 RHI backend (written; Windows-only, needs a real driver to compile)

Phase 4's native-platform expansion, D3D12 ONLY (Metal stays out of scope this slice).
`RHI/d3d12/` joins Vulkan / WebGPU / OpenGL as the fourth RHI backend:

| File | Purpose |
|---|---|
| `RHI/d3d12/D3D12Convert.hpp` | the pure RHI → DXGI/D3D12 tables, OS-INDEPENDENT (stable ABI constants spelled out; `D3D12ConvertTests` runs them on every OS, and D3D12Device.cpp's static_asserts pin them against the real SDK headers) |
| `RHI/d3d12/D3D12Device.*` | `IDevice`: DXGI adapter pick (HIGH_PERFORMANCE, software excluded, WARP last resort), direct/compute/copy queues, one fence + event per frame slot (3 in flight), persistent RTV/DSV + per-frame shader-visible CBV-SRV-UAV ring, the pipeline cache (root signatures built from the pipeline layout: buffers ride root descriptors — the dynamic offset is a GPU-VA add, D3D12's native fit — textures/samplers ride tables, push constants ride root constants), HLSL compiled with D3DCompile at pipeline creation (DXIL rides the SPIRV tag), queue-ordered GpuOnly writes through a 32 MB staging ring, timestamps pools |
| `RHI/d3d12/D3D12CommandList.*` | `ICommandList` over ID3D12GraphicsCommandList (one allocator per list — the MT recording contract), pass emulation (transitions + clears; EndRenderPass leaves targets sampleable+copyable, the Vulkan convention), bind groups copy descriptors into the frame ring, the embedded fullscreen-triangle blit/mipmap pipeline (D3D12 has no native mip blit — the WebGPU road), indirect draws through device-created command signatures |
| `RHI/d3d12/D3D12Swapchain.*` | FLIP_DISCARD, 3 buffers, B8G8R8A8_UNORM (the as-is color regime), tearing checked once (DXGI_FEATURE_PRESENT_ALLOW_TEARING): vsync off = SyncInterval 0 + ALLOW_TEARING **if the device allows it**, else FIFO (the D3D12 counterpart of MAILBOX / swap-interval 0) |
| `shaders/d3d12/rhi/*.hlsl` | the HLSL 5.1 twins of the core shaders (unlit, depth, sprite2d, light2d) — column_major matrices matching the CPU packing, TEXCOORD semantics = the RHI locations |

Wiring: `TITAN_ENABLE_D3D12` (Windows-only, ON by default; links d3d12/dxgi/d3dcompiler — the
Windows SDK ships them), the device + renderer factories, `--renderer=d3d12`, and the F2 cycle
(Vulkan → OpenGL → WebGPU → **D3D12**). The D3D12 UI rides nothing yet: `options.ui` stays
unset and RHIRenderer's null-UI guards keep the scene rendering (the ImGui-D3D12 backend is
the next slice). Honest status — the same staging Vulkan and GL started with: **written and
logic-table-tested, never compiled on Windows or run on a real driver**; the convert tables
are the only part CI exercises (6/6). The lit/gbuffer/bloom HLSL twins are the follow-up
shader slice (their Vulkan/WebGPU binaries exist; D3D12 compiles text at runtime, so the
missing files fail the pipeline creation and the fallback chain hands over to Vulkan).

## 17. The D3D11 RHI backend (`RHI/d3d11/`, Windows-only)

The fifth native backend: Direct3D 11 for GPUs / drivers / VMs without D3D12 or Vulkan. Immediate
context with a record-then-replay command list (the GL pattern), the existing D3D12 HLSL reused
through a (set, binding) -> flat-slot plan plus an SM5.1 -> SM5.0 register remap, direct or
copy-based dynamic constant-buffer offsets, queue-ordered uploads. Design, limits, switches and
the honest verification status (pure parts unit-tested; device code type-checked but not yet run
on a real driver) are in `docs/D3D11_BACKEND.md`.

## 15. M0 completion: the remaining backlog (2026-12-02, suite green at HEAD)

The seven items M0_STATUS.md left open are implemented, tested and demoed. All public API
surface lives in the headers as before; this section records the shape and the per-backend
notes a reviewer (or the next session) needs.

1. **Texture-to-texture blit with scaling** — `BlitRegion` + `ICommandList::BlitTexture`:
   the source rect stretches into the destination rect, Linear or Nearest, one `CopySrc`
   texture into one `CopyDst` texture of the SAME single-sample 2D format (no stencil
   formats — no API blits stencil bits portably; depth blits are Nearest-only). Vulkan:
   `vkCmdBlitImage` (level-local barriers as the copies). GL: `glBlitFramebuffer` between
   the two textures' FBOs, rects converted top-left-origin → GL's bottom-origin so the
   result matches the other backends exactly (the fake-GL test asserts the exact call).
   WebGPU: no blit API — an internal sample-and-draw pipeline with a 32-byte params uniform
   in a dynamic-offset ring (`WriteBlitParams`; the rects become dst NDC + src UV
   scale/offsets), loadOp Load so a partial destination rect does not clear the rest.
   0-size rects mean the whole mip level on the raw-device path, as the copies always did.

2. **GPU timestamps + pipeline statistics** — `QueryPoolDesc` (`Timestamps` /
   `PipelineStatistics`, capped by `caps`), `ICommandList::WriteTimestamp` /
   `BeginQuery` / `EndQuery`, `IDevice::ResolveQueryPool` / `ResolveStats` /
   `ResetQueryPool`. Resolve is the documented "after WaitIdle" contract. Vulkan:
   `vkCmdWriteTimestamp2` at ALL_COMMANDS + statistics pools (results masked to the queue
   family's `timestampValidBits`). GL: `glQueryCounter(GL_TIMESTAMP)` through the
   dynamically-loaded query entry points (3.3 core; a loader without them keeps the caps
   flag off). WebGPU: the timestamp-query feature (requested when the adapter has it);
   `writeTimestamp` lands on the live pass encoder, `resolveQuerySet` brings the raw
   device ticks back through a MapRead scratch buffer — **the values are the device's raw
   timestamps** (browsers quantize them; wgpu-native counts GPU ticks): compare deltas
   within one device, never absolute values across APIs. Null simulates with the steady
   clock and counts the stream's own vertices / primitives / invocations.

3. **Push constants / root constants** — `PipelineLayoutDesc::pushConstants`
   (non-overlapping, 4-byte-aligned ranges inside `caps.maxPushConstantsSize` = 128 B,
   the Vulkan minimum every backend emulates) + `ICommandList::SetPushConstants`.
   Vulkan: native ranges + `vkCmdPushConstants`. GL: the `TitanPush` uniform block
   (the GLSL authoring convention) binds at the reserved binding point 15 and reads a
   32 KB streaming ring the draw re-binds through the state cache; a pipeline change
   deactivates the pending slot (the contract). WebGPU: one reserved dynamic-offset
   uniform group appended after the user's sets (`@group(N) @binding(0) var<uniform>
   TitanPush: array<vec4f, 8>;` where N = the layout's set count), slot writes are
   queue-ordered, the group re-binds at the next draw / dispatch. Validation refuses
   bad layouts and writes that no declared range covers.

4. **WebGPU async readback** — `IDevice::ReadBufferAsync` + `Pump()` (`caps.asyncReadback`):
   mapAsync on the Readback buffer (created MapRead|CopyDst), the callback delivers on
   the pumping thread; Null answers synchronously. The blocking `caps.readback` stays
   false on WebGPU, as the plan said.

5. **The MT recording contract** — command lists may be recorded on ANY thread
   (`CreateCommandList` is thread-safe; Vulkan hands every recording thread its own
   command pool, because pools are externally synchronized), one list belongs to one
   thread at a time, and submission stays on the render thread in recording order —
   which also orders the frees back into the pools. Documented on `ICommandList`;
   `ConformanceSuite.MultithreadedRecordingSubmitsInOrder` pins it.

6. **Foundation: jobs + pacing** — `ThreadPool::SubmitJob` / `After` (continuations) /
   `ParallelFor` (frame-scoped fan-out with an optional dependency gate) / `Wait`
   (core/ThreadPool; JobSystemTests). `FixedStepAccumulator` + `FrameLimiter` +
   `FrameBudget` (core/FramePacing.hpp; FramePacingTests) wired into `Application`:
   `Config::fixedStepHz` drives `Layer::OnFixedUpdate(step)` after the variable
   `OnUpdate`, the interpolation alpha rides the RenderFrame, `Config::fpsLimit` is
   the CPU limiter next to vsync (`--fixed-step=N` / `--fps-limit=N` on the app).

7. **Shader hot-reload** — `core/renderer/ShaderHotReload.{hpp,cpp}` (desktop / editor
   only): watches shader source files (last_write_time + a 150 ms debounce + a content
   hash, exactly like core/assets/resources/HotReload), re-creates the RHI shader and hands
   the new handle to the entry's rebuild callback (the owner rebuilds its pipelines —
   the atomic swap — then frees the old handle). A failed recompile keeps the last good
   shader; the round trip measures ~170 ms against the plan's 500 ms budget. The Slang
   toolchain plugs into the same hook when it produces the compiled blobs.

The rule-4 demo harness (`entry/TitanDemos`) grew with them: scenes 6-9 (blit, timestamps,
push constants, hot-reload), and the harness itself now takes `--api none|opengl|vulkan|
webgpu` to run any scene's checks on a REAL backend in a window (`--frames N` to
auto-close, `--width/--height` for the window), presenting until the window closes —
what the checks proved headlessly, shown on real hardware. `RHI::CreateDevice` gained
the WebGPU branch, so the factory now carries every backend like RendererFactory.
