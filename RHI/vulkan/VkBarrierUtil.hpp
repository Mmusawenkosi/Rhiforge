// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <span>
#include <vector>

#include "RHI/vulkan/VkConvert.hpp"
#include "RHI/vulkan/VkSyncLogic.hpp"

namespace rhi::Vk {
    // One sync2 image barrier for `from` -> `to` on a mip range, built from the (unit-tested) abstract rules.
    // Same structures the legacy renderer's TransitionImageLayout uses.
    inline vk::ImageMemoryBarrier2 MakeImageBarrier2(vk::Image image, vk::ImageAspectFlags aspect, uint32_t baseMip, uint32_t mipCount, Usage from, Usage to) {
        const Barrier b = MakeBarrier(from, to);
        vk::ImageMemoryBarrier2 barrier{};
        barrier.srcStageMask = ToVk(b.srcStage);
        barrier.srcAccessMask = ToVk(b.srcAccess);
        barrier.dstStageMask = ToVk(b.dstStage);
        barrier.dstAccessMask = ToVk(b.dstAccess);
        // A depth resolve reads and writes its depth images as COLOUR attachment accesses (Vulkan rule),
        // so every depth-attachment side of a barrier covers that stage too.
        const vk::AccessFlags2 resolveAccess = vk::AccessFlagBits2::eColorAttachmentRead | vk::AccessFlagBits2::eColorAttachmentWrite;
        if (from == Usage::DepthAttachment) {
            barrier.srcStageMask |= vk::PipelineStageFlagBits2::eColorAttachmentOutput;
            barrier.srcAccessMask |= vk::AccessFlagBits2::eColorAttachmentWrite;
        }
        if (to == Usage::DepthAttachment) {
            barrier.dstStageMask |= vk::PipelineStageFlagBits2::eColorAttachmentOutput;
            barrier.dstAccessMask |= resolveAccess;
        }
        barrier.oldLayout = ToVk(b.oldLayout);
        barrier.newLayout = ToVk(b.newLayout);
        barrier.srcQueueFamilyIndex = vk::QueueFamilyIgnored;
        barrier.dstQueueFamilyIndex = vk::QueueFamilyIgnored;
        barrier.image = image;
        barrier.subresourceRange = vk::ImageSubresourceRange{aspect, baseMip, mipCount, 0, 1};
        return barrier;
    }

    // Phase 0: per-subresource windows — a barrier addressing [baseMip..baseMip+mipCount) x
    // [baseLayer..baseLayer+layerCount), which is how the subresource state tracker sees the world.
    inline vk::ImageMemoryBarrier2 MakeImageBarrier2Range(vk::Image image, vk::ImageAspectFlags aspect,
                                                          uint32_t baseMip, uint32_t mipCount,
                                                          uint32_t baseLayer, uint32_t layerCount,
                                                          Usage from, Usage to) {
        vk::ImageMemoryBarrier2 barrier = MakeImageBarrier2(image, aspect, baseMip, mipCount, from, to);
        barrier.subresourceRange = vk::ImageSubresourceRange{aspect, baseMip, mipCount, baseLayer, layerCount};
        return barrier;
    }

    // Phase 0: queue-family ownership transfer release/acquire halves. The RELEASE barrier is
    // recorded on the source queue's command buffer (it ends the old usage, src family -> dst
    // family), the ACQUIRE barrier on the destination queue's (it begins the new usage). The
    // pair replaces QueueFamilyIgnored on both sides. `layout` changes ride the same barriers.
    inline vk::ImageMemoryBarrier2 MakeOwnershipBarrier(vk::Image image, vk::ImageAspectFlags aspect,
                                                        uint32_t baseMip, uint32_t mipCount,
                                                        Usage from, Usage to,
                                                        const QueueFamilyPair& families) {
        vk::ImageMemoryBarrier2 barrier = MakeImageBarrier2(image, aspect, baseMip, mipCount, from, to);
        barrier.srcQueueFamilyIndex = families.src;
        barrier.dstQueueFamilyIndex = families.dst;
        return barrier;
    }

    // ---- RHI-V3: the sync2 -> legacy 1.0 conversion --------------------------------------------------
    // The render-pass tier has no Synchronization2: the same tracked state emits the legacy
    // vkCmdPipelineBarrier structs instead of vkCmdPipelineBarrier2. Everything recorded is a
    // sync2-shaped struct (the producers above stay untouched); these helpers convert at the
    // emission point only.
    inline vk::PipelineStageFlags Stage2ToLegacy(vk::PipelineStageFlags2 stages) {
        // Every stage the RHI records exists in the 1.0 flag set; the bits share their values
        // ( VkPipelineStageFlags2 is uint64, VkPipelineStageFlags uint32 — all fit ).
        return vk::PipelineStageFlags(static_cast<uint32_t>(static_cast<VkPipelineStageFlags2>(stages)));
    }
    inline vk::AccessFlags Access2ToLegacy(vk::AccessFlags2 access) {
        // Same-value overlap with the 1.0 access bits (eShaderRead == SHADER_READ etc.).
        return vk::AccessFlags(static_cast<uint32_t>(static_cast<VkAccessFlags2>(access)));
    }
    inline vk::ImageMemoryBarrier ToLegacyImage(const vk::ImageMemoryBarrier2& b) {
        vk::ImageMemoryBarrier out{};
        out.oldLayout = b.oldLayout;
        out.newLayout = b.newLayout;
        out.srcQueueFamilyIndex = b.srcQueueFamilyIndex;
        out.dstQueueFamilyIndex = b.dstQueueFamilyIndex;
        out.image = b.image;
        out.subresourceRange = b.subresourceRange;
        out.srcAccessMask = Access2ToLegacy(b.srcAccessMask);
        out.dstAccessMask = Access2ToLegacy(b.dstAccessMask);
        return out;
    }
    inline vk::BufferMemoryBarrier ToLegacyBuffer(const vk::BufferMemoryBarrier2& b) {
        vk::BufferMemoryBarrier out{};
        out.srcQueueFamilyIndex = b.srcQueueFamilyIndex;
        out.dstQueueFamilyIndex = b.dstQueueFamilyIndex;
        out.buffer = b.buffer;
        out.offset = b.offset;
        out.size = b.size;
        out.srcAccessMask = Access2ToLegacy(b.srcAccessMask);
        out.dstAccessMask = Access2ToLegacy(b.dstAccessMask);
        return out;
    }
    inline vk::MemoryBarrier ToLegacyMemory(const vk::MemoryBarrier2& b) {
        vk::MemoryBarrier out{};
        out.srcAccessMask = Access2ToLegacy(b.srcAccessMask);
        out.dstAccessMask = Access2ToLegacy(b.dstAccessMask);
        return out;
    }
    // The legacy call carries ONE (srcStage, dstStage) pair for the whole batch: OR them.
    inline void StageRangeOf(std::span<const vk::ImageMemoryBarrier2> images,
                             std::span<const vk::BufferMemoryBarrier2> buffers,
                             vk::PipelineStageFlags2& src, vk::PipelineStageFlags2& dst) {
        src = dst = vk::PipelineStageFlags2{};
        for (const vk::ImageMemoryBarrier2& b : images) { src |= b.srcStageMask; dst |= b.dstStageMask; }
        for (const vk::BufferMemoryBarrier2& b : buffers) { src |= b.srcStageMask; dst |= b.dstStageMask; }
        if (!src) src = vk::PipelineStageFlagBits2::eTopOfPipe;
        if (!dst) dst = vk::PipelineStageFlagBits2::eBottomOfPipe;
    }

    // ---- Phase 0: real buffer barriers --------------------------------------------------------------------------
    // vk::BufferMemoryBarrier2 from the (unit-tested) BufferState rules. `size` 0 = whole buffer
    // (VK_WHOLE_SIZE), matching the RHI's offset/size conventions.
    inline vk::BufferMemoryBarrier2 MakeBufferBarrier2(vk::Buffer buffer, BufferState from, BufferState to,
                                                       vk::DeviceSize offset = 0, vk::DeviceSize size = 0) {
        const Barrier b = MakeBufferBarrier(from, to);
        vk::BufferMemoryBarrier2 barrier{};
        barrier.srcStageMask = ToVk(b.srcStage);
        barrier.srcAccessMask = ToVk(b.srcAccess);
        barrier.dstStageMask = ToVk(b.dstStage);
        barrier.dstAccessMask = ToVk(b.dstAccess);
        barrier.srcQueueFamilyIndex = vk::QueueFamilyIgnored;
        barrier.dstQueueFamilyIndex = vk::QueueFamilyIgnored;
        barrier.buffer = buffer;
        barrier.offset = offset;
        barrier.size = size ? size : VK_WHOLE_SIZE;
        return barrier;
    }

    // Every Cmd* helper takes `sync2` after the command buffer (default true — the Synchronization2
    // path). On the render-pass tier (RHI-V3) the same batch converts to the legacy 1.0 structs and
    // goes out as one vkCmdPipelineBarrier.
    inline void CmdBufferBarrier(const vk::raii::CommandBuffer& cb, bool sync2, vk::Buffer buffer,
                                 BufferState from, BufferState to,
                                 vk::DeviceSize offset = 0, vk::DeviceSize size = 0) {
        if (!NeedsBufferBarrier(from, to)) return;
        const vk::BufferMemoryBarrier2 barrier = MakeBufferBarrier2(buffer, from, to, offset, size);
        if (sync2) {
            vk::DependencyInfo dependencyInfo{};
            dependencyInfo.bufferMemoryBarrierCount = 1;
            dependencyInfo.pBufferMemoryBarriers = &barrier;
            cb.pipelineBarrier2(dependencyInfo);
        } else {
            vk::PipelineStageFlags2 src2, dst2;
            StageRangeOf({}, std::span<const vk::BufferMemoryBarrier2>(&barrier, 1), src2, dst2);
            const vk::BufferMemoryBarrier legacy = ToLegacyBuffer(barrier);
            cb.pipelineBarrier(Stage2ToLegacy(src2), Stage2ToLegacy(dst2), {},
                vk::ArrayProxy<const vk::MemoryBarrier>(0, nullptr),
                vk::ArrayProxy<const vk::BufferMemoryBarrier>(1, &legacy),
                vk::ArrayProxy<const vk::ImageMemoryBarrier>(0, nullptr));
        }
    }

    // Both kinds in one DependencyInfo (the command list batches image + buffer barriers of a
    // transition together — one pipelineBarrier2 call, one driver round trip).
    inline void CmdAllBarriers(const vk::raii::CommandBuffer& cb, bool sync2,
                               std::span<const vk::ImageMemoryBarrier2> images,
                               std::span<const vk::BufferMemoryBarrier2> buffers) {
        if (images.empty() && buffers.empty()) return;
        if (!sync2) {
            vk::PipelineStageFlags2 src2, dst2;
            StageRangeOf(images, buffers, src2, dst2);
            std::vector<vk::ImageMemoryBarrier> legacyImages;
            legacyImages.reserve(images.size());
            for (const vk::ImageMemoryBarrier2& b : images) legacyImages.push_back(ToLegacyImage(b));
            std::vector<vk::BufferMemoryBarrier> legacyBuffers;
            legacyBuffers.reserve(buffers.size());
            for (const vk::BufferMemoryBarrier2& b : buffers) legacyBuffers.push_back(ToLegacyBuffer(b));
            cb.pipelineBarrier(Stage2ToLegacy(src2), Stage2ToLegacy(dst2), {},
                vk::ArrayProxy<const vk::MemoryBarrier>(0, nullptr),
                vk::ArrayProxy<const vk::BufferMemoryBarrier>(static_cast<uint32_t>(legacyBuffers.size()), legacyBuffers.data()),
                vk::ArrayProxy<const vk::ImageMemoryBarrier>(static_cast<uint32_t>(legacyImages.size()), legacyImages.data()));
            return;
        }
        vk::DependencyInfo dependencyInfo{};
        dependencyInfo.imageMemoryBarrierCount = static_cast<uint32_t>(images.size());
        dependencyInfo.pImageMemoryBarriers = images.data();
        dependencyInfo.bufferMemoryBarrierCount = static_cast<uint32_t>(buffers.size());
        dependencyInfo.pBufferMemoryBarriers = buffers.data();
        cb.pipelineBarrier2(dependencyInfo);
    }

    inline void CmdBarriers(const vk::raii::CommandBuffer& cb, bool sync2, std::span<const vk::ImageMemoryBarrier2> barriers) {
        if (barriers.empty()) return;
        if (!sync2) {
            CmdAllBarriers(cb, false, barriers, {});
            return;
        }
        vk::DependencyInfo dependencyInfo{};
        dependencyInfo.imageMemoryBarrierCount = static_cast<uint32_t>(barriers.size());
        dependencyInfo.pImageMemoryBarriers = barriers.data();
        cb.pipelineBarrier2(dependencyInfo);
    }

    // Phase 5: read-only -> same read-only needs no barrier (VkSyncLogic::NeedsBarrier); the
    // tracked state makes those redundant transitions vanish instead of being re-issued.
    inline bool CmdImageBarrier(const vk::raii::CommandBuffer& cb, bool sync2, vk::Image image, vk::ImageAspectFlags aspect, uint32_t baseMip, uint32_t mipCount, Usage from, Usage to) {
        if (!NeedsBarrier(from, to)) return false;
        const vk::ImageMemoryBarrier2 barrier = MakeImageBarrier2(image, aspect, baseMip, mipCount, from, to);
        CmdBarriers(cb, sync2, std::span<const vk::ImageMemoryBarrier2>(&barrier, 1));
        return true;
    }

    // Phase 0: the per-subresource flavor — the state tracker hands us a window, this emits
    // exactly that window's barrier (no whole-image coercion).
    inline bool CmdImageBarrierRange(const vk::raii::CommandBuffer& cb, bool sync2, vk::Image image, vk::ImageAspectFlags aspect,
                                     uint32_t baseMip, uint32_t mipCount, uint32_t baseLayer, uint32_t layerCount,
                                     Usage from, Usage to) {
        if (!NeedsBarrier(from, to)) return false;
        const vk::ImageMemoryBarrier2 barrier = MakeImageBarrier2Range(image, aspect, baseMip, mipCount, baseLayer, layerCount, from, to);
        CmdBarriers(cb, sync2, std::span<const vk::ImageMemoryBarrier2>(&barrier, 1));
        return true;
    }
}
