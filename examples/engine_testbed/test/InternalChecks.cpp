#include "test/InternalChecks.hpp"
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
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
            c.device.Destroy(vertices);
            c.device.Destroy(write);
            c.device.Destroy(test);
            for (auto texture : {msColor, msDepth, depth, color}) c.device.Destroy(texture);
            return ok ? CheckResult::Pass : CheckResult::Fail;
        }
    }

    std::span<const Check> InternalChecks() {
        static constexpr Check kChecks[] = {{"mipmaps", &Mipmaps}, {"blit", &Blit}, {"depth_resolve", &DepthResolve}};
        return kChecks;
    }
}
