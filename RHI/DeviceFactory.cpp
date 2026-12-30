// SPDX-License-Identifier: Apache-2.0
// RhiForge - the one place that knows which backends exist.
//
// Which backends are compiled in is decided by the build through RHI_HAS_<API> (RHI/Config.hpp); everything else in the
// library is backend-agnostic. Failures are reported as rhi::Error (RHI/Error.hpp) with a code the caller can act on.
#include <string>
#include <utility>

#include "RHI/Config.hpp"
#include "RHI/Device.hpp"
#include "RHI/Error.hpp"
#include "RHI/Log.hpp"
#include "RHI/Validation.hpp"
#include "RHI/null/NullDevice.hpp"

#if RHI_HAS_OPENGL
    #include "RHI/opengl/GLDevice.hpp"
#endif
#if RHI_HAS_WEBGL1
    #include "RHI/webgl1/GL1Device.hpp"
#endif
#if RHI_HAS_VULKAN
    #include "RHI/vulkan/VulkanDevice.hpp"
#endif
#if RHI_HAS_WEBGPU
    #include "RHI/webgpu/WgpuDevice.hpp"
#endif
#if RHI_HAS_D3D12
    #include "RHI/d3d12/D3D12Device.hpp"
#endif
#if RHI_HAS_D3D11
    #include "RHI/d3d11/D3D11Device.hpp"
#endif
#if RHI_HAS_SOFTWARE
    #include "RHI/software/SwDevice.hpp"
#endif

namespace rhi {
    namespace {
        constexpr bool HasApi(GraphicsAPI api) {
            switch (api) {
                case GraphicsAPI::None:   return RHI_HAS_NULL != 0;
                case GraphicsAPI::Vulkan: return RHI_HAS_VULKAN != 0;
                case GraphicsAPI::OpenGL: return RHI_HAS_OPENGL != 0;
                case GraphicsAPI::WebGPU: return RHI_HAS_WEBGPU != 0;
                case GraphicsAPI::WebGL1: return RHI_HAS_WEBGL1 != 0;
                case GraphicsAPI::D3D12:  return RHI_HAS_D3D12 != 0;
                case GraphicsAPI::D3D11:  return RHI_HAS_D3D11 != 0;
                case GraphicsAPI::Software: return RHI_HAS_SOFTWARE != 0;
            }
            return false;
        }

#if RHI_HAS_OPENGL || RHI_HAS_WEBGL1 || RHI_HAS_WEBGPU || RHI_HAS_D3D12 || RHI_HAS_D3D11
        // A backend that creates its context / surface from a window reports a missing one as a typed error.
        NativeWindow& RequireWindow(NativeWindow* window, const char* message) {
            if (!window) throw Error(ErrorCode::WindowRequired, message);
            return *window;
        }
#endif
    }

    bool IsApiAvailable(GraphicsAPI api) { return HasApi(api); }

    std::vector<GraphicsAPI> AvailableApis() {
        std::vector<GraphicsAPI> apis;
        for (const GraphicsAPI api : {GraphicsAPI::None, GraphicsAPI::Vulkan, GraphicsAPI::D3D12, GraphicsAPI::D3D11,
                                      GraphicsAPI::OpenGL, GraphicsAPI::WebGPU, GraphicsAPI::WebGL1,
                                      GraphicsAPI::Software}) {
            if (HasApi(api)) apis.push_back(api);
        }
        return apis;
    }

    std::unique_ptr<IDevice> CreateDevice(GraphicsAPI api, const DeviceConfig& config, NativeWindow* window) {
        // Used only by the backends that need it; the (void) cast keeps builds with no window-consuming backend
        // (Null-only test configurations) warning-free under -Werror.
        (void)window;
        std::unique_ptr<IDevice> device;
        switch (api) {
            case GraphicsAPI::None:
                device = std::make_unique<Null::NullDevice>(config);
                break;
#if RHI_HAS_VULKAN
            case GraphicsAPI::Vulkan:
                // window may be null: a surfaceless / headless device (tests, CI). CreateSwapchain throws on such a
                // device; buffer / texture / command-list work does not need one.
                device = Vk::CreateVulkanDevice(config, window);
                break;
#endif
#if RHI_HAS_OPENGL
            case GraphicsAPI::OpenGL:
                device = Gl::CreateGLDevice(config, RequireWindow(window, "RHI: the OpenGL backend needs a window (its GL context)"));
                break;
#endif
#if RHI_HAS_WEBGL1
            case GraphicsAPI::WebGL1:
                device = Gl1::CreateGL1Device(config, RequireWindow(window, "RHI: the WebGL1 backend needs a window (its GL context)"));
                break;
#endif
#if RHI_HAS_WEBGPU
            case GraphicsAPI::WebGPU:
                // A window (desktop native) or the page's canvas (browser, exposed through the window object).
                device = Wgpu::CreateWgpuDevice(config, RequireWindow(window, "RHI: the WebGPU backend needs a window (its surface)"));
                break;
#endif
#if RHI_HAS_D3D12
            case GraphicsAPI::D3D12:
                device = Dx12::CreateD3D12Device(config, RequireWindow(window, "RHI: the D3D12 backend needs a window"));
                break;
#endif
#if RHI_HAS_D3D11
            case GraphicsAPI::D3D11:
                device = Dx11::CreateD3D11Device(config, RequireWindow(window, "RHI: the D3D11 backend needs a window"));
                break;
#endif
#if RHI_HAS_SOFTWARE
            case GraphicsAPI::Software:
                // window may be null: a headless CPU device (tests, CI, screenshots). With a window, Present() hands the
                // finished frame to NativeWindow::PresentPixels.
                device = Software::CreateSoftwareDevice(config, window);
                break;
#endif
            default:
                throw Error(ErrorCode::BackendNotBuilt, std::string("RHI backend not available in this build: ") + ToString(api));
        }
        if (config.enableValidation) {
            auto validating = std::make_unique<ValidationDevice>(std::move(device), config.throwOnValidationError);
            validating->SetMessageHandler(config.validationHandler ? config.validationHandler : ValidationDevice::MessageHandler([](const std::string& message) {
                RHI_LOG_ERROR("RHI validation: {}", message);
            }));
            device = std::move(validating);
        }
        return device;
    }
}
