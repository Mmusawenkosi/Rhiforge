// SPDX-License-Identifier: Apache-2.0
// WGSL generated from RHI/shaders/internal, one module per stage.
#include "kInternalWgpuBlit_fs.hpp"
#include "kInternalWgpuBlit_vs.hpp"
#include "kInternalWgpuMip_fs.hpp"
#include "kInternalWgpuMip_vs.hpp"
#include "kInternalWgpuDepthResolve_fs.hpp"
#include "kInternalWgpuDepthResolve_vs.hpp"
#include "RHI/Env.hpp"
#include "RHI/Error.hpp"
#include "RHI/webgpu/WgpuDevice.hpp"

#if defined(__EMSCRIPTEN__)
    #include <emscripten.h>
#elif defined(__ANDROID__)
    #include <android/native_window.h>
#elif !defined(_WIN32) && !defined(__linux__)
    // Linux is a real target now: wgpu-native presents through the window's Wayland or X11
    // surface (see CreateSurface below). macOS (metal layers) remains unwired.
    #error "The WebGPU backend supports the browser (Emscripten), Windows, Android (Dawn), and Linux (wgpu-native)."
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <stdexcept>
#include <thread>
#include <vector>

#include "RHI/webgpu/WgpuCommandList.hpp"
#include "RHI/webgpu/WgpuConvert.hpp"
#include "RHI/webgpu/WgpuSwapchain.hpp"
#include "RHI/Log.hpp"
#include "RHI/NativeWindow.hpp"
#include "RHI/webgpu/WebGPUGpuInfo.hpp"

namespace rhi::Wgpu {
    namespace {
        constexpr double kInitTimeoutMs = 20000.0;

        // Header-version shims (identical to the legacy renderer)
#if defined(__EMSCRIPTEN__)
  #if defined(RHI_WGPU_CANVAS_SUFFIX_NAMES)
        using CanvasSource = WGPUSurfaceSourceCanvasHTMLSelector_Emscripten;
        constexpr WGPUSType kCanvasSType = WGPUSType_SurfaceSourceCanvasHTMLSelector_Emscripten;
  #else
        using CanvasSource = WGPUEmscriptenSurfaceSourceCanvasHTMLSelector;
        constexpr WGPUSType kCanvasSType = WGPUSType_EmscriptenSurfaceSourceCanvasHTMLSelector;
  #endif
#endif

        double NowMs() {
#if defined(__EMSCRIPTEN__)
            return emscripten_get_now();
#else
            using namespace std::chrono;
            return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
#endif
        }

        // Adapter / device requests are asynchronous. Browser: sleep through Asyncify / JSPI so the page can
        // run the promise callbacks. Native (Dawn): pump the instance until they arrive.
        template <typename Done>
        void WaitUntil(WGPUInstance instance, Done&& done, const char* what) {
            const double start = NowMs();
            while (!done()) {
#if defined(__EMSCRIPTEN__)
                (void)instance;
                emscripten_sleep(1);
#else
                wgpuInstanceProcessEvents(instance);
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
#endif
                if (NowMs() - start > kInitTimeoutMs) throw rhi::Error(rhi::ErrorCode::DeviceCreationFailed, std::string("Timed out waiting for ") + what);
            }
        }

        void BoxDownsample(const uint8_t* src, uint32_t sourceWidth, uint32_t sourceHeight, uint8_t* dst, uint32_t destWidth, uint32_t destHeight) {
            for (uint32_t y = 0; y < destHeight; ++y) {
                const uint32_t y0 = std::min(y * 2, sourceHeight - 1), y1 = std::min(y * 2 + 1, sourceHeight - 1);
                for (uint32_t x = 0; x < destWidth; ++x) {
                    const uint32_t x0 = std::min(x * 2, sourceWidth - 1), x1 = std::min(x * 2 + 1, sourceWidth - 1);
                    const uint8_t* p00 = src + (static_cast<size_t>(y0) * sourceWidth + x0) * 4;
                    const uint8_t* p10 = src + (static_cast<size_t>(y0) * sourceWidth + x1) * 4;
                    const uint8_t* p01 = src + (static_cast<size_t>(y1) * sourceWidth + x0) * 4;
                    const uint8_t* p11 = src + (static_cast<size_t>(y1) * sourceWidth + x1) * 4;
                    uint8_t* out = dst + (static_cast<size_t>(y) * destWidth + x) * 4;
                    for (int channel = 0; channel < 4; ++channel) {
                        out[channel] = static_cast<uint8_t>((p00[channel] + p10[channel] + p01[channel] + p11[channel] + 2) / 4);
                    }
                }
            }
        }
    }

    std::unique_ptr<IDevice> CreateWgpuDevice(const DeviceConfig& config, NativeWindow& window) {
        return std::make_unique<WgpuDevice>(config, window);
    }

    // setup
    WgpuDevice::WgpuDevice(const DeviceConfig& config, NativeWindow& window) : m_window(window), m_vsync(config.vsync) {
        m_instance.reset(wgpuCreateInstance(nullptr));
        if (!m_instance) throw rhi::Error(rhi::ErrorCode::DeviceCreationFailed, "WebGPU: wgpuCreateInstance failed");
        CreateSurface();          // before the adapter: native Dawn picks an adapter that can present to it
        RequestAdapterAndDevice();
        FillCaps();
        const GpuInfo info = GetGpuInfo();
        RHI_LOG_INFO("WebGPU adapter: {} | {} | {}", info.vendor.empty() ? "?" : info.vendor, info.driver.empty() ? "?" : info.driver, info.deviceName);
        const WGPUBackendType backend = AdapterBackend();
        RHI_LOG_INFO("WebGPU backend: {}", backend == WGPUBackendType_Vulkan ? "Vulkan" : backend == WGPUBackendType_D3D12 ? "D3D12"
                     : backend == WGPUBackendType_D3D11 ? "D3D11" : backend == WGPUBackendType_Metal ? "Metal"
                     : backend == WGPUBackendType_OpenGL || backend == WGPUBackendType_OpenGLES ? "OpenGL" : "not reported");
    }

    WGPUBackendType WgpuDevice::AdapterBackend() const {
        WGPUAdapterInfo info = {};
        if (wgpuAdapterGetInfo(m_adapter.get(), &info) != WGPUStatus_Success) return WGPUBackendType_Undefined;
        const WGPUBackendType backend = info.backendType;
        wgpuAdapterInfoFreeMembers(info);
        return backend;
    }

    WgpuDevice::~WgpuDevice() {
        if (m_surface) wgpuSurfaceUnconfigure(m_surface.get());
        // Everything else is released by the members, resources before the device.
    }

    void WgpuDevice::CreateSurface() {
        WGPUSurfaceDescriptor desc = {};
        desc.label = View("TitanForge surface");

        // A window that makes its own surface (sdl3webgpu) wins over the platform code below.
        if (void* own = m_window.CreateWebGPUSurface(m_instance.get())) {
            m_surface.reset(static_cast<WGPUSurface>(own));
            return;
        }

#if defined(__EMSCRIPTEN__)
        // Browser: draw into the canvas SDL created for the window.
        const std::string selector = m_window.GetCanvasSelector();
        if (selector.empty()) throw rhi::Error(rhi::ErrorCode::WindowRequired, "WebGPU: this window is not backed by a canvas");
        CanvasSource canvas = {};
        canvas.chain.sType = kCanvasSType;
        canvas.selector = View(selector);
        desc.nextInChain = &canvas.chain;
#elif defined(__ANDROID__)
        auto* nativeWindow = static_cast<ANativeWindow*>(m_window.GetAndroidNativeWindow());
        if (!nativeWindow) throw rhi::Error(rhi::ErrorCode::WindowRequired, "WebGPU: SDL has no Android native window yet");
        WGPUSurfaceSourceAndroidNativeWindow androidWindow = {};
        androidWindow.chain.sType = WGPUSType_SurfaceSourceAndroidNativeWindow;
        androidWindow.window = nativeWindow;
        desc.nextInChain = &androidWindow.chain;
#elif defined(_WIN32)
        // Windows: draw into the window's HWND.
        WGPUSurfaceSourceWindowsHWND hwnd = {};
        hwnd.chain.sType = WGPUSType_SurfaceSourceWindowsHWND;
        hwnd.hinstance = m_window.GetWin32Instance();
        hwnd.hwnd = m_window.GetWin32Window();
        if (!hwnd.hwnd) throw rhi::Error(rhi::ErrorCode::WindowRequired, "WebGPU: this window has no Win32 handle");
        desc.nextInChain = &hwnd.chain;
#else
        // Linux desktop: Wayland when the window lives on Wayland, else X11 through Xlib —
        // both source structs carry plain void* / uint64_t, so SDL's property pointers map
        // straight in (no X11 / Wayland headers in the backend).
        void* wlDisplay = m_window.GetWaylandDisplay();
        void* wlSurface = m_window.GetWaylandSurface();
        if (wlDisplay && wlSurface) {
            WGPUSurfaceSourceWaylandSurface wayland = {};
            wayland.chain.sType = WGPUSType_SurfaceSourceWaylandSurface;
            wayland.display = wlDisplay;
            wayland.surface = wlSurface;
            desc.nextInChain = &wayland.chain;
        } else {
            void* xDisplay = m_window.GetX11Display();
            const uint64_t xWindow = m_window.GetX11Window();
            if (!xDisplay || xWindow == 0) {
                throw rhi::Error(rhi::ErrorCode::WindowRequired, "WebGPU: this window exposes no Wayland or X11 surface (macOS metal layers are not wired yet)");
            }
            WGPUSurfaceSourceXlibWindow xlib = {};
            xlib.chain.sType = WGPUSType_SurfaceSourceXlibWindow;
            xlib.display = xDisplay;
            xlib.window = xWindow;
            desc.nextInChain = &xlib.chain;
        }
#endif
        m_surface.reset(wgpuInstanceCreateSurface(m_instance.get(), &desc));
        if (!m_surface) throw rhi::Error(rhi::ErrorCode::SwapchainFailed, "WebGPU: could not create a surface for the window");
    }

    void WgpuDevice::ReleaseSurface() {
        if (m_surface) wgpuSurfaceUnconfigure(m_surface.get());
        m_surface.reset();
    }

    void WgpuDevice::RequestAdapterAndDevice() {
        struct AdapterResult { std::atomic<bool> done{false}; WGPURequestAdapterStatus status = WGPURequestAdapterStatus_Error; WGPUAdapter adapter = nullptr; std::string message; };
#if defined(__ANDROID__)
        constexpr WGPUBackendType backends[] = {
            WGPUBackendType_Vulkan,
            // Dawn's native GL backend is named OpenGL even when it creates an EGL/GLES context.
            WGPUBackendType_OpenGL
        };
        const char* backendNames[] = {"Vulkan", "Dawn OpenGL (EGL/GLES)"};
        std::string failures;
        for (size_t backendIndex = 0; backendIndex < std::size(backends); ++backendIndex) {
            AdapterResult adapterResult;
            WGPURequestAdapterOptions options = {};
            options.powerPreference = WGPUPowerPreference_HighPerformance;
            options.backendType = backends[backendIndex];
            options.compatibleSurface = m_surface.get();

            WGPURequestAdapterCallbackInfo adapterCb = {};
            adapterCb.mode = WGPUCallbackMode_AllowSpontaneous;
            adapterCb.userdata1 = &adapterResult;
            adapterCb.callback = [](WGPURequestAdapterStatus status, WGPUAdapter adapter, WGPUStringView message, void* userdata1, void*) {
                auto* r = static_cast<AdapterResult*>(userdata1);
                r->status = status;
                r->adapter = adapter;
                r->message = FromView(message);
                r->done = true;
            };
            wgpuInstanceRequestAdapter(m_instance.get(), &options, adapterCb);
            WaitUntil(m_instance.get(), [&] { return adapterResult.done.load(); }, "a WebGPU adapter");
            if (adapterResult.status != WGPURequestAdapterStatus_Success || !adapterResult.adapter) {
                if (!failures.empty()) failures += "; ";
                failures += std::string(backendNames[backendIndex]) + ": " + adapterResult.message;
                continue;
            }

            WGPUAdapterInfo adapterInfo = {};
            const WGPUStatus infoStatus = wgpuAdapterGetInfo(adapterResult.adapter, &adapterInfo);
            const WGPUBackendType actualBackend = infoStatus == WGPUStatus_Success ? adapterInfo.backendType : WGPUBackendType_Undefined;
            wgpuAdapterInfoFreeMembers(adapterInfo);
            if (actualBackend != backends[backendIndex]) {
                wgpuAdapterRelease(adapterResult.adapter);
                if (!failures.empty()) failures += "; ";
                failures += std::string(backendNames[backendIndex]) + ": Dawn returned a different backend";
                continue;
            }

            m_adapter.reset(adapterResult.adapter);
            RHI_LOG_INFO("WebGPU: selected Android {} backend", backendNames[backendIndex]);
            break;
        }
        if (!m_adapter) {
            throw rhi::Error(rhi::ErrorCode::NoCompatibleDevice, 
                "WebGPU: no usable Android GPU backend. Dawn must be built with Vulkan and/or "
                "OpenGL ES support, and the device needs a driver for one of them. " + failures);
        }
#else
        AdapterResult adapterResult;
        WGPURequestAdapterOptions options = {};
        options.powerPreference = WGPUPowerPreference_HighPerformance;
#if !defined(__EMSCRIPTEN__)
        options.compatibleSurface = m_surface.get();
        // Diagnostics: TITAN_WGPU_BACKEND=vulkan|d3d12|opengl forces wgpu's backend.
        if (const auto wanted = rhi::detail::EnvValue("TITAN_WGPU_BACKEND")) {
            const std::string_view name = *wanted;
            if (name == "vulkan") options.backendType = WGPUBackendType_Vulkan;
            else if (name == "d3d12") options.backendType = WGPUBackendType_D3D12;
            else if (name == "opengl") options.backendType = WGPUBackendType_OpenGL;
            else RHI_LOG_WARN("WebGPU: unknown TITAN_WGPU_BACKEND '{}'", name);
        }
#endif

        WGPURequestAdapterCallbackInfo adapterCb = {};
        adapterCb.mode = WGPUCallbackMode_AllowSpontaneous;
        adapterCb.userdata1 = &adapterResult;
        adapterCb.callback = [](WGPURequestAdapterStatus status, WGPUAdapter adapter, WGPUStringView message, void* userdata1, void*) {
            auto* r = static_cast<AdapterResult*>(userdata1);
            r->status = status;
            r->adapter = adapter;
            r->message = FromView(message);
            r->done = true;
        };
        wgpuInstanceRequestAdapter(m_instance.get(), &options, adapterCb);
        WaitUntil(m_instance.get(), [&] { return adapterResult.done.load(); }, "a WebGPU adapter");
        if (adapterResult.status != WGPURequestAdapterStatus_Success || !adapterResult.adapter) {
            throw rhi::Error(rhi::ErrorCode::NoCompatibleDevice, "WebGPU adapter request failed (is WebGPU enabled in this browser, and is the page served over https or localhost?): " + adapterResult.message);
        }
        m_adapter.reset(adapterResult.adapter);
#endif

        struct DeviceResult { std::atomic<bool> done{false}; WGPURequestDeviceStatus status = WGPURequestDeviceStatus_Error; WGPUDevice device = nullptr; std::string message; };
        DeviceResult deviceResult;

        WGPUDeviceDescriptor deviceDesc = {};
        deviceDesc.label = View("TitanForge device");
        // No required limits: the renderer only uses what every WebGPU device has. The one
        // OPTIONAL feature the query pools want is requested when the adapter has it, so
        // caps.timestampQueries says yes only then (a browser without it keeps the feature off
        // and validation refuses the pool's creation with a message).
        WGPUFeatureName features[3];
        size_t featureCount = 0;
        for (const WGPUFeatureName feature : {WGPUFeatureName_TimestampQuery, WGPUFeatureName_TextureCompressionBC,
                                              WGPUFeatureName_TextureCompressionASTC}) {
            if (wgpuAdapterHasFeature(m_adapter.get(), feature)) features[featureCount++] = feature;
        }
        deviceDesc.requiredFeatureCount = featureCount;
        deviceDesc.requiredFeatures = features;

        deviceDesc.deviceLostCallbackInfo.mode = WGPUCallbackMode_AllowSpontaneous;
        deviceDesc.deviceLostCallbackInfo.userdata1 = this;
        deviceDesc.deviceLostCallbackInfo.callback = [](WGPUDevice const*, WGPUDeviceLostReason reason, WGPUStringView message, void* userdata1, void*) {
            if (reason == WGPUDeviceLostReason_Destroyed) return; // we are shutting down: `this` may be gone
            RHI_LOG_ERROR("WebGPU device lost: {}", FromView(message));
            static_cast<WgpuDevice*>(userdata1)->m_deviceLost = true;
        };
        deviceDesc.uncapturedErrorCallbackInfo.callback = [](WGPUDevice const*, WGPUErrorType, WGPUStringView message, void*, void*) {
            RHI_LOG_ERROR("WebGPU error: {}", FromView(message));
        };

        WGPURequestDeviceCallbackInfo deviceCb = {};
        deviceCb.mode = WGPUCallbackMode_AllowSpontaneous;
        deviceCb.userdata1 = &deviceResult;
        deviceCb.callback = [](WGPURequestDeviceStatus status, WGPUDevice device, WGPUStringView message, void* userdata1, void*) {
            auto* r = static_cast<DeviceResult*>(userdata1);
            r->status = status;
            r->device = device;
            r->message = FromView(message);
            r->done = true;
        };
        wgpuAdapterRequestDevice(m_adapter.get(), &deviceDesc, deviceCb);
        WaitUntil(m_instance.get(), [&] { return deviceResult.done.load(); }, "a WebGPU device");
        if (deviceResult.status != WGPURequestDeviceStatus_Success || !deviceResult.device) {
            throw rhi::Error(rhi::ErrorCode::DeviceCreationFailed, "WebGPU device request failed: " + deviceResult.message);
        }
        m_device.reset(deviceResult.device);
        m_queue.reset(wgpuDeviceGetQueue(m_device.get()));
    }

    void WgpuDevice::FillCaps() {
        m_caps.api = GraphicsAPI::WebGPU;
        m_caps.clipDepthZeroToOne = true; // WebGPU clip space: depth 0..1 and +Y up
        m_caps.clipYDown = false;
        m_caps.minUniformOffsetAlignment = 256; // the default limit of a device created without extra limits
        m_caps.maxTexture2D = 8192;
        m_caps.maxColorAttachments = kMaxColorAttachments;
        m_caps.maxBindGroups = kMaxBindGroups; // the default-limit tier (Dawn defaults to 4 sets)
        m_caps.msaaMask = 1 | 4;                // 4x is guaranteed for the renderable formats
        // Depth32Float, by a fullscreen pass (EnsureDepthResolvePipeline). Not on wgpu's GL backends, where a
        // sampled multisampled texture reads as zero (gfx-rs/wgpu issue 11562).
        const WGPUBackendType backend = AdapterBackend();
        m_caps.depthResolve = backend != WGPUBackendType_OpenGL && backend != WGPUBackendType_OpenGLES;
        m_caps.copyRowPitchAlignment = 256;     // buffer -> texture copies
        m_caps.compute = true;
        m_caps.storageBuffers = true;
        m_caps.dispatchIndirect = true; // wgpuComputePassEncoderDispatchWorkgroupsIndirect
        m_caps.storageTextures = true; // write-only RGBA8Unorm / RGBA16Float / RGBA32Float (core WebGPU)
        m_caps.instancing = true;
        m_caps.anisotropy = true;               // only with Linear min/mag/mip: the validation layer enforces it
        m_caps.timestampQueries = wgpuDeviceHasFeature(m_device.get(), WGPUFeatureName_TimestampQuery);
        m_caps.textureCompressionBC = wgpuDeviceHasFeature(m_device.get(), WGPUFeatureName_TextureCompressionBC);
        m_caps.textureCompressionASTC = wgpuDeviceHasFeature(m_device.get(), WGPUFeatureName_TextureCompressionASTC);
        m_caps.pipelineStatistics = false; // no WebGPU equivalent
        m_caps.asyncReadback = true;       // mapAsync + Pump (ReadBufferAsync below)
        m_caps.indirectDraw = true;             // core WebGPU (drawIndirect / drawIndexedIndirect)
        // args.firstInstance inside an INDIRECT buffer needs the optional feature (the plain
        // DrawIndexed's firstInstance parameter is core and always available).
        m_caps.indirectFirstInstance = wgpuDeviceHasFeature(m_device.get(), WGPUFeatureName_IndirectFirstInstance);
        // Native builds get the blocking readback (ReadBufferSync pumps the instance loop
        // until the staging map lands); the browser keeps the async-only road.
#if defined(__EMSCRIPTEN__)
        m_caps.readback = false;                // the browser's page loop runs the callbacks
#else
        m_caps.readback = true;                 // the staging-map pump is a real blocking read
#endif
        m_caps.maxComputeWorkGroupCount = 65535; // the default limit (limits below may raise it)

        WGPULimits limits = {};
        if (wgpuDeviceGetLimits(m_device.get(), &limits) == WGPUStatus_Success) {
            if (limits.maxTextureDimension2D > 0) m_caps.maxTexture2D = limits.maxTextureDimension2D;
            if (limits.minUniformBufferOffsetAlignment > 0) m_caps.minUniformOffsetAlignment = limits.minUniformBufferOffsetAlignment;
            if (limits.maxComputeWorkgroupsPerDimension > 0) m_caps.maxComputeWorkGroupCount = limits.maxComputeWorkgroupsPerDimension;
        }
    }

    GpuInfo WgpuDevice::GetGpuInfo() const {
        return rhi::WebGPU::BuildGpuInfo(m_adapter.get(), m_surfaceFormat, m_presentMode);
    }

    NativeDeviceHandles WgpuDevice::GetNativeHandles() const {
        NativeDeviceHandles h;
        h.api = GraphicsAPI::WebGPU;
        h.instance = m_instance.get();
        h.adapter = m_adapter.get();
        h.device = m_device.get();
        h.queue = m_queue.get();
        return h;
    }

    // The WGPUTexture + its view ride out (imgui_impl_wgpu consumes the view as
    // ImTextureID).
    NativeTextureHandles WgpuDevice::GetTextureNative(TextureHandle texture) const {
        NativeTextureHandles out;
        const TextureRec* rec = m_textures.Get(texture);
        if (!rec || !rec->texture.get() || !rec->view.get()) return out;
        out.api = GraphicsAPI::WebGPU;
        out.resource = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(rec->texture.get()));
        out.view = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(rec->view.get()));
        return out;
    }

    // resources
    void WgpuDevice::WriteBufferPadded(WGPUBuffer buffer, uint64_t offset, const std::byte* data, size_t size) {
        if (size == 0) return;
        const size_t rounded = (size + 3) & ~static_cast<size_t>(3); // queue writes must be a multiple of 4 bytes
        if (rounded == size) {
            wgpuQueueWriteBuffer(m_queue.get(), buffer, offset, data, size);
            return;
        }
        // Only reached for a write that ends at the end of the buffer (the RHI rule), whose size was rounded up too.
        std::vector<std::byte> padded(rounded, std::byte{0});
        std::memcpy(padded.data(), data, size);
        wgpuQueueWriteBuffer(m_queue.get(), buffer, offset, padded.data(), rounded);
    }

    BufferHandle WgpuDevice::CreateBuffer(const BufferDesc& d, std::span<const std::byte> initial) {
        const bool readback = d.memory == MemoryType::Readback;
        const uint64_t size = (d.size + 3) & ~static_cast<uint64_t>(3);
        WGPUBufferDescriptor desc = {};
        desc.label = View(d.name ? d.name : "");
        // WebGPU allows MapRead together with CopyDst only.
        desc.usage = readback ? (WGPUBufferUsage_MapRead | WGPUBufferUsage_CopyDst)
                              : ToWgpu(d.usage) | (initial.empty() ? 0 : WGPUBufferUsage_CopyDst);
        desc.size = size;
        BufferRef buffer(wgpuDeviceCreateBuffer(m_device.get(), &desc));
        if (!buffer) return {};
        WriteBufferPadded(buffer.get(), 0, initial.data(), initial.size());
        return m_buffers.Allocate(BufferRec{std::move(buffer), d.size, readback});
    }

    // Task 1: the internal downsample pipeline GenerateMipmaps renders each mip level
    // from the previous one. A fullscreen triangle (no vertex buffer) whose fragment shader
    // samples the source view with a LINEAR sampler — the GPU's bilinear filter IS the 2x2 box
    // average the CPU chain used, so the committed CPU chains and the GPU-generated ones match.
    // Shared pieces (bind group layout, linear sampler, shader module) are built once; one
    // PIPELINE per filterable 8-bit format, because the pipeline's colour-target format must
    // equal the texture's (a BGRA texture cannot be rendered into by an RGBA8 pipeline).
    uint32_t WgpuDevice::MipFormatIndex(Format f) {
        switch (f) {
            case Format::RGBA8Unorm: return 0;
            case Format::RGBA8Srgb: return 1;
            case Format::BGRA8Unorm: return 2;
            case Format::BGRA8Srgb: return 3;
            default: return UINT32_MAX; // GenerateMipmaps refuses non-8-bit formats first
        }
    }

    bool WgpuDevice::EnsureMipPipeline(Format format) {
        const uint32_t index = MipFormatIndex(format);
        if (index == UINT32_MAX) return false;
        if (m_mipPipelines[index]) return true;

        // The shared bind group layout (first call only): binding 0 = the per-level source
        // view, binding 1 = the shared linear sampler. The SAME layout object backs the
        // pipeline AND every bind group — a mismatched pair is the classic "incompatible bind
        // group layout" validation error at draw time.
        if (!m_mipBindLayout) {
            WGPUBindGroupLayoutEntry entries[2] = {};
            entries[0].binding = 0;
            entries[0].visibility = WGPUShaderStage_Fragment;
            entries[0].texture.sampleType = WGPUTextureSampleType_Float;
            entries[0].texture.viewDimension = WGPUTextureViewDimension_2D;
            entries[0].texture.multisampled = false;
            entries[1].binding = 1;
            entries[1].visibility = WGPUShaderStage_Fragment;
            entries[1].sampler.type = WGPUSamplerBindingType_Filtering;
            WGPUBindGroupLayoutDescriptor layoutDesc = {};
            layoutDesc.label = View("titan.mip.bgl");
            layoutDesc.entryCount = 2;
            layoutDesc.entries = entries;
            m_mipBindLayout.reset(wgpuDeviceCreateBindGroupLayout(m_device.get(), &layoutDesc));
            if (!m_mipBindLayout) return false;
        }

        // The shared linear sampler (first call only). The defaults matter: maxAnisotropy 0 is
        // INVALID (spec default 1 — a zero-initialised descriptor is the "Invalid anisotropic
        // clamp" validation error) and lodMaxClamp 0 would clamp every mip away.
        if (!m_mipSampler) {
            WGPUSamplerDescriptor samplerDesc = {};
            samplerDesc.label = View("titan.mip.sampler");
            samplerDesc.addressModeU = WGPUAddressMode_ClampToEdge;
            samplerDesc.addressModeV = WGPUAddressMode_ClampToEdge;
            samplerDesc.addressModeW = WGPUAddressMode_ClampToEdge;
            samplerDesc.magFilter = WGPUFilterMode_Linear;
            samplerDesc.minFilter = WGPUFilterMode_Linear;
            samplerDesc.mipmapFilter = WGPUMipmapFilterMode_Nearest; // exactly one source level is visible
            samplerDesc.lodMinClamp = 0.0f;
            samplerDesc.lodMaxClamp = 32.0f;
            samplerDesc.maxAnisotropy = 1;
            m_mipSampler.reset(wgpuDeviceCreateSampler(m_device.get(), &samplerDesc));
            if (!m_mipSampler) return false;
        }

        // The shared shader module (first call only). Fullscreen triangle: vertex 0 at
        // (-1,-3), 1 at (3,1), 2 at (-1,1) — covers the viewport with no degenerate edge. The
        // fragment shader derives UVs from @builtin(position): pixel centre / DESTINATION size (half the
        // source view, min 1: dividing by the source size sampled only the top-left quarter of the level),
        // no half-texel guesswork (the sampler's ClampToEdge handles the last row/column).
        if (!m_mipModule) {
            const char* kWgsl = reinterpret_cast<const char*>(kInternalWgpuMip_vs);
            WGPUShaderSourceWGSL source = {};
            source.chain.sType = WGPUSType_ShaderSourceWGSL;
            source.code = View(kWgsl);
            WGPUShaderModuleDescriptor moduleDesc = {};
            moduleDesc.nextInChain = &source.chain;
            moduleDesc.label = View("titan.mip.wgsl");
            m_mipModule.reset(wgpuDeviceCreateShaderModule(m_device.get(), &moduleDesc));
            if (!m_mipModule) return false;
            source.code = View(reinterpret_cast<const char*>(kInternalWgpuMip_fs)); // slangc writes one module per stage
            m_mipFragmentModule.reset(wgpuDeviceCreateShaderModule(m_device.get(), &moduleDesc));
            if (!m_mipFragmentModule) {
                m_mipModule.reset(nullptr); // try both again next time
                return false;
            }
        }

        // The per-format pipeline: the colour-target format must equal the texture's format.
        WGPUPipelineLayoutDescriptor plDesc = {};
        plDesc.label = View("titan.mip.layout");
        plDesc.bindGroupLayoutCount = 1;
        const WGPUBindGroupLayout layoutHandle = m_mipBindLayout.get();
        plDesc.bindGroupLayouts = &layoutHandle;
        PipelineLayoutRef pl(wgpuDeviceCreatePipelineLayout(m_device.get(), &plDesc));
        if (!pl) return false;

        WGPUColorTargetState target = {};
        target.format = ToWgpu(format);
        target.blend = nullptr; // no blending: the pass overwrites the level. (A zero-initialised WGPUBlendState
                                // is NOT "one / zero / add": its Undefined factors can zero the colour and alpha.)
        target.writeMask = WGPUColorWriteMask_All;
        WGPUFragmentState fragment = {};
        fragment.module = m_mipFragmentModule ? m_mipFragmentModule.get() : m_mipModule.get();
        fragment.entryPoint = View("fs");
        fragment.targetCount = 1;
        fragment.targets = &target;
        WGPURenderPipelineDescriptor pipeDesc = {};
        pipeDesc.label = View("titan.mip.pipeline");
        pipeDesc.layout = pl.get();
        pipeDesc.vertex.module = m_mipModule.get();
        pipeDesc.vertex.entryPoint = View("vs");
        pipeDesc.vertex.constantCount = 0;
        pipeDesc.vertex.buffers = nullptr;
        pipeDesc.vertex.bufferCount = 0;
        pipeDesc.fragment = &fragment;
        pipeDesc.primitive.topology = WGPUPrimitiveTopology_TriangleList;
        pipeDesc.multisample.count = 1;
        pipeDesc.multisample.mask = 0xFFFFFFFF; // zero-initialised would write no samples
        m_mipPipelines[index].reset(wgpuDeviceCreateRenderPipeline(m_device.get(), &pipeDesc));
        return static_cast<bool>(m_mipPipelines[index]);
    }

    bool WgpuDevice::EnsureDepthResolvePipeline() {
        if (m_depthResolvePipeline) return true;
        if (!m_depthResolveLayout) {
            WGPUBindGroupLayoutEntry entry = {};
            entry.binding = 0;
            entry.visibility = WGPUShaderStage_Fragment;
            entry.texture.sampleType = WGPUTextureSampleType_Depth; // matches the Slang texture type
            entry.texture.viewDimension = WGPUTextureViewDimension_2D;
            entry.texture.multisampled = true;
            WGPUBindGroupLayoutDescriptor layoutDesc = {};
            layoutDesc.label = View("titan.depthResolve.bgl");
            layoutDesc.entryCount = 1;
            layoutDesc.entries = &entry;
            m_depthResolveLayout.reset(wgpuDeviceCreateBindGroupLayout(m_device.get(), &layoutDesc));
            if (!m_depthResolveLayout) return false;
        }
        if (!m_depthResolveModule) {
            const char* kWgsl = reinterpret_cast<const char*>(kInternalWgpuDepthResolve_vs);
            WGPUShaderSourceWGSL source = {};
            source.chain.sType = WGPUSType_ShaderSourceWGSL;
            source.code = View(kWgsl);
            WGPUShaderModuleDescriptor moduleDesc = {};
            moduleDesc.nextInChain = &source.chain;
            moduleDesc.label = View("titan.depthResolve.wgsl");
            m_depthResolveModule.reset(wgpuDeviceCreateShaderModule(m_device.get(), &moduleDesc));
            if (!m_depthResolveModule) return false;
            source.code = View(reinterpret_cast<const char*>(kInternalWgpuDepthResolve_fs));
            m_depthResolveFragmentModule.reset(wgpuDeviceCreateShaderModule(m_device.get(), &moduleDesc));
            if (!m_depthResolveFragmentModule) {
                m_depthResolveModule.reset(nullptr); // try both again next time
                return false;
            }
        }
        WGPUPipelineLayoutDescriptor plDesc = {};
        plDesc.label = View("titan.depthResolve.layout");
        plDesc.bindGroupLayoutCount = 1;
        const WGPUBindGroupLayout layoutHandle = m_depthResolveLayout.get();
        plDesc.bindGroupLayouts = &layoutHandle;
        PipelineLayoutRef pl(wgpuDeviceCreatePipelineLayout(m_device.get(), &plDesc));
        if (!pl) return false;

        WGPUDepthStencilState depthState = {};
        depthState.format = WGPUTextureFormat_Depth32Float;
        depthState.depthWriteEnabled = WGPUOptionalBool_True;
        depthState.depthCompare = WGPUCompareFunction_Always;
        WGPUFragmentState fragment = {};
        fragment.module = m_depthResolveFragmentModule.get();
        fragment.entryPoint = View("fs");
        fragment.targetCount = 0; // depth only
        WGPURenderPipelineDescriptor pipeDesc = {};
        pipeDesc.label = View("titan.depthResolve.pipeline");
        pipeDesc.layout = pl.get();
        pipeDesc.vertex.module = m_depthResolveModule.get();
        pipeDesc.vertex.entryPoint = View("vs");
        pipeDesc.fragment = &fragment;
        pipeDesc.depthStencil = &depthState;
        pipeDesc.primitive.topology = WGPUPrimitiveTopology_TriangleList;
        pipeDesc.multisample.count = 1;
        pipeDesc.multisample.mask = 0xFFFFFFFF; // zero-initialised would write no samples
        m_depthResolvePipeline.reset(wgpuDeviceCreateRenderPipeline(m_device.get(), &pipeDesc));
        return static_cast<bool>(m_depthResolvePipeline);
    }

    // The internal scaled-blit machinery. Same per-format pattern as the mip pipeline, plus
    // the 32-byte params uniform in a dynamic-offset ring and the two filter samplers: that is
    // what turns "sample one level into the next" into "blit any rect into any rect, scaled".
    bool WgpuDevice::EnsureBlitPipeline(Format format) {
        const uint32_t index = MipFormatIndex(format);
        if (index == UINT32_MAX) return false;
        if (m_blitPipelines[index]) return true;

        // The shared params ring (first call only): 64 slots of 256 bytes (the
        // minUniformOffsetAlignment) — the dynamic offset addresses a slot, the write lands
        // queue-ordered (WriteBlitParams), so reuse is safe.
        if (!m_blitUniforms) {
            WGPUBufferDescriptor bufDesc = {};
            bufDesc.label = View("titan.blit.uniforms");
            bufDesc.usage = WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst;
            bufDesc.size = kBlitSlots * 256;
            m_blitUniforms.reset(wgpuDeviceCreateBuffer(m_device.get(), &bufDesc));
            if (!m_blitUniforms) return false;
        }
        // The shared bind layout (first call only): the params uniform (dynamic offset, vertex
        // stage), the source view and the filter sampler (fragment stage).
        if (!m_blitBindLayout) {
            WGPUBindGroupLayoutEntry entries[3] = {};
            entries[0].binding = 0;
            entries[0].visibility = WGPUShaderStage_Vertex;
            entries[0].buffer.type = WGPUBufferBindingType_Uniform;
            entries[0].buffer.hasDynamicOffset = true;
            entries[0].buffer.minBindingSize = 32;
            entries[1].binding = 1;
            entries[1].visibility = WGPUShaderStage_Fragment;
            entries[1].texture.sampleType = WGPUTextureSampleType_Float;
            entries[1].texture.viewDimension = WGPUTextureViewDimension_2D;
            entries[1].texture.multisampled = false;
            entries[2].binding = 2;
            entries[2].visibility = WGPUShaderStage_Fragment;
            entries[2].sampler.type = WGPUSamplerBindingType_Filtering;
            WGPUBindGroupLayoutDescriptor layoutDesc = {};
            layoutDesc.label = View("titan.blit.bgl");
            layoutDesc.entryCount = 3;
            layoutDesc.entries = entries;
            m_blitBindLayout.reset(wgpuDeviceCreateBindGroupLayout(m_device.get(), &layoutDesc));
            if (!m_blitBindLayout) return false;
        }
        // The two filter samplers (first call only). The defaults matter, as in the mip sampler:
        // maxAnisotropy 0 is invalid, lodMaxClamp 0 clamps every mip away, and the source view
        // shows exactly one level so the mip filter stays Nearest.
        if (!m_blitSamplers[0]) {
            for (uint32_t i = 0; i < 2; ++i) {
                WGPUSamplerDescriptor samplerDesc = {};
                samplerDesc.label = View(i == 0 ? "titan.blit.sampler.linear" : "titan.blit.sampler.nearest");
                samplerDesc.addressModeU = WGPUAddressMode_ClampToEdge;
                samplerDesc.addressModeV = WGPUAddressMode_ClampToEdge;
                samplerDesc.addressModeW = WGPUAddressMode_ClampToEdge;
                const WGPUFilterMode f = i == 0 ? WGPUFilterMode_Linear : WGPUFilterMode_Nearest;
                samplerDesc.magFilter = f;
                samplerDesc.minFilter = f;
                samplerDesc.mipmapFilter = WGPUMipmapFilterMode_Nearest;
                samplerDesc.lodMinClamp = 0.0f;
                samplerDesc.lodMaxClamp = 32.0f;
                samplerDesc.maxAnisotropy = 1;
                m_blitSamplers[i].reset(wgpuDeviceCreateSampler(m_device.get(), &samplerDesc));
                if (!m_blitSamplers[i]) return false;
            }
        }
        // The shared shader module (first call only). The fullscreen triangle is remapped by the
        // params: dst (NDC scale/offset) places it on the destination rect, src (UV scale/offset)
        // picks the source rect. t is the top-left-origin fullscreen coordinate (NDC y is up).
        if (!m_blitModule) {
            const char* kWgsl = reinterpret_cast<const char*>(kInternalWgpuBlit_vs);
            WGPUShaderSourceWGSL source = {};
            source.chain.sType = WGPUSType_ShaderSourceWGSL;
            source.code = View(kWgsl);
            WGPUShaderModuleDescriptor moduleDesc = {};
            moduleDesc.nextInChain = &source.chain;
            moduleDesc.label = View("titan.blit.wgsl");
            m_blitModule.reset(wgpuDeviceCreateShaderModule(m_device.get(), &moduleDesc));
            if (!m_blitModule) return false;
            source.code = View(reinterpret_cast<const char*>(kInternalWgpuBlit_fs)); // slangc writes one module per stage
            m_blitFragmentModule.reset(wgpuDeviceCreateShaderModule(m_device.get(), &moduleDesc));
            if (!m_blitFragmentModule) {
                m_blitModule.reset(nullptr); // try both again next time
                return false;
            }
        }

        // The per-format pipeline (the colour target must equal the blitted format), no blend:
        // the pass loads the destination and the draw covers exactly the destination rect.
        WGPUPipelineLayoutDescriptor plDesc = {};
        plDesc.label = View("titan.blit.layout");
        plDesc.bindGroupLayoutCount = 1;
        const WGPUBindGroupLayout layoutHandle = m_blitBindLayout.get();
        plDesc.bindGroupLayouts = &layoutHandle;
        PipelineLayoutRef pl(wgpuDeviceCreatePipelineLayout(m_device.get(), &plDesc));
        if (!pl) return false;

        WGPUColorTargetState target = {};
        target.format = ToWgpu(format);
        target.blend = nullptr;
        target.writeMask = WGPUColorWriteMask_All;
        WGPUFragmentState fragment = {};
        fragment.module = m_blitFragmentModule ? m_blitFragmentModule.get() : m_blitModule.get();
        fragment.entryPoint = View("fs");
        fragment.targetCount = 1;
        fragment.targets = &target;
        WGPURenderPipelineDescriptor pipeDesc = {};
        pipeDesc.label = View("titan.blit.pipeline");
        pipeDesc.layout = pl.get();
        pipeDesc.vertex.module = m_blitModule.get();
        pipeDesc.vertex.entryPoint = View("vs");
        pipeDesc.vertex.constantCount = 0;
        pipeDesc.vertex.buffers = nullptr;
        pipeDesc.vertex.bufferCount = 0;
        pipeDesc.fragment = &fragment;
        pipeDesc.primitive.topology = WGPUPrimitiveTopology_TriangleList;
        pipeDesc.multisample.count = 1;
        pipeDesc.multisample.mask = 0xFFFFFFFF; // zero-initialised would write no samples
        m_blitPipelines[index].reset(wgpuDeviceCreateRenderPipeline(m_device.get(), &pipeDesc));
        return static_cast<bool>(m_blitPipelines[index]);
    }

    uint64_t WgpuDevice::WriteBlitParams(const float params[8]) {
        const uint64_t offset = static_cast<uint64_t>(m_blitSlot) * 256;
        m_blitSlot = (m_blitSlot + 1) % kBlitSlots;
        // Queue-ordered: the write lands after already-submitted work (which read the old slot
        // contents) and before the commands this list is still recording get submitted.
        wgpuQueueWriteBuffer(m_queue.get(), m_blitUniforms.get(), offset, params, sizeof(float) * 8);
        return offset;
    }

    // Query pools (timestamps) + the async readback road
    QueryPoolHandle WgpuDevice::CreateQueryPool(const QueryPoolDesc& d) {
        if (d.kind == QueryKind::PipelineStatistics) {
            RHI_LOG_ERROR("WebGPU RHI: WebGPU has no pipeline-statistics queries (caps.pipelineStatistics is false)");
            return {};
        }
        if (!m_caps.timestampQueries) return {}; // the adapter/device had no timestamp-query
        WGPUQuerySetDescriptor desc = {};
        desc.label = View(d.name ? d.name : "");
        desc.type = WGPUQueryType_Timestamp;
        desc.count = d.capacity;
        QuerySetRef querySet(wgpuDeviceCreateQuerySet(m_device.get(), &desc));
        if (!querySet) return {};
        QueryPoolRec rec;
        rec.desc = d;
        rec.querySet = std::move(querySet);
        return m_queryPools.Allocate(std::move(rec));
    }

    std::vector<uint64_t> WgpuDevice::ResolveQueryPool(QueryPoolHandle h, uint32_t firstQuery, uint32_t count) {
        QueryPoolRec* rec = m_queryPools.Get(h);
        if (!rec || !m_caps.timestampQueries || firstQuery >= rec->desc.capacity) return {};
        const uint32_t n = count ? std::min(count, rec->desc.capacity - firstQuery) : rec->desc.capacity - firstQuery;
        // The spec's resolve road: the set resolves into a MapRead buffer as raw 64-bit device
        // timestamps, the submit carries it, then the mapping brings the values back. The values
        // are the DEVICE's raw timestamps — browsers quantize them, wgpu-native counts GPU ticks
        // — compare deltas within one device, never absolute values across APIs.
        WGPUBufferDescriptor bufDesc = {};
        bufDesc.label = View("titan.query.resolve");
        bufDesc.usage = WGPUBufferUsage_QueryResolve | WGPUBufferUsage_CopySrc | WGPUBufferUsage_MapRead;
        bufDesc.size = static_cast<uint64_t>(n) * 8;
        BufferRef buffer(wgpuDeviceCreateBuffer(m_device.get(), &bufDesc));
        if (!buffer) return {};
        WGPUCommandEncoder encoder = wgpuDeviceCreateCommandEncoder(m_device.get(), nullptr);
        wgpuCommandEncoderResolveQuerySet(encoder, rec->querySet.get(), firstQuery, n, buffer.get(), 0);
        WGPUCommandBuffer cmd = wgpuCommandEncoderFinish(encoder, nullptr);
        wgpuCommandEncoderRelease(encoder);
        wgpuQueueSubmit(m_queue.get(), 1, &cmd);
        wgpuCommandBufferRelease(cmd);

        struct Mapped { std::atomic<bool> done{false}; const void* data = nullptr; WGPUBuffer buffer = nullptr; size_t size = 0; };
        Mapped m;
        m.buffer = buffer.get();
        m.size = static_cast<size_t>(bufDesc.size);
        WGPUBufferMapCallbackInfo mapCb = {};
        mapCb.mode = WGPUCallbackMode_AllowSpontaneous;
        mapCb.userdata1 = &m;
        mapCb.callback = [](WGPUMapAsyncStatus status, WGPUStringView, void* userdata1, void*) {
            Mapped* r = static_cast<Mapped*>(userdata1);
            r->done = true;
            if (status == WGPUMapAsyncStatus_Success)
                r->data = wgpuBufferGetConstMappedRange(r->buffer, 0, r->size);
        };
        wgpuBufferMapAsync(buffer.get(), WGPUMapMode_Read, 0, bufDesc.size, mapCb);
#if defined(__EMSCRIPTEN__)
        while (!m.done) emscripten_sleep(1); // Asyncify: the same cooperative wait the device request uses
#else
        while (!m.done) {
            wgpuInstanceProcessEvents(m_instance.get());
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
#endif
        std::vector<uint64_t> out(n, 0);
        if (m.data) std::memcpy(out.data(), m.data, out.size() * 8);
        wgpuBufferUnmap(buffer.get());
        return out;
    }

    void WgpuDevice::ResetQueryPool(QueryPoolHandle h) {
        if (QueryPoolRec* rec = m_queryPools.Get(h); rec && rec->querySet) {
            // WebGPU has no query reset: a fresh set with the same shape takes the old one's
            // place (the Ref releases the old one, after the submissions using it are done).
            WGPUQuerySetDescriptor desc = {};
            desc.label = View("titan.query.reset");
            desc.type = WGPUQueryType_Timestamp;
            desc.count = rec->desc.capacity;
            QuerySetRef fresh(wgpuDeviceCreateQuerySet(m_device.get(), &desc));
            if (fresh) rec->querySet = std::move(fresh);
        }
    }

    // The blocking read for native builds (Dawn / wgpu-native). Copies the source buffer
    // into a MapRead staging buffer, then pumps the instance event loop until the mapAsync
    // callback lands - the same cooperative wait ResolveQueryPool uses. The browser build
    // keeps the async road (ReadBufferAsync + Pump): caps.readback stays false there.
    std::vector<std::byte> WgpuDevice::ReadBufferSync(BufferHandle h, uint64_t offset, uint64_t size) {
        BufferRec* rec = m_buffers.Get(h);
        if (!rec || !rec->buffer) return {};
#if defined(__EMSCRIPTEN__)
        (void)offset;
        (void)size;
        RHI_LOG_WARN("WebGPU RHI: blocking readback is native-only; use ReadBufferAsync + Pump");
        return {};
#else
        const uint64_t end = size ? std::min(offset + size, rec->size) : rec->size;
        if (offset >= end) return {};
        // A Readback buffer is mapped directly (it cannot be a copy source). Anything else is
        // copied into a MapRead staging buffer first.
        BufferRef staging;
        WGPUBuffer mapTarget = rec->buffer.get();
        uint64_t mapSize = (rec->size + 3) & ~static_cast<uint64_t>(3);
        if (!rec->readback) {
            WGPUBufferDescriptor stagingDesc = {};
            stagingDesc.label = View("titan.readback.staging");
            stagingDesc.usage = WGPUBufferUsage_MapRead | WGPUBufferUsage_CopyDst;
            stagingDesc.size = end - offset;
            stagingDesc.mappedAtCreation = false;
            staging = BufferRef(wgpuDeviceCreateBuffer(m_device.get(), &stagingDesc));
            if (!staging) return {};
            WGPUCommandEncoder encoder = wgpuDeviceCreateCommandEncoder(m_device.get(), nullptr);
            wgpuCommandEncoderCopyBufferToBuffer(encoder, rec->buffer.get(), offset, staging.get(), 0, end - offset);
            WGPUCommandBuffer cmd = wgpuCommandEncoderFinish(encoder, nullptr);
            wgpuCommandEncoderRelease(encoder);
            wgpuQueueSubmit(m_queue.get(), 1, &cmd);
            wgpuCommandBufferRelease(cmd);
            mapTarget = staging.get();
            mapSize = stagingDesc.size;
        }

        struct Mapped { std::atomic<bool> done{false}; const void* data = nullptr; WGPUBuffer buffer = nullptr; size_t size = 0; };
        Mapped m;
        m.buffer = mapTarget;
        m.size = static_cast<size_t>(mapSize);
        WGPUBufferMapCallbackInfo mapCb = {};
        mapCb.mode = WGPUCallbackMode_AllowSpontaneous;
        mapCb.userdata1 = &m;
        mapCb.callback = [](WGPUMapAsyncStatus status, WGPUStringView, void* userdata1, void*) {
            Mapped* r = static_cast<Mapped*>(userdata1);
            r->done = true;
            if (status == WGPUMapAsyncStatus_Success)
                r->data = wgpuBufferGetConstMappedRange(r->buffer, 0, r->size);
        };
        wgpuBufferMapAsync(mapTarget, WGPUMapMode_Read, 0, mapSize, mapCb);
        while (!m.done) {
            wgpuInstanceProcessEvents(m_instance.get());
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        std::vector<std::byte> out;
        // The whole Readback buffer was mapped; return the requested range of it.
        const size_t first = rec->readback ? static_cast<size_t>(offset) : 0;
        if (m.data) {
            const std::byte* bytes = static_cast<const std::byte*>(m.data) + first;
            out.assign(bytes, bytes + static_cast<size_t>(end - offset));
        }
        wgpuBufferUnmap(mapTarget);
        return out;
#endif
    }

    void WgpuDevice::ReadBufferAsync(BufferHandle h, uint64_t offset, uint64_t size,
                                     std::function<void(std::vector<std::byte>)> onReady) {
        BufferRec* rec = m_buffers.Get(h);
        if (!rec || !rec->buffer || !onReady) {
            if (onReady) onReady({});
            return;
        }
        const uint64_t end = size ? std::min(offset + size, rec->size) : rec->size;
        if (offset >= end) {
            onReady({});
            return;
        }
        // MapRead buffers (MemoryType::Readback, created with MapRead|CopyDst — see CreateBuffer)
        // are exactly what this road needs; the caller must not Destroy the buffer before the
        // callback ran (PendingRead keeps the raw WGPUBuffer alive through WebGPU's own
        // refcount while the mapping is open).
        auto pending = std::make_unique<PendingRead>();
        pending->buffer = h.value;
        pending->rawBuffer = rec->buffer.get();
        pending->offset = offset;
        pending->size = end - offset;
        pending->onReady = std::move(onReady);
        PendingRead* p = pending.get();
        m_pendingReads.push_back(std::move(pending));
        WGPUBufferMapCallbackInfo mapCb = {};
        mapCb.mode = WGPUCallbackMode_AllowSpontaneous;
        mapCb.userdata1 = p;
        mapCb.callback = [](WGPUMapAsyncStatus status, WGPUStringView, void* userdata1, void*) {
            PendingRead* r = static_cast<PendingRead*>(userdata1);
            r->done = true;
            if (status == WGPUMapAsyncStatus_Success)
                if (const void* data = wgpuBufferGetConstMappedRange(r->rawBuffer, r->offset, static_cast<size_t>(r->size)))
                    r->bytes.assign(static_cast<const std::byte*>(data), static_cast<const std::byte*>(data) + r->size);
        };
        wgpuBufferMapAsync(rec->buffer.get(), WGPUMapMode_Read, offset, end - offset, mapCb);
    }

    void WgpuDevice::Pump() {
#if defined(__EMSCRIPTEN__)
        // The browser's page loop runs the callbacks between frames: nothing to pump here.
#else
        wgpuInstanceProcessEvents(m_instance.get());
        // Deliver the finished reads at their place in the queue: one read's callback ran,
        // its bytes are ready, the caller's onReady gets them on THIS (pumping) thread.
        for (size_t i = 0; i < m_pendingReads.size(); ) {
            PendingRead& p = *m_pendingReads[i];
            if (!p.done) { ++i; continue; }
            wgpuBufferUnmap(p.rawBuffer);
            auto onReady = std::move(p.onReady);
            onReady(std::move(p.bytes));
            m_pendingReads.erase(m_pendingReads.begin() + static_cast<std::ptrdiff_t>(i));
        }
#endif
    }

    void WgpuDevice::UploadTexture(WGPUTexture texture, const TextureDesc& desc, std::span<const std::byte> data) {
        const uint32_t blockW = FormatBlockWidth(desc.format), blockH = FormatBlockHeight(desc.format);
        const uint8_t* src = reinterpret_cast<const uint8_t*>(data.data());
        // The CPU mip chain (box downsample) is a 2D-only path; layered textures upload level 0
        // of every slice in one copy (the extent covers the layer / depth count).
        const uint32_t slices = TextureSlices(desc);
        const bool chain = desc.mipLevels > 1 && IsRgba8(desc.format) && desc.dimension == TextureViewDimension::D2;
        if (desc.mipLevels > 1 && !chain) RHI_LOG_WARN("WebGPU RHI: texture '{}' ({}) has mip levels but no mip chain is built for this format", desc.name ? desc.name : "", ToString(desc.format));

        std::vector<uint8_t> current, next, padded;
        uint32_t sourceWidth = desc.width, sourceHeight = desc.height;
        const uint32_t levels = chain ? desc.mipLevels : 1;
        for (uint32_t level = 0; level < levels; ++level) {
            WGPUTexelCopyTextureInfo destination = {};
            destination.texture = texture;
            destination.mipLevel = level;
            destination.origin = {0, 0, 0};
            destination.aspect = WGPUTextureAspect_All;
            WGPUTexelCopyBufferLayout dataLayout = {};
            dataLayout.offset = 0;
            // WebGPU requires bytesPerRow to be a multiple of 256 (a copy-validation rule, not a
            // device limit). A tight row layout is rejected wholesale and the texture stays
            // zero-initialised — black objects whose textures have a width that is not a multiple
            // of 64 (RGBA8). Rows are therefore repacked into a padded staging buffer first; the
            // CPU mip chain keeps using the tight data.
            const size_t rowBytes = size_t(FormatRowPitch(desc.format, sourceWidth));
            const uint32_t rows = (sourceHeight + blockH - 1) / blockH;
            const uint32_t layers = desc.dimension == TextureViewDimension::D3 ? desc.depth : slices;
            const size_t paddedRow = (rowBytes + 255) & ~size_t(255);
            dataLayout.bytesPerRow = paddedRow;
            dataLayout.rowsPerImage = rows;
            // One copy covers every slice - array layers for 2D arrays / cubes, the depth
            // extent for volumes (data covers all slices, as the descriptor contract says).
            const WGPUExtent3D extent = {(sourceWidth + blockW - 1) / blockW * blockW, rows * blockH, layers};
            const void* uploadData = src;
            if (paddedRow != rowBytes) {
                padded.assign(paddedRow * rows * layers, 0);
                for (uint32_t r = 0; r < rows * layers; ++r)
                    std::memcpy(padded.data() + r * paddedRow, src + r * rowBytes, rowBytes);
                uploadData = padded.data();
            }
            wgpuQueueWriteTexture(m_queue.get(), &destination, uploadData, paddedRow * rows * layers, &dataLayout, &extent);

            if (level + 1 < levels) {
                const uint32_t destWidth = std::max(1u, sourceWidth / 2), destHeight = std::max(1u, sourceHeight / 2);
                next.resize(static_cast<size_t>(destWidth) * destHeight * 4);
                BoxDownsample(src, sourceWidth, sourceHeight, next.data(), destWidth, destHeight);
                current.swap(next);
                src = current.data();
                sourceWidth = destWidth;
                sourceHeight = destHeight;
            }
        }
    }

    TextureHandle WgpuDevice::CreateTexture(const TextureDesc& d, std::span<const std::byte> initial) {
        WGPUTextureDescriptor desc = {};
        desc.label = View(d.name ? d.name : "");
        desc.usage = ToWgpu(d.usage) | (initial.empty() ? 0 : WGPUTextureUsage_CopyDst);
        // Task 1: GenerateMipmaps renders each level from the previous one, so a
        // texture with a mip chain needs RenderAttachment even when the caller only samples it
        // (the caller cannot know the backend's mipmap mechanism — this is the backend adding
        // the usage IT needs itself, like the header documents).
        if (d.mipLevels > 1 && IsRgba8(d.format)) desc.usage |= WGPUTextureUsage_RenderAttachment;
        // A multisampled depth buffer is resolved by sampling it (EnsureDepthResolvePipeline).
        if (d.samples > 1 && Any(d.usage & TextureUsage::DepthStencil)) desc.usage |= WGPUTextureUsage_TextureBinding;
        // Blit: the internal scaled blit samples the source and renders into the
        // destination, so textures that might blit get the two usages the mechanism needs
        // (the caller cannot know this backend's blit is a render — the mip line above is
        // the same pattern).
        if (IsRgba8(d.format) && Any(d.usage & (TextureUsage::CopySrc | TextureUsage::CopyDst)))
            desc.usage |= WGPUTextureUsage_TextureBinding | WGPUTextureUsage_RenderAttachment;
        // Dimensions: volumes are 3D textures; 2D arrays and cubes are layered 2D textures
        // (WebGPU cubes are a VIEW dimension over a 6-layer 2D texture).
        const uint32_t slices = TextureSlices(d);
        desc.dimension = d.dimension == TextureViewDimension::D3 ? WGPUTextureDimension_3D : WGPUTextureDimension_2D;
        desc.size = {d.width, d.height, d.dimension == TextureViewDimension::D3 ? d.depth : slices};
        desc.format = ToWgpu(d.format);
        desc.mipLevelCount = d.mipLevels;
        desc.sampleCount = d.samples;
        TextureRef texture(wgpuDeviceCreateTexture(m_device.get(), &desc));
        if (!texture) return {};

        TextureViewRef view;
        if (Any(d.usage & (TextureUsage::Sampled | TextureUsage::RenderTarget | TextureUsage::DepthStencil | TextureUsage::Storage))) {
            if (d.dimension == TextureViewDimension::D2) {
                view.reset(wgpuTextureCreateView(texture.get(), nullptr)); // all mips, like the legacy renderer
            } else {
                // the view's dimension says how shaders sample it (samplerCube / texture_2d_array / texture_3d)
                WGPUTextureViewDescriptor vd = {};
                vd.label = View(d.name ? d.name : "");
                vd.format = desc.format;
                vd.dimension = ToWgpu(d.dimension);
                vd.mipLevelCount = d.mipLevels;
                vd.arrayLayerCount = d.dimension == TextureViewDimension::D3 ? 1u : slices;
                vd.aspect = WGPUTextureAspect_All;
                view.reset(wgpuTextureCreateView(texture.get(), &vd));
            }
            if (!view) return {};
        }
        if (!initial.empty()) {
            if (initial.size() != FormatBytesForExtent(d.format, d.width, d.height) * (d.dimension == TextureViewDimension::D3 ? d.depth : slices)) {
                RHI_LOG_ERROR("WebGPU RHI: initial data of texture '{}' has the wrong size", d.name ? d.name : "");
                return {};
            }
            UploadTexture(texture.get(), d, initial);
        }
        TextureRec rec{std::move(texture), std::move(view), d, false};
        rec.cpuMipChain = !initial.empty() && d.mipLevels > 1 && IsRgba8(d.format) && !Any(d.usage & TextureUsage::RenderTarget);
        return m_textures.Allocate(std::move(rec));
    }

    TextureHandle WgpuDevice::RegisterExternalTexture(WGPUTexture texture, const TextureDesc& desc) {
        TextureRef owned(texture);
        TextureViewRef view(wgpuTextureCreateView(texture, nullptr));
        if (!view) return {};
        return m_textures.Allocate(TextureRec{std::move(owned), std::move(view), desc, true});
    }

    SamplerHandle WgpuDevice::CreateSampler(const SamplerDesc& d) {
        WGPUSamplerDescriptor desc = {};
        desc.label = View(d.name ? d.name : "");
        desc.addressModeU = ToWgpu(d.addressU);
        desc.addressModeV = ToWgpu(d.addressV);
        desc.addressModeW = ToWgpu(d.addressU);
        desc.magFilter = ToWgpu(d.magFilter);
        desc.minFilter = ToWgpu(d.minFilter);
        desc.mipmapFilter = ToWgpuMip(d.mipFilter);
        desc.lodMinClamp = 0.0f;
        desc.lodMaxClamp = 32.0f; // 0 would disable every mip level
        desc.maxAnisotropy = static_cast<uint16_t>(d.maxAnisotropy < 1.0f ? 1.0f : d.maxAnisotropy);
        SamplerRef sampler(wgpuDeviceCreateSampler(m_device.get(), &desc));
        if (!sampler) return {};
        return m_samplers.Allocate(SamplerRec{std::move(sampler)});
    }

    ShaderHandle WgpuDevice::CreateShader(const ShaderDesc& d) {
        if (d.language != ShaderLanguage::WGSL) {
            RHI_LOG_ERROR("WebGPU RHI: shader '{}' is not WGSL", d.name ? d.name : "");
            return {};
        }
        const std::string code(reinterpret_cast<const char*>(d.code.data()), d.code.size());
        WGPUShaderSourceWGSL source = {};
        source.chain.sType = WGPUSType_ShaderSourceWGSL;
        source.code = View(code);
        WGPUShaderModuleDescriptor desc = {};
        desc.nextInChain = &source.chain;
        desc.label = View(d.name ? d.name : "");
        ShaderModuleRef module(wgpuDeviceCreateShaderModule(m_device.get(), &desc));
        if (!module) return {};
        return m_shaders.Allocate(ShaderRec{std::move(module), d.entryPoint ? d.entryPoint : "main"});
    }

    BindLayoutHandle WgpuDevice::CreateBindLayout(const BindLayoutDesc& d) {
        std::vector<WGPUBindGroupLayoutEntry> entries(d.bindings.size());
        for (size_t i = 0; i < d.bindings.size(); ++i) {
            const BindingDesc& b = d.bindings[i];
            WGPUBindGroupLayoutEntry& e = entries[i];
            e = {};
            e.binding = b.binding;
            e.visibility = ToWgpu(b.visibility);
            switch (b.type) {
                case BindingType::UniformBuffer:
                    e.buffer.type = WGPUBufferBindingType_Uniform;
                    e.buffer.hasDynamicOffset = b.dynamicOffset;
                    break;
                case BindingType::StorageBuffer:
                    // Compute-visible storage is read-write; for graphics stages it stays read-only
                    // (vertex stages cannot write storage buffers). Same rule as D3D12's UAV / SRV.
                    e.buffer.type = Any(b.visibility & ShaderStage::Compute) ? WGPUBufferBindingType_Storage
                                                                              : WGPUBufferBindingType_ReadOnlyStorage;
                    e.buffer.hasDynamicOffset = b.dynamicOffset;
                    break;
                case BindingType::SampledTexture:
                    // The layout must match the actual texture view (wgpu validates bind group
                    // creation against it): shadow maps are texture_depth_2d in WGSL -> Depth.
                    if (b.sampleType == TextureSampleType::Depth) {
                        e.texture.sampleType = WGPUTextureSampleType_Depth;
                    } else if (b.sampleType == TextureSampleType::UnfilterableFloat) {
                        e.texture.sampleType = WGPUTextureSampleType_UnfilterableFloat;
                    } else {
                        e.texture.sampleType = WGPUTextureSampleType_Float;
                    }
                    e.texture.viewDimension = ToWgpu(b.viewDimension); // Cube / array / 3D sampling
                    break;
                case BindingType::StorageTexture:
                    e.storageTexture.access = WGPUStorageTextureAccess_WriteOnly; // the portable subset
                    e.storageTexture.format = ToWgpu(b.storageFormat);
                    e.storageTexture.viewDimension = WGPUTextureViewDimension_2D;
                    break;
                case BindingType::Sampler:
                    e.sampler.type = WGPUSamplerBindingType_Filtering;
                    break;
            }
        }
        WGPUBindGroupLayoutDescriptor desc = {};
        desc.label = View(d.name ? d.name : "");
        desc.entryCount = entries.size();
        desc.entries = entries.data();
        BindGroupLayoutRef layout(wgpuDeviceCreateBindGroupLayout(m_device.get(), &desc));
        if (!layout) return {};
        return m_bindLayouts.Allocate(BindLayoutRec{std::move(layout), d});
    }

    PipelineLayoutHandle WgpuDevice::CreatePipelineLayout(const PipelineLayoutDesc& d) {
        std::vector<WGPUBindGroupLayout> layouts;
        for (BindLayoutHandle h : d.sets) {
            const BindLayoutRec* rec = m_bindLayouts.Get(h);
            if (!rec) return {};
            layouts.push_back(rec->layout.get());
        }
        // Push constants: one RESERVED group appended after the user's sets (the WGSL
        // convention names the block TitanPush at exactly that group), served by the shared
        // dynamic-offset ring.
        bool hasPush = !d.pushConstants.empty();
        if (hasPush && !EnsurePushBindings()) {
            RHI_LOG_ERROR("WebGPU RHI: could not build the internal push-constant bindings for '{}'",
                             d.name ? d.name : "");
            return {};
        }
        if (hasPush) layouts.push_back(m_pushBindLayout.get());
        WGPUPipelineLayoutDescriptor desc = {};
        desc.label = View(d.name ? d.name : "");
        desc.bindGroupLayoutCount = layouts.size();
        desc.bindGroupLayouts = layouts.data();
        PipelineLayoutRef layout(wgpuDeviceCreatePipelineLayout(m_device.get(), &desc));
        if (!layout) return {};
        PipelineLayoutRec rec{std::move(layout)};
        if (hasPush) rec.pushGroupIndex = static_cast<uint32_t>(d.sets.size());
        return m_pipelineLayouts.Allocate(std::move(rec));
    }

    // The shared push-constant bindings — one bind layout (uniform, dynamic offset, every
    // stage) and one bind group wrapping the internal 256-byte-slot ring the blit params also
    // use. The command list rebinds the group with the slot's offset whenever SetPushConstants
    // changed the values (queue-ordered writes: the bytes land before the submit that uses them).
    bool WgpuDevice::EnsurePushBindings() {
        if (m_pushBindGroup) return true;
        // The shared internal ring (created here when the blit path has not made it yet).
        if (!m_blitUniforms) {
            WGPUBufferDescriptor bufDesc = {};
            bufDesc.label = View("titan.blit.uniforms");
            bufDesc.usage = WGPUBufferUsage_Uniform | WGPUBufferUsage_CopyDst;
            bufDesc.size = kBlitSlots * 256;
            m_blitUniforms.reset(wgpuDeviceCreateBuffer(m_device.get(), &bufDesc));
            if (!m_blitUniforms) return false;
        }
        WGPUBindGroupLayoutEntry entry = {};
        entry.binding = 0;
        entry.visibility = WGPUShaderStage_Vertex | WGPUShaderStage_Fragment | WGPUShaderStage_Compute;
        entry.buffer.type = WGPUBufferBindingType_Uniform;
        entry.buffer.hasDynamicOffset = true;
        entry.buffer.minBindingSize = kPushBlockSize;
        WGPUBindGroupLayoutDescriptor layoutDesc = {};
        layoutDesc.label = View("titan.push.bgl");
        layoutDesc.entryCount = 1;
        layoutDesc.entries = &entry;
        m_pushBindLayout.reset(wgpuDeviceCreateBindGroupLayout(m_device.get(), &layoutDesc));
        if (!m_pushBindLayout) return false;

        WGPUBindGroupEntry groupEntry = {};
        groupEntry.binding = 0;
        groupEntry.buffer = m_blitUniforms.get();
        groupEntry.offset = 0;
        groupEntry.size = kPushBlockSize;
        WGPUBindGroupDescriptor groupDesc = {};
        groupDesc.label = View("titan.push.group");
        groupDesc.layout = m_pushBindLayout.get();
        groupDesc.entryCount = 1;
        groupDesc.entries = &groupEntry;
        m_pushBindGroup.reset(wgpuDeviceCreateBindGroup(m_device.get(), &groupDesc));
        return static_cast<bool>(m_pushBindGroup);
    }

    uint64_t WgpuDevice::WritePushSlot(std::span<const std::byte> data) {
        const uint64_t offset = static_cast<uint64_t>(m_pushSlot) * 256;
        m_pushSlot = (m_pushSlot + 1) % kBlitSlots;
        // Zero the slot first: a partial write must not leave the previous slot's tail in the
        // block the shader reads (one padded staging write keeps it a single queue write).
        static thread_local std::array<std::byte, 256> staging = {};
        std::fill(staging.begin(), staging.end(), std::byte{0});
        std::memcpy(staging.data(), data.data(), std::min(data.size(), size_t(kPushBlockSize)));
        // Queue-ordered: lands after already-submitted work, before this list's submit.
        wgpuQueueWriteBuffer(m_queue.get(), m_blitUniforms.get(), offset, staging.data(), staging.size());
        return offset;
    }

    BindGroupHandle WgpuDevice::CreateBindGroup(const BindGroupDesc& d) {
        const BindLayoutRec* layout = m_bindLayouts.Get(d.layout);
        if (!layout) return {};

        std::vector<WGPUBindGroupEntry> entries;
        std::vector<TextureViewRef> mipViews; // storage views: the bind group keeps its own reference
        for (const BindGroupEntry& e : d.entries) {
            WGPUBindGroupEntry out = {};
            out.binding = e.binding;
            bool storage = false;
            for (const BindingDesc& b : layout->desc.bindings) storage = storage || (b.binding == e.binding && b.type == BindingType::StorageTexture);
            if (storage) {
                // A storage binding is ONE mip level: the texture's default view spans all of them.
                const TextureRec* t = m_textures.Get(e.texture);
                if (!t || !t->texture) return {};
                WGPUTextureViewDescriptor viewDesc = {};
                viewDesc.label = View("titan.storage.view");
                viewDesc.format = ToWgpu(t->desc.format);
                viewDesc.dimension = WGPUTextureViewDimension_2D;
                viewDesc.baseMipLevel = e.mipLevel;
                viewDesc.mipLevelCount = 1;
                viewDesc.baseArrayLayer = 0;
                viewDesc.arrayLayerCount = 1;
                viewDesc.aspect = WGPUTextureAspect_All;
                mipViews.emplace_back(wgpuTextureCreateView(t->texture.get(), &viewDesc));
                if (!mipViews.back()) return {};
                out.textureView = mipViews.back().get();
            } else if (e.buffer) {
                const BufferRec* b = m_buffers.Get(e.buffer);
                if (!b) return {};
                out.buffer = b->buffer.get();
                out.offset = e.offset;
                out.size = e.size ? e.size : WGPU_WHOLE_SIZE;
            } else if (e.texture) {
                const TextureRec* t = m_textures.Get(e.texture);
                if (!t || !t->view) return {};
                out.textureView = t->view.get();
            } else if (e.sampler) {
                const SamplerRec* s = m_samplers.Get(e.sampler);
                if (!s) return {};
                out.sampler = s->sampler.get();
            }
            entries.push_back(out);
        }
        // WebGPU has no static samplers: the layout's baked-in sampler becomes an ordinary entry here.
        for (const BindingDesc& b : layout->desc.bindings) {
            if (b.type != BindingType::Sampler || !b.staticSampler) continue;
            const SamplerRec* s = m_samplers.Get(b.staticSampler);
            if (!s) return {};
            WGPUBindGroupEntry out = {};
            out.binding = b.binding;
            out.sampler = s->sampler.get();
            entries.push_back(out);
        }

        WGPUBindGroupDescriptor desc = {};
        desc.label = View(d.name ? d.name : "");
        desc.layout = layout->layout.get();
        desc.entryCount = entries.size();
        desc.entries = entries.data();
        BindGroupRef group(wgpuDeviceCreateBindGroup(m_device.get(), &desc));
        if (!group) return {};
        return m_bindGroups.Allocate(BindGroupRec{std::move(group)});
    }

    PipelineHandle WgpuDevice::CreateRenderPipeline(const RenderPipelineDesc& d) {
        const ShaderRec* vs = m_shaders.Get(d.vertex);
        const ShaderRec* fs = d.fragment ? m_shaders.Get(d.fragment) : nullptr;
        const PipelineLayoutRec* layout = m_pipelineLayouts.Get(d.layout);
        if (!vs || !layout || (d.fragment && !fs)) return {};

        // vertex buffers (the attribute arrays must outlive the create call)
        std::vector<std::vector<WGPUVertexAttribute>> attributes(d.vertexBuffers.size());
        std::vector<WGPUVertexBufferLayout> vertexLayouts(d.vertexBuffers.size());
        for (size_t s = 0; s < d.vertexBuffers.size(); ++s) {
            const VertexLayout& vl = d.vertexBuffers[s];
            for (const VertexAttribute& a : vl.attributes) {
                WGPUVertexAttribute attr = {};
                attr.format = ToWgpu(a.format);
                attr.offset = a.offset;
                attr.shaderLocation = a.location;
                attributes[s].push_back(attr);
            }
            vertexLayouts[s] = {};
            vertexLayouts[s].stepMode = ToWgpu(vl.step);
            vertexLayouts[s].arrayStride = vl.stride;
            vertexLayouts[s].attributeCount = attributes[s].size();
            vertexLayouts[s].attributes = attributes[s].data();
        }

        // colour targets (+ their blend states, in a parallel array that must not reallocate)
        std::vector<WGPUBlendState> blends(d.colorTargets.size());
        std::vector<WGPUColorTargetState> targets(d.colorTargets.size());
        for (size_t i = 0; i < d.colorTargets.size(); ++i) {
            const ColorTargetState& c = d.colorTargets[i];
            targets[i] = {};
            targets[i].format = ToWgpu(c.format);
            targets[i].writeMask = ToWgpu(c.writeMask);
            if (c.blendEnable) {
                blends[i] = {};
                blends[i].color.srcFactor = ToWgpu(c.srcColor);
                blends[i].color.dstFactor = ToWgpu(c.dstColor);
                blends[i].color.operation = ToWgpu(c.colorOp);
                blends[i].alpha.srcFactor = ToWgpu(c.srcAlpha);
                blends[i].alpha.dstFactor = ToWgpu(c.dstAlpha);
                blends[i].alpha.operation = ToWgpu(c.alphaOp);
                targets[i].blend = &blends[i];
            }
        }

        WGPUFragmentState fragment = {};
        if (fs) {
            fragment.module = fs->module.get();
            fragment.entryPoint = View(fs->entryPoint);
            fragment.targetCount = targets.size();
            fragment.targets = targets.data();
        }

        WGPUDepthStencilState depth = {};
        const bool hasDepth = d.depthStencil.format != Format::Undefined;
        if (hasDepth) {
            depth.format = ToWgpu(d.depthStencil.format);
            depth.depthWriteEnabled = d.depthStencil.depthWrite ? WGPUOptionalBool_True : WGPUOptionalBool_False;
            depth.depthCompare = ToWgpu(d.depthStencil.depthCompare);
            depth.stencilReadMask = d.depthStencil.stencilReadMask;
            depth.stencilWriteMask = d.depthStencil.stencilWriteMask;
            if (d.depthStencil.stencilTest) { // Front and back test state (the reference is set on the pass encoder)
                depth.stencilFront = ToWgpu(d.depthStencil.stencilFront);
                depth.stencilBack = ToWgpu(d.depthStencil.stencilBack);
            }
        }

        WGPURenderPipelineDescriptor desc = {};
        desc.label = View(d.name ? d.name : "");
        desc.layout = layout->layout.get();
        desc.vertex.module = vs->module.get();
        desc.vertex.entryPoint = View(vs->entryPoint);
        desc.vertex.bufferCount = vertexLayouts.size();
        desc.vertex.buffers = vertexLayouts.data();
        desc.primitive.topology = ToWgpu(d.primitive.topology);
        desc.primitive.frontFace = ToWgpu(d.primitive.frontFace);
        desc.primitive.cullMode = ToWgpu(d.primitive.cull);
        desc.depthStencil = hasDepth ? &depth : nullptr;
        desc.multisample.count = d.samples;
        desc.multisample.mask = 0xFFFFFFFF;
        desc.fragment = fs ? &fragment : nullptr;
        RenderPipelineRef pipeline(wgpuDeviceCreateRenderPipeline(m_device.get(), &desc));
        if (!pipeline) return {};
        PipelineRec rec;
        rec.pipeline = std::move(pipeline);
        rec.stencilReference = hasDepth && d.depthStencil.stencilTest ? d.depthStencil.stencilReference : 0u;
        rec.layout = d.layout;
        return m_pipelines.Allocate(std::move(rec));
    }

    ComputePipelineHandle WgpuDevice::CreateComputePipeline(const ComputePipelineDesc& d) {
        const ShaderRec* cs = m_shaders.Get(d.shader);
        const PipelineLayoutRec* layout = m_pipelineLayouts.Get(d.layout);
        if (!cs || !layout) return {};

        // webgpu.h has renamed this stage struct more than once: Dawn's C header v2+ calls it
        // WGPUComputeStage, wgpu-native releases spell it differently again. Spelling ANY name
        // breaks the other header, so the code never names it: the fields are set directly on
        // the descriptor's own `compute` member, whose type is whatever webgpu.h declares. The
        // zero-initialized descriptor leaves constantCount/constants at their empty values, the
        // only fields this engine ever sets are module and entryPoint, present in every version.
        WGPUComputePipelineDescriptor desc = {};
        desc.label = View(d.name ? d.name : "");
        desc.layout = layout->layout.get();
        desc.compute.module = cs->module.get();
        desc.compute.entryPoint = View(cs->entryPoint);
        ComputePipelineRef pipeline(wgpuDeviceCreateComputePipeline(m_device.get(), &desc));
        if (!pipeline) return {};
        return m_computePipelines.Allocate(ComputePipelineRec{std::move(pipeline), d.layout});
    }

    // writes
    void WgpuDevice::WriteBuffer(BufferHandle h, uint64_t offset, std::span<const std::byte> data) {
        const BufferRec* b = m_buffers.Get(h);
        if (!b) return; // the validation layer reports it
        WriteBufferPadded(b->buffer.get(), offset, data.data(), data.size());
    }

    void WgpuDevice::WriteTexture(TextureHandle h, std::span<const std::byte> data) {
        const TextureRec* t = m_textures.Get(h);
        if (!t || data.size() != FormatBytesForExtent(t->desc.format, t->desc.width, t->desc.height)
                      * (t->desc.dimension == TextureViewDimension::D3 ? t->desc.depth : TextureSlices(t->desc))) return;
        UploadTexture(t->texture.get(), t->desc, data); // mip 0 and, for RGBA8, the chain, so mips never go stale
        if (t->desc.mipLevels > 1 && IsRgba8(t->desc.format) && !Any(t->desc.usage & TextureUsage::RenderTarget)) t->cpuMipChain = true;
    }

    void WgpuDevice::WriteTextureMip(TextureHandle h, uint32_t mip, std::span<const std::byte> data) {
        const TextureRec* t = m_textures.Get(h);
        if (!t || t->external || m_deviceLost) return;
        const TextureDesc& d = t->desc;
        if (d.dimension != TextureViewDimension::D2 || d.samples > 1) {
            RHI_LOG_ERROR("WebGPU RHI: WriteTextureMip supports single-sampled 2D textures only ('{}')", d.name ? d.name : "");
            return;
        }
        if (mip >= d.mipLevels) {
            RHI_LOG_ERROR("WebGPU RHI: WriteTextureMip level {} of a {}-level texture", mip, d.mipLevels);
            return;
        }
        const uint32_t width = std::max(1u, d.width >> mip);
        const uint32_t height = std::max(1u, d.height >> mip);
        const uint64_t expected = FormatBytesForExtent(d.format, width, height);
        if (data.size() != expected) {
            RHI_LOG_ERROR("WebGPU RHI: WriteTextureMip level {} needs {} bytes, got {}", mip, expected, data.size());
            return;
        }
        // Rows are rows of blocks for compressed formats; the copy extent must cover whole blocks.
        const uint32_t blockW = FormatBlockWidth(d.format), blockH = FormatBlockHeight(d.format);
        const uint32_t rows = (height + blockH - 1) / blockH;
        const size_t rowBytes = size_t(FormatRowPitch(d.format, width));

        WGPUTexelCopyTextureInfo destination = {};
        destination.texture = t->texture.get();
        destination.mipLevel = mip;
        destination.aspect = WGPUTextureAspect_All;
        WGPUTexelCopyBufferLayout layout = {};
        layout.bytesPerRow = static_cast<uint32_t>(rowBytes);
        layout.rowsPerImage = rows;
        const WGPUExtent3D extent = {(width + blockW - 1) / blockW * blockW, rows * blockH, 1};
        // Queue writes, unlike buffer-to-texture copies, need no 256-byte row alignment.
        wgpuQueueWriteTexture(m_queue.get(), &destination, data.data(), data.size(), &layout, &extent);
        if (mip == 0) t->cpuMipChain = false; // a later GenerateMipmaps must rebuild from the new level 0
    }

    DeviceStats WgpuDevice::GetStats() const {
        DeviceStats s;
        s.buffers = m_buffers.Size();
        s.textures = m_textures.Size();
        s.samplers = m_samplers.Size();
        s.shaders = m_shaders.Size();
        s.bindLayouts = m_bindLayouts.Size();
        s.pipelineLayouts = m_pipelineLayouts.Size();
        s.bindGroups = m_bindGroups.Size();
        s.pipelines = m_pipelines.Size();
        s.computePipelines = m_computePipelines.Size();
        m_buffers.ForEach([&](BufferHandle, const BufferRec& r) { s.bufferBytes += r.size; });
        m_textures.ForEach([&](TextureHandle, const TextureRec& r) {
            uint32_t w = std::max(1u, r.desc.width), h = std::max(1u, r.desc.height);
            for (uint32_t level = 0; level < r.desc.mipLevels; ++level) {
                s.textureBytes += static_cast<uint64_t>(w) * h * FormatBytes(r.desc.format);
                w = std::max(1u, w >> 1);
                h = std::max(1u, h >> 1);
            }
        });
        s.frameIndex = m_frameIndex;
        return s;
    }

    // Loss / leak diagnostics
    void WgpuDevice::InjectDeviceLossForTesting() {
        if (!m_deviceLost) RHI_LOG_ERROR("WebGPU RHI: device lost (injected for testing); frames are skipped until the renderer is rebuilt");
        m_deviceLost = true;
    }

    std::vector<std::string> WgpuDevice::DescribeLiveResources() const {
        std::vector<std::string> out;
        m_buffers.ForEach([&](BufferHandle, const BufferRec& r) { out.push_back("buffer " + std::to_string(r.size) + " B"); });
        m_textures.ForEach([&](TextureHandle, const TextureRec& r) {
            out.push_back(std::string("texture ") + std::to_string(r.desc.width) + "x" + std::to_string(r.desc.height)
                          + " '" + (r.desc.name ? r.desc.name : "") + "'" + (r.external ? " (external)" : "")); });
        m_samplers.ForEach([&](SamplerHandle, const SamplerRec&) { out.push_back("sampler"); });
        m_shaders.ForEach([&](ShaderHandle, const ShaderRec&) { out.push_back("shader"); });
        m_bindLayouts.ForEach([&](BindLayoutHandle, const BindLayoutRec&) { out.push_back("bind layout"); });
        m_pipelineLayouts.ForEach([&](PipelineLayoutHandle, const PipelineLayoutRec&) { out.push_back("pipeline layout"); });
        m_bindGroups.ForEach([&](BindGroupHandle, const BindGroupRec&) { out.push_back("bind group"); });
        m_pipelines.ForEach([&](PipelineHandle, const PipelineRec&) { out.push_back("pipeline"); });
        m_computePipelines.ForEach([&](ComputePipelineHandle, const ComputePipelineRec&) { out.push_back("compute pipeline"); });
        return out;
    }

    // work / frames
    std::unique_ptr<ICommandList> WgpuDevice::CreateCommandList() { return std::make_unique<WgpuCommandList>(*this); }

    std::unique_ptr<ISwapchain> WgpuDevice::CreateSwapchain(NativeWindow* window, const SwapchainDesc& desc) {
        (void)window; // one window per device: the one the surface was created for
        return std::make_unique<WgpuSwapchain>(*this, m_window, desc);
    }

    void WgpuDevice::Submit(ICommandList& commands) {
        if (m_deviceLost) return; // dead device: submitting is a no-op, never a crash on stale refs
        auto* list = dynamic_cast<WgpuCommandList*>(&commands);
        if (!list) return;
        WGPUCommandBuffer buffer = list->Finish();
        if (!buffer) return;
        wgpuQueueSubmit(m_queue.get(), 1, &buffer);
        wgpuCommandBufferRelease(buffer);
    }

    void WgpuDevice::EndFrame() { wgpuInstanceProcessEvents(m_instance.get()); }

    // WebGPU has no blocking "wait for the GPU". Resources are reference-counted and stay alive while submitted
    // work uses them, so there is nothing to wait for before teardown; this only lets pending callbacks run.
    void WgpuDevice::WaitIdle() { wgpuInstanceProcessEvents(m_instance.get()); }
}
