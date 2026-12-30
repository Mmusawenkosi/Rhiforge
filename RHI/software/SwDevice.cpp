// SPDX-License-Identifier: Apache-2.0
#include "RHI/software/SwDevice.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>

#include "RHI/Env.hpp"
#include "RHI/Log.hpp"
#include "RHI/software/SwFormat.hpp"
#include "RHI/software/SwSwapchain.hpp"

namespace rhi::Software {
    // ---- command list: records a plain CommandStream (the Null backend's trick), executed at Submit ----------------
    class SoftwareCommandList final : public ICommandList {
        public:
        void BeginRenderPass(const RenderPassDesc& d) override {
            CmdBeginRenderPass c{d};
            c.desc.name = ""; // the caller's string may be gone by Submit
            m_cmds.emplace_back(c);
        }
        void EndRenderPass() override { m_cmds.emplace_back(CmdEndRenderPass{}); }
        void SetPipeline(PipelineHandle p) override { m_cmds.emplace_back(CmdSetPipeline{p}); }
        void SetBindGroup(uint32_t set, BindGroupHandle g, std::span<const uint32_t> o) override {
            m_cmds.emplace_back(CmdSetBindGroup{set, g, std::vector<uint32_t>(o.begin(), o.end())});
        }
        void SetVertexBuffer(uint32_t slot, BufferHandle b, uint64_t offset) override { m_cmds.emplace_back(CmdSetVertexBuffer{slot, b, offset}); }
        void SetIndexBuffer(BufferHandle b, IndexType t, uint64_t offset) override { m_cmds.emplace_back(CmdSetIndexBuffer{b, t, offset}); }
        void SetViewport(const Viewport& v) override { m_cmds.emplace_back(CmdSetViewport{v}); }
        void SetScissor(const Rect2D& r) override { m_cmds.emplace_back(CmdSetScissor{r}); }
        void SetStencilReference(uint32_t r) override { m_cmds.emplace_back(CmdSetStencilReference{r}); }
        void Draw(uint32_t vc, uint32_t ic, uint32_t fv, uint32_t fi) override { m_cmds.emplace_back(CmdDraw{vc, ic, fv, fi}); }
        void DrawIndexed(uint32_t ic, uint32_t inst, uint32_t fi, int32_t bv, uint32_t fInst) override {
            m_cmds.emplace_back(CmdDrawIndexed{ic, inst, fi, bv, fInst});
        }
        void DrawIndirect(BufferHandle a, uint64_t o) override { m_cmds.emplace_back(CmdDrawIndirect{a, o}); }
        void DrawIndexedIndirect(BufferHandle a, uint64_t o) override { m_cmds.emplace_back(CmdDrawIndexedIndirect{a, o}); }
        void DrawIndirectCount(BufferHandle a, BufferHandle c, uint32_t m, uint64_t ao, uint64_t co) override { m_cmds.emplace_back(CmdDrawIndirectCount{a, c, m, ao, co}); }
        void DrawIndexedIndirectCount(BufferHandle a, BufferHandle c, uint32_t m, uint64_t ao, uint64_t co) override { m_cmds.emplace_back(CmdDrawIndexedIndirectCount{a, c, m, ao, co}); }
        void DispatchIndirect(BufferHandle a, uint64_t o) override { m_cmds.emplace_back(CmdDispatchIndirect{a, o}); }
        void BeginComputePass(const char* name) override { m_cmds.emplace_back(CmdBeginComputePass{name ? name : ""}); }
        void EndComputePass() override { m_cmds.emplace_back(CmdEndComputePass{}); }
        void SetComputePipeline(ComputePipelineHandle p) override { m_cmds.emplace_back(CmdSetComputePipeline{p}); }
        void Dispatch(uint32_t x, uint32_t y, uint32_t z) override { m_cmds.emplace_back(CmdDispatch{x, y, z}); }
        void CopyTextureToTexture(const TextureCopyRegion& r) override { m_cmds.emplace_back(CmdCopyTextureToTexture{r}); }
        void CopyBuffer(BufferHandle s, BufferHandle d, uint64_t size, uint64_t so, uint64_t dof) override { m_cmds.emplace_back(CmdCopyBuffer{s, d, size, so, dof}); }
        void CopyBufferToTexture(BufferHandle s, TextureHandle d, const TextureCopy& c) override { m_cmds.emplace_back(CmdCopyBufferToTexture{s, d, c}); }
        void CopyTextureToBuffer(TextureHandle s, BufferHandle d, const TextureCopy& c) override { m_cmds.emplace_back(CmdCopyTextureToBuffer{s, d, c}); }
        void GenerateMipmaps(TextureHandle t) override { m_cmds.emplace_back(CmdGenerateMipmaps{t}); }
        void BlitTexture(const BlitRegion& r) override { m_cmds.emplace_back(CmdBlitTexture{r}); }
        void SetPushConstants(ShaderStage s, std::span<const std::byte> d) override {
            m_cmds.emplace_back(CmdSetPushConstants{s, std::vector<std::byte>(d.begin(), d.end())});
        }
        void WriteTimestamp(QueryPoolHandle p, uint32_t i) override { m_cmds.emplace_back(CmdWriteTimestamp{p, i}); }
        void BeginQuery(QueryPoolHandle p, uint32_t i) override { m_cmds.emplace_back(CmdBeginQuery{p, i}); }
        void EndQuery(QueryPoolHandle p, uint32_t i) override { m_cmds.emplace_back(CmdEndQuery{p, i}); }
        void PushDebugGroup(const char* n) override { m_cmds.emplace_back(CmdPushDebugGroup{n ? n : ""}); }
        void PopDebugGroup() override { m_cmds.emplace_back(CmdPopDebugGroup{}); }
        void RecordNative(std::function<void(const NativeCommandContext&)> fn) override {
            m_cmds.emplace_back(CmdNative{});
            if (fn) { NativeCommandContext ctx; ctx.api = GraphicsAPI::Software; fn(ctx); } // no native objects exist
        }
        CommandStream Take() { CommandStream out = std::move(m_cmds); m_cmds.clear(); return out; }

        private:
        CommandStream m_cmds;
    };

    namespace {
        unsigned WorkerCount() {
            if (const auto env = rhi::detail::EnvValue("TITAN_SW_THREADS"); env && !env->empty()) {
                const int n = std::atoi(env->c_str());
                return n <= 1 ? 0u : static_cast<unsigned>(std::min(n, 64)) - 1u;
            }
            const unsigned hw = std::thread::hardware_concurrency();
            return hw <= 1 ? 0u : std::min(hw, 16u) - 1u;
        }

        void AllocateTexture(SwTexture& t) {
            const TextureDesc& d = t.desc;
            t.slices = d.dimension == TextureViewDimension::D2 ? 1u : std::max(1u, d.arrayLayers);
            t.subs.resize(static_cast<size_t>(d.mipLevels) * t.slices);
            for (uint32_t mip = 0; mip < d.mipLevels; ++mip)
                for (uint32_t s = 0; s < t.slices; ++s) {
                    SwSubresource& sub = t.Sub(mip, s);
                    sub.width = std::max(1u, d.width >> mip);
                    sub.height = std::max(1u, d.height >> mip);
                    const size_t texels = static_cast<size_t>(sub.width) * sub.height;
                    if (IsDepthFormat(d.format)) {
                        sub.depth.assign(texels, 0.0f);
                        if (HasStencil(d.format)) sub.stencil.assign(texels, 0);
                    } else {
                        sub.color.assign(texels * FormatBytes(d.format), std::byte{0});
                    }
                }
        }

        // Copies tightly packed rows of one mip (all slices back to back) into the texture.
        void UploadMip(SwTexture& t, uint32_t mip, std::span<const std::byte> data) {
            size_t offset = 0;
            for (uint32_t s = 0; s < t.slices; ++s) {
                SwSubresource& sub = t.Sub(mip, s);
                const size_t texels = static_cast<size_t>(sub.width) * sub.height;
                if (t.IsDepth()) {
                    if (t.desc.format == Format::Depth32Float) {
                        if (offset + texels * 4 > data.size()) return;
                        std::memcpy(sub.depth.data(), data.data() + offset, texels * 4);
                        offset += texels * 4;
                    } else {
                        if (offset + texels * 4 > data.size()) return;
                        for (size_t i = 0; i < texels; ++i) {
                            uint32_t v;
                            std::memcpy(&v, data.data() + offset + i * 4, 4);
                            sub.depth[i] = static_cast<float>(v & 0xFFFFFFu) / 16777215.0f;
                            sub.stencil[i] = static_cast<uint8_t>(v >> 24);
                        }
                        offset += texels * 4;
                    }
                } else {
                    const size_t bytes = sub.color.size();
                    if (offset + bytes > data.size()) return;
                    std::memcpy(sub.color.data(), data.data() + offset, bytes);
                    offset += bytes;
                }
            }
        }
    }

    SoftwareDevice::SoftwareDevice(const DeviceConfig& config) : m_config(config) {
        RegisterBuiltinPrograms();
        m_caps.api = GraphicsAPI::Software;
        m_caps.clipDepthZeroToOne = true;
        m_caps.clipYDown = false;
        m_caps.minUniformOffsetAlignment = 256; // kept: the renderer's rings align to it whatever the CPU would accept
        m_caps.maxTexture2D = 16384;
        m_caps.maxColorAttachments = kMaxColorAttachments;
        m_caps.maxBindGroups = kMaxBindGroups;
        m_caps.msaaMask = 1;
        // compute / storage buffers drive the Forward+ cluster path (lit_clustered), which has no C++ twin yet: off by
        // default so the renderer stays on the forward path. Applications that register their own compute programs
        // (SoftwareShader.hpp) opt in with TITAN_SW_COMPUTE=1.
        const bool compute = rhi::detail::EnvOn("TITAN_SW_COMPUTE");
        m_caps.compute = compute;
        m_caps.storageBuffers = compute;
        m_caps.dispatchIndirect = compute;
        m_caps.storageTextures = false;
        m_caps.anisotropy = false;
        m_caps.timestampQueries = true;
        m_caps.pipelineStatistics = true;
        m_caps.indirectDraw = true;
        m_caps.indirectFirstInstance = true;
        m_caps.indirectCount = true;
        m_caps.readback = true;
        m_caps.maxComputeWorkGroupCount = 65535;
        m_workers = std::make_unique<WorkerPool>(WorkerCount());
        m_executor = std::make_unique<Executor>(m_pools, m_caps, *m_workers);
    }
    SoftwareDevice::~SoftwareDevice() = default;

    GpuInfo SoftwareDevice::GetGpuInfo() const {
        GpuInfo info;
        info.api = GraphicsAPI::Software;
        info.deviceName = "Software rasterizer (CPU)";
        info.vendor = "TitanForge";
        info.apiVersion = "1.0";
        info.deviceType = "software";
        info.propertyGroups.push_back({"Rasterizer", {{"threads", std::to_string(m_workers->Concurrency())}, {"samples", "1"}}});
        return info;
    }

    BufferHandle SoftwareDevice::CreateBuffer(const BufferDesc& d, std::span<const std::byte> initial) {
        SwBuffer b;
        b.desc = d;
        b.name = d.name ? d.name : "";
        b.desc.name = "";
        b.data.assign(static_cast<size_t>(d.size), std::byte{0});
        if (!initial.empty()) std::memcpy(b.data.data(), initial.data(), std::min<size_t>(initial.size(), b.data.size()));
        return m_pools.buffers.Allocate(std::move(b));
    }

    TextureHandle SoftwareDevice::CreateTexture(const TextureDesc& d, std::span<const std::byte> initial) {
        if (d.width == 0 || d.height == 0 || d.format == Format::Undefined || d.mipLevels == 0) return {};
        if (IsCompressedFormat(d.format) || d.samples > 1 || d.dimension == TextureViewDimension::D3) {
            RHI_LOG_WARN("Software: texture '{}' needs BC/ASTC, MSAA or a 3D volume, which this backend does not support", d.name ? d.name : "");
            return {};
        }
        SwTexture t;
        t.desc = d;
        t.name = d.name ? d.name : "";
        t.desc.name = "";
        AllocateTexture(t);
        if (!initial.empty()) UploadMip(t, 0, initial);
        return m_pools.textures.Allocate(std::move(t));
    }

    SamplerHandle SoftwareDevice::CreateSampler(const SamplerDesc& d) { return m_pools.samplers.Allocate(SwSampler{d}); }

    ShaderHandle SoftwareDevice::CreateShader(const ShaderDesc& d) {
        SwShader s;
        s.stage = d.stage;
        s.name = d.name ? d.name : "";
        bool found = false;
        switch (d.stage) {
            case ShaderStage::Vertex: if (auto p = FindVertexProgram(s.name)) { s.vs = *p; found = true; } break;
            case ShaderStage::Fragment: if (auto p = FindFragmentProgram(s.name)) { s.fs = *p; found = true; } break;
            case ShaderStage::Compute: if (auto p = FindComputeProgram(s.name)) { s.cs = *p; found = true; } break;
            default: break;
        }
        if (!found) {
            RHI_LOG_ERROR("Software: no C++ shader program registered for '{}' (stage {}); see RHI/software/SoftwareShader.hpp", s.name, static_cast<int>(d.stage));
            return {};
        }
        return m_pools.shaders.Allocate(std::move(s));
    }

    BindLayoutHandle SoftwareDevice::CreateBindLayout(const BindLayoutDesc& d) {
        SwBindLayout l{d, d.name ? d.name : ""};
        l.desc.name = "";
        return m_pools.bindLayouts.Allocate(std::move(l));
    }
    PipelineLayoutHandle SoftwareDevice::CreatePipelineLayout(const PipelineLayoutDesc& d) {
        SwPipelineLayout l{d, d.name ? d.name : ""};
        l.desc.name = "";
        return m_pools.pipelineLayouts.Allocate(std::move(l));
    }
    BindGroupHandle SoftwareDevice::CreateBindGroup(const BindGroupDesc& d) {
        if (!m_pools.bindLayouts.Contains(d.layout)) return {};
        SwBindGroup g{d, d.name ? d.name : ""};
        g.desc.name = "";
        return m_pools.bindGroups.Allocate(std::move(g));
    }

    PipelineHandle SoftwareDevice::CreateRenderPipeline(const RenderPipelineDesc& d) {
        const SwShader* vs = m_pools.shaders.Get(d.vertex);
        if (!vs || vs->stage != ShaderStage::Vertex) return {};
        SwPipeline p;
        p.desc = d;
        p.name = d.name ? d.name : "";
        p.desc.name = "";
        p.vs = vs->vs;
        if (d.fragment) {
            const SwShader* fs = m_pools.shaders.Get(d.fragment);
            if (!fs || fs->stage != ShaderStage::Fragment) return {};
            p.fs = fs->fs;
            p.hasFragment = true;
        }
        if (d.samples > 1) return {};
        return m_pools.pipelines.Allocate(std::move(p));
    }

    ComputePipelineHandle SoftwareDevice::CreateComputePipeline(const ComputePipelineDesc& d) {
        const SwShader* cs = m_pools.shaders.Get(d.shader);
        if (!cs || cs->stage != ShaderStage::Compute) return {};
        SwComputePipeline p;
        p.desc = d;
        p.name = d.name ? d.name : "";
        p.desc.name = "";
        p.cs = cs->cs;
        return m_pools.computePipelines.Allocate(std::move(p));
    }

    void SoftwareDevice::WriteBuffer(BufferHandle h, uint64_t offset, std::span<const std::byte> data) {
        SwBuffer* b = m_pools.buffers.Get(h);
        if (!b || offset + data.size() > b->data.size()) return;
        std::memcpy(b->data.data() + offset, data.data(), data.size());
        m_uploadBytes += data.size();
    }
    void SoftwareDevice::WriteTexture(TextureHandle h, std::span<const std::byte> data) { WriteTextureMip(h, 0, data); }
    void SoftwareDevice::WriteTextureMip(TextureHandle h, uint32_t mip, std::span<const std::byte> data) {
        SwTexture* t = m_pools.textures.Get(h);
        if (!t || mip >= t->desc.mipLevels) return;
        UploadMip(*t, mip, data);
        m_uploadBytes += data.size();
    }

    std::vector<std::byte> SoftwareDevice::ReadBufferSync(BufferHandle h, uint64_t offset, uint64_t size) {
        const SwBuffer* b = m_pools.buffers.Get(h);
        if (!b) return {};
        const uint64_t end = size ? std::min<uint64_t>(offset + size, b->data.size()) : b->data.size();
        if (offset >= end) return {};
        return std::vector<std::byte>(b->data.begin() + static_cast<std::ptrdiff_t>(offset), b->data.begin() + static_cast<std::ptrdiff_t>(end));
    }
    void SoftwareDevice::ReadBufferAsync(BufferHandle h, uint64_t offset, uint64_t size, std::function<void(std::vector<std::byte>)> onReady) {
        if (onReady) onReady(ReadBufferSync(h, offset, size)); // the bytes are already in host memory
    }

    DeviceStats SoftwareDevice::GetStats() const {
        DeviceStats s;
        s.buffers = m_pools.buffers.Size(); s.textures = m_pools.textures.Size(); s.samplers = m_pools.samplers.Size();
        s.shaders = m_pools.shaders.Size(); s.bindLayouts = m_pools.bindLayouts.Size(); s.pipelineLayouts = m_pools.pipelineLayouts.Size();
        s.bindGroups = m_pools.bindGroups.Size(); s.pipelines = m_pools.pipelines.Size(); s.computePipelines = m_pools.computePipelines.Size();
        m_pools.buffers.ForEach([&](BufferHandle, const SwBuffer& b) { s.bufferBytes += b.data.size(); });
        m_pools.textures.ForEach([&](TextureHandle, const SwTexture& t) {
            for (const SwSubresource& sub : t.subs) s.textureBytes += sub.color.size() + sub.depth.size() * 4 + sub.stencil.size();
        });
        s.frameIndex = m_frameIndex;
        s.counters = m_executor->counters;
        s.counters.uploadBytes = m_uploadBytes;
        return s;
    }

    QueryPoolHandle SoftwareDevice::CreateQueryPool(const QueryPoolDesc& d) {
        if (d.capacity == 0) return {};
        SwQueryPool p;
        p.desc = d;
        p.name = d.name ? d.name : "";
        p.desc.name = "";
        p.timestamps.assign(d.capacity, 0);
        p.stats.assign(d.capacity, PipelineStats{});
        p.written.assign(d.capacity, 0);
        return m_pools.queryPools.Allocate(std::move(p));
    }
    std::vector<uint64_t> SoftwareDevice::ResolveQueryPool(QueryPoolHandle h, uint32_t first, uint32_t count) {
        const SwQueryPool* p = m_pools.queryPools.Get(h);
        if (!p || first >= p->desc.capacity) return {};
        const uint32_t n = count ? std::min(count, p->desc.capacity - first) : p->desc.capacity - first;
        if (p->desc.kind == QueryKind::PipelineStatistics) {
            std::vector<uint64_t> out;
            out.reserve(size_t(n) * kPipelineStatsCounters);
            for (uint32_t i = first; i < first + n; ++i) {
                const PipelineStats& s = p->stats[i]; // zero until a query wrote it
                out.insert(out.end(), {s.inputVertices, s.inputPrimitives, s.vertexInvocations,
                                       s.fragmentInvocations, s.computeInvocations});
            }
            return out;
        }
        return std::vector<uint64_t>(p->timestamps.begin() + first, p->timestamps.begin() + first + n);
    }
    PipelineStats SoftwareDevice::ResolveStats(QueryPoolHandle h) {
        const SwQueryPool* p = m_pools.queryPools.Get(h);
        PipelineStats sum;
        if (!p || p->desc.kind != QueryKind::PipelineStatistics) return sum;
        for (size_t i = 0; i < p->stats.size(); ++i)
            if (p->written[i]) {
                sum.inputVertices += p->stats[i].inputVertices;
                sum.inputPrimitives += p->stats[i].inputPrimitives;
                sum.vertexInvocations += p->stats[i].vertexInvocations;
                sum.fragmentInvocations += p->stats[i].fragmentInvocations;
                sum.computeInvocations += p->stats[i].computeInvocations;
            }
        return sum;
    }
    void SoftwareDevice::ResetQueryPool(QueryPoolHandle h) {
        if (SwQueryPool* p = m_pools.queryPools.Get(h)) {
            std::fill(p->timestamps.begin(), p->timestamps.end(), 0);
            std::fill(p->stats.begin(), p->stats.end(), PipelineStats{});
            std::fill(p->written.begin(), p->written.end(), uint8_t{0});
        }
    }

    std::vector<std::string> SoftwareDevice::DescribeLiveResources() const {
        std::vector<std::string> out;
        m_pools.buffers.ForEach([&](BufferHandle, const SwBuffer& r) { out.push_back("buffer '" + r.name + "'"); });
        m_pools.textures.ForEach([&](TextureHandle, const SwTexture& r) { out.push_back("texture '" + r.name + "'"); });
        m_pools.samplers.ForEach([&](SamplerHandle, const SwSampler&) { out.push_back("sampler"); });
        m_pools.shaders.ForEach([&](ShaderHandle, const SwShader& r) { out.push_back("shader '" + r.name + "'"); });
        m_pools.bindLayouts.ForEach([&](BindLayoutHandle, const SwBindLayout&) { out.push_back("bind layout"); });
        m_pools.pipelineLayouts.ForEach([&](PipelineLayoutHandle, const SwPipelineLayout&) { out.push_back("pipeline layout"); });
        m_pools.bindGroups.ForEach([&](BindGroupHandle, const SwBindGroup&) { out.push_back("bind group"); });
        m_pools.pipelines.ForEach([&](PipelineHandle, const SwPipeline& r) { out.push_back("pipeline '" + r.name + "'"); });
        m_pools.computePipelines.ForEach([&](ComputePipelineHandle, const SwComputePipeline&) { out.push_back("compute pipeline"); });
        return out;
    }

    std::unique_ptr<ICommandList> SoftwareDevice::CreateCommandList() { return std::make_unique<SoftwareCommandList>(); }
    std::unique_ptr<ISwapchain> SoftwareDevice::CreateSwapchain(NativeWindow* window, const SwapchainDesc& desc) {
        return std::make_unique<SoftwareSwapchain>(*this, window, desc);
    }

    void SoftwareDevice::BeginFrame() {
        ++m_frameIndex;
        m_executor->counters = {};
        m_frameRenderNs = 0;
    }
    void SoftwareDevice::Submit(ICommandList& commands) {
        if (m_lost) return;
        if (auto* list = dynamic_cast<SoftwareCommandList*>(&commands)) {
            const uint64_t start = NowNs();
            m_executor->Run(list->Take());
            m_frameRenderNs += NowNs() - start;
        }
    }

    std::unique_ptr<IDevice> CreateSoftwareDevice(const DeviceConfig& config, NativeWindow*) { return std::make_unique<SoftwareDevice>(config); }
}
