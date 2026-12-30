// SPDX-License-Identifier: Apache-2.0
#include "WebGPUGpuInfo.hpp"

#include <string>
#include <utility>

namespace rhi::WebGPU {
    namespace {
        std::string FromView(WGPUStringView value) {
            if (!value.data) return {};
            return value.length == WGPU_STRLEN ? std::string(value.data) : std::string(value.data, value.length);
        }

        const char* AdapterTypeName(WGPUAdapterType type) {
            switch (type) {
                case WGPUAdapterType_DiscreteGPU: return "Discrete GPU";
                case WGPUAdapterType_IntegratedGPU: return "Integrated GPU";
                case WGPUAdapterType_CPU: return "CPU";
                default: return "Unknown";
            }
        }
    }

    GpuInfo BuildGpuInfo(WGPUAdapter adapter, WGPUTextureFormat surfaceFormat, WGPUPresentMode presentMode) {
        GpuInfo info;
        info.api = GraphicsAPI::WebGPU;
#if defined(__EMSCRIPTEN__)
        info.apiVersion = "WebGPU (browser)";
#else
        info.apiVersion = "WebGPU (Dawn)";
#endif

        WGPUAdapterInfo adapterInfo = {};
        if (wgpuAdapterGetInfo(adapter, &adapterInfo) == WGPUStatus_Success) {
            info.vendor = FromView(adapterInfo.vendor);
            info.driver = FromView(adapterInfo.architecture);
            info.deviceName = FromView(adapterInfo.device);
            if (info.deviceName.empty()) info.deviceName = FromView(adapterInfo.description);
            info.deviceType = AdapterTypeName(adapterInfo.adapterType);
            wgpuAdapterInfoFreeMembers(adapterInfo);
        }
        if (info.deviceName.empty()) info.deviceName = "(the browser does not expose the GPU name)";

        WGPULimits limits = {};
        if (wgpuAdapterGetLimits(adapter, &limits) == WGPUStatus_Success) {
            GpuPropertyGroup group;
            group.title = "Limits";
            auto add = [&](const char* key, uint64_t value) { group.items.emplace_back(key, std::to_string(value)); };
            add("maxTextureDimension2D", limits.maxTextureDimension2D);
            add("maxBindGroups", limits.maxBindGroups);
            add("maxVertexBuffers", limits.maxVertexBuffers);
            add("maxVertexAttributes", limits.maxVertexAttributes);
            add("maxColorAttachments", limits.maxColorAttachments);
            add("maxUniformBufferBindingSize", limits.maxUniformBufferBindingSize);
            add("maxBufferSize", limits.maxBufferSize);
            add("maxSamplersPerShaderStage", limits.maxSamplersPerShaderStage);
            info.propertyGroups.push_back(std::move(group));
        }

        GpuPropertyGroup surface;
        surface.title = "Canvas";
        surface.items.emplace_back("format", surfaceFormat == WGPUTextureFormat_BGRA8Unorm ? "BGRA8Unorm" : surfaceFormat == WGPUTextureFormat_RGBA8Unorm ? "RGBA8Unorm" : "other");
        const char* presentModeName = presentMode == WGPUPresentMode_Immediate ? "Immediate" :
            presentMode == WGPUPresentMode_FifoRelaxed ? "FifoRelaxed" : "Fifo";
        surface.items.emplace_back("present mode", presentModeName);
        surface.items.emplace_back("depth format", "Depth32Float");
        info.propertyGroups.push_back(std::move(surface));

        GpuFeatureGroup optional;
        optional.title = "Optional WebGPU features";
        auto feature = [&](const char* name, WGPUFeatureName value) {
            optional.features.push_back({name, wgpuAdapterHasFeature(adapter, value) != 0, false});
        };
        feature("depth-clip-control", WGPUFeatureName_DepthClipControl);
        feature("depth32float-stencil8", WGPUFeatureName_Depth32FloatStencil8);
        feature("texture-compression-bc", WGPUFeatureName_TextureCompressionBC);
        feature("texture-compression-etc2", WGPUFeatureName_TextureCompressionETC2);
        feature("texture-compression-astc", WGPUFeatureName_TextureCompressionASTC);
        feature("timestamp-query", WGPUFeatureName_TimestampQuery);
        feature("indirect-first-instance", WGPUFeatureName_IndirectFirstInstance);
        feature("shader-f16", WGPUFeatureName_ShaderF16);
        feature("rg11b10ufloat-renderable", WGPUFeatureName_RG11B10UfloatRenderable);
        feature("bgra8unorm-storage", WGPUFeatureName_BGRA8UnormStorage);
        feature("float32-filterable", WGPUFeatureName_Float32Filterable);
        info.featureGroups.push_back(std::move(optional));
        return info;
    }
}