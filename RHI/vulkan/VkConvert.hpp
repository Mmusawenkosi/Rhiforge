// SPDX-License-Identifier: Apache-2.0
#pragma once

// RHI -> Vulkan translation tables (pure functions, no device). Unit-tested against the REAL Vulkan headers by
// tests/VkConvertTests.cpp: a wrong row here is a silent rendering bug.

#include <vulkan/vulkan_raii.hpp>
#include "RHI/Error.hpp"

#include "RHI/Descriptors.hpp"
#include "RHI/Types.hpp"
#include "RHI/vulkan/VkSyncLogic.hpp"

namespace rhi::Vk {
    vk::Format ToVk(Format f);       // Depth32Float -> D32Sfloat; VulkanDevice::ResolveFormat picks a supported depth format
    Format FromVk(vk::Format f);     // Undefined for anything the RHI cannot name

    vk::Format ToVk(VertexFormat f);
    vk::VertexInputRate ToVk(VertexStep s);
    vk::IndexType ToVk(IndexType t);
    vk::PrimitiveTopology ToVk(PrimitiveTopology t);
    vk::CullModeFlags ToVk(CullMode c);
    // Direct: the scene renderer's projection already flips Y for Vulkan, so a world-CCW triangle is CCW on screen
    // and native counter-clockwise means the same thing as on the other backends.
    vk::FrontFace ToVk(FrontFace f);
    vk::CompareOp ToVk(CompareOp op);
    vk::StencilOp ToVk(StencilOp op);
    vk::StencilOpState ToVk(const StencilFaceState& face, uint32_t readMask, uint32_t writeMask, uint32_t reference);
    vk::BlendFactor ToVk(BlendFactor f);
    vk::BlendOp ToVk(BlendOp op);
    vk::AttachmentLoadOp ToVk(LoadOp op);
    vk::AttachmentStoreOp ToVk(StoreOp op);
    vk::Filter ToVk(FilterMode f);
    vk::SamplerMipmapMode ToVkMip(FilterMode f);
    vk::SamplerAddressMode ToVk(AddressMode m);

    vk::ShaderStageFlags ToVk(ShaderStage s);
    vk::ColorComponentFlags ToVk(ColorWriteMask m);
    vk::BufferUsageFlags ToVk(BufferUsage u);
    vk::ImageUsageFlags ToVk(TextureUsage u);
    vk::DescriptorType ToVk(BindingType t, bool dynamicOffset);
    vk::SampleCountFlagBits ToVkSamples(uint32_t samples);

    // abstract barrier values (VkSyncLogic) -> Vulkan
    vk::ImageLayout ToVk(Layout l);
    vk::PipelineStageFlags2 ToVk(Stage s);
    vk::AccessFlags2 ToVk(Access a);

    constexpr bool IsDepthFormatVk(vk::Format f) {
        return f == vk::Format::eD32Sfloat || f == vk::Format::eD32SfloatS8Uint || f == vk::Format::eD24UnormS8Uint || f == vk::Format::eD16Unorm;
    }
    constexpr bool HasStencilVk(vk::Format f) { return f == vk::Format::eD32SfloatS8Uint || f == vk::Format::eD24UnormS8Uint; }

    // Phase 3: the HDR10 surface-format pick (pure, unit-tested in VulkanLogicTests). Requests an
    // HDR10 (ST2084) presentation when the surface offers a suitable format (10-bit UNORM pack32 /
    // 16-bit float) and falls back to the classic SRGB pick otherwise - SwapchainDesc::colorSpace
    // = Hdr10 silently degrades when the display or driver has no HDR. INLINE: header-only, so
    // the no-GPU logic tests can run it without linking the Vulkan backend.
    inline vk::SurfaceFormatKHR PickSwapchainColorFormat(const std::vector<vk::SurfaceFormatKHR>& available, bool requestHdr10,
                                                       vk::Format requested = vk::Format::eUndefined) {
        if (available.empty()) throw rhi::Error(rhi::ErrorCode::SwapchainFailed, "Surface reports no formats");
        if (requestHdr10) {
            for (auto preferred : {vk::Format::eA2B10G10R10UnormPack32, vk::Format::eR16G16B16A16Sfloat}) {
                const auto it = std::ranges::find_if(available, [preferred](const auto& f) {
                    return f.format == preferred && f.colorSpace == vk::ColorSpaceKHR::eHdr10St2084EXT;
                });
                if (it != available.end()) return *it;
            }
            // no HDR10 format on this surface: silently fall back (caps.hdr10Output reflects the
            // INSTANCE capability; the per-surface format list decides for real)
        }
        // SwapchainDesc::preferredFormat. A UNORM request also accepts the other channel order
        // (Android surfaces are usually RGBA only).
        if (requested != vk::Format::eUndefined) {
            auto other = requested;
            if (requested == vk::Format::eB8G8R8A8Unorm) other = vk::Format::eR8G8B8A8Unorm;
            else if (requested == vk::Format::eR8G8B8A8Unorm) other = vk::Format::eB8G8R8A8Unorm;
            for (auto wanted : {requested, other}) {
                const auto it = std::ranges::find_if(available, [wanted](const auto& f) { return f.format == wanted && f.colorSpace == vk::ColorSpaceKHR::eSrgbNonlinear; });
                if (it != available.end()) return *it;
            }
        }
        for (auto preferred : {vk::Format::eB8G8R8A8Srgb, vk::Format::eR8G8B8A8Srgb}) {
            const auto it = std::ranges::find_if(available, [preferred](const auto& f) { return f.format == preferred && f.colorSpace == vk::ColorSpaceKHR::eSrgbNonlinear; });
            if (it != available.end()) return *it;
        }
        return available[0];
    }
}
