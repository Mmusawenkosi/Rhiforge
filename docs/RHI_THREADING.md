# RHI threading contract (Phases 0–1: the parallel recording work)

## The contract

- **The render thread drives the frame.** `BeginFrame / Submit / SubmitBatch / EndFrame`,
  swapchain acquire/present and the frame fences run on the thread that created the device
  (the thread `Application::Frame()` runs on).
- **Command recording is parallel.** A command list is created on and used by ONE thread (lists
  are not synchronized), but several lists can record at the same time — that is the whole point
  of Phase 1:
  * `IDevice::CreateCommandList()` per worker thread. The Vulkan backend allocates from
    **per-thread command pools** (`VulkanContext::GetCommandPool()`, one pool per recording
    thread besides the creator's), so recording threads never touch the same pool.
  * Secondary command buffers (`ICommandList::BeginSecondary / EndSecondary /
    ExecuteSecondaries`): allocated from the *calling* thread's pool, so a worker can record a
    chunk of work while the render thread keeps recording the primary. Execution order inside
    the primary is exactly the order passed to `ExecuteSecondaries` — the deterministic order
    again. They must be executed **outside** render/compute passes (the dynamic-rendering
    inheritance would need the attachment formats; per-pass splitting is future work).
  * **Join before submitting.** `Finish`, `ExecuteSecondaries`, `Submit`/`SubmitBatch` must run
    after every recording thread is joined: a command pool is externally synchronized, so a
    finished pool may only be touched by one thread at a time.
- **Deterministic submit order.** `IDevice::SubmitBatch(lists)` submits N lists as ONE queue
  submission whose command-buffer order is the vector's order — no other submit can slip
  between them. At most one list of the batch may render into the swapchain image (one acquire
  wait + one present signal per frame, wherever it sits in the order). The plan is the pure
  `PlanSubmitBatch` in `RHI/vulkan/VkSyncLogic.{hpp,cpp}` (unit-tested in VulkanLogicTests);
  the Vulkan implementation is one `vk::SubmitInfo2`/`vk::SubmitInfo` with N command buffers
  and ONE frame fence retiring the whole batch (primaries *and* executed secondaries).
  Backends with a single queue (GL / WebGPU / Null) fall back to ordered `Submit` calls.
- **Resource creation may run on worker threads.** `CreateBuffer / CreateTexture` (with initial
  data), the handle pools (`RHI::HandlePool` is mutex-protected; the concurrency test lives in
  RHITests) and Vulkan object creation (VMA + `vk::raii`) are thread-safe. The pieces that
  serialize on `VulkanDevice::m_uploadMutex` are the shared staging ring and the shared upload
  batch command buffer (`StageWrite / UploadCommand / FlushUploadBatch / RetireStaging`) —
  so two workers can stage and upload concurrently, just not byte-for-byte simultaneously.
  The pipeline cache is guarded by `VulkanDevice::m_pipelineCacheMutex`.
- **Async pipeline compilation.** `IDevice::CreateRenderPipelineAsync(desc, done)` compiles on a
  dedicated worker thread (the *only* second thread that touches the pipeline cache) and runs
  `done(handle)` on that thread when ready — hand the handle back to the job system inside the
  callback. Use it for first-use-hitch-free pipelines: create early, use only after `done`.
  Every backend inherits the synchronous fallback from `Device.hpp`; Vulkan overrides it. If
  `std::thread` cannot spawn, the call degrades to the synchronous path automatically.
- **Async compute (cross-queue).** `SubmitToQueue(list, QueueType::AsyncCompute)` signals the
  **device timeline semaphore** at a unique value (when `caps.timelineSemaphore`); the next
  frame-path submit (`Submit`, `SubmitBatch`, `SubmitEmpty`) waits every pending value via
  `vk::SubmitInfo2` and signals the frame's own value (`VulkanContext::ReleaseTimeline()`), so
  the host can join a frame with `VulkanContext::WaitTimeline(frameValue)`. Without the
  timeline feature the R1 binary-semaphore path stays (`m_computeDone*` recycling).
- **Assets** (`AssetManager`) still load through the job system and marshal GPU-side results
  (Create* calls are fine on workers) — the file/database side has no internal locking.
- The validation decorator adds no locking; it checks the same contract.

## ThreadSanitizer

Configure with `-DTITAN_ENABLE_SANITIZERS=ON` (adds -fsanitize=thread) and run the test suite.
The Null backend covers the RHI core; the VK/GL backends need the lab runners. Known-safe
cross-thread state: the handle pools, the staging ring/upload batch (`m_uploadMutex`), the
pipeline cache (`m_pipelineCacheMutex`), the compile worker's job queue, and the platform event
callback (posts to the main loop).
