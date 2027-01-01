// SPDX-License-Identifier: Apache-2.0
#include "RHI/vulkan/VulkanCommandList.hpp"

#include <algorithm>
#include <atomic>

#include "RHI/vulkan/VkBarrierUtil.hpp"
#include "RHI/vulkan/VkConvert.hpp"
#include "RHI/Log.hpp"

namespace rhi::Vk {
    VulkanCommandList::~VulkanCommandList() {
        if (m_cb && m_inPass) EndOpenPass(); // tier-appropriate end (endRendering / endRenderPass)
        // an unfinished command buffer is simply freed (vk::raii)
    }

    const vk::raii::CommandBuffer& VulkanCommandList::Cb() {
        if (!m_cb) {
            vk::CommandBufferAllocateInfo allocInfo{};
            // async-compute lists allocate from the compute family's pool (family-compatible pools are mandatory).
            allocInfo.commandPool = *(m_queue == QueueType::AsyncCompute && m_dev.Context().HasComputeQueue()
                                          ? m_dev.Context().GetComputePool()
                                          : m_dev.Context().GetCommandPool());
            allocInfo.level = vk::CommandBufferLevel::ePrimary;
            allocInfo.commandBufferCount = 1;
            vk::raii::CommandBuffers buffers(m_dev.Context().GetDevice(), allocInfo);
            m_cb.emplace(std::move(buffers.front()));
            vk::CommandBufferBeginInfo beginInfo{};
            beginInfo.flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit;
            m_cb->begin(beginInfo);
        }
        return *m_cb;
    }

    // A global memory barrier, e.g. after a Dispatch (its shader writes must be visible to
    // everything that follows) — same shape as the one CopyBuffer emits. On the render-pass
    // tier the same domain goes out as the legacy 1.0 vkCmdPipelineBarrier.
    static void CmdMemoryBarrier(const vk::raii::CommandBuffer& cb, bool sync2, vk::PipelineStageFlags2 srcStage,
                                 vk::AccessFlags2 srcAccess, vk::PipelineStageFlags2 dstStage, vk::AccessFlags2 dstAccess) {
        vk::MemoryBarrier2 barrier{};
        barrier.srcStageMask = srcStage;
        barrier.srcAccessMask = srcAccess;
        barrier.dstStageMask = dstStage;
        barrier.dstAccessMask = dstAccess;
        if (!sync2) {
            const vk::MemoryBarrier legacy = ToLegacyMemory(barrier);
            const vk::PipelineStageFlags2 src2 = srcStage ? srcStage : vk::PipelineStageFlagBits2::eTopOfPipe;
            const vk::PipelineStageFlags2 dst2 = dstStage ? dstStage : vk::PipelineStageFlagBits2::eBottomOfPipe;
            cb.pipelineBarrier(Stage2ToLegacy(src2), Stage2ToLegacy(dst2), {},
                vk::ArrayProxy<const vk::MemoryBarrier>(1, &legacy),
                vk::ArrayProxy<const vk::BufferMemoryBarrier>(0, nullptr),
                vk::ArrayProxy<const vk::ImageMemoryBarrier>(0, nullptr));
            return;
        }
        vk::DependencyInfo dependencyInfo{};
        dependencyInfo.memoryBarrierCount = 1;
        dependencyInfo.pMemoryBarriers = &barrier;
        cb.pipelineBarrier2(dependencyInfo);
    }

    // per-subresource + buffer barrier emission
    // Windowed image transition. Whole-image windows keep the legacy single-barrier fast path;
    // windowed ones (one mip, one cascade layer) emit exactly the touched window's barrier from
    // the tracked per-subresource state, leaving the rest of the image's layouts alone.
    void VulkanCommandList::TransitionWindow(VulkanDevice::TextureRec& t, const SubresourceRange& window, Usage to) {
        const bool wholeWindow = window.baseMip == 0 && window.baseLayer == 0
            && window.mipCount >= t.desc.mipLevels && window.layerCount >= t.subresources.LayerCount();
        if (wholeWindow && t.subresources.Uniform()) {
            CmdImageBarrier(Cb(), m_sync2, t.image, t.aspect, 0, t.desc.mipLevels, t.state, to); // no-op when NeedsBarrier says so
            t.state = to;
            t.subresources.ForceUniform(to);
            return;
        }
        // The window's (mixed) current state: one barrier over the window from the DOMINANT
        // tracked state; cells in other states inside the window are write-targets of this
        // transition anyway (their old layout is subsumed by the write, e.g. blit dst).
        Usage from = t.subresources.Uniform() ? t.state : t.subresources.Get(window.baseMip, window.baseLayer);
        CmdImageBarrierRange(Cb(), m_sync2, t.image, t.aspect, window.baseMip, window.mipCount, window.baseLayer, window.layerCount, from, to);
        t.subresources.Set(window, to);
        if (t.subresources.Uniform()) t.state = t.subresources.UniformValue(); // collapsed back
    }

    // Buffer state tracking + real buffer barrier: the last use of the buffer (per list) vs the
    // next use, a vk::BufferMemoryBarrier2 (scope-exact, not a global memory barrier).
    void VulkanCommandList::TransitionBuffer(VulkanDevice::BufferRec& b, BufferState to, vk::DeviceSize offset, vk::DeviceSize size) {
        // keyed by the raw Vulkan handle bits (unique per allocation, stable while the buffer lives)
        const uint64_t key = reinterpret_cast<uint64_t>(static_cast<VkBuffer>(b.buffer));
        const auto it = m_bufferStates.find(static_cast<uint32_t>(key));
        const BufferState from = it != m_bufferStates.end() ? it->second : BufferState::None;
        CmdBufferBarrier(Cb(), m_sync2, b.buffer, from, to, offset, size);
        m_bufferStates[static_cast<uint32_t>(key)] = to;
    }

    // render pass
    void VulkanCommandList::BeginRenderPass(const RenderPassDesc& d) {
        if (m_inPass) { RHI_LOG_ERROR("Vulkan RHI: BeginRenderPass inside a render pass"); return; }
        if (m_inCompute) { RHI_LOG_ERROR("Vulkan RHI: BeginRenderPass inside a compute pass"); return; }

        // Dynamic rendering is the primary path; the render-pass tier (a device without
        // dynamic rendering in any spelling — core 1.3 or the KHR extension) records a
        // traditional VkRenderPass + VkFramebuffer instead.
        if (!m_dev.DynamicRendering()) {
            LegacyBeginRenderPass(d);
            return;
        }

        std::vector<vk::ImageMemoryBarrier2> barriers;
        std::array<vk::RenderingAttachmentInfo, kMaxColorAttachments> colors{};
        vk::RenderingAttachmentInfo depthInfo{};
        bool hasDepth = false;
        vk::RenderingAttachmentInfo stencilInfo{}; // stencil-capable depth formats attach the same view here too
        bool hasStencilAttachment = false;
        uint32_t width = 0, height = 0;
        m_passAttachments.clear(); // per pass: the attachments EndRenderPass may move to ShaderRead

        for (uint32_t i = 0; i < d.colorCount && i < kMaxColorAttachments; ++i) {
            VulkanDevice::TextureRec* t = m_dev.GetTexture(d.colors[i].target);
            if (!t || !t->view) { RHI_LOG_ERROR("Vulkan RHI: colour attachment {} is not a renderable texture", i); return; }
            width = t->desc.width;
            height = t->desc.height;
            // Clear / DontCare discard the old contents, so the old layout may be Undefined; Load keeps the tracked one.
            // The barrier is ALWAYS emitted: frame N+1 must wait for frame N's writes to the same image.
            const Usage from = d.colors[i].load == LoadOp::Load ? t->state : Usage::Undefined;
            barriers.push_back(MakeImageBarrier2(t->image, t->aspect, 0, t->desc.mipLevels, from, Usage::ColorAttachment));
            t->state = Usage::ColorAttachment;
            if (t->presentable) {
                m_touchesPresentable = true;
                if (std::find(m_presentables.begin(), m_presentables.end(), d.colors[i].target) == m_presentables.end()) m_presentables.push_back(d.colors[i].target);
            }
            if (HasFlag(t->desc.usage, TextureUsage::Sampled)) m_passAttachments.push_back(d.colors[i].target); // e.g. the scene target the post pass presents
            colors[i].imageView = t->view;
            colors[i].imageLayout = vk::ImageLayout::eColorAttachmentOptimal;
            colors[i].loadOp = ToVk(d.colors[i].load);
            colors[i].storeOp = ToVk(d.colors[i].store);
            const auto& c = d.colors[i].clear; // already in the target's own encoding (the renderer linearised sRGB for sRGB targets)
            colors[i].clearValue = vk::ClearValue{vk::ClearColorValue{std::array<float, 4>{c[0], c[1], c[2], c[3]}}};
            // MSAA resolve: Vulkan resolves at the end of the dynamic render pass. The resolve
            // image is transitioned to the attachment layout here and tracked like a written target.
            if (d.colors[i].resolveTarget) {
                VulkanDevice::TextureRec* r = m_dev.GetTexture(d.colors[i].resolveTarget);
                if (r && r->view) {
                    barriers.push_back(MakeImageBarrier2(r->image, r->aspect, 0, r->desc.mipLevels, Usage::Undefined, Usage::ColorAttachment));
                    r->state = Usage::ColorAttachment;
                    if (HasFlag(r->desc.usage, TextureUsage::Sampled)) m_passAttachments.push_back(d.colors[i].resolveTarget);
                    colors[i].resolveMode = vk::ResolveModeFlagBits::eAverage;
                    colors[i].resolveImageView = r->view;
                    colors[i].resolveImageLayout = vk::ImageLayout::eColorAttachmentOptimal;
                }
            }
        }
        if (d.depth.target) {
            VulkanDevice::TextureRec* t = m_dev.GetTexture(d.depth.target);
            if (!t || !t->view) { RHI_LOG_ERROR("Vulkan RHI: the depth attachment is not a renderable texture"); return; }
            // baseLayer > 0 renders into that LAYER of a D2Array depth target
            // (cascade i of the shadow map) through its per-layer view.
            if (d.depth.baseLayer > 0) {
                if (t->desc.dimension != TextureViewDimension::D2Array || d.depth.baseLayer >= t->desc.arrayLayers) {
                    RHI_LOG_ERROR("Vulkan RHI: the depth pass addresses layer {} of a non-layered depth target", d.depth.baseLayer);
                    return;
                }
            }
            if (width == 0) { width = t->desc.width; height = t->desc.height; }
            const Usage from = d.depth.load == LoadOp::Load ? t->state : Usage::Undefined;
            barriers.push_back(MakeImageBarrier2(t->image, t->aspect, 0, t->desc.mipLevels, from, Usage::DepthAttachment));
            t->state = Usage::DepthAttachment;
            if (HasFlag(t->desc.usage, TextureUsage::Sampled)) m_passAttachments.push_back(d.depth.target); // e.g. the shadow map the lit pass samples
            depthInfo.imageView = d.depth.baseLayer > 0 ? m_dev.LayerDepthView(d.depth.target, d.depth.baseLayer) : t->view;
            depthInfo.imageLayout = vk::ImageLayout::eDepthStencilAttachmentOptimal;
            depthInfo.loadOp = ToVk(d.depth.load);
            depthInfo.storeOp = ToVk(d.depth.store);
            depthInfo.clearValue = vk::ClearValue{vk::ClearDepthStencilValue{d.depth.clearDepth, d.depth.clearStencil}};
            hasDepth = true;
            // Depth resolve (caps.depthResolve): sample-zero is the universally supported mode
            // (average needs a filterable depth format; eMin/eMax are their own feature bits).
            if (d.depth.resolveTarget) {
                VulkanDevice::TextureRec* r = m_dev.GetTexture(d.depth.resolveTarget);
                if (r && r->view) {
                    barriers.push_back(MakeImageBarrier2(r->image, r->aspect, 0, r->desc.mipLevels, Usage::Undefined, Usage::DepthAttachment));
                    r->state = Usage::DepthAttachment;
                    if (HasFlag(r->desc.usage, TextureUsage::Sampled)) m_passAttachments.push_back(d.depth.resolveTarget);
                    depthInfo.resolveMode = vk::ResolveModeFlagBits::eSampleZero;
                    depthInfo.resolveImageView = r->view;
                    depthInfo.resolveImageLayout = vk::ImageLayout::eDepthStencilAttachmentOptimal;
                }
            }
            // stencil formats: the same view (depth + stencil aspects) is the stencil attachment
            if (HasStencilVk(t->format)) {
                stencilInfo = depthInfo; // same view, same load/store/clear
                hasStencilAttachment = true;
            }
        }

        const vk::raii::CommandBuffer& cb = Cb();
        m_dev.m_barriersEmitted += static_cast<uint32_t>(barriers.size()); // Overlay counter
        CmdBarriers(cb, m_sync2, barriers);

        vk::RenderingInfo renderingInfo{};
        renderingInfo.renderArea = vk::Rect2D{vk::Offset2D{0, 0}, vk::Extent2D{width, height}};
        renderingInfo.layerCount = 1;
        renderingInfo.colorAttachmentCount = d.colorCount;
        renderingInfo.pColorAttachments = colors.data();
        renderingInfo.pDepthAttachment = hasDepth ? &depthInfo : nullptr;
        renderingInfo.pStencilAttachment = hasStencilAttachment ? &stencilInfo : nullptr;
        cb.beginRendering(renderingInfo);
        m_inPass = true;

        // RHI contract (CommandList.hpp): a pass starts with a full-target viewport + scissor.
        SetViewport({0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f});
        SetScissor({0, 0, width, height});

        m_layout = vk::PipelineLayout{}; // state is per pass, as in WebGPU
        m_layoutSetCount = 0;
        for (BoundGroup& g : m_groups) g = {};
    }

    // The render-pass tier (traditional VkRenderPass + VkFramebuffer)
    // Same attachment handling and tracked barriers as the dynamic path; the pass itself is a
    // cached VkRenderPass + VkFramebuffer (VulkanDevice owns both caches). Colour MSAA resolves
    // ride POST-PASS blits: subpass resolve attachments would need pipelines created with the
    // same resolve structure (a compatibility the desc does not know about at creation time),
    // while vkCmdBlitImage resolves multisample -> single sample in core 1.0. Depth resolve has
    // no such road (caps.depthResolve is false on this tier), so a request logs and is skipped.
    void VulkanCommandList::LegacyBeginRenderPass(const RenderPassDesc& d) {
        VulkanDevice::RenderPassKey key{};
        std::vector<vk::ClearValue> clears;
        std::array<VkImageView, kMaxColorAttachments + 1> views{};
        uint32_t width = 0, height = 0;
        m_passAttachments.clear();
        m_legacyResolves.clear();
        vk::SampleCountFlagBits samples = vk::SampleCountFlagBits::e1;

        for (uint32_t i = 0; i < d.colorCount && i < kMaxColorAttachments; ++i) {
            VulkanDevice::TextureRec* t = m_dev.GetTexture(d.colors[i].target);
            if (!t || !t->view) { RHI_LOG_ERROR("Vulkan RHI: colour attachment {} is not a renderable texture", i); return; }
            width = t->desc.width;
            height = t->desc.height;
            const Usage from = d.colors[i].load == LoadOp::Load ? t->state : Usage::Undefined;
            CmdImageBarrier(Cb(), m_sync2, t->image, t->aspect, 0, t->desc.mipLevels, from, Usage::ColorAttachment);
            t->state = Usage::ColorAttachment;
            if (t->presentable) {
                m_touchesPresentable = true;
                if (std::find(m_presentables.begin(), m_presentables.end(), d.colors[i].target) == m_presentables.end()) m_presentables.push_back(d.colors[i].target);
            }
            if (HasFlag(t->desc.usage, TextureUsage::Sampled)) m_passAttachments.push_back(d.colors[i].target);
            key.color[i] = static_cast<VkFormat>(t->format);
            key.colorLoad[i] = static_cast<uint8_t>(ToVk(d.colors[i].load));
            key.colorStore[i] = static_cast<uint8_t>(ToVk(d.colors[i].store));
            views[i] = static_cast<VkImageView>(t->view);
            clears.push_back(vk::ClearValue{vk::ClearColorValue{std::array<float, 4>{d.colors[i].clear[0], d.colors[i].clear[1], d.colors[i].clear[2], d.colors[i].clear[3]}}});
            if (t->desc.samples > 1) samples = ToVkSamples(t->desc.samples); // targets agree; take whatever an MSAA target needs
            // Colour MSAA resolve: queued as a post-pass blit (see the comment above).
            if (d.colors[i].resolveTarget) {
                VulkanDevice::TextureRec* r = m_dev.GetTexture(d.colors[i].resolveTarget);
                if (r && r->view && t->desc.samples > 1 && r->desc.samples == 1) {
                    m_legacyResolves.push_back({d.colors[i].target, d.colors[i].resolveTarget});
                    if (HasFlag(r->desc.usage, TextureUsage::Sampled)) m_passAttachments.push_back(d.colors[i].resolveTarget);
                }
            }
        }
        key.colorCount = std::min<uint32_t>(d.colorCount, kMaxColorAttachments);
        key.samples = std::max(1u, static_cast<uint32_t>(vk::SampleCountFlagBits(samples)));

        vk::ImageView depthView = nullptr;
        if (d.depth.target) {
            VulkanDevice::TextureRec* t = m_dev.GetTexture(d.depth.target);
            if (!t || !t->view) { RHI_LOG_ERROR("Vulkan RHI: the depth attachment is not a renderable texture"); return; }
            if (d.depth.baseLayer > 0) {
                if (t->desc.dimension != TextureViewDimension::D2Array || d.depth.baseLayer >= t->desc.arrayLayers) {
                    RHI_LOG_ERROR("Vulkan RHI: the depth pass addresses layer {} of a non-layered depth target", d.depth.baseLayer);
                    return;
                }
            }
            if (width == 0) { width = t->desc.width; height = t->desc.height; }
            const Usage from = d.depth.load == LoadOp::Load ? t->state : Usage::Undefined;
            CmdImageBarrier(Cb(), m_sync2, t->image, t->aspect, 0, t->desc.mipLevels, from, Usage::DepthAttachment);
            t->state = Usage::DepthAttachment;
            if (HasFlag(t->desc.usage, TextureUsage::Sampled)) m_passAttachments.push_back(d.depth.target);
            key.depth = static_cast<VkFormat>(t->format);
            key.depthLoad = static_cast<uint8_t>(ToVk(d.depth.load));
            key.depthStore = static_cast<uint8_t>(ToVk(d.depth.store));
            key.hasStencil = HasStencilVk(t->format);
            depthView = d.depth.baseLayer > 0 ? m_dev.LayerDepthView(d.depth.target, d.depth.baseLayer) : t->view;
            views[key.colorCount] = static_cast<VkImageView>(depthView);
            clears.push_back(vk::ClearValue{vk::ClearDepthStencilValue{d.depth.clearDepth, d.depth.clearStencil}});
            if (d.depth.resolveTarget) {
                // No subpass depth resolve on this tier (caps.depthResolve says so): skip and say so once.
                static std::atomic<bool> warned{false};
                if (!warned.exchange(true)) RHI_LOG_WARN("Vulkan render-pass tier: depth resolve is not supported - pass without it (caps.depthResolve = false)");
            }
        }
        if (width == 0) { RHI_LOG_ERROR("Vulkan RHI: BeginRenderPass with no attachments"); return; }

        vk::RenderPass pass = m_dev.GetRenderPassFor(key);
        VulkanDevice::FramebufferKey fbKey{};
        fbKey.pass = static_cast<VkRenderPass>(pass);
        for (uint32_t i = 0; i <= key.colorCount; ++i) fbKey.views[i] = views[i];
        fbKey.viewCount = key.colorCount + (key.depth != VK_FORMAT_UNDEFINED ? 1u : 0u);
        fbKey.width = width;
        fbKey.height = height;
        const vk::Framebuffer framebuffer = m_dev.GetFramebufferFor(fbKey);

        vk::RenderPassBeginInfo beginInfo{};
        beginInfo.renderPass = pass;
        beginInfo.framebuffer = framebuffer;
        beginInfo.renderArea = vk::Rect2D{vk::Offset2D{0, 0}, vk::Extent2D{width, height}};
        beginInfo.clearValueCount = static_cast<uint32_t>(clears.size());
        beginInfo.pClearValues = clears.data();
        m_cb->beginRenderPass(beginInfo, vk::SubpassContents::eInline);
        m_inPass = true;

        // RHI contract (CommandList.hpp): a pass starts with a full-target viewport + scissor.
        SetViewport({0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f});
        SetScissor({0, 0, width, height});

        m_layout = vk::PipelineLayout{}; // state is per pass, as in WebGPU
        m_layoutSetCount = 0;
        for (BoundGroup& g : m_groups) g = {};
    }

    void VulkanCommandList::EndOpenPass() {
        if (m_dev.DynamicRendering()) m_cb->endRendering();
        else m_cb->endRenderPass();
    }

    // The tier's colour resolve: one vkCmdBlitImage per queued pair (multisample source ->
    // single-sample destination is exactly a resolve). Runs AFTER the pass, before the
    // attachment ShaderRead moves, so the resolved data is included in the tracking.
    void VulkanCommandList::RecordLegacyResolves() {
        for (const LegacyResolve& r : m_legacyResolves) {
            VulkanDevice::TextureRec* src = m_dev.GetTexture(r.source);
            VulkanDevice::TextureRec* dst = m_dev.GetTexture(r.target);
            if (!src || !dst || !dst->view) continue;
            CmdImageBarrier(Cb(), m_sync2, src->image, src->aspect, 0, src->desc.mipLevels, src->state, Usage::TransferSrc);
            src->state = Usage::TransferSrc;
            CmdImageBarrier(Cb(), m_sync2, dst->image, dst->aspect, 0, dst->desc.mipLevels, Usage::Undefined, Usage::TransferDst);
            dst->state = Usage::TransferDst;
            const vk::ImageBlit region{
                vk::ImageSubresourceLayers{vk::ImageAspectFlagBits::eColor, 0, 0, 1},
                std::array<vk::Offset3D, 2>{vk::Offset3D{0, 0, 0}, vk::Offset3D{static_cast<int32_t>(src->desc.width), static_cast<int32_t>(src->desc.height), 1}},
                vk::ImageSubresourceLayers{vk::ImageAspectFlagBits::eColor, 0, 0, 1},
                std::array<vk::Offset3D, 2>{vk::Offset3D{0, 0, 0}, vk::Offset3D{static_cast<int32_t>(dst->desc.width), static_cast<int32_t>(dst->desc.height), 1}}};
            m_cb->blitImage(src->image, vk::ImageLayout::eTransferSrcOptimal, dst->image, vk::ImageLayout::eTransferDstOptimal, {region}, vk::Filter::eNearest);
            // Resolve image ends sampled when it will be sampled, otherwise in its written state.
            if (HasFlag(dst->desc.usage, TextureUsage::Sampled)) {
                CmdImageBarrier(Cb(), m_sync2, dst->image, dst->aspect, 0, dst->desc.mipLevels, Usage::TransferDst, Usage::ShaderRead);
                dst->state = Usage::ShaderRead;
            }
        }
        m_legacyResolves.clear();
    }

    void VulkanCommandList::EndRenderPass() {
        if (!m_inPass) return;
        EndOpenPass();
        RecordLegacyResolves();
        // This pass's attachments with Sampled usage are about to be sampled by a later
        // pass (the post pass presenting the scene target, the lit pass sampling the shadow map) —
        // their descriptors expect ShaderReadOnlyOptimal, so move them there now (like
        // CopyBufferToTexture does for uploads). Presentable back buffers have no Sampled usage and
        // stay in ColorAttachment until Finish() moves them to Present.
        std::vector<vk::ImageMemoryBarrier2> barriers;
        for (TextureHandle h : m_passAttachments) {
            VulkanDevice::TextureRec* t = m_dev.GetTexture(h);
            if (!t || !HasFlag(t->desc.usage, TextureUsage::Sampled)) continue;
            if (t->state != Usage::ColorAttachment && t->state != Usage::DepthAttachment) continue;
            barriers.push_back(MakeImageBarrier2(t->image, t->aspect, 0, t->desc.mipLevels, t->state, Usage::ShaderRead));
            t->state = Usage::ShaderRead;
        }
        if (!barriers.empty()) CmdBarriers(Cb(), m_sync2, barriers);
        m_passAttachments.clear();
        m_inPass = false;
    }

    void VulkanCommandList::SetPipeline(PipelineHandle pipeline) {
        VulkanDevice::PipelineRec* p = m_dev.GetPipeline(pipeline);
        if (!m_inPass || !p) return;
        m_cb->bindPipeline(vk::PipelineBindPoint::eGraphics, *p->pipeline);
        m_layout = p->layout;
        m_layoutSetCount = p->setCount;
        for (BoundGroup& g : m_groups) g.dirty = static_cast<bool>(g.group); // re-bind everything for the new layout
        // dynamic stencil reference: the pipeline's own value becomes current at bind time.
        // Without extended dynamic state (core 1.3 / EXT) the reference is static —
        // the pipeline's own value already applies, so the call is skipped.
        if (m_dev.HasExtendedDynamicState()) m_cb->setStencilReference(vk::StencilFaceFlagBits::eFrontAndBack, p->stencilReference);
    }

    void VulkanCommandList::SetBindGroup(uint32_t set, BindGroupHandle group, std::span<const uint32_t> dynamicOffsets) {
        if ((!m_inPass && !m_inCompute) || set >= kMaxBindGroups) return;
        m_groups[set].group = group;
        m_groups[set].offsets.assign(dynamicOffsets.begin(), dynamicOffsets.end());
        m_groups[set].dirty = true;
    }

    void VulkanCommandList::FlushBindGroups() {
        // The bind point follows the open pass kind (compute pipelines bind at eCompute).
        const vk::PipelineBindPoint bindPoint = m_inCompute ? vk::PipelineBindPoint::eCompute : vk::PipelineBindPoint::eGraphics;
        for (uint32_t set = 0; set < m_layoutSetCount && set < kMaxBindGroups; ++set) {
            BoundGroup& g = m_groups[set];
            if (!g.dirty || !g.group) continue;
            VulkanDevice::BindGroupRec* rec = m_dev.GetBindGroup(g.group);
            if (!rec) { RHI_LOG_ERROR("Vulkan RHI: bind group {} was destroyed", set); g.dirty = false; continue; }
            const vk::DescriptorSet descriptorSet = rec->Raw();
            const vk::ArrayProxy<const uint32_t> offsets(static_cast<uint32_t>(g.offsets.size()), g.offsets.empty() ? nullptr : g.offsets.data());
            m_cb->bindDescriptorSets(bindPoint, m_layout, set, descriptorSet, offsets);
            g.dirty = false;
        }
    }

    void VulkanCommandList::SetVertexBuffer(uint32_t slot, BufferHandle buffer, uint64_t offset) {
        VulkanDevice::BufferRec* b = m_dev.GetBuffer(buffer);
        if (!m_inPass || !b) return;
        // Real buffer barrier — TransferDst/StorageWrite/
        // HostWrite -> VertexRead is scoped, not a global memory barrier.
        TransitionBuffer(*b, BufferState::VertexRead, offset, VK_WHOLE_SIZE);
        const vk::Buffer handle = b->buffer;
        const vk::DeviceSize vertexOffset = offset;
        m_cb->bindVertexBuffers(slot, handle, vertexOffset);
    }

    void VulkanCommandList::SetIndexBuffer(BufferHandle buffer, IndexType type, uint64_t offset) {
        VulkanDevice::BufferRec* b = m_dev.GetBuffer(buffer);
        if (!m_inPass || !b) return;
        TransitionBuffer(*b, BufferState::IndexRead, offset, VK_WHOLE_SIZE); // Index fetch scope
        m_cb->bindIndexBuffer(b->buffer, offset, ToVk(type));
    }

    void VulkanCommandList::SetViewport(const Viewport& v) {
        if (!m_inPass) return;
        m_cb->setViewport(0, vk::Viewport{v.x, v.y, v.width, v.height, v.minDepth, v.maxDepth}); // Y is flipped by the projection, not here
    }

    void VulkanCommandList::SetScissor(const Rect2D& r) {
        if (!m_inPass) return;
        m_cb->setScissor(0, vk::Rect2D{vk::Offset2D{r.x, r.y}, vk::Extent2D{r.width, r.height}});
    }

    void VulkanCommandList::SetStencilReference(uint32_t reference) {
        if (!m_inPass) return;
        m_cb->setStencilReference(vk::StencilFaceFlagBits::eFrontAndBack, reference);
    }

    void VulkanCommandList::Draw(uint32_t vertexCount, uint32_t instanceCount, uint32_t firstVertex, uint32_t firstInstance) {
        if (!m_inPass) return;
        FlushBindGroups();
        m_cb->draw(vertexCount, instanceCount, firstVertex, firstInstance);
    }

    void VulkanCommandList::DrawIndexed(uint32_t indexCount, uint32_t instanceCount, uint32_t firstIndex, int32_t baseVertex, uint32_t firstInstance) {
        if (!m_inPass) return;
        FlushBindGroups();
        m_cb->drawIndexed(indexCount, instanceCount, firstIndex, baseVertex, firstInstance);
    }

    // GPU-driven / indirect
    void VulkanCommandList::DrawIndirect(BufferHandle argsBuffer, uint64_t offset) {
        VulkanDevice::BufferRec* args = m_dev.GetBuffer(argsBuffer);
        if (!m_inPass || !args) return;
        TransitionBuffer(*args, BufferState::IndirectRead, offset, sizeof(DrawIndirectArgs)); // The compute-written args -> indirect-read scope
        FlushBindGroups();
        m_cb->drawIndirect(args->buffer, static_cast<vk::DeviceSize>(offset), 1, sizeof(DrawIndirectArgs));
    }

    void VulkanCommandList::DrawIndexedIndirect(BufferHandle argsBuffer, uint64_t offset) {
        VulkanDevice::BufferRec* args = m_dev.GetBuffer(argsBuffer);
        if (!m_inPass || !args) return;
        TransitionBuffer(*args, BufferState::IndirectRead, offset, sizeof(DrawIndexedIndirectArgs));
        FlushBindGroups();
        m_cb->drawIndexedIndirect(args->buffer, static_cast<vk::DeviceSize>(offset), 1, sizeof(DrawIndexedIndirectArgs));
    }

    // Indirect with a DEVICE-side count
    // The count buffer is read at DRAW time by the GPU: a compute cull pass writes the draw
    // count directly and no host round trip happens. maxDraws is the hard capacity (the device
    // never executes more, no matter what a broken count buffer says). The count buffer rides
    // the same IndirectRead scope as the args buffer (both are compute-written before this).
    void VulkanCommandList::DrawIndirectCount(BufferHandle argsBuffer, BufferHandle countBuffer,
                                              uint32_t maxDraws, uint64_t argsOffset, uint64_t countOffset) {
        VulkanDevice::BufferRec* args = m_dev.GetBuffer(argsBuffer);
        VulkanDevice::BufferRec* count = m_dev.GetBuffer(countBuffer);
        if (!m_inPass || !args || !count) return;
        if (!m_dev.Context().HasDrawIndirectCount()) {
            RHI_LOG_ERROR("Vulkan RHI: DrawIndirectCount needs caps.indirectCount (drawIndirectCount feature off)");
            return;
        }
        TransitionBuffer(*args, BufferState::IndirectRead, argsOffset, sizeof(DrawIndirectArgs) * maxDraws);
        TransitionBuffer(*count, BufferState::IndirectRead, countOffset, sizeof(uint32_t));
        FlushBindGroups();
        m_cb->drawIndirectCount(args->buffer, static_cast<vk::DeviceSize>(argsOffset),
                                count->buffer, static_cast<vk::DeviceSize>(countOffset),
                                maxDraws, sizeof(DrawIndirectArgs));
    }

    void VulkanCommandList::DrawIndexedIndirectCount(BufferHandle argsBuffer, BufferHandle countBuffer,
                                                     uint32_t maxDraws, uint64_t argsOffset, uint64_t countOffset) {
        VulkanDevice::BufferRec* args = m_dev.GetBuffer(argsBuffer);
        VulkanDevice::BufferRec* count = m_dev.GetBuffer(countBuffer);
        if (!m_inPass || !args || !count) return;
        if (!m_dev.Context().HasDrawIndirectCount()) {
            RHI_LOG_ERROR("Vulkan RHI: DrawIndexedIndirectCount needs caps.indirectCount (drawIndirectCount feature off)");
            return;
        }
        TransitionBuffer(*args, BufferState::IndirectRead, argsOffset, sizeof(DrawIndexedIndirectArgs) * maxDraws);
        TransitionBuffer(*count, BufferState::IndirectRead, countOffset, sizeof(uint32_t));
        FlushBindGroups();
        m_cb->drawIndexedIndirectCount(args->buffer, static_cast<vk::DeviceSize>(argsOffset),
                                       count->buffer, static_cast<vk::DeviceSize>(countOffset),
                                       maxDraws, sizeof(DrawIndexedIndirectArgs));
    }

    // compute
    void VulkanCommandList::BeginComputePass(const char*) {
        if (m_inPass) { RHI_LOG_ERROR("Vulkan RHI: BeginComputePass inside a render pass"); return; }
        if (m_inCompute) { RHI_LOG_ERROR("Vulkan RHI: BeginComputePass inside a compute pass"); return; }
        Cb();
        m_inCompute = true;
        m_layout = vk::PipelineLayout{}; // state is per pass, as in WebGPU
        m_layoutSetCount = 0;
        for (BoundGroup& g : m_groups) g = {};
    }

    void VulkanCommandList::EndComputePass() {
        if (!m_inCompute) return;
        m_inCompute = false;
        m_layout = vk::PipelineLayout{};
        m_layoutSetCount = 0;
        for (BoundGroup& g : m_groups) g = {};
    }

    void VulkanCommandList::SetComputePipeline(ComputePipelineHandle pipeline) {
        VulkanDevice::ComputePipelineRec* p = m_dev.GetComputePipeline(pipeline);
        if (!m_inCompute || !p) return;
        m_cb->bindPipeline(vk::PipelineBindPoint::eCompute, *p->pipeline);
        m_layout = p->layout;
        m_layoutSetCount = p->setCount;
        for (BoundGroup& g : m_groups) g.dirty = static_cast<bool>(g.group);
    }

    // device-side dispatch args (a compute pass spawns the next one — compaction,
    // scan, cull chains). argsBuffer holds DispatchIndirectCommand { x, y, z } uint32s.
    void VulkanCommandList::DispatchIndirect(BufferHandle argsBuffer, uint64_t offset) {
        VulkanDevice::BufferRec* args = m_dev.GetBuffer(argsBuffer);
        if (!m_inCompute || !args) return;
        TransitionBuffer(*args, BufferState::IndirectRead, offset, sizeof(vk::DispatchIndirectCommand));
        FlushBindGroups();
        m_cb->dispatchIndirect(args->buffer, static_cast<vk::DeviceSize>(offset));
    }

    void VulkanCommandList::Dispatch(uint32_t x, uint32_t y, uint32_t z) {
        if (!m_inCompute) return;
        FlushBindGroups();
        // Storage textures are in the general layout only while the dispatch runs; afterwards they can be sampled.
        const auto transitionStorage = [&](Usage to) {
            for (uint32_t set = 0; set < m_layoutSetCount && set < kMaxBindGroups; ++set) {
                const VulkanDevice::BindGroupRec* group = m_groups[set].group ? m_dev.GetBindGroup(m_groups[set].group) : nullptr;
                if (!group) continue;
                for (const TextureHandle handle : group->storageTextures)
                    if (VulkanDevice::TextureRec* t = m_dev.GetTexture(handle))
                        TransitionWindow(*t, SubresourceRange{.baseMip = 0, .mipCount = 1, .baseLayer = 0, .layerCount = 1}, to);
            }
        };
        transitionStorage(Usage::StorageWrite);
        m_cb->dispatch(x, y, z);
        transitionStorage(Usage::ShaderRead);
        // The dispatch's storage-buffer writes must be visible to everything that follows (a later
        // dispatch reading them, an indirect draw consuming the args buffer it produced, a transfer).
        CmdMemoryBarrier(Cb(), m_sync2, vk::PipelineStageFlagBits2::eComputeShader, vk::AccessFlagBits2::eShaderWrite,
                         vk::PipelineStageFlagBits2::eAllCommands, vk::AccessFlagBits2::eMemoryRead | vk::AccessFlagBits2::eMemoryWrite);
    }

    // copies
    void VulkanCommandList::CopyTextureToTexture(const TextureCopyRegion& region) {
        VulkanDevice::TextureRec* s = m_dev.GetTexture(region.src);
        VulkanDevice::TextureRec* d = m_dev.GetTexture(region.dst);
        if (m_inPass || m_inCompute || !s || !d || s->external || d->external) return;

        const vk::raii::CommandBuffer& cb = Cb();
        CmdImageBarrier(cb, m_sync2, s->image, s->aspect, 0, s->desc.mipLevels, s->state, Usage::TransferSrc);
        CmdImageBarrier(cb, m_sync2, d->image, d->aspect, 0, d->desc.mipLevels, d->state, Usage::TransferDst);
        s->state = Usage::TransferSrc;
        d->state = Usage::TransferDst;

        // copyImage requires identical src/dst aspects: validation guarantees same-format copies
        // (both colour or both depth), so one aspect derivation covers both sides.
        const vk::ImageAspectFlags copyAspect = IsDepthFormatVk(s->format) ? vk::ImageAspectFlagBits::eDepth : vk::ImageAspectFlagBits::eColor;
        vk::ImageCopy copy{};
        copy.srcSubresource = vk::ImageSubresourceLayers{copyAspect, region.srcMip, 0, 1};
        copy.srcOffset = vk::Offset3D{static_cast<int32_t>(region.srcX), static_cast<int32_t>(region.srcY), 0};
        copy.dstSubresource = vk::ImageSubresourceLayers{copyAspect, region.dstMip, 0, 1};
        copy.dstOffset = vk::Offset3D{static_cast<int32_t>(region.dstX), static_cast<int32_t>(region.dstY), 0};
        copy.extent = vk::Extent3D{region.width, region.height, 1};
        cb.copyImage(s->image, vk::ImageLayout::eTransferSrcOptimal, d->image, vk::ImageLayout::eTransferDstOptimal, copy);

        // Sampled textures never stay in a transfer layout (as CopyBufferToTexture); the transfer
        // states stay for everything else until the next tracked transition.
        if (HasFlag(s->desc.usage, TextureUsage::Sampled)) {
            CmdImageBarrier(cb, m_sync2, s->image, s->aspect, 0, s->desc.mipLevels, Usage::TransferSrc, Usage::ShaderRead);
            s->state = Usage::ShaderRead;
        }
        if (HasFlag(d->desc.usage, TextureUsage::Sampled)) {
            CmdImageBarrier(cb, m_sync2, d->image, d->aspect, 0, d->desc.mipLevels, Usage::TransferDst, Usage::ShaderRead);
            d->state = Usage::ShaderRead;
        }
    }

    void VulkanCommandList::CopyBuffer(BufferHandle src, BufferHandle dst, uint64_t size, uint64_t srcOffset, uint64_t dstOffset) {
        VulkanDevice::BufferRec* s = m_dev.GetBuffer(src);
        VulkanDevice::BufferRec* d = m_dev.GetBuffer(dst);
        if (m_inPass || m_inCompute || !s || !d) return;
        const vk::raii::CommandBuffer& cb = Cb();
        // Real buffer barriers both sides of the copy ("real buffer barriers
        // instead of global ones"): src -> TransferSrc (its last writer must be visible to the
        // transfer read), dst -> TransferDst (the written range available to the next reader).
        // Emitted through the tracked per-buffer state, so redundant ones vanish.
        TransitionBuffer(*s, BufferState::TransferSrc, srcOffset, size);
        TransitionBuffer(*d, BufferState::TransferDst, dstOffset, size);
        cb.copyBuffer(s->buffer, d->buffer, vk::BufferCopy{srcOffset, dstOffset, size});
    }

    void VulkanCommandList::CopyBufferToTexture(BufferHandle src, TextureHandle dst, const TextureCopy& c) {
        VulkanDevice::BufferRec* s = m_dev.GetBuffer(src);
        VulkanDevice::TextureRec* t = m_dev.GetTexture(dst);
        if (m_inPass || !s || !t || t->external) return;
        const uint32_t bpp = FormatBytes(t->desc.format);
        if (c.bytesPerRow % bpp != 0) { RHI_LOG_ERROR("Vulkan RHI: bytesPerRow must be a multiple of the texel size"); return; }

        const vk::raii::CommandBuffer& cb = Cb();
        CmdImageBarrier(cb, m_sync2, t->image, t->aspect, 0, t->desc.mipLevels, t->state, Usage::TransferDst); // whole image, contents kept
        // `z` selects the base layer (2D array / cube) or depth position (volume); the extent
        // covers depthOrLayers slices in one copy.
        const bool volume = t->desc.dimension == TextureViewDimension::D3;
        const uint32_t layerCount = volume ? 1u : c.depthOrLayers;
        vk::BufferImageCopy region{};
        region.bufferOffset = c.bufferOffset;
        region.bufferRowLength = c.bytesPerRow ? c.bytesPerRow / bpp : 0; // in texels; 0 = tightly packed
        region.bufferImageHeight = 0;
        region.imageSubresource = vk::ImageSubresourceLayers{vk::ImageAspectFlagBits::eColor, c.mipLevel, volume ? 0u : c.z, layerCount};
        region.imageOffset = vk::Offset3D{static_cast<int32_t>(c.x), static_cast<int32_t>(c.y), volume ? static_cast<int32_t>(c.z) : 0};
        region.imageExtent = vk::Extent3D{c.width, c.height, volume ? c.depthOrLayers : 1u};
        cb.copyBufferToImage(s->buffer, t->image, vk::ImageLayout::eTransferDstOptimal, region);
        t->state = Usage::TransferDst;
        if (HasFlag(t->desc.usage, TextureUsage::Sampled)) { // sampled textures never stay in a transfer layout
            CmdImageBarrier(cb, m_sync2, t->image, t->aspect, 0, t->desc.mipLevels, Usage::TransferDst, Usage::ShaderRead);
            t->state = Usage::ShaderRead;
        }
    }

    // The mirror of CopyBufferToTexture (vkCmdCopyImageToBuffer): the golden-image harness and
    // the conformance suite render into an offscreen target and read it back through this.
    void VulkanCommandList::CopyTextureToBuffer(TextureHandle src, BufferHandle dst, const TextureCopy& c) {
        VulkanDevice::TextureRec* t = m_dev.GetTexture(src);
        VulkanDevice::BufferRec* b = m_dev.GetBuffer(dst);
        if (m_inPass || !t || !b || t->external) return;
        const uint32_t bpp = FormatBytes(t->desc.format);
        if (c.bytesPerRow % bpp != 0) { RHI_LOG_ERROR("Vulkan RHI: bytesPerRow must be a multiple of the texel size"); return; }

        const vk::raii::CommandBuffer& cb = Cb();
        CmdImageBarrier(cb, m_sync2, t->image, t->aspect, c.mipLevel, 1, t->state, Usage::TransferSrc); // the copied level only
        // Slice addressing mirrors CopyBufferToTexture (baseArrayLayer for layers, z + depth for volumes).
        const bool volume = t->desc.dimension == TextureViewDimension::D3;
        const uint32_t layerCount = volume ? 1u : c.depthOrLayers;
        vk::BufferImageCopy region{};
        region.bufferOffset = c.bufferOffset;
        region.bufferRowLength = c.bytesPerRow ? c.bytesPerRow / bpp : 0; // in texels; 0 = tightly packed
        region.bufferImageHeight = 0;
        region.imageSubresource = vk::ImageSubresourceLayers{vk::ImageAspectFlagBits::eColor, c.mipLevel, volume ? 0u : c.z, layerCount};
        region.imageOffset = vk::Offset3D{static_cast<int32_t>(c.x), static_cast<int32_t>(c.y), volume ? static_cast<int32_t>(c.z) : 0};
        region.imageExtent = vk::Extent3D{c.width, c.height, volume ? c.depthOrLayers : 1u};
        cb.copyImageToBuffer(t->image, vk::ImageLayout::eTransferSrcOptimal, b->buffer, region);
        if (t->state == Usage::TransferSrc) { // restore the sampled state the texture came in with
            CmdImageBarrier(cb, m_sync2, t->image, t->aspect, 0, t->desc.mipLevels, Usage::TransferSrc, Usage::ShaderRead);
            t->state = Usage::ShaderRead;
        }
    }

    // Box-filter chain by repeated linear blits (the legacy GenerateMipmaps): level 0 becomes the first source, every
    // new level is written, turned into the next source, and the whole image ends sampled.
    void VulkanCommandList::GenerateMipmaps(TextureHandle texture) {
        VulkanDevice::TextureRec* t = m_dev.GetTexture(texture);
        if (m_inPass || !t || t->external) return;
        const uint32_t levels = t->desc.mipLevels;
        if (levels < 2) return; // nothing to generate (also: the format could not blit and was created single-level)

        // Every step is a per-mip window transition (per-subresource
        // tracking). Each level's state lives in its own table cell; the mip chain no longer
        // re-orders the whole image's layout.
        const vk::raii::CommandBuffer& cb = Cb();
        TransitionWindow(*t, {0, 1, 0, ~0u}, Usage::TransferSrc);               // level 0 keeps its pixels
        TransitionWindow(*t, {1, levels - 1, 0, ~0u}, Usage::TransferDst);     // the rest is about to be overwritten

        for (uint32_t level = 1; level < levels; ++level) {
            const MipExtent from = MipSize(t->desc.width, t->desc.height, level - 1);
            const MipExtent to = MipSize(t->desc.width, t->desc.height, level);
            vk::ImageBlit blit{};
            blit.srcOffsets[0] = vk::Offset3D{0, 0, 0};
            blit.srcOffsets[1] = vk::Offset3D{static_cast<int32_t>(from.width), static_cast<int32_t>(from.height), 1};
            blit.srcSubresource = vk::ImageSubresourceLayers{vk::ImageAspectFlagBits::eColor, level - 1, 0, 1};
            blit.dstOffsets[0] = vk::Offset3D{0, 0, 0};
            blit.dstOffsets[1] = vk::Offset3D{static_cast<int32_t>(to.width), static_cast<int32_t>(to.height), 1};
            blit.dstSubresource = vk::ImageSubresourceLayers{vk::ImageAspectFlagBits::eColor, level, 0, 1};
            cb.blitImage(t->image, vk::ImageLayout::eTransferSrcOptimal, t->image, vk::ImageLayout::eTransferDstOptimal, blit, vk::Filter::eLinear);
            if (level + 1 < levels) TransitionWindow(*t, {level, 1, 0, ~0u}, Usage::TransferSrc); // next source
        }
        // levels 0..N-2 are TRANSFER_SRC; the last one was only written (TRANSFER_DST)
        TransitionWindow(*t, {0, levels - 1, 0, ~0u}, Usage::ShaderRead);
        TransitionWindow(*t, {levels - 1, 1, 0, ~0u}, Usage::ShaderRead);
        t->state = Usage::ShaderRead;
    }

    // The scaled blit. vkCmdBlitImage with the two rects as offset pairs; validation has
    // already guaranteed same format, single sample, 2D, no stencil (stencil aspects cannot
    // blit) and Nearest on depth — the only remaining rule is Vulkan's own: Linear-filtered
    // blits need the format to be filterable (integers are Nearest; the RHI exposes none yet).
    void VulkanCommandList::BlitTexture(const BlitRegion& region) {
        VulkanDevice::TextureRec* s = m_dev.GetTexture(region.src);
        VulkanDevice::TextureRec* d = m_dev.GetTexture(region.dst);
        if (m_inPass || m_inCompute || !s || !d || s->external || d->external) return;

        const vk::raii::CommandBuffer& cb = Cb();
        CmdImageBarrier(cb, m_sync2, s->image, s->aspect, region.srcMip, 1, s->state, Usage::TransferSrc);
        CmdImageBarrier(cb, m_sync2, d->image, d->aspect, region.dstMip, 1, d->state, Usage::TransferDst);
        s->state = Usage::TransferSrc;
        d->state = Usage::TransferDst;

        const vk::ImageAspectFlags blitAspect = IsDepthFormatVk(s->format) ? vk::ImageAspectFlagBits::eDepth : vk::ImageAspectFlagBits::eColor;
        // 0-size rects mean the whole mip level (the raw-device path; the validation layer
        // fills the same defaults when it is in the loop).
        const uint32_t sw = std::max(1u, s->desc.width >> region.srcMip), sh = std::max(1u, s->desc.height >> region.srcMip);
        const uint32_t dw = std::max(1u, d->desc.width >> region.dstMip), dh = std::max(1u, d->desc.height >> region.dstMip);
        const Rect2D sr = region.srcRect.width && region.srcRect.height ? region.srcRect : Rect2D{0, 0, sw, sh};
        const Rect2D dr = region.dstRect.width && region.dstRect.height ? region.dstRect : Rect2D{0, 0, dw, dh};
        vk::ImageBlit blit{};
        blit.srcOffsets[0] = vk::Offset3D{static_cast<int32_t>(sr.x), static_cast<int32_t>(sr.y), 0};
        blit.srcOffsets[1] = vk::Offset3D{static_cast<int32_t>(sr.x + sr.width), static_cast<int32_t>(sr.y + sr.height), 1};
        blit.srcSubresource = vk::ImageSubresourceLayers{blitAspect, region.srcMip, 0, 1};
        blit.dstOffsets[0] = vk::Offset3D{static_cast<int32_t>(dr.x), static_cast<int32_t>(dr.y), 0};
        blit.dstOffsets[1] = vk::Offset3D{static_cast<int32_t>(dr.x + dr.width), static_cast<int32_t>(dr.y + dr.height), 1};
        blit.dstSubresource = vk::ImageSubresourceLayers{blitAspect, region.dstMip, 0, 1};
        const vk::Filter filter = region.filter == FilterMode::Linear ? vk::Filter::eLinear : vk::Filter::eNearest;
        cb.blitImage(s->image, vk::ImageLayout::eTransferSrcOptimal, d->image, vk::ImageLayout::eTransferDstOptimal, blit, filter);

        // Sampled textures never stay in a transfer layout (as CopyTextureToTexture).
        if (HasFlag(s->desc.usage, TextureUsage::Sampled)) {
            CmdImageBarrier(cb, m_sync2, s->image, s->aspect, 0, s->desc.mipLevels, Usage::TransferSrc, Usage::ShaderRead);
            s->state = Usage::ShaderRead;
        }
        if (HasFlag(d->desc.usage, TextureUsage::Sampled)) {
            CmdImageBarrier(cb, m_sync2, d->image, d->aspect, 0, d->desc.mipLevels, Usage::TransferDst, Usage::ShaderRead);
            d->state = Usage::ShaderRead;
        }
    }

    // queries. WriteTimestamp uses the sync-2 write at ALL_COMMANDS (the point-write the
    // stream's exact place means); the statistics brackets arm / close a pool slot around the
    // commands between Begin and End (draws and dispatches both count).
    void VulkanCommandList::WriteTimestamp(QueryPoolHandle pool, uint32_t index) {
        const VulkanDevice::QueryPoolRec* rec = m_dev.GetQueryPool(pool);
        if (!rec || index >= rec->desc.capacity) return;
        Cb().writeTimestamp2(vk::PipelineStageFlagBits2::eAllCommands, *rec->pool, index);
    }
    void VulkanCommandList::BeginQuery(QueryPoolHandle pool, uint32_t index) {
        const VulkanDevice::QueryPoolRec* rec = m_dev.GetQueryPool(pool);
        if (!rec || index >= rec->desc.capacity) return;
        Cb().beginQuery(*rec->pool, index, vk::QueryControlFlags{});
    }
    void VulkanCommandList::EndQuery(QueryPoolHandle pool, uint32_t index) {
        const VulkanDevice::QueryPoolRec* rec = m_dev.GetQueryPool(pool);
        if (!rec || index >= rec->desc.capacity) return;
        Cb().endQuery(*rec->pool, index);
    }

    // Native push constants — vkCmdPushConstants into the bound pipeline layout's ranges
    // (validation already checked the write fits a declared range); offset 0 of the block.
    void VulkanCommandList::SetPushConstants(ShaderStage stages, std::span<const std::byte> data) {
        if (data.empty() || !m_layout) return;
        // The byte-pointer form (layout, stages, offset, size, void*) exists in the RAII headers
        // only from newer SDKs (1.4.363 has both); older ones (1.3.282) only have the ArrayProxy
        // template. The byte-element proxy call is the one shape every SDK takes.
        Cb().pushConstants(m_layout, ToVk(stages), 0,
                           vk::ArrayProxy<const uint8_t>(
                               static_cast<uint32_t>(data.size()),
                               reinterpret_cast<const uint8_t*>(data.data())));
    }

    void VulkanCommandList::RecordNative(std::function<void(const NativeCommandContext&)> fn) {
        if (!fn) return;
        const vk::raii::CommandBuffer& cb = Cb();
        NativeCommandContext ctx;
        ctx.api = GraphicsAPI::Vulkan;
        ctx.inRenderPass = m_inPass;
        ctx.commandBuffer = static_cast<VkCommandBuffer>(*cb); // what imgui_impl_vulkan records into
        fn(ctx);
    }

    // Readable captures. The group name lands in RenderDoc / PIX / the validation
    // output; a stack counter keeps them balanced even when the app forgets a Pop.
    void VulkanCommandList::PushDebugGroup(const char* name) {
        if (!name) return;
        if (m_dev.Context().ValidationEnabled()) { // EXT_debug_utils rides with the validation setup
            vk::DebugUtilsLabelEXT label{};
            label.pLabelName = name;
            Cb().insertDebugUtilsLabelEXT(label);
        }
        ++m_debugDepth;
    }

    void VulkanCommandList::PopDebugGroup() {
        if (m_debugDepth == 0) return; // a stray Pop: validation reports it upstream already
        --m_debugDepth;
    }

    std::optional<VulkanCommandList::Finished> VulkanCommandList::Finish() {
        if (m_cb && m_inPass) { EndOpenPass(); RecordLegacyResolves(); m_inPass = false; }
        if (m_cb && m_inCompute) m_inCompute = false; // an open compute pass has no Vulkan object to end
        if (!m_cb) return std::nullopt;

        // swapchain images this list drew into go to PRESENT_SRC (the legacy renderer's final transition)
        for (TextureHandle h : m_presentables) {
            VulkanDevice::TextureRec* t = m_dev.GetTexture(h);
            if (!t || t->state == Usage::Present) continue;
            CmdImageBarrier(*m_cb, m_sync2, t->image, vk::ImageAspectFlagBits::eColor, 0, 1, t->state, Usage::Present);
            t->state = Usage::Present;
        }
        m_cb->end();

        Finished out{std::move(*m_cb), m_touchesPresentable, /*secondaries=*/{}};
        m_cb.reset();
        m_presentables.clear();
        m_touchesPresentable = false;
        // The executed secondaries ride along so they stay alive until the frame fence
        // retires them (they are freed back into their per-thread pools from there).
        for (SecondarySlot& slot : m_secondaries) {
            if (slot.cb && slot.ended) out.secondaries.push_back(std::move(*slot.cb));
        }
        m_secondaries.clear();
        return out;
    }

    // Parallel recording (secondary command buffers)
    // Allocated from the CALLING thread's pool (VulkanContext::GetCommandPool is per-thread),
    // so several worker threads can record at once. The buffers are executed OUTSIDE render /
    // compute passes (ExecuteSecondaries validates that): a dynamic-rendering secondary inside
    // a pass would need the attachment formats in its inheritance info, which BeginSecondary
    // does not know — per-pass splitting is future work, cross-pass parallelism is here.
    uint32_t VulkanCommandList::BeginSecondary() {
        vk::CommandBufferAllocateInfo allocInfo{};
        allocInfo.commandPool = m_dev.m_context->GetCommandPool();
        allocInfo.level = vk::CommandBufferLevel::eSecondary;
        allocInfo.commandBufferCount = 1;
        vk::raii::CommandBuffers buffers(m_dev.m_context->GetDevice(), allocInfo);
        SecondarySlot slot;
        slot.cb = std::move(buffers.front());
        vk::CommandBufferBeginInfo beginInfo{};
        slot.cb->begin(beginInfo); // no RENDER_PASS_CONTINUE bit: this secondary is for use outside passes
        m_secondaries.push_back(std::move(slot));
        return static_cast<uint32_t>(m_secondaries.size() - 1);
    }

    bool VulkanCommandList::EndSecondary(uint32_t id) {
        if (id >= m_secondaries.size()) {
            RHI_LOG_ERROR("Vulkan RHI: EndSecondary({}) never began", id);
            return false;
        }
        SecondarySlot& slot = m_secondaries[id];
        if (!slot.cb || slot.ended) {
            RHI_LOG_ERROR("Vulkan RHI: EndSecondary({}) already ended", id);
            return false;
        }
        slot.cb->end();
        slot.ended = true;
        return true;
    }

    void VulkanCommandList::ExecuteSecondaries(std::span<const uint32_t> ids) {
        if (ids.empty()) return;
        if (m_inPass || m_inCompute) {
            RHI_LOG_ERROR("Vulkan RHI: ExecuteSecondaries inside a pass - record the pass itself on the worker instead "
                             "(in-pass secondary execution needs the attachment formats in the inheritance info)");
            return;
        }
        std::vector<vk::CommandBuffer> buffers;
        buffers.reserve(ids.size());
        for (uint32_t id : ids) {
            if (id >= m_secondaries.size() || !m_secondaries[id].ended) {
                RHI_LOG_ERROR("Vulkan RHI: ExecuteSecondaries({}) is not an ended secondary", id);
                return;
            }
            buffers.push_back(*m_secondaries[id].cb);
        }
        Cb().executeCommands(buffers); // executes in the GIVEN order — the deterministic order again
    }
}
