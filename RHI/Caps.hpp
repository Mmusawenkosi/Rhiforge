// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>

#include "RHI/GraphicsAPI.hpp"

namespace rhi {
    // What the device can do, in the terms the renderer needs to decide things. (The long,
    // human-readable report stays in core/renderer/GpuInfo and IDevice::GetGpuInfo().)
    struct DeviceCaps {
        GraphicsAPI api = GraphicsAPI::None;

        // Clip-space conventions: the ONE place that knows them. MakeProjection() (scene renderer)
        // reads these instead of each backend building its own projection.
        bool clipDepthZeroToOne = true; // Vulkan, WebGPU: true.  OpenGL: false (unless glClipControl)
        bool clipYDown = false;         // Vulkan: true.          WebGPU, OpenGL: false

        uint32_t minUniformOffsetAlignment = 256; // dynamic UBO offsets must be a multiple of this
        uint32_t maxTexture2D = 8192;
        // Phase 0: colour attachments raised to the 8-attachment MRT ceiling (the portable
        // guarantee; Vulkan clamps to the device's real limit in FillCaps).
        uint32_t maxColorAttachments = 8;
        // Phase 0: the device's bound-descriptor-set limit (Vulkan: maxBoundDescriptorSets,
        // min(8, device); WebGPU/GL: 4). Bind-group SETS beyond the portable floor of 4 are
        // available when this says so; layouts validate against min(kMaxBindGroups, this).
        uint32_t maxBindGroups = 4;
        uint32_t msaaMask = 1;       // bit n set <=> n samples supported (1, 2, 4, 8)
        // M0: can a multisampled DEPTH attachment resolve into a single-sample depth texture
        // (DepthAttachment::resolveTarget)? Vulkan: subpass depth-stencil resolve. GL: blit.
        // WebGPU: not in the core spec (false). Null: records the request, no hardware (false).
        bool depthResolve = false;
        // CopyBufferToTexture: bytes per row must be a multiple of this (WebGPU: 256; others 1). A copy of a
        // single row is exempt. Upload through CreateTexture / WriteTexture has no such rule.
        uint32_t copyRowPitchAlignment = 1;

        bool compute = false;        // false on GLES 3.0 / GL 3.3, true on 4.3+ / ES 3.1+ / Vulkan / WebGPU / Null
        // A depth texture can be SAMPLED by a shader (shadow maps, the deferred depth read). True everywhere
        // except a WebGL 1.0 context without WEBGL_depth_texture: there the scene renderer keeps its depth
        // buffer render-only and turns shadows / the deferred path off instead of failing the frame.
        bool sampledDepth = true;
        bool storageBuffers = false; // SSBOs for compute (GL 4.3+ / ES 3.1+)
        bool storageTextures = false; // BindingType::StorageTexture: D3D12, WebGPU (Vulkan / GL: not yet)
        bool instancing = true;
        bool anisotropy = true;
        // M0: GPU timestamps (WriteTimestamp + CreateQueryPool). Vulkan: core. GL: glQueryCounter
        // (GL_TIMESTAMP, 3.3 core). WebGPU: the timestamp-query feature. Null: the CPU clock.
        bool timestampQueries = false;
        // M0: pipeline-statistics query pools (BeginQuery/EndQuery: the draws / clip primitives /
        // invocations counters). Vulkan only — GL and WebGPU have no equivalent, so those backends
        // refuse the pool's creation (caps says so before any descriptor is filled).
        bool pipelineStatistics = false;
        // M0: IDevice::ReadBufferAsync (the callback-based GPU -> CPU road). WebGPU only today:
        // mapAsync + Pump. The blocking caps.readback stays false there.
        bool asyncReadback = false;
        // M0: the largest push-constants block a pipeline layout may declare (the portable
        // guarantee is Vulkan's minimum: 128 bytes = 8 vec4s; GL / WebGPU / Null emulate the same
        // budget so one layout works on every backend).
        uint32_t maxPushConstantsSize = 128;

        // ---- GPU-driven / indirect (Phase 9) ----------------------------------------------------
        // DrawIndirect / DrawIndexedIndirect. Vulkan: core. WebGPU: core (the args' firstInstance
        // field additionally needs the indirect-first-instance device feature, see below).
        // OpenGL: 4.0+ (desktop; the entry points are loaded dynamically, so a driver without
        // them reports false). ES 3.x: not exposed (false).
        bool indirectDraw = false;
        // firstInstance > 0 inside an INDIRECT args buffer: Vulkan needs the shaderDrawParameters
        // feature (enabled by the backend when the device offers it), WebGPU the
        // indirect-first-instance feature, GL 4.6. The plain DrawIndexed has no such constraint.
        bool indirectFirstInstance = false;
        // MemoryType::Readback buffers + IDevice::ReadBufferSync (GPU -> CPU). Vulkan / GL / Null:
        // yes. WebGPU: no yet (mapAsync is callback-based; a blocking read would need Asyncify).
        bool readback = false;
        // Per-dimension Dispatch(x, y, z) limit (GL_MAX_COMPUTE_WORK_GROUP_COUNT / Vulkan maxComputeWorkGroupCount /
        // WebGPU default 65535).
        uint32_t maxComputeWorkGroupCount = 65535;

        // ---- R1: compressed textures + the async compute queue -------------------------------------
        // BC1/3/5/7 creation + sampling (Vulkan: the textureCompressionBC feature; GL: S3TC /
        // RGTC / BPTC extensions; WebGPU: the texture-compression-bc adapter feature). False on
        // backends without it - validation refuses the formats instead of failing later, and the
        // KTX2 consumer transcodes to RGBA8 ("WebGPU-limited devices transcode to RGBA rather
        // than failing").
        bool textureCompressionBC = false;
        // ASTC 4x4 LDR (Vulkan: textureCompressionASTC_LDR; GL: KHR_texture_compression_astc_ldr;
        // WebGPU: the texture-compression-astc feature; the Android mobile path).
        bool textureCompressionASTC = false;
        // A dedicated (compute-only) queue family exists and the device submits to it:
        // Vulkan finds one where present. GL / WebGPU / Null report false and the frame list
        // stays the single ordered queue - Submit(list, QueueType::AsyncCompute) serializes there.
        bool asyncCompute = false;
        // Phase 1: cross-queue sync through a TIMELINE semaphore (Vulkan 1.2+ core / the
        // timelineSemaphore feature). Without it the async-compute path falls back to binary
        // semaphores (R1 behaviour). The host join (WaitTimeline) needs it too.
        bool timelineSemaphore = false;
        // Phase 1: VK_EXT_graphics_pipeline_library is available on the device (probed at
        // FillCaps). The async compile worker is the first-use hitch fix today; the fast-link
        // (compile vertex-input/pre-raster + fragment fragments separately) can key off this.
        bool pipelineLibraries = false;

        // ---- RHI-V1..V4: the Vulkan version matrix (section 4.1 of the standalone plan) ------
        // The API version the device was created with, packed VK-style (1.3.0 -> 0x00403000).
        // min(requested, device): the request is explicit (DeviceConfig::requestedApiVersion),
        // the achieved version is reported here; features below follow what the achieved
        // version and the enabled extensions actually granted. 0 = the backend does not report
        // an API version (GL / WebGPU / Null / Software).
        uint32_t apiVersion = 0;
        // Render into a multi-view framebuffer (Vulkan 1.1 core feature; stereo / VR passes).
        // Probed + enabled when the device offers it; no renderer pass consumes it yet.
        bool multiview = false;
        // 16-bit storage in shader interfaces (Vulkan 1.1 storageInputOutput16 feature).
        bool storageInputOutput16 = false;
        // Buffers created with ShaderDeviceAddress usage expose their device address
        // (IDevice::BufferDeviceAddress); the compute/storage side consumes it raw.
        // Vulkan 1.2 core feature, VK_KHR_buffer_device_address below it.
        bool bufferDeviceAddress = false;
        // The pass pipeline: dynamic rendering (vkCmdBeginRendering) is the primary path; when
        // false the backend drives traditional VkRenderPass + VkFramebuffer (RHI-V3 fallback
        // for 1.0/1.1 devices without the KHR extensions either).
        bool dynamicRendering = true;
        // Synchronization2 barriers (vkCmdPipelineBarrier2). When false the backend emits the
        // legacy 1.0 barrier structs from the same tracked state.
        bool synchronization2 = true;
        // Host-side image copies (Vulkan 1.4 hostImageCopy / VK_EXT_host_image_copy). Probed
        // only until a consumer pass needs it.
        bool hostImageCopy = false;

        // ---- Phase 2: GPU-driven features -----------------------------------------------------
        // Bindless: descriptor indexing with update-after-bind, partially-bound and
        // variable-count arrays (Vulkan: the descriptorIndexing feature group plus the four
        // features the global tables need). GL and WebGPU report false — the renderer falls
        // back to fixed-size texture ARRAYS there, selected by this flag.
        bool bindless = false;
        // The per-stage update-after-bind sampled-image limit the bindless tables are sized
        // against (Vulkan: maxPerStageDescriptorUpdateAfterBindSampledImages). 0 = bindless off.
        uint32_t maxBindlessResources = 0;
        // Multi-draw-indirect with a DEVICE-side count (vkCmdDrawIndirectCount /
        // DrawIndexedIndirectCount; the drawIndirectCount feature, Vulkan 1.2 core). A compute
        // cull pass writes the draw count directly — no host round trip.
        bool indirectCount = false;
        // Device-side dispatch args (vkCmdDispatchIndirect; Vulkan core, GL 4.0+).
        bool dispatchIndirect = false;
        // Probed, not yet consumed by a pass (renderers gate on them; driver-dependent):
        // per-region shading rate (VK_KHR_fragment_shading_rate), ray queries
        // (VK_KHR_acceleration_structure + ray_query + ray_tracing_pipeline), mesh shaders
        // (VK_EXT_mesh_shader).
        bool fragmentShadingRate = false;
        bool rayTracing = false;
        bool meshShaders = false;

        // ---- Phase 3: memory and streaming ----------------------------------------------------
        // VK_EXT_memory_budget present and the allocator tracks it: GetMemoryBudget() reports
        // real VRAM used / budget; the residency manager keys off this.
        bool memoryBudget = false;
        // Sparse residency for 2D images (sparseResidencyImage2D + a usable virtual address
        // space). Probed only: a virtual-texture system rides on it later.
        bool sparseResidency = false;
        // The surface can present HDR10 (VK_EXT_swapchain_colorspace on the instance and the
        // swapchain asked for it; SwapchainDesc::colorSpace). Vulkan only today.
        bool hdr10Output = false;
    };
}
