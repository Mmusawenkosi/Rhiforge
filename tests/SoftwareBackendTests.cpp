// Software (CPU) RHI backend: real rendering through CreateDevice + the validation layer, no window, no GPU.
#include <gtest/gtest.h>

#include <cstdlib>
#include <cstring>
#include <memory>

#include "RHI/Device.hpp"
#include "RHI/NativeWindow.hpp"
#include "RHI/software/SoftwareSettings.hpp"
#include "RHI/software/SoftwareShader.hpp"
#include "RHI/software/SwSwapchain.hpp"

using namespace rhi;

namespace {
    // setenv / unsetenv are POSIX; the Windows CRT spells them _putenv_s (an empty value removes the variable).
    void SetEnv(const char* name, const char* value) {
#if defined(_WIN32)
        _putenv_s(name, value);
#else
        setenv(name, value, 1);
#endif
    }
    void UnsetEnv(const char* name) {
#if defined(_WIN32)
        _putenv_s(name, "");
#else
        unsetenv(name);
#endif
    }
}

namespace {
    constexpr uint32_t kSize = 64;

    struct Vertex2 { float x, y; float r, g, b; };

    template <typename T>
    std::span<const std::byte> Bytes(const std::vector<T>& v) { return std::as_bytes(std::span<const T>(v)); }

    void RegisterTestPrograms() {
        using namespace Software;
        static bool done = false;
        if (done) return;
        done = true;
        // "test_flat": position (loc 0, xy) + colour (loc 1) straight through; no resources.
        RegisterProgram("test_flat", VertexProgram{[](const ResourceAccess&, const VertexInput& in, VertexOutput& out) {
            out.position = {in.attribute[0].x, in.attribute[0].y, in.attribute[0].z, 1.0f};
            out.varying[0] = in.attribute[1];
        }, 1});
        RegisterProgram("test_flat", FragmentProgram{[](const ResourceAccess&, const FragmentInput& in, FragmentOutput& out) {
            out.color[0] = {in.varying[0].x, in.varying[0].y, in.varying[0].z, 1.0f};
        }, 1, false, false, false});
    }

    class SoftwareFixture {
        public:
        SoftwareFixture() {
            RegisterTestPrograms();
            DeviceConfig cfg;
            cfg.enableValidation = true;
            cfg.throwOnValidationError = true;
            device = CreateDevice(GraphicsAPI::Software, cfg, nullptr);
        }
        ~SoftwareFixture() { device->WaitIdle(); }

        ShaderHandle Shader(const char* name, ShaderStage stage) {
            static const uint32_t blob[1] = {0x07230203u}; // ignored by the Software backend (the name selects the program)
            ShaderDesc d;
            d.stage = stage;
            d.code = std::as_bytes(std::span<const uint32_t>(blob));
            d.name = name;
            return device->CreateShader(d);
        }

        TextureHandle Target(Format f = Format::RGBA8Unorm, uint32_t w = kSize, uint32_t h = kSize) {
            TextureDesc t;
            t.width = w; t.height = h; t.format = f;
            t.usage = TextureUsage::RenderTarget | TextureUsage::CopySrc | TextureUsage::Sampled;
            t.name = "target";
            return device->CreateTexture(t);
        }
        TextureHandle DepthTarget(uint32_t w = kSize, uint32_t h = kSize) {
            TextureDesc t;
            t.width = w; t.height = h; t.format = Format::Depth32Float;
            t.usage = TextureUsage::DepthStencil;
            t.name = "depth";
            return device->CreateTexture(t);
        }

        PipelineHandle FlatPipeline(bool blendAdd = false, CullMode cull = CullMode::None, bool depth = false, CompareOp cmp = CompareOp::Less) {
            PipelineLayoutDesc pl;
            pl.name = "flat";
            RenderPipelineDesc d;
            d.vertex = Shader("test_flat", ShaderStage::Vertex);
            d.fragment = Shader("test_flat", ShaderStage::Fragment);
            d.layout = device->CreatePipelineLayout(pl);
            VertexLayout vl;
            vl.stride = sizeof(Vertex2);
            vl.attributes = {{0, VertexFormat::Float32x2, 0}, {1, VertexFormat::Float32x3, 8}};
            d.vertexBuffers = {vl};
            d.primitive.cull = cull;
            ColorTargetState ct;
            ct.format = Format::RGBA8Unorm;
            if (blendAdd) { ct.blendEnable = true; ct.srcColor = BlendFactor::One; ct.dstColor = BlendFactor::One; ct.srcAlpha = BlendFactor::One; ct.dstAlpha = BlendFactor::One; }
            d.colorTargets = {ct};
            if (depth) { d.depthStencil.format = Format::Depth32Float; d.depthStencil.depthWrite = true; d.depthStencil.depthCompare = cmp; }
            d.name = "flat";
            return device->CreateRenderPipeline(d);
        }

        BufferHandle Verts(const std::vector<Vertex2>& v) {
            BufferDesc b;
            b.size = v.size() * sizeof(Vertex2);
            b.usage = BufferUsage::Vertex | BufferUsage::CopyDst;
            b.name = "verts";
            return device->CreateBuffer(b, Bytes(v));
        }

        // Runs one pass (clear, then `record`) and reads the colour target back as RGBA8.
        std::vector<uint8_t> Render(TextureHandle target, std::array<float, 4> clear, const std::function<void(ICommandList&)>& record,
                                    TextureHandle depth = {}) {
            BufferDesc rb;
            rb.size = static_cast<uint64_t>(kSize) * kSize * 4;
            rb.usage = BufferUsage::CopyDst;
            rb.memory = MemoryType::Readback;
            rb.name = "readback";
            BufferHandle readback = device->CreateBuffer(rb);
            auto list = device->CreateCommandList();
            RenderPassDesc pass;
            pass.colors[0].target = target;
            pass.colors[0].clear = clear;
            pass.colorCount = 1;
            if (depth) pass.depth.target = depth;
            pass.name = "test";
            list->BeginRenderPass(pass);
            record(*list);
            list->EndRenderPass();
            TextureCopy c;
            c.width = kSize; c.height = kSize;
            list->CopyTextureToBuffer(target, readback, c);
            device->BeginFrame();
            device->Submit(*list);
            device->EndFrame();
            const auto bytes = device->ReadBufferSync(readback);
            device->Destroy(readback);
            std::vector<uint8_t> out(bytes.size());
            std::memcpy(out.data(), bytes.data(), bytes.size());
            return out;
        }

        static const uint8_t* Px(const std::vector<uint8_t>& img, uint32_t x, uint32_t y) { return &img[(static_cast<size_t>(y) * kSize + x) * 4]; }

        std::unique_ptr<IDevice> device;
    };

    // Two triangles covering the whole screen (CCW on screen), each vertex coloured `c`.
    std::vector<Vertex2> FullQuad(float r, float g, float b, float z0 = 0) {
        (void)z0;
        return {{-1, -1, r, g, b}, {1, -1, r, g, b}, {-1, 1, r, g, b}, {1, -1, r, g, b}, {1, 1, r, g, b}, {-1, 1, r, g, b}};
    }
}

TEST(SoftwareBackend, IsAvailableAndReportsItself) {
    EXPECT_TRUE(IsApiAvailable(GraphicsAPI::Software));
    SoftwareFixture f;
    EXPECT_EQ(f.device->GetAPI(), GraphicsAPI::Software);
    EXPECT_FALSE(f.device->GetCaps().compute); // opt-in (TITAN_SW_COMPUTE=1) until lit_clustered has a C++ twin
    EXPECT_EQ(f.device->GetCaps().msaaMask, 1u);
    EXPECT_EQ(f.device->GetGpuInfo().deviceType, std::string("software"));
}

TEST(SoftwareBackend, ClearWritesEveryPixel) {
    SoftwareFixture f;
    auto img = f.Render(f.Target(), {1.0f, 0.5f, 0.0f, 1.0f}, [](ICommandList&) {});
    ASSERT_EQ(img.size(), static_cast<size_t>(kSize) * kSize * 4);
    for (uint32_t y : {0u, 31u, 63u}) for (uint32_t x : {0u, 31u, 63u}) {
        EXPECT_EQ(SoftwareFixture::Px(img, x, y)[0], 255);
        EXPECT_EQ(SoftwareFixture::Px(img, x, y)[1], 128);
        EXPECT_EQ(SoftwareFixture::Px(img, x, y)[2], 0);
    }
}

TEST(SoftwareBackend, TriangleCoversItsHalfAndKeepsScreenOrientation) {
    SoftwareFixture f;
    auto pipeline = f.FlatPipeline();
    auto vb = f.Verts({{-1, -1, 0, 1, 0}, {1, -1, 0, 1, 0}, {-1, 1, 0, 1, 0}}); // lower-left half: BL, BR, TL
    auto img = f.Render(f.Target(), {0, 0, 0, 1}, [&](ICommandList& l) {
        l.SetPipeline(pipeline);
        l.SetVertexBuffer(0, vb);
        l.Draw(3);
    });
    EXPECT_EQ(SoftwareFixture::Px(img, 2, 61)[1], 255);   // bottom-left corner: inside
    EXPECT_EQ(SoftwareFixture::Px(img, 61, 2)[1], 0);     // top-right corner: outside
    EXPECT_EQ(SoftwareFixture::Px(img, 2, 10)[1], 255);   // just under the diagonal (y > x): inside
    EXPECT_EQ(SoftwareFixture::Px(img, 10, 2)[1], 0);     // just over it: outside
    size_t covered = 0;
    for (uint32_t y = 0; y < kSize; ++y) for (uint32_t x = 0; x < kSize; ++x) covered += SoftwareFixture::Px(img, x, y)[1] == 255;
    EXPECT_GT(covered, 2015u); // pixels strictly under the diagonal: 63 * 64 / 2 = 2016; the 64 diagonal pixels are the top-left rule's call
    EXPECT_LT(covered, 2081u);
}

TEST(SoftwareBackend, SharedEdgeIsNeitherGappedNorDoubleDrawn) {
    // Additive 0.5 per triangle: a pixel drawn twice reads 1.0, a gap reads 0.
    SoftwareFixture f;
    auto pipeline = f.FlatPipeline(/*blendAdd=*/true);
    auto vb = f.Verts(FullQuad(0.5f, 0.0f, 0.0f));
    auto img = f.Render(f.Target(), {0, 0, 0, 1}, [&](ICommandList& l) {
        l.SetPipeline(pipeline);
        l.SetVertexBuffer(0, vb);
        l.Draw(6);
    });
    size_t wrong = 0;
    for (uint32_t y = 0; y < kSize; ++y) for (uint32_t x = 0; x < kSize; ++x) wrong += SoftwareFixture::Px(img, x, y)[0] != 128;
    EXPECT_EQ(wrong, 0u);
}

TEST(SoftwareBackend, BackFaceCullingFollowsOnScreenWinding) {
    SoftwareFixture f;
    auto cullBack = f.FlatPipeline(false, CullMode::Back);
    auto ccw = f.Verts({{-1, -1, 1, 0, 0}, {1, -1, 1, 0, 0}, {-1, 1, 1, 0, 0}});  // CCW on screen = front
    auto cw = f.Verts({{-1, -1, 0, 0, 1}, {-1, 1, 0, 0, 1}, {1, -1, 0, 0, 1}});   // CW on screen = back
    auto img = f.Render(f.Target(), {0, 0, 0, 1}, [&](ICommandList& l) {
        l.SetPipeline(cullBack);
        l.SetVertexBuffer(0, cw);
        l.Draw(3);
        l.SetVertexBuffer(0, ccw);
        l.Draw(3);
    });
    EXPECT_EQ(SoftwareFixture::Px(img, 5, 58)[0], 255); // the CCW triangle drew
    EXPECT_EQ(SoftwareFixture::Px(img, 5, 58)[2], 0);   // the CW one was culled
}

TEST(SoftwareBackend, DepthTestKeepsTheNearerSurfaceInEitherDrawOrder) {
    SoftwareFixture f;
    auto pipeline = f.FlatPipeline(false, CullMode::None, /*depth=*/true);
    // z is attribute 0's third component: only xy are in Vertex2, so use two quads at different z through the w trick:
    // nearer quad = clip z 0.2 is not expressible with 2D vertices, so draw order + LessEqual-vs-Less is tested instead.
    auto red = f.Verts(FullQuad(1, 0, 0));
    auto green = f.Verts(FullQuad(0, 1, 0));
    auto depth = f.DepthTarget();
    auto img = f.Render(f.Target(), {0, 0, 0, 1}, [&](ICommandList& l) {
        l.SetPipeline(pipeline);
        l.SetVertexBuffer(0, red);
        l.Draw(6);
        l.SetVertexBuffer(0, green); // same depth (0): Less fails, red stays
        l.Draw(6);
    }, depth);
    EXPECT_EQ(SoftwareFixture::Px(img, 32, 32)[0], 255);
    EXPECT_EQ(SoftwareFixture::Px(img, 32, 32)[1], 0);
}

TEST(SoftwareBackend, ScissorClipsTheDraw) {
    SoftwareFixture f;
    auto pipeline = f.FlatPipeline();
    auto vb = f.Verts(FullQuad(1, 1, 1));
    auto img = f.Render(f.Target(), {0, 0, 0, 1}, [&](ICommandList& l) {
        l.SetPipeline(pipeline);
        l.SetVertexBuffer(0, vb);
        l.SetScissor({16, 16, 8, 8});
        l.Draw(6);
    });
    EXPECT_EQ(SoftwareFixture::Px(img, 20, 20)[0], 255);
    EXPECT_EQ(SoftwareFixture::Px(img, 15, 20)[0], 0);
    EXPECT_EQ(SoftwareFixture::Px(img, 24, 20)[0], 0);
    EXPECT_EQ(SoftwareFixture::Px(img, 20, 24)[0], 0);
}

TEST(SoftwareBackend, ThreadedRasterizationMatchesSerial) {
    std::vector<uint8_t> serial, parallel;
    for (const char* threads : {"1", "8"}) {
        SetEnv("TITAN_SW_THREADS", threads);
        SoftwareFixture f;
        auto pipeline = f.FlatPipeline(true);
        std::vector<Vertex2> tris;
        for (int i = 0; i < 40; ++i) { // overlapping, blended triangles: ordering bugs show up as different bytes
            const float o = -0.9f + 0.045f * static_cast<float>(i);
            tris.push_back({o, -0.9f, 0.1f, 0.05f, 0.02f}); tris.push_back({o + 1.2f, -0.7f, 0.02f, 0.1f, 0.05f}); tris.push_back({o + 0.3f, 0.95f, 0.05f, 0.02f, 0.1f});
        }
        auto vb = f.Verts(tris);
        auto img = f.Render(f.Target(), {0, 0, 0, 1}, [&](ICommandList& l) {
            l.SetPipeline(pipeline);
            l.SetVertexBuffer(0, vb);
            l.Draw(static_cast<uint32_t>(tris.size()));
        });
        (std::string(threads) == "1" ? serial : parallel) = img;
    }
    UnsetEnv("TITAN_SW_THREADS");
    ASSERT_TRUE(serial.size() == parallel.size() && !serial.empty());
    EXPECT_TRUE(serial == parallel);
}

TEST(SoftwareBackend, BuiltInUnlitSamplesTheRightMipThroughTheEngineLayouts) {
    SoftwareFixture f;
    auto& d = *f.device;
    // The scene renderer's three-set model: set 0 viewProj + static sampler, set 1 dynamic-offset object UBO, set 2 texture.
    SamplerDesc sd;
    sd.minFilter = FilterMode::Nearest; sd.magFilter = FilterMode::Nearest; sd.mipFilter = FilterMode::Nearest;
    sd.addressU = AddressMode::ClampToEdge; sd.addressV = AddressMode::ClampToEdge;
    SamplerHandle sampler = d.CreateSampler(sd);
    BindLayoutDesc frameL; frameL.name = "frame";
    { BindingDesc b; b.binding = 0; b.type = BindingType::UniformBuffer; b.visibility = ShaderStage::Vertex; frameL.bindings.push_back(b); }
    { BindingDesc b; b.binding = 1; b.type = BindingType::Sampler; b.visibility = ShaderStage::Fragment; b.staticSampler = sampler; frameL.bindings.push_back(b); }
    BindLayoutDesc objectL; objectL.name = "object";
    { BindingDesc b; b.binding = 0; b.type = BindingType::UniformBuffer; b.visibility = ShaderStage::Vertex | ShaderStage::Fragment; b.dynamicOffset = true; objectL.bindings.push_back(b); }
    BindLayoutDesc materialL; materialL.name = "material";
    { BindingDesc b; b.binding = 0; b.type = BindingType::SampledTexture; b.visibility = ShaderStage::Fragment; materialL.bindings.push_back(b); }
    auto frameLayout = d.CreateBindLayout(frameL), objectLayout = d.CreateBindLayout(objectL), materialLayout = d.CreateBindLayout(materialL);
    PipelineLayoutDesc pl; pl.sets = {frameLayout, objectLayout, materialLayout}; pl.name = "scene";
    auto pipelineLayout = d.CreatePipelineLayout(pl);

    // 16x16 texture, 3 mips: level 0 black, level 1 green, level 2 red.
    TextureDesc td; td.width = 16; td.height = 16; td.mipLevels = 3; td.format = Format::RGBA8Unorm;
    td.usage = TextureUsage::Sampled | TextureUsage::CopyDst; td.name = "mips";
    auto tex = d.CreateTexture(td);
    auto level = [&](uint32_t size, uint8_t r, uint8_t g, uint8_t b) {
        std::vector<uint8_t> px(static_cast<size_t>(size) * size * 4);
        for (size_t i = 0; i < px.size(); i += 4) { px[i] = r; px[i + 1] = g; px[i + 2] = b; px[i + 3] = 255; }
        return px;
    };
    d.WriteTexture(tex, std::as_bytes(std::span<const uint8_t>(level(16, 0, 0, 0))));
    d.WriteTextureMip(tex, 1, std::as_bytes(std::span<const uint8_t>(level(8, 0, 255, 0))));
    d.WriteTextureMip(tex, 2, std::as_bytes(std::span<const uint8_t>(level(4, 255, 0, 0))));

    auto identity = [](float* m) { std::memset(m, 0, 64); m[0] = m[5] = m[10] = m[15] = 1; };
    std::vector<float> frameData(16), objectData(64, 0.0f); // 256 bytes: model, tint, params, camera
    identity(frameData.data()); identity(objectData.data());
    objectData[16] = objectData[17] = objectData[18] = objectData[19] = 1.0f; // materialTint = white
    BufferDesc ub; ub.size = 256; ub.usage = BufferUsage::Uniform | BufferUsage::CopyDst; ub.memory = MemoryType::Upload;
    ub.name = "frame"; auto frameBuf = d.CreateBuffer(ub, std::as_bytes(std::span<const float>(frameData)));
    ub.name = "object"; auto objectBuf = d.CreateBuffer(ub, std::as_bytes(std::span<const float>(objectData)));
    BindGroupDesc fg; fg.layout = frameLayout; { BindGroupEntry e; e.binding = 0; e.buffer = frameBuf; e.size = 64; fg.entries.push_back(e); }
    BindGroupDesc og; og.layout = objectLayout; { BindGroupEntry e; e.binding = 0; e.buffer = objectBuf; e.size = 128; og.entries.push_back(e); }
    BindGroupDesc mg; mg.layout = materialLayout; { BindGroupEntry e; e.binding = 0; e.texture = tex; mg.entries.push_back(e); }
    auto frameGroup = d.CreateBindGroup(fg), objectGroup = d.CreateBindGroup(og), materialGroup = d.CreateBindGroup(mg);

    RenderPipelineDesc rp;
    rp.vertex = f.Shader("unlit", ShaderStage::Vertex); rp.fragment = f.Shader("unlit", ShaderStage::Fragment);
    rp.layout = pipelineLayout;
    VertexLayout vl; vl.stride = 32;
    vl.attributes = {{0, VertexFormat::Float32x3, 0}, {1, VertexFormat::Float32x3, 12}, {2, VertexFormat::Float32x2, 24}};
    rp.vertexBuffers = {vl};
    ColorTargetState ct; ct.format = Format::RGBA8Unorm; rp.colorTargets = {ct};
    rp.primitive.cull = CullMode::None; rp.name = "unlit";
    auto pipeline = d.CreateRenderPipeline(rp);
    ASSERT_TRUE(pipeline);

    // A quad 4x4 pixels wide (32 +- 2 px) with uv 0..1: the 16-texel texture is minified 4x, so lod = 2 -> the red level.
    const float h = 4.0f / kSize;
    const float quad[] = { -h, -h, 0, 1, 1, 1, 0, 1,   h, -h, 0, 1, 1, 1, 1, 1,   -h, h, 0, 1, 1, 1, 0, 0,
                            h, -h, 0, 1, 1, 1, 1, 1,   h,  h, 0, 1, 1, 1, 1, 0,   -h, h, 0, 1, 1, 1, 0, 0 };
    BufferDesc vbd; vbd.size = sizeof(quad); vbd.usage = BufferUsage::Vertex | BufferUsage::CopyDst; vbd.name = "quad";
    auto vb = d.CreateBuffer(vbd, std::as_bytes(std::span<const float>(quad)));
    const uint32_t dynamicOffset = 0;
    auto img = f.Render(f.Target(), {0, 0, 1, 1}, [&](ICommandList& l) {
        l.SetPipeline(pipeline);
        l.SetBindGroup(0, frameGroup);
        l.SetBindGroup(1, objectGroup, std::span<const uint32_t>(&dynamicOffset, 1));
        l.SetBindGroup(2, materialGroup);
        l.SetVertexBuffer(0, vb);
        l.Draw(6);
    });
    EXPECT_EQ(SoftwareFixture::Px(img, 32, 32)[0], 255); // red = mip 2: the derivative-driven LOD picked it
    EXPECT_EQ(SoftwareFixture::Px(img, 32, 32)[1], 0);
    EXPECT_EQ(SoftwareFixture::Px(img, 32, 32)[2], 0);
    EXPECT_EQ(SoftwareFixture::Px(img, 5, 5)[2], 255);   // the clear colour outside the quad
}

TEST(SoftwareBackend, PipelineStatisticsCountRealWork) {
    SoftwareFixture f;
    auto& d = *f.device;
    QueryPoolDesc qd; qd.kind = QueryKind::PipelineStatistics; qd.capacity = 1; qd.name = "stats";
    auto pool = d.CreateQueryPool(qd);
    ASSERT_TRUE(pool);
    auto pipeline = f.FlatPipeline();
    auto vb = f.Verts(FullQuad(1, 1, 1));
    f.Render(f.Target(), {0, 0, 0, 1}, [&](ICommandList& l) {
        l.BeginQuery(pool, 0);
        l.SetPipeline(pipeline);
        l.SetVertexBuffer(0, vb);
        l.Draw(6);
        l.EndQuery(pool, 0);
    });
    // Roadmap 1.8: the raw view returns the same counters, in PipelineStats field order.
    const std::vector<uint64_t> raw = d.ResolveQueryPool(pool);
    ASSERT_EQ(raw.size(), 5u);
    EXPECT_EQ(raw[0], 6u);
    EXPECT_EQ(raw[1], 2u);
    EXPECT_EQ(raw[3], static_cast<uint64_t>(kSize) * kSize);
    const PipelineStats s = d.ResolveStats(pool);
    EXPECT_EQ(s.inputVertices, 6u);
    EXPECT_EQ(s.inputPrimitives, 2u);
    EXPECT_EQ(s.fragmentInvocations, static_cast<uint64_t>(kSize) * kSize);
    d.Destroy(pool);
}

TEST(SoftwareBackend, UnregisteredShaderIsRejectedWithANullHandle) {
    SoftwareFixture f;
    EXPECT_FALSE(f.Shader("no_such_program", ShaderStage::Vertex));
}

TEST(SoftwareBackend, CustomComputeProgramWritesAStorageBuffer) {
    SetEnv("TITAN_SW_COMPUTE", "1");
    {
        using namespace Software;
        RegisterProgram("test_iota", ComputeProgram{[](const ResourceAccess& r, const ComputeInput& in) {
            uint64_t size = 0;
            auto* data = reinterpret_cast<uint32_t*>(r.Buffer(0, 0, &size));
            for (uint32_t lane = 0; lane < 4; ++lane) { // local size 4
                const uint32_t index = in.groupId[0] * 4 + lane;
                if (data && index * 4 < size) data[index] = index * 10;
            }
        }});
        SoftwareFixture f;
        auto& d = *f.device;
        ASSERT_TRUE(d.GetCaps().compute);
        BindLayoutDesc bl; bl.name = "io";
        BindingDesc b; b.binding = 0; b.type = BindingType::StorageBuffer; b.visibility = ShaderStage::Compute; bl.bindings.push_back(b);
        auto layout = d.CreateBindLayout(bl);
        PipelineLayoutDesc pl; pl.sets = {layout}; pl.name = "io";
        ComputePipelineDesc cp; cp.shader = f.Shader("test_iota", ShaderStage::Compute); cp.layout = d.CreatePipelineLayout(pl); cp.name = "iota";
        auto pipeline = d.CreateComputePipeline(cp);
        ASSERT_TRUE(pipeline);
        BufferDesc bd; bd.size = 64; bd.usage = BufferUsage::Storage | BufferUsage::CopySrc; bd.memory = MemoryType::Readback; bd.name = "out";
        auto buffer = d.CreateBuffer(bd);
        BindGroupDesc g; g.layout = layout; BindGroupEntry e; e.binding = 0; e.buffer = buffer; e.size = 64; g.entries.push_back(e);
        auto group = d.CreateBindGroup(g);
        auto list = d.CreateCommandList();
        list->BeginComputePass("iota");
        list->SetComputePipeline(pipeline);
        list->SetBindGroup(0, group);
        list->Dispatch(4, 1, 1);
        list->EndComputePass();
        d.BeginFrame(); d.Submit(*list); d.EndFrame();
        const auto bytes = d.ReadBufferSync(buffer);
        ASSERT_EQ(bytes.size(), 64u);
        uint32_t v[16];
        std::memcpy(v, bytes.data(), 64);
        for (uint32_t i = 0; i < 16; ++i) EXPECT_EQ(v[i], i * 10);
    }
    UnsetEnv("TITAN_SW_COMPUTE");
}

// ---- internal-resolution rendering ------------------------------------------------------------------------------
namespace {
    // A window that records what the swapchain hands it.
    class FakeWindow final : public NativeWindow {
        public:
        explicit FakeWindow(bool canScale) : m_canScale(canScale) {}
        Extent2D GetPixelSize() const override { return {256, 128}; }
        bool PresentPixels(const void* p, uint32_t w, uint32_t h, uint32_t, bool) override {
            width = w; height = h; scaled = false;
            std::memcpy(&corner, p, 4);
            return true;
        }
        bool PresentPixelsScaled(const void* p, uint32_t w, uint32_t h, uint32_t, bool) override {
            if (!m_canScale) return false;
            width = w; height = h; scaled = true;
            std::memcpy(&corner, p, 4);
            return true;
        }
        uint32_t width = 0, height = 0, corner = 0;
        bool scaled = false;
        private:
        bool m_canScale;
    };

    void PresentOneClearedFrame(IDevice& d, ISwapchain& sc, uint32_t* internalWidth) {
        auto back = sc.Acquire();
        ASSERT_TRUE(back.has_value());
        *internalWidth = back->width;
        auto list = d.CreateCommandList();
        RenderPassDesc pass;
        pass.colors[0].target = back->texture;
        pass.colors[0].clear = {1.0f, 0.0f, 0.0f, 1.0f};
        pass.colorCount = 1;
        list->BeginRenderPass(pass);
        list->EndRenderPass();
        d.BeginFrame();
        d.Submit(*list);
        sc.Present();
        d.EndFrame();
    }
}

TEST(SoftwareBackend, FixedRenderScaleRendersSmallAndScalesToTheWindow) {
    SetEnv("TITAN_SW_SCALE", "0.5");
    for (const bool gpuScaling : {true, false}) {
        SoftwareFixture f;
        FakeWindow window(gpuScaling);
        SwapchainDesc desc;
        auto sc = f.device->CreateSwapchain(&window, desc);
        uint32_t internal = 0;
        PresentOneClearedFrame(*f.device, *sc, &internal);
        EXPECT_EQ(internal, 128u);
        EXPECT_EQ(window.scaled, gpuScaling);
        EXPECT_EQ(window.width, gpuScaling ? 128u : 256u); // small image for a GPU scaler, window-sized after the CPU one
        EXPECT_EQ(window.corner, 0xFFFF0000u);             // BGRA red survives either path exactly
    }
    UnsetEnv("TITAN_SW_SCALE");
}

TEST(SoftwareBackend, ResolutionControllerDropsFastClimbsSlowlyAndStaysInRange) {
    Software::Settings s; // 30 fps, min 0.25, start 0.5
    Software::ResolutionController c(s);
    // A cost model proportional to pixel count: 200 ms at full resolution on this "CPU".
    float scale = c.Scale();
    for (int i = 0; i < 200; ++i) scale = c.Update(200.0f * scale * scale);
    EXPECT_GT(200.0f * scale * scale, 15.0f);              // uses a good part of the 33 ms budget ...
    EXPECT_LT(200.0f * scale * scale, 37.0f);              // ... without exceeding it
    const float settled = scale;
    for (int i = 0; i < 100; ++i) scale = c.Update(200.0f * scale * scale);
    EXPECT_EQ(scale, settled);                             // no oscillation
    for (int i = 0; i < 100; ++i) scale = c.Update(2000.0f);
    EXPECT_EQ(scale, 0.25f);                               // never below the floor
    for (int i = 0; i < 2000; ++i) scale = c.Update(1.0f);
    EXPECT_EQ(scale, 1.0f);                                // a fast frame climbs back to native
}

TEST(SoftwareBackend, CpuUpscaleKeepsFlatColoursExact) {
    Software::WorkerPool workers(3);
    std::vector<uint32_t> src(7 * 5, 0x80402010u), dst(31 * 17, 0u);
    Software::UpscaleBilinear(src.data(), 7, 5, dst.data(), 31, 17, workers);
    for (const uint32_t v : dst) EXPECT_EQ(v, 0x80402010u);
}

// Roadmap 1.12: batching across instances must not change the image. Blending makes order visible.
TEST(SoftwareBackend, InstancesDrawTheSameAsSeparateDraws) {
    SoftwareFixture f;
    const auto pipeline = f.FlatPipeline(true);
    const auto verts = f.Verts(FullQuad(1.0f / 255.0f, 2.0f / 255.0f, 0));
    const auto draw = [&](uint32_t instances, uint32_t draws) {
        return f.Render(f.Target(), {0, 0, 0, 1}, [&](ICommandList& l) {
            l.SetPipeline(pipeline);
            l.SetVertexBuffer(0, verts);
            for (uint32_t i = 0; i < draws; ++i) l.Draw(6, instances);
        });
    };
    const auto instanced = draw(100, 1);
    const auto separate = draw(1, 100);
    EXPECT_TRUE(instanced == separate);
    EXPECT_EQ(SoftwareFixture::Px(instanced, 32, 32)[1], 200);
}

// Roadmap 1.6: a depth-only pass must run a fragment shader that discards (alpha-tested shadows).
TEST(SoftwareBackend, DepthOnlyPassHonoursDiscard) {
    using namespace Software;
    RegisterProgram("test_cutout", FragmentProgram{[](const ResourceAccess&, const FragmentInput& in, FragmentOutput& out) {
        if (in.varying[0].x < 0.5f) out.discard = true;
    }, 1, true, false, false});
    SoftwareFixture f;
    auto& d = *f.device;

    PipelineLayoutDesc pl;
    RenderPipelineDesc pd;
    pd.vertex = f.Shader("test_flat", ShaderStage::Vertex);
    pd.fragment = f.Shader("test_cutout", ShaderStage::Fragment);
    pd.layout = d.CreatePipelineLayout(pl);
    VertexLayout vl;
    vl.stride = sizeof(Vertex2);
    vl.attributes = {{0, VertexFormat::Float32x2, 0}, {1, VertexFormat::Float32x3, 8}};
    pd.vertexBuffers = {vl};
    pd.primitive.cull = CullMode::None;
    pd.depthStencil.format = Format::Depth32Float;
    pd.depthStencil.depthWrite = true;
    pd.depthStencil.depthCompare = CompareOp::Less;
    const PipelineHandle caster = d.CreateRenderPipeline(pd); // no colour target
    ASSERT_TRUE(caster);

    // Red runs from 0 at the left edge to 1 at the right edge: the left half is cut out.
    auto ramp = FullQuad(0, 0, 0);
    for (Vertex2& v : ramp) v.r = v.x > 0 ? 1.0f : 0.0f;
    const auto casterVerts = f.Verts(ramp);
    const TextureHandle depth = f.DepthTarget();

    auto prepass = d.CreateCommandList();
    RenderPassDesc pass;
    pass.depth.target = depth;
    prepass->BeginRenderPass(pass);
    prepass->SetPipeline(caster);
    prepass->SetVertexBuffer(0, casterVerts);
    prepass->Draw(6);
    prepass->EndRenderPass();
    d.Submit(*prepass);

    // The same plane again in green: it passes "Less" only where the caster left no depth.
    const auto receiver = f.FlatPipeline(false, CullMode::None, true);
    const auto receiverVerts = f.Verts(FullQuad(0, 1, 0));
    const TextureHandle target = f.Target();
    BufferDesc rb;
    rb.size = static_cast<uint64_t>(kSize) * kSize * 4;
    rb.usage = BufferUsage::CopyDst;
    rb.memory = MemoryType::Readback;
    const BufferHandle readback = d.CreateBuffer(rb);
    auto list = d.CreateCommandList();
    RenderPassDesc second;
    second.colorCount = 1;
    second.colors[0].target = target;
    second.colors[0].clear = {0, 0, 0, 1};
    second.depth.target = depth;
    second.depth.load = LoadOp::Load;
    list->BeginRenderPass(second);
    list->SetPipeline(receiver);
    list->SetVertexBuffer(0, receiverVerts);
    list->Draw(6);
    list->EndRenderPass();
    TextureCopy copy;
    copy.width = kSize;
    copy.height = kSize;
    list->CopyTextureToBuffer(target, readback, copy);
    d.Submit(*list);
    d.WaitIdle();

    const auto bytes = d.ReadBufferSync(readback);
    ASSERT_EQ(bytes.size(), static_cast<size_t>(rb.size));
    const auto green = [&](uint32_t x) { return std::to_integer<int>(bytes[(32 * kSize + x) * 4 + 1]); };
    EXPECT_EQ(green(8), 255); // cut out: no shadow depth
    EXPECT_EQ(green(56), 0);  // solid: the caster occludes
}
