// SPDX-License-Identifier: Apache-2.0
#include "RHI/null/NullDevice.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <string>
#include <variant>

#include "RHI/NativeWindow.hpp"

namespace rhi::Null {
    // The simulated GPU clock: steady nanoseconds since the process start (monotonic, like a
    // real GPU timestamp period's counter).
    uint64_t NowNs() {
        static const std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
        return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - start).count());
    }

    // ---- command list: records into a CommandStream ------------------------------------------
    class NullCommandList final : public ICommandList {
        public:
        // The desc's `name` points at caller-owned storage (the render graph's per-frame strings):
        // the recorded stream outlives it, so the name is copied into the list.
        void BeginRenderPass(const RenderPassDesc& d) override {
            m_inPass = true;
            m_passNames.push_back(d.name ? d.name : "");
            CmdBeginRenderPass copy{d};
            copy.desc.name = m_passNames.back().c_str();
            m_cmds.emplace_back(copy);
        }
        void EndRenderPass() override { m_inPass = false; m_cmds.emplace_back(CmdEndRenderPass{}); }
        void SetPipeline(PipelineHandle p) override { m_cmds.emplace_back(CmdSetPipeline{p}); }
        void SetBindGroup(uint32_t set, BindGroupHandle g, std::span<const uint32_t> offsets) override {
            m_cmds.emplace_back(CmdSetBindGroup{set, g, std::vector<uint32_t>(offsets.begin(), offsets.end())});
        }
        void SetVertexBuffer(uint32_t slot, BufferHandle b, uint64_t offset) override { m_cmds.emplace_back(CmdSetVertexBuffer{slot, b, offset}); }
        void SetIndexBuffer(BufferHandle b, IndexType t, uint64_t offset) override { m_cmds.emplace_back(CmdSetIndexBuffer{b, t, offset}); }
        void SetViewport(const Viewport& v) override { m_cmds.emplace_back(CmdSetViewport{v}); }
        void SetScissor(const Rect2D& r) override { m_cmds.emplace_back(CmdSetScissor{r}); }
        void SetStencilReference(uint32_t ref) override { m_cmds.emplace_back(CmdSetStencilReference{ref}); }
        void Draw(uint32_t vc, uint32_t ic, uint32_t fv, uint32_t fi) override { m_cmds.emplace_back(CmdDraw{vc, ic, fv, fi}); }
        void DrawIndexed(uint32_t ic, uint32_t inst, uint32_t fi, int32_t bv, uint32_t fInst) override {
            m_cmds.emplace_back(CmdDrawIndexed{ic, inst, fi, bv, fInst});
        }
        void DrawIndirect(BufferHandle args, uint64_t offset) override { m_cmds.emplace_back(CmdDrawIndirect{args, offset}); }
        // Phase 2: device-side count / dispatch args
        void DrawIndirectCount(BufferHandle args, BufferHandle count, uint32_t maxDraws, uint64_t argsOffset, uint64_t countOffset) override {
            m_cmds.emplace_back(CmdDrawIndirectCount{args, count, maxDraws, argsOffset, countOffset});
        }
        void DrawIndexedIndirectCount(BufferHandle args, BufferHandle count, uint32_t maxDraws, uint64_t argsOffset, uint64_t countOffset) override {
            m_cmds.emplace_back(CmdDrawIndexedIndirectCount{args, count, maxDraws, argsOffset, countOffset});
        }
        void DrawIndexedIndirect(BufferHandle args, uint64_t offset) override { m_cmds.emplace_back(CmdDrawIndexedIndirect{args, offset}); }
        void BeginComputePass(const char* name) override {
            m_inCompute = true;
            m_cmds.emplace_back(CmdBeginComputePass{name ? name : ""}); // the command owns the copy
        }
        void EndComputePass() override { m_inCompute = false; m_cmds.emplace_back(CmdEndComputePass{}); }
        void SetComputePipeline(ComputePipelineHandle p) override { m_cmds.emplace_back(CmdSetComputePipeline{p}); }
        void Dispatch(uint32_t x, uint32_t y, uint32_t z) override { m_cmds.emplace_back(CmdDispatch{x, y, z}); }
        void DispatchIndirect(BufferHandle args, uint64_t offset) override { m_cmds.emplace_back(CmdDispatchIndirect{args, offset}); }
        void CopyTextureToTexture(const TextureCopyRegion& region) override { m_cmds.emplace_back(CmdCopyTextureToTexture{region}); }
        void BlitTexture(const BlitRegion& region) override { m_cmds.emplace_back(CmdBlitTexture{region}); }
        void WriteTimestamp(QueryPoolHandle pool, uint32_t index) override { m_cmds.emplace_back(CmdWriteTimestamp{pool, index}); }
        void BeginQuery(QueryPoolHandle pool, uint32_t index) override { m_cmds.emplace_back(CmdBeginQuery{pool, index}); }
        void EndQuery(QueryPoolHandle pool, uint32_t index) override { m_cmds.emplace_back(CmdEndQuery{pool, index}); }
        void SetPushConstants(ShaderStage stages, std::span<const std::byte> data) override {
            m_cmds.emplace_back(CmdSetPushConstants{stages, std::vector<std::byte>(data.begin(), data.end())});
        }
        void CopyBuffer(BufferHandle s, BufferHandle d, uint64_t size, uint64_t so, uint64_t dof) override {
            m_cmds.emplace_back(CmdCopyBuffer{s, d, size, so, dof});
        }
        void CopyBufferToTexture(BufferHandle s, TextureHandle d, const TextureCopy& c) override { m_cmds.emplace_back(CmdCopyBufferToTexture{s, d, c}); }
        void CopyTextureToBuffer(TextureHandle s, BufferHandle d, const TextureCopy& c) override { m_cmds.emplace_back(CmdCopyTextureToBuffer{s, d, c}); }
        void GenerateMipmaps(TextureHandle t) override { m_cmds.emplace_back(CmdGenerateMipmaps{t}); }
        void PushDebugGroup(const char* n) override { m_cmds.emplace_back(CmdPushDebugGroup{n ? n : ""}); }
        void PopDebugGroup() override { m_cmds.emplace_back(CmdPopDebugGroup{}); }
        void RecordNative(std::function<void(const NativeCommandContext&)> fn) override {
            m_cmds.emplace_back(CmdNative{});
            if (fn) { NativeCommandContext ctx; ctx.inRenderPass = m_inPass; fn(ctx); } // api None, no native objects
        }

        struct Taken {
            CommandStream cmds;
            std::deque<std::string> passNames; // the name backings travel WITH the stream
        };
        Taken Take() {
            Taken out;
            out.cmds = std::move(m_cmds);
            m_cmds.clear();
            out.passNames = std::move(m_passNames);
            m_passNames.clear();
            return out;
        }

        private:
        CommandStream m_cmds;
        std::deque<std::string> m_passNames; // backings for the recorded pass names (see BeginRenderPass)
        bool m_inPass = false;
        bool m_inCompute = false;
    };

    // ---- device ------------------------------------------------------------------------------
    NullDevice::NullDevice(const DeviceConfig& config, uint32_t framesInFlight)
        : m_config(config), m_framesInFlight(framesInFlight), m_deferred(framesInFlight) {
        m_caps.api = GraphicsAPI::None;
        m_caps.clipDepthZeroToOne = true;
        m_caps.clipYDown = false;
        m_caps.minUniformOffsetAlignment = 256;
        m_caps.storageTextures = true;
        m_caps.maxTexture2D = 16384;
        m_caps.maxColorAttachments = kMaxColorAttachments;
        m_caps.maxBindGroups = kMaxBindGroups; // the default-limit tier (Dawn defaults to 4 sets)
        m_caps.msaaMask = 1 | 4;
        m_caps.compute = true;
        m_caps.asyncCompute = true;        // the null device simulates the dedicated async-compute queue
        m_caps.storageBuffers = true;
        m_caps.indirectDraw = true;
        m_caps.indirectFirstInstance = true;
        m_caps.readback = true;
        m_caps.timestampQueries = true;    // the CPU steady clock stands in for the GPU's counter
        m_caps.pipelineStatistics = true;  // the stream itself counts the simulation's counters
        m_caps.asyncReadback = true;       // the callback road works (Null delivers synchronously)
        m_caps.maxComputeWorkGroupCount = 65535;
    }

    NullDevice::~NullDevice() { m_deferred.Flush(); }

    GpuInfo NullDevice::GetGpuInfo() const {
        GpuInfo info;
        info.deviceName = "Null RHI device";
        info.vendor = "TitanForge";
        info.apiVersion = "n/a";
        return info;
    }

    BufferHandle NullDevice::CreateBuffer(const BufferDesc& d, std::span<const std::byte> initial) {
        BufferRecord r{d, d.name ? d.name : "", {}};
        if (!initial.empty()) {
            r.contents.assign(d.size, std::byte{0});
            std::memcpy(r.contents.data(), initial.data(), std::min<size_t>(initial.size(), r.contents.size()));
        }
        return Create(m_buffers, std::move(r));
    }

    TextureHandle NullDevice::CreateTexture(const TextureDesc& d, std::span<const std::byte> initial) {
        return Create(m_textures, TextureRecord{d, d.name ? d.name : "", initial.size()});
    }
    SamplerHandle NullDevice::CreateSampler(const SamplerDesc& d) { return Create(m_samplers, SamplerRecord{d}); }
    ShaderHandle NullDevice::CreateShader(const ShaderDesc& d) { return Create(m_shaders, ShaderRecord{d.stage, d.code.size()}); }
    BindLayoutHandle NullDevice::CreateBindLayout(const BindLayoutDesc& d) { return Create(m_bindLayouts, BindLayoutRecord{d}); }
    PipelineLayoutHandle NullDevice::CreatePipelineLayout(const PipelineLayoutDesc& d) { return Create(m_pipelineLayouts, PipelineLayoutRecord{d}); }
    BindGroupHandle NullDevice::CreateBindGroup(const BindGroupDesc& d) { return Create(m_bindGroups, BindGroupRecord{d}); }
    PipelineHandle NullDevice::CreateRenderPipeline(const RenderPipelineDesc& d) { return Create(m_pipelines, PipelineRecord{d}); }
    ComputePipelineHandle NullDevice::CreateComputePipeline(const ComputePipelineDesc& d) { return Create(m_computePipelines, ComputePipelineRecord{d}); }

    void NullDevice::WriteBuffer(BufferHandle h, uint64_t offset, std::span<const std::byte> data) {
        BufferRecord* r = m_buffers.Get(h);
        if (!r || offset + data.size() > r->desc.size) return; // the validation layer reports it; the Null device just ignores it
        if (r->contents.empty()) r->contents.assign(r->desc.size, std::byte{0});
        std::memcpy(r->contents.data() + offset, data.data(), data.size());
    }

    void NullDevice::WriteTexture(TextureHandle h, std::span<const std::byte> data) {
        if (TextureRecord* r = m_textures.Get(h)) r->bytesWritten += data.size();
    }

    const std::vector<std::byte>* NullDevice::BufferContents(BufferHandle h) const {
        const BufferRecord* r = m_buffers.Get(h);
        return r ? &r->contents : nullptr;
    }

    std::vector<std::byte> NullDevice::ReadBufferSync(BufferHandle h, uint64_t offset, uint64_t size) {
        const BufferRecord* r = m_buffers.Get(h);
        if (!r) return {};
        const uint64_t end = size ? std::min<uint64_t>(offset + size, r->desc.size) : r->desc.size;
        if (offset >= end) return {};
        const uint64_t availEnd = std::min<uint64_t>(end, static_cast<uint64_t>(r->contents.size()));
        if (offset >= availEnd) return std::vector<std::byte>(static_cast<size_t>(end - offset), std::byte{0}); // never written: zeros
        std::vector<std::byte> out(static_cast<size_t>(end - offset), std::byte{0});
        std::memcpy(out.data(), r->contents.data() + offset, static_cast<size_t>(availEnd - offset));
        return out;
    }

    // ---- M0: the simulated query pools -------------------------------------------------------------
    QueryPoolHandle NullDevice::CreateQueryPool(const QueryPoolDesc& d) {
        if (d.capacity == 0) return {}; // validation reports why; the raw device just refuses
        QueryPoolRecord r;
        r.desc = d;
        r.timestamps.assign(d.capacity, 0);
        r.stats.assign(d.capacity, PipelineStats{});
        r.written.assign(d.capacity, 0);
        return Create(m_queryPools, std::move(r));
    }

    std::vector<uint64_t> NullDevice::ResolveQueryPool(QueryPoolHandle h, uint32_t firstQuery, uint32_t count) {
        const QueryPoolRecord* r = m_queryPools.Get(h);
        if (!r || firstQuery >= r->desc.capacity) return {};
        const uint32_t n = count ? std::min(count, r->desc.capacity - firstQuery) : r->desc.capacity - firstQuery;
        if (r->desc.kind == QueryKind::PipelineStatistics) {
            std::vector<uint64_t> out;
            out.reserve(size_t(n) * kPipelineStatsCounters);
            for (uint32_t i = firstQuery; i < firstQuery + n; ++i) {
                const PipelineStats& s = r->stats[i]; // zero until a query wrote it
                out.insert(out.end(), {s.inputVertices, s.inputPrimitives, s.vertexInvocations,
                                       s.fragmentInvocations, s.computeInvocations});
            }
            return out;
        }
        return std::vector<uint64_t>(r->timestamps.begin() + firstQuery, r->timestamps.begin() + firstQuery + n);
    }

    PipelineStats NullDevice::ResolveStats(QueryPoolHandle h) {
        const QueryPoolRecord* r = m_queryPools.Get(h);
        if (!r || r->desc.kind != QueryKind::PipelineStatistics) return {};
        PipelineStats sum; // several queried slots sum, like one measured range per slot
        for (size_t i = 0; i < r->stats.size(); ++i)
            if (r->written[i]) {
                sum.inputVertices += r->stats[i].inputVertices;
                sum.inputPrimitives += r->stats[i].inputPrimitives;
                sum.vertexInvocations += r->stats[i].vertexInvocations;
                sum.fragmentInvocations += r->stats[i].fragmentInvocations;
                sum.computeInvocations += r->stats[i].computeInvocations;
            }
        return sum;
    }

    void NullDevice::ResetQueryPool(QueryPoolHandle h) {
        if (QueryPoolRecord* r = m_queryPools.Get(h)) {
            std::fill(r->timestamps.begin(), r->timestamps.end(), 0);
            std::fill(r->stats.begin(), r->stats.end(), PipelineStats{});
            // uint8_t{0}, not 0: a plain int sentinel makes MSVC's generic std::fill loop
            // narrow int -> unsigned char inside <xutility> (C4244, an error under /WX).
            std::fill(r->written.begin(), r->written.end(), uint8_t{0});
        }
    }

    void NullDevice::ReadBufferAsync(BufferHandle h, uint64_t offset, uint64_t size,
                                     std::function<void(std::vector<std::byte>)> onReady) {
        if (!onReady) return;
        onReady(ReadBufferSync(h, offset, size)); // the Null "GPU" is the CPU: the bytes exist now
    }

    DeviceStats NullDevice::GetStats() const {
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
        m_buffers.ForEach([&](BufferHandle, const BufferRecord& r) { s.bufferBytes += r.desc.size; });
        m_textures.ForEach([&](TextureHandle, const TextureRecord& r) {
            // the whole mip chain, like GenerateMipmaps builds it (dimensions never drop below 1)
            uint32_t w = std::max(1u, r.desc.width), h = std::max(1u, r.desc.height);
            for (uint32_t level = 0; level < r.desc.mipLevels; ++level) {
                s.textureBytes += FormatBytesForExtent(r.desc.format, w, h);
                w = std::max(1u, w >> 1);
                h = std::max(1u, h >> 1);
            }
        });
        s.frameIndex = m_frameIndex;
        // one draw per Draw/DrawIndexed/indirect command in the last submitted stream
        if (!m_submitted.empty())
            for (const auto& cmd : m_submitted.back())
                if (std::holds_alternative<CmdDraw>(cmd) || std::holds_alternative<CmdDrawIndexed>(cmd)
                    || std::holds_alternative<CmdDrawIndirect>(cmd) || std::holds_alternative<CmdDrawIndexedIndirect>(cmd)
                    || std::holds_alternative<CmdDrawIndirectCount>(cmd) || std::holds_alternative<CmdDrawIndexedIndirectCount>(cmd)
                    || std::holds_alternative<CmdDispatchIndirect>(cmd))
                    ++s.counters.draws;
        return s;
    }

    // ---- Phase 4: loss + leak report -----------------------------------------------------------------
    void NullDevice::InjectDeviceLossForTesting() {
        // No log line: titan_rhi stays spdlog-free (Validation reports through its handler;
        // tests assert on IsDeviceLost() / frames-skipped directly).
        m_lost = true;
    }

    std::vector<std::string> NullDevice::DescribeLiveResources() const {
        std::vector<std::string> out;
        m_buffers.ForEach([&](BufferHandle, const BufferRecord& r) { out.push_back("buffer '" + r.name + "'"); });
        m_textures.ForEach([&](TextureHandle, const TextureRecord& r) { out.push_back("texture '" + r.name + "'"); });
        m_samplers.ForEach([&](SamplerHandle, const SamplerRecord& r) {
            out.push_back(std::string("sampler '") + (r.desc.name ? r.desc.name : "") + "'"); });
        m_shaders.ForEach([&](ShaderHandle, const ShaderRecord&) { out.push_back("shader"); });
        m_bindLayouts.ForEach([&](BindLayoutHandle, const BindLayoutRecord&) { out.push_back("bind layout"); });
        m_pipelineLayouts.ForEach([&](PipelineLayoutHandle, const PipelineLayoutRecord&) { out.push_back("pipeline layout"); });
        m_bindGroups.ForEach([&](BindGroupHandle, const BindGroupRecord&) { out.push_back("bind group"); });
        m_pipelines.ForEach([&](PipelineHandle, const PipelineRecord& r) {
            out.push_back(std::string("pipeline '") + (r.desc.name ? r.desc.name : "") + "'"); });
        m_computePipelines.ForEach([&](ComputePipelineHandle, const ComputePipelineRecord&) { out.push_back("compute pipeline"); });
        return out;
    }

    // ---- Phase 6: readable traces of the last submitted streams --------------------------------------
    namespace {
        // One command -> one line, stable grammar: "Draw 36 x1", "SetBindGroup 0", "BeginRenderPass 'name'".
        // The frame-dump hook (F12 / --dump-frames) writes exactly these lines, and the replay test
        // parses them back, so the format is a contract, not a debug print.
        void FormatCommand(const Command& cmd, std::string& out) {
            auto visit = [&](const auto& c) {
                using T = std::decay_t<decltype(c)>;
                if constexpr (std::is_same_v<T, CmdBeginRenderPass>) {
                    out = "BeginRenderPass '"; out += c.desc.name ? c.desc.name : ""; out += "'";
                } else if constexpr (std::is_same_v<T, CmdEndRenderPass>) out = "EndRenderPass";
                else if constexpr (std::is_same_v<T, CmdSetPipeline>) out = "SetPipeline";
                else if constexpr (std::is_same_v<T, CmdSetBindGroup>) out = "SetBindGroup " + std::to_string(c.set);
                else if constexpr (std::is_same_v<T, CmdSetVertexBuffer>) out = "SetVertexBuffer " + std::to_string(c.slot);
                else if constexpr (std::is_same_v<T, CmdSetIndexBuffer>) out = "SetIndexBuffer";
                else if constexpr (std::is_same_v<T, CmdSetViewport>) out = "SetViewport";
                else if constexpr (std::is_same_v<T, CmdSetScissor>) out = "SetScissor";
                else if constexpr (std::is_same_v<T, CmdSetStencilReference>) out = "SetStencilReference " + std::to_string(c.reference);
                else if constexpr (std::is_same_v<T, CmdDraw>) out = "Draw " + std::to_string(c.vertexCount) + " x" + std::to_string(c.instanceCount);
                else if constexpr (std::is_same_v<T, CmdDrawIndexed>) out = "DrawIndexed " + std::to_string(c.indexCount) + " x" + std::to_string(c.instanceCount);
                else if constexpr (std::is_same_v<T, CmdDrawIndirect>) out = "DrawIndirect";
                else if constexpr (std::is_same_v<T, CmdDrawIndirectCount>) out = "DrawIndirectCount";
                else if constexpr (std::is_same_v<T, CmdDrawIndexedIndirectCount>) out = "DrawIndexedIndirectCount";
                else if constexpr (std::is_same_v<T, CmdDispatchIndirect>) out = "DispatchIndirect";
                else if constexpr (std::is_same_v<T, CmdDrawIndexedIndirect>) out = "DrawIndexedIndirect";
                else if constexpr (std::is_same_v<T, CmdBeginComputePass>) out = "BeginComputePass '" + c.name + "'";
                else if constexpr (std::is_same_v<T, CmdEndComputePass>) out = "EndComputePass";
                else if constexpr (std::is_same_v<T, CmdSetComputePipeline>) out = "SetComputePipeline";
                else if constexpr (std::is_same_v<T, CmdDispatch>) out = "Dispatch " + std::to_string(c.x) + "," + std::to_string(c.y) + "," + std::to_string(c.z);
                else if constexpr (std::is_same_v<T, CmdCopyTextureToTexture>) out = "CopyTextureToTexture";
                else if constexpr (std::is_same_v<T, CmdBlitTexture>) out = "BlitTexture";
                else if constexpr (std::is_same_v<T, CmdWriteTimestamp>) out = "WriteTimestamp";
                else if constexpr (std::is_same_v<T, CmdBeginQuery>) out = "BeginQuery";
                else if constexpr (std::is_same_v<T, CmdEndQuery>) out = "EndQuery";
                else if constexpr (std::is_same_v<T, CmdSetPushConstants>) out = "SetPushConstants";
                else if constexpr (std::is_same_v<T, CmdCopyBuffer>) out = "CopyBuffer " + std::to_string(c.size);
                else if constexpr (std::is_same_v<T, CmdCopyBufferToTexture>) out = "CopyBufferToTexture";
                else if constexpr (std::is_same_v<T, CmdCopyTextureToBuffer>) out = "CopyTextureToBuffer";
                else if constexpr (std::is_same_v<T, CmdGenerateMipmaps>) out = "GenerateMipmaps";
                else if constexpr (std::is_same_v<T, CmdPushDebugGroup>) out = "PushDebugGroup '" + c.name + "'";
                else if constexpr (std::is_same_v<T, CmdPopDebugGroup>) out = "PopDebugGroup";
                else if constexpr (std::is_same_v<T, CmdNative>) out = "RecordNative";
                else out = "Unknown";
            };
            std::visit(visit, cmd);
        }

        void FormatStream(const CommandStream& stream, std::vector<std::string>& out) {
            for (const auto& cmd : stream) {
                std::string line;
                FormatCommand(cmd, line);
                out.push_back(std::move(line));
            }
        }
    }

    std::vector<std::string> NullDevice::RecentFrameTraces() const {
        constexpr size_t kMaxTracedLists = 4; // the last few submitted lists (a frame is 1-3)
        std::vector<std::string> out;
        const size_t first = m_submitted.size() > kMaxTracedLists ? m_submitted.size() - kMaxTracedLists : 0;
        for (size_t i = first; i < m_submitted.size(); ++i) FormatStream(m_submitted[i], out);
        return out;
    }

    size_t NullDevice::TextureBytesWritten(TextureHandle h) const {
        const TextureRecord* r = m_textures.Get(h);
        return r ? r->bytesWritten : 0;
    }

    std::unique_ptr<ICommandList> NullDevice::CreateCommandList() { return std::make_unique<NullCommandList>(); }

    std::unique_ptr<ISwapchain> NullDevice::CreateSwapchain(NativeWindow* window, const SwapchainDesc& desc) {
        SwapchainDesc d = desc;
        if (window && (d.width == 0 || d.height == 0)) {
            const Extent2D px = window->GetPixelSize();
            d.width = px.width;
            d.height = px.height;
        }
        return std::make_unique<NullSwapchain>(*this, d);
    }

    void NullDevice::BeginFrame() {
        m_inFrame = true;
        ++m_frameIndex;
        m_deferred.BeginFrame();
    }

    void NullDevice::Submit(ICommandList& commands) {
        // A lost device silently swallows the frame, exactly like the real backends: the app's
        // loop keeps running (it must not crash on a dead GPU) while the recreate path runs.
        if (m_lost) return;
        if (auto* list = dynamic_cast<NullCommandList*>(&commands)) {
            NullCommandList::Taken taken = list->Take();
            m_passNameStorage.push_back(std::move(taken.passNames)); // element addresses survive the move
            // Simulate the copy commands on the CPU-side contents (WriteBuffer already keeps
            // them): the conformance suite / golden harness round-trip data through Null
            // devices, so buffer->buffer and buffer->texture writes must land like on a GPU.
            // The query pools simulate their half of the feature too: timestamps come from
            // the steady clock, the statistics count what the recorded stream knows (the
            // fragment stage has no simulation, so its counter stays 0 — documented).
            struct ActiveStats { QueryPoolRecord* pool; uint32_t index; };
            std::vector<ActiveStats> activeStats;
            const auto countVertices = [&](uint64_t vertices, uint64_t instances) {
                for (const ActiveStats& a : activeStats) {
                    PipelineStats& s = a.pool->stats[a.index];
                    s.inputVertices += vertices * instances;
                    s.vertexInvocations = s.inputVertices;
                    s.inputPrimitives += (vertices / 3) * instances; // triangles: the Null stream knows no other topology count
                }
            };
            for (const auto& cmd : taken.cmds) {
                if (const auto* copy = std::get_if<CmdCopyBuffer>(&cmd)) {
                    BufferRecord* src = m_buffers.Get(copy->src);
                    BufferRecord* dst = m_buffers.Get(copy->dst);
                    if (!src || !dst || copy->size == 0) continue;
                    const uint64_t size = std::min<uint64_t>(copy->size, src->desc.size - std::min(copy->srcOffset, src->desc.size));
                    if (copy->srcOffset + size > src->desc.size || copy->dstOffset + size > dst->desc.size) continue; // validation reports it
                    if (src->contents.empty()) src->contents.assign(src->desc.size, std::byte{0});
                    if (dst->contents.empty()) dst->contents.assign(dst->desc.size, std::byte{0});
                    std::memcpy(dst->contents.data() + copy->dstOffset, src->contents.data() + copy->srcOffset,
                                static_cast<size_t>(size));
                } else if (const auto* upload = std::get_if<CmdCopyBufferToTexture>(&cmd)) {
                    if (TextureRecord* tex = m_textures.Get(upload->dst)) tex->bytesWritten += static_cast<size_t>(FormatBytesForExtent(tex->desc.format, upload->copy.width, upload->copy.height));
                } else if (const auto* ts = std::get_if<CmdWriteTimestamp>(&cmd)) {
                    if (QueryPoolRecord* pool = m_queryPools.Get(ts->pool); pool && ts->index < pool->desc.capacity && pool->desc.kind == QueryKind::Timestamps) {
                        pool->timestamps[ts->index] = NowNs();
                        pool->written[ts->index] = 1;
                    }
                } else if (const auto* begin = std::get_if<CmdBeginQuery>(&cmd)) {
                    if (QueryPoolRecord* pool = m_queryPools.Get(begin->pool); pool && begin->index < pool->desc.capacity && pool->desc.kind == QueryKind::PipelineStatistics) {
                        pool->stats[begin->index] = PipelineStats{};
                        pool->written[begin->index] = 1;
                        activeStats.push_back({pool, begin->index});
                    }
                } else if (const auto* end = std::get_if<CmdEndQuery>(&cmd)) {
                    const QueryPoolRecord* pool = m_queryPools.Get(end->pool);
                    std::erase_if(activeStats, [pool, end](const ActiveStats& a) { return a.pool == pool && a.index == end->index; });
                } else if (const auto* draw = std::get_if<CmdDraw>(&cmd)) {
                    countVertices(draw->vertexCount, draw->instanceCount);
                } else if (const auto* drawIndexed = std::get_if<CmdDrawIndexed>(&cmd)) {
                    countVertices(drawIndexed->indexCount, drawIndexed->instanceCount);
                } else if (const auto* dispatch = std::get_if<CmdDispatch>(&cmd)) {
                    for (const ActiveStats& a : activeStats)
                        a.pool->stats[a.index].computeInvocations += uint64_t(dispatch->x) * dispatch->y * dispatch->z;
                }
                // CmdCopyTextureToBuffer: the Null device has no texture contents to copy (the
                // target stays zeroed), which is exactly what the golden runner on Null asserts.
            }
            m_submitted.push_back(std::move(taken.cmds));
        }
    }

    void NullDevice::EndFrame() { m_inFrame = false; }

    void NullDevice::WaitIdle() { m_deferred.Flush(); }

    // ---- swapchain ---------------------------------------------------------------------------
    NullSwapchain::NullSwapchain(IDevice& device, const SwapchainDesc& desc)
        : m_device(device),
          m_format(desc.preferredFormat == Format::Undefined ? Format::BGRA8Unorm : desc.preferredFormat),
          m_width(desc.width), m_height(desc.height) {
        Recreate();
    }

    NullSwapchain::~NullSwapchain() {
        if (m_backBuffer) m_device.Destroy(m_backBuffer);
    }

    void NullSwapchain::Recreate() {
        if (m_backBuffer) m_device.Destroy(m_backBuffer);
        m_backBuffer = {};
        if (m_width == 0 || m_height == 0) return; // minimized
        TextureDesc td;
        td.width = m_width;
        td.height = m_height;
        td.format = m_format;
        td.usage = TextureUsage::RenderTarget | TextureUsage::CopySrc;
        td.name = "NullSwapchain.backbuffer";
        m_backBuffer = m_device.CreateTexture(td);
    }

    std::optional<BackBuffer> NullSwapchain::Acquire() {
        if (!m_surface || !m_backBuffer) return std::nullopt;
        // The device itself is gone: every frame is skipped until the app rebuilds the renderer.
        if (m_device.IsDeviceLost()) return std::nullopt;
        m_acquired = true;
        return BackBuffer{m_backBuffer, m_width, m_height, m_format};
    }

    void NullSwapchain::Present() {
        if (!m_acquired) return;
        m_acquired = false;
        ++m_presented;
    }

    void NullSwapchain::Resize(uint32_t width, uint32_t height) {
        if (width == m_width && height == m_height) return;
        m_width = width;
        m_height = height;
        m_acquired = false;
        Recreate();
    }
}
