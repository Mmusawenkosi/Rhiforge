#include "test/InternalChecks.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <vector>
#include "render/Shaders.hpp"

namespace testbed {
    namespace {
        using Rgba = std::array<int, 4>;
        constexpr auto kFormat = rhi::Format::RGBA8Unorm;
        constexpr auto kUsage = rhi::TextureUsage::Sampled | rhi::TextureUsage::CopySrc | rhi::TextureUsage::CopyDst
                              | rhi::TextureUsage::RenderTarget;

        // Rows are read 256-byte aligned, the strictest backend rule. Widths here are at most 64.
        constexpr uint32_t kRow = 256;

        std::vector<std::byte> Read(CheckContext& c, rhi::TextureHandle texture, uint32_t mip, uint32_t size) {
            const auto buffer = c.device.CreateBuffer({.size = uint64_t{kRow} * size, .usage = rhi::BufferUsage::CopyDst,
                                                       .memory = rhi::MemoryType::Readback, .name = "check.readback"}, {});
            auto commands = c.device.CreateCommandList();
            rhi::TextureCopy copy;
            copy.bytesPerRow = kRow;
            copy.mipLevel = mip;
            copy.width = copy.height = size;
            commands->CopyTextureToBuffer(texture, buffer, copy);
            c.device.Submit(*commands);
            c.device.WaitIdle();
            auto data = c.device.ReadBufferSync(buffer);
            c.device.Destroy(buffer);
            if (c.corrupt && !data.empty()) data[0] ^= std::byte{0x80};
            return data;
        }

        bool Expect(CheckContext& c, const std::vector<std::byte>& data, uint32_t x, uint32_t y, Rgba want, const char* what, int tolerance = 3) {
            const size_t at = size_t{y} * kRow + x * 4;
            if (at + 4 > data.size()) { c.why = std::string(what) + ": readback failed"; return false; }
            for (int i = 0; i < 4; ++i) {
                const int got = std::to_integer<int>(data[at + i]);
                if (std::abs(got - want[i]) <= tolerance) continue;
                char text[160];
                std::snprintf(text, sizeof(text), "%s: pixel (%u,%u) channel %d is %d, expected %d", what, x, y, i, got, want[i]);
                c.why = text;
                return false;
            }
            return true;
        }

        // A square RGBA8 texture whose texels come from `color(x, y)`.
        template <class F>
        rhi::TextureHandle Make(CheckContext& c, uint32_t size, uint32_t mips, F color) {
            std::vector<uint8_t> pixels;
            for (uint32_t y = 0; y < size; ++y)
                for (uint32_t x = 0; x < size; ++x)
                    for (int v : color(x, y)) pixels.push_back(static_cast<uint8_t>(v));
            return c.device.CreateTexture({.width = size, .height = size, .mipLevels = mips, .format = kFormat,
                                           .usage = kUsage, .name = "check.texture"}, std::as_bytes(std::span(pixels)));
        }

        // Left half red, top half green, blue a 1-pixel checkerboard: every mip has a known value,
        // and the checkerboard only averages to grey if the downsample really filters.
        CheckResult Mipmaps(CheckContext& c) {
            const auto texture = Make(c, 64, 7, [](uint32_t x, uint32_t y) {
                return Rgba{x < 32 ? 200 : 0, y < 32 ? 100 : 0, (x + y) % 2 ? 255 : 0, 255};
            });
            auto commands = c.device.CreateCommandList();
            commands->GenerateMipmaps(texture);
            c.device.Submit(*commands);
            c.device.WaitIdle();
            bool ok = true;
            for (uint32_t mip = 1; ok && mip < 7; ++mip) {
                const uint32_t size = 64u >> mip;
                const auto data = Read(c, texture, mip, size);
                if (size == 1) ok = Expect(c, data, 0, 0, {100, 50, 128, 255}, "1x1 mip");
                else
                    ok = Expect(c, data, 0, 0, {200, 100, 128, 255}, "top-left")
                      && Expect(c, data, size - 1, 0, {0, 100, 128, 255}, "top-right")
                      && Expect(c, data, 0, size - 1, {200, 0, 128, 255}, "bottom-left")
                      && Expect(c, data, size - 1, size - 1, {0, 0, 128, 255}, "bottom-right");
                if (!ok) c.why = "mip " + std::to_string(mip) + ", " + c.why;
            }
            c.device.Destroy(texture);
            if (!ok) return CheckResult::Fail;

            // Columns in pairs (0 0 255 255 ...): mip 1 must alternate exactly. Sampling one source texel
            // off-centre would mix each pair and give grey.
            const auto stripes = Make(c, 16, 2, [](uint32_t x, uint32_t) { const int v = (x / 2) % 2 ? 255 : 0; return Rgba{v, v, v, 255}; });
            auto again = c.device.CreateCommandList();
            again->GenerateMipmaps(stripes);
            c.device.Submit(*again);
            c.device.WaitIdle();
            const auto half = Read(c, stripes, 1, 8);
            const bool aligned = Expect(c, half, 0, 0, {0, 0, 0, 255}, "stripes") && Expect(c, half, 1, 0, {255, 255, 255, 255}, "stripes")
                              && Expect(c, half, 4, 4, {0, 0, 0, 255}, "stripes") && Expect(c, half, 5, 4, {255, 255, 255, 255}, "stripes");
            c.device.Destroy(stripes);
            return aligned ? CheckResult::Pass : CheckResult::Fail;
        }

        // Catches flipped or offset UVs and wrong rectangles.
        CheckResult Blit(CheckContext& c) {
            constexpr Rgba red{255, 0, 0, 255}, green{0, 255, 0, 255}, blue{0, 0, 255, 255}, white{255, 255, 255, 255},
                           grey{40, 40, 40, 255};
            const auto source = Make(c, 4, 1, [&](uint32_t x, uint32_t y) { return y < 2 ? (x < 2 ? red : green) : (x < 2 ? blue : white); });
            const auto whole = Make(c, 16, 1, [&](uint32_t, uint32_t) { return grey; });
            const auto part = Make(c, 16, 1, [&](uint32_t, uint32_t) { return grey; });
            auto commands = c.device.CreateCommandList();
            rhi::BlitRegion region;
            region.src = source;
            region.dst = whole;
            region.filter = rhi::FilterMode::Nearest;
            commands->BlitTexture(region);
            region.dst = part;
            region.srcRect = {2, 0, 2, 2}; // the green quadrant
            region.dstRect = {4, 8, 8, 4};
            commands->BlitTexture(region);
            c.device.Submit(*commands);
            c.device.WaitIdle();
            const auto a = Read(c, whole, 0, 16), b = Read(c, part, 0, 16);
            const bool ok = Expect(c, a, 0, 0, red, "scaled") && Expect(c, a, 7, 7, red, "scaled")
                && Expect(c, a, 8, 7, green, "scaled") && Expect(c, a, 7, 8, blue, "scaled") && Expect(c, a, 15, 15, white, "scaled")
                && Expect(c, b, 4, 8, green, "rect") && Expect(c, b, 11, 11, green, "rect")
                && Expect(c, b, 3, 8, grey, "outside rect") && Expect(c, b, 12, 11, grey, "outside rect")
                && Expect(c, b, 4, 7, grey, "outside rect") && Expect(c, b, 4, 12, grey, "outside rect");
            for (auto texture : {source, whole, part}) c.device.Destroy(texture);
            return ok ? CheckResult::Pass : CheckResult::Fail;
        }

        // Resolve a 4x depth buffer (left half near, right half cleared far), then draw at mid depth
        // against the resolved copy: only the right half may pass.
        CheckResult DepthResolve(CheckContext& c) {
            const auto caps = c.device.GetCaps();
            if (!caps.depthResolve || !(caps.msaaMask & 4)) { c.why = "no 4x depth resolve on this backend"; return CheckResult::Skip; }
            using rhi::TextureUsage;
            constexpr auto depthFormat = rhi::Format::Depth32Float;
            constexpr uint32_t kSize = 64;
            const auto msColor = c.device.CreateTexture({.width = kSize, .height = kSize, .format = kFormat,
                .usage = TextureUsage::RenderTarget, .samples = 4, .name = "check.msColor"}, {});
            const auto msDepth = c.device.CreateTexture({.width = kSize, .height = kSize, .format = depthFormat,
                .usage = TextureUsage::DepthStencil | TextureUsage::Sampled, .samples = 4, .name = "check.msDepth"}, {});
            const auto depth = c.device.CreateTexture({.width = kSize, .height = kSize, .format = depthFormat,
                .usage = TextureUsage::DepthStencil | TextureUsage::Sampled, .name = "check.depth"}, {});
            const auto color = c.device.CreateTexture({.width = kSize, .height = kSize, .format = kFormat,
                .usage = kUsage, .name = "check.color"}, {});

            const float quads[] = {
                // left half at z = 0.25, red
                -1, -1, 0.25f, 1, 0, 0,   0, -1, 0.25f, 1, 0, 0,   0, 1, 0.25f, 1, 0, 0,
                -1, -1, 0.25f, 1, 0, 0,   0,  1, 0.25f, 1, 0, 0,  -1, 1, 0.25f, 1, 0, 0,
                // fullscreen at z = 0.5, green
                -1, -1, 0.5f, 0, 1, 0,   3, -1, 0.5f, 0, 1, 0,  -1, 3, 0.5f, 0, 1, 0};
            const auto vertices = c.device.CreateBuffer({.size = sizeof(quads), .usage = rhi::BufferUsage::Vertex,
                                                         .name = "check.quads"}, std::as_bytes(std::span(quads)));
            const auto write = CreateColorPipeline(c.device, c.api, kFormat, {depthFormat, rhi::CompareOp::Always, true, 4});
            const auto test = CreateColorPipeline(c.device, c.api, kFormat, {depthFormat, rhi::CompareOp::Less, false, 1});

            auto commands = c.device.CreateCommandList();
            rhi::RenderPassDesc first;
            first.colorCount = 1;
            first.colors[0].target = msColor;
            first.depth.target = msDepth;
            first.depth.resolveTarget = depth;
            commands->BeginRenderPass(first);
            commands->SetPipeline(write);
            commands->SetVertexBuffer(0, vertices);
            commands->Draw(6);
            commands->EndRenderPass();
            rhi::RenderPassDesc second;
            second.colorCount = 1;
            second.colors[0].target = color;
            second.colors[0].clear = {0, 0, 0, 1};
            second.depth.target = depth;
            second.depth.load = rhi::LoadOp::Load;
            commands->BeginRenderPass(second);
            commands->SetPipeline(test);
            commands->SetVertexBuffer(0, vertices);
            commands->Draw(3, 1, 6);
            commands->EndRenderPass();
            c.device.Submit(*commands);
            c.device.WaitIdle();

            const auto data = Read(c, color, 0, kSize);
            constexpr Rgba black{0, 0, 0, 255}, green{0, 255, 0, 255};
            const bool ok = Expect(c, data, 0, 0, black, "near half") && Expect(c, data, 30, 60, black, "near half")
                         && Expect(c, data, 33, 3, green, "far half") && Expect(c, data, 63, 63, green, "far half");
            // On failure, measure what was resolved: a draw at depth z passes only where z < resolved depth.
            if (!ok) {
                for (const uint32_t px : {16u, 48u}) {
                    float above = 0;
                    for (const float z : {0.0001f, 0.2f, 0.3f, 0.9f}) {
                        const float probe[] = {-1, -1, z, 0, 1, 0,  3, -1, z, 0, 1, 0,  -1, 3, z, 0, 1, 0};
                        const auto buffer = c.device.CreateBuffer({.size = sizeof(probe), .usage = rhi::BufferUsage::Vertex,
                                                                   .name = "check.probe"}, std::as_bytes(std::span(probe)));
                        auto again = c.device.CreateCommandList();
                        again->BeginRenderPass(second);
                        again->SetPipeline(test);
                        again->SetVertexBuffer(0, buffer);
                        again->Draw(3);
                        again->EndRenderPass();
                        c.device.Submit(*again);
                        c.device.WaitIdle();
                        const auto seen = Read(c, color, 0, kSize);
                        const size_t at = size_t{32} * kRow + px * 4 + 1;
                        if (at < seen.size() && std::to_integer<int>(seen[at]) > 127) above = z;
                        c.device.Destroy(buffer);
                    }
                    char text[120];
                    std::snprintf(text, sizeof(text), "; %s half: resolved depth %s %g (expected %s)", px < 32 ? "near" : "far",
                                  above > 0 ? "is above" : "is not above", above > 0 ? above : 0.0001f, px < 32 ? "0.25" : "1.0");
                    c.why += text;
                }
            }
            c.device.Destroy(vertices);
            c.device.Destroy(write);
            c.device.Destroy(test);
            for (auto texture : {msColor, msDepth, depth, color}) c.device.Destroy(texture);
            return ok ? CheckResult::Pass : CheckResult::Fail;
        }

        // One check per row of the backend feature table. A backend whose caps say no is skipped.
        CheckResult Unsupported(CheckContext& c, const char* why) { c.why = why; return CheckResult::Skip; }

        constexpr Rgba kBlack{0, 0, 0, 255}, kGreen{0, 255, 0, 255};

        rhi::TextureHandle Target(CheckContext& c, uint32_t samples = 1) {
            const auto usage = samples > 1 ? rhi::TextureUsage::RenderTarget : kUsage;
            return c.device.CreateTexture({.width = 16, .height = 16, .format = kFormat, .usage = usage,
                                           .samples = samples, .name = "check.target"}, {});
        }

        rhi::BufferHandle Data(CheckContext& c, std::span<const std::byte> bytes, rhi::BufferUsage usage) {
            return c.device.CreateBuffer({.size = bytes.size(), .usage = usage, .name = "check.data"}, bytes);
        }

        rhi::RenderPassDesc ClearBlack(rhi::TextureHandle target) {
            rhi::RenderPassDesc pass;
            pass.colorCount = 1;
            pass.colors[0].target = target;
            pass.colors[0].clear = {0, 0, 0, 1};
            return pass;
        }

        void Finish(CheckContext& c, rhi::ICommandList& commands) {
            c.device.Submit(commands);
            c.device.WaitIdle();
        }

        // Green triangles in the position + color layout of CreateColorPipeline.
        constexpr float kLeftHalf[] = {-1, -1, 0, 0, 1, 0,  0, -1, 0, 0, 1, 0,  0, 1, 0, 0, 1, 0,
                                       -1, -1, 0, 0, 1, 0,  0,  1, 0, 0, 1, 0, -1, 1, 0, 0, 1, 0};
        constexpr float kFullscreen[] = {-1, -1, 0, 0, 1, 0,  3, -1, 0, 0, 1, 0,  -1, 3, 0, 0, 1, 0};

        CheckResult MipUpload(CheckContext& c) {
            const auto texture = Make(c, 8, 2, [](uint32_t, uint32_t) { return kBlack; });
            std::vector<uint8_t> green;
            for (int i = 0; i < 16; ++i)
                for (int v : kGreen) green.push_back(static_cast<uint8_t>(v));
            c.device.WriteTextureMip(texture, 1, std::as_bytes(std::span(green)));
            c.device.WaitIdle();
            const auto data = Read(c, texture, 1, 4);
            const bool ok = Expect(c, data, 0, 0, kGreen, "mip 1") && Expect(c, data, 3, 3, kGreen, "mip 1");
            c.device.Destroy(texture);
            return ok ? CheckResult::Pass : CheckResult::Fail;
        }

        CheckResult AsyncReadback(CheckContext& c) {
            if (!c.device.GetCaps().asyncReadback) return Unsupported(c, "no async readback");
            const uint32_t words[] = {1, 2, 3, 4};
            const auto source = Data(c, std::as_bytes(std::span(words)), rhi::BufferUsage::CopySrc);
            const auto readback = c.device.CreateBuffer({.size = sizeof(words), .usage = rhi::BufferUsage::CopyDst,
                                                         .memory = rhi::MemoryType::Readback, .name = "check.async"}, {});
            auto commands = c.device.CreateCommandList();
            commands->CopyBuffer(source, readback, sizeof(words));
            Finish(c, *commands);
            bool done = false;
            std::vector<std::byte> got;
            c.device.ReadBufferAsync(readback, 0, sizeof(words), [&](std::vector<std::byte> bytes) { got = std::move(bytes); done = true; });
            for (int i = 0; !done && i < 2000; ++i) {
                c.device.Pump();
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            const bool ok = done && std::ranges::equal(got, std::as_bytes(std::span(words)));
            if (!ok) c.why = done ? "wrong bytes" : "callback never ran";
            c.device.Destroy(source);
            if (done) c.device.Destroy(readback);
            return ok ? CheckResult::Pass : CheckResult::Fail;
        }

        // Creation only: a pixel test needs a compute shader per backend.
        CheckResult StorageTexture(CheckContext& c) {
            if (!c.device.GetCaps().storageTextures) return Unsupported(c, "no storage textures");
            const auto texture = c.device.CreateTexture({.width = 16, .height = 16, .format = kFormat,
                .usage = rhi::TextureUsage::Storage | rhi::TextureUsage::Sampled, .name = "check.storage"}, {});
            if (!texture) { c.why = "creation failed"; return CheckResult::Fail; }
            c.device.Destroy(texture);
            return CheckResult::Pass;
        }

        // Two draws in the args buffer, a count of 1: only the first (left half) may appear.
        CheckResult IndirectCount(CheckContext& c) {
            if (!c.device.GetCaps().indirectCount) return Unsupported(c, "no indirect count");
            float vertices[36 + 18];
            std::ranges::copy(kLeftHalf, vertices);
            std::ranges::copy(kFullscreen, vertices + 36);
            const rhi::DrawIndirectArgs args[] = {{.vertexCount = 6}, {.vertexCount = 3, .firstVertex = 6}};
            const uint32_t count = 1;
            const auto vertexBuffer = Data(c, std::as_bytes(std::span(vertices)), rhi::BufferUsage::Vertex);
            const auto argsBuffer = Data(c, std::as_bytes(std::span(args)), rhi::BufferUsage::Indirect);
            const auto countBuffer = Data(c, std::as_bytes(std::span(&count, 1)), rhi::BufferUsage::Indirect);
            const auto pipeline = CreateColorPipeline(c.device, c.api, kFormat);
            const auto target = Target(c);
            auto commands = c.device.CreateCommandList();
            commands->BeginRenderPass(ClearBlack(target));
            commands->SetPipeline(pipeline);
            commands->SetVertexBuffer(0, vertexBuffer);
            commands->DrawIndirectCount(argsBuffer, countBuffer, 2);
            commands->EndRenderPass();
            Finish(c, *commands);
            const auto data = Read(c, target, 0, 16);
            const bool ok = Expect(c, data, 2, 8, kGreen, "counted draw") && Expect(c, data, 13, 8, kBlack, "uncounted draw");
            for (auto buffer : {vertexBuffer, argsBuffer, countBuffer}) c.device.Destroy(buffer);
            c.device.Destroy(pipeline);
            c.device.Destroy(target);
            return ok ? CheckResult::Pass : CheckResult::Fail;
        }

        CheckResult Msaa(CheckContext& c) {
            if (!(c.device.GetCaps().msaaMask & 4)) return Unsupported(c, "no 4x MSAA");
            const auto vertexBuffer = Data(c, std::as_bytes(std::span(kLeftHalf)), rhi::BufferUsage::Vertex);
            const auto pipeline = CreateColorPipeline(c.device, c.api, kFormat, {.samples = 4});
            const auto multisampled = Target(c, 4);
            const auto target = Target(c);
            auto pass = ClearBlack(multisampled);
            pass.colors[0].resolveTarget = target;
            auto commands = c.device.CreateCommandList();
            commands->BeginRenderPass(pass);
            commands->SetPipeline(pipeline);
            commands->SetVertexBuffer(0, vertexBuffer);
            commands->Draw(6);
            commands->EndRenderPass();
            Finish(c, *commands);
            const auto data = Read(c, target, 0, 16);
            const bool ok = Expect(c, data, 2, 8, kGreen, "resolved") && Expect(c, data, 13, 8, kBlack, "resolved");
            c.device.Destroy(vertexBuffer);
            c.device.Destroy(pipeline);
            c.device.Destroy(multisampled);
            c.device.Destroy(target);
            return ok ? CheckResult::Pass : CheckResult::Fail;
        }

        CheckResult PipelineStatistics(CheckContext& c) {
            if (!c.device.GetCaps().pipelineStatistics) return Unsupported(c, "no pipeline statistics");
            const auto pool = c.device.CreateQueryPool({.kind = rhi::QueryKind::PipelineStatistics, .capacity = 1});
            const auto vertexBuffer = Data(c, std::as_bytes(std::span(kFullscreen)), rhi::BufferUsage::Vertex);
            const auto pipeline = CreateColorPipeline(c.device, c.api, kFormat);
            const auto target = Target(c);
            c.device.ResetQueryPool(pool);
            auto commands = c.device.CreateCommandList();
            commands->BeginRenderPass(ClearBlack(target));
            commands->SetPipeline(pipeline);
            commands->SetVertexBuffer(0, vertexBuffer);
            commands->BeginQuery(pool, 0);
            commands->Draw(3);
            commands->EndQuery(pool, 0);
            commands->EndRenderPass();
            Finish(c, *commands);
            const auto stats = c.device.ResolveStats(pool);
            const bool ok = stats.inputVertices == 3 && stats.fragmentInvocations > 0;
            if (!ok) c.why = "input vertices " + std::to_string(stats.inputVertices);
            c.device.Destroy(pool);
            c.device.Destroy(vertexBuffer);
            c.device.Destroy(pipeline);
            c.device.Destroy(target);
            return ok ? CheckResult::Pass : CheckResult::Fail;
        }

        // Every backend must hand out a usable render target, pooled or not.
        CheckResult TransientTexture(CheckContext& c) {
            c.device.BeginFrame();
            const auto target = c.device.CreateTransientTexture({.width = 16, .height = 16, .format = kFormat,
                                                                 .usage = kUsage, .name = "check.transient"});
            auto pass = ClearBlack(target);
            pass.colors[0].clear = {0, 1, 0, 1};
            auto commands = c.device.CreateCommandList();
            commands->BeginRenderPass(pass);
            commands->EndRenderPass();
            c.device.Submit(*commands);
            c.device.EndFrame();
            c.device.WaitIdle();
            const auto data = Read(c, target, 0, 16);
            return Expect(c, data, 8, 8, kGreen, "transient clear") ? CheckResult::Pass : CheckResult::Fail;
        }
    }

    std::span<const Check> InternalChecks() {
        static constexpr Check kChecks[] = {{"mipmaps", &Mipmaps}, {"blit", &Blit}, {"depth_resolve", &DepthResolve},
            {"mip_upload", &MipUpload}, {"async_readback", &AsyncReadback}, {"storage_texture", &StorageTexture},
            {"indirect_count", &IndirectCount}, {"msaa", &Msaa}, {"pipeline_statistics", &PipelineStatistics},
            {"transient_texture", &TransientTexture}};
        return kChecks;
    }
}
