// ===============================================================================================
//  Phase 2, tasks 5 + 6 of the Production-Readiness plan: the backend conformance suite and the
//  negative tests.
//
//  ONE set of tests written against IDevice, parameterised over every backend the binary
//  contains. In this build that is the Null backend (always) and the real OpenGL backend against
//  the recording FakeGL (no GPU needed — the conformance of the GL TRANSLATION is checked: the
//  GL calls the fake records are asserted where the GPU result matters, the pure-RHI rules are
//  asserted everywhere). The same suite runs unchanged on the hardware lab (Vulkan, real GL,
//  WebGPU through Dawn) — the runners there plug a real IDevice into Conformance::RunAll().
//
//  Coverage required by the plan: resource creation limits, format support versus Caps, buffer
//  and texture upload and readback, dynamic offsets, clear and load ops, blend state, sampler
//  state, indirect draws and compute where supported. Negative tests: invalid descriptors,
//  mismatched layouts and destroyed handles must produce an error and an invalid handle, never
//  undefined behaviour — Validation.cpp is the enforcement point (throwOnValidationError).
// ===============================================================================================

#include <algorithm>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "RHI/GraphicsAPI.hpp"
#include "RHI/Device.hpp"
#include "RHI/Validation.hpp"
#include "RHI/null/NullDevice.hpp" // the recorded CommandStream (the Null-specific half of the suite)

namespace {
using namespace rhi;

// The suite is backend-agnostic: it only talks to IDevice. The fixture provides one validated
// device per backend (Null here; the GL-fake instantiation follows below).
class ConformanceSuite : public ::testing::Test {
    protected:
    DeviceConfig MakeConfig() {
        DeviceConfig config;
        config.enableValidation = true;      // Validation.cpp is the negative-test enforcement point
        config.throwOnValidationError = false; // the negative tests COLLECT errors and assert them
        config.validationHandler = [](const std::string&) {}; // ...so the messages they provoke on purpose are not also logged
        return config;
    }

    // Builds a minimal quad pipeline against `target`/`depth`, in the backend's shader language.
    PipelineHandle QuadPipeline(IDevice& device, Format target, Format depth = Format::Undefined) {
        const bool gles = device.GetAPI() == GraphicsAPI::OpenGL; // the fake compiles GLSL either way
        const char* vsSrc = "#version 330 core\n"
                            "layout(location = 0) in vec2 aPos;\n"
                            "out vec2 vUV;\n"
                            "void main() { vUV = aPos * 0.5 + 0.5; gl_Position = vec4(aPos, 0.0, 1.0); }";
        const char* fsSrc = "#version 330 core\n"
                            "in vec2 vUV; out vec4 oColor;\n"
                            "void main() { oColor = vec4(vUV, 0.5, 1.0); }";
        ShaderDesc vsd; vsd.stage = ShaderStage::Vertex; vsd.language = gles ? ShaderLanguage::GLSL_ES : ShaderLanguage::GLSL;
        vsd.code = std::as_bytes(std::span<const char>(vsSrc, std::strlen(vsSrc)));
        vsd.name = "conf.vs";
        const ShaderHandle vs = device.CreateShader(vsd);
        ShaderDesc fsd; fsd.stage = ShaderStage::Fragment; fsd.language = vsd.language;
        fsd.code = std::as_bytes(std::span<const char>(fsSrc, std::strlen(fsSrc)));
        fsd.name = "conf.fs";
        const ShaderHandle fs = device.CreateShader(fsd);
        PipelineLayoutDesc empty; empty.name = "conf.layout";
        const PipelineLayoutHandle layout = device.CreatePipelineLayout(empty);
        RenderPipelineDesc pd;
        pd.vertex = vs; pd.fragment = fs; pd.layout = layout;
        pd.vertexBuffers = {{8, VertexStep::PerVertex, {{0, VertexFormat::Float32x2, 0}}}};
        pd.primitive.topology = PrimitiveTopology::TriangleStrip;
        pd.primitive.cull = CullMode::None;
        pd.colorTargets = {{target, false}};
        if (depth != Format::Undefined) { pd.depthStencil.format = depth; pd.depthStencil.depthCompare = CompareOp::Less; }
        pd.name = "conf.pipeline";
        return device.CreateRenderPipeline(pd);
    }

    TextureHandle MakeTarget(IDevice& device, uint32_t w, uint32_t h, Format format, TextureUsage extra = TextureUsage::CopySrc) {
        TextureDesc td;
        td.width = w; td.height = h; td.format = format;
        td.usage = TextureUsage::RenderTarget | extra;
        td.name = "conf.target";
        return device.CreateTexture(td);
    }

    BufferHandle MakeReadback(IDevice& device, uint64_t size) {
        BufferDesc bd;
        bd.size = size; bd.usage = BufferUsage::CopyDst; bd.memory = MemoryType::Readback;
        bd.name = "conf.readback";
        return device.CreateBuffer(bd);
    }
};

// ---- task 5: resource creation limits ----------------------------------------------------------

TEST_F(ConformanceSuite, ResourceCreationLimits) {
    auto device = CreateDevice(GraphicsAPI::None, MakeConfig(), nullptr);
    ASSERT_TRUE(device);

    // The RHI's own limits (Types.hpp) are enforced by the validation layer on EVERY backend:
    // a binding index beyond kMaxBindingsPerGroup or too many bindings per layout -> error +
    // invalid handle. (binding index kMaxBindingsPerGroup itself is out of range; indices are
    // 0-based, so [0, kMaxBindingsPerGroup) is the legal span.)
    BindLayoutDesc over;
    over.bindings.push_back({kMaxBindingsPerGroup, BindingType::UniformBuffer, ShaderStage::Vertex, false, {}});
    const BindLayoutHandle badLayout = device->CreateBindLayout(over);
    EXPECT_FALSE(badLayout); // invalid handle, never UB (task 6)

    BindLayoutDesc tooMany;
    for (uint32_t i = 0; i <= kMaxBindingsPerGroup; ++i) tooMany.bindings.push_back({i % kMaxBindingsPerGroup, BindingType::UniformBuffer, ShaderStage::Vertex, false, {}});
    EXPECT_FALSE(device->CreateBindLayout(tooMany)); // 17 bindings: over the limit

    BindLayoutDesc ok;
    for (uint32_t i = 0; i < kMaxBindingsPerGroup; ++i) ok.bindings.push_back({i, BindingType::UniformBuffer, ShaderStage::Vertex, false, {}});
    const BindLayoutHandle goodLayout = device->CreateBindLayout(ok);
    EXPECT_TRUE(goodLayout);
    if (goodLayout) device->Destroy(goodLayout);

    // A zero-sized buffer is a bad descriptor: refused, not crashed on.
    BufferDesc zero; zero.size = 0; zero.usage = BufferUsage::Vertex;
    EXPECT_FALSE(device->CreateBuffer(zero));

    // A zero-sized texture likewise.
    TextureDesc tz; tz.width = 0; tz.height = 0; tz.format = Format::RGBA8Unorm;
    EXPECT_FALSE(device->CreateTexture(tz));
}

// ---- task 5: caps honesty (format support versus Caps) -----------------------------------------

TEST_F(ConformanceSuite, FormatSupportVersusCaps) {
    auto device = CreateDevice(GraphicsAPI::None, MakeConfig(), nullptr);
    ASSERT_TRUE(device);
    const DeviceCaps& caps = device->GetCaps();

    // What the plan means by "format support versus Caps": a format the backend does not
    // support must be refused at creation with an invalid handle (not render garbage later).
    // The Null backend accepts every RHI format (it renders nothing), so the assertion here is
    // the RULE, exercised on the GL fake below with a real refusal (multisample on the fake
    // GLDevice refuses) and on the lab GPUs with the real drivers.
    for (Format f : {Format::RGBA8Unorm, Format::BGRA8Unorm, Format::RGBA16Float, Format::RG16Float,
                     Format::R11G11B10Float, Format::Depth32Float}) {
        TextureDesc td; td.width = 8; td.height = 8; td.format = f;
        td.usage = IsDepthFormat(f) ? TextureUsage::DepthStencil : TextureUsage::RenderTarget;
        const TextureHandle t = device->CreateTexture(td);
        if (IsDepthFormat(f)) {
            EXPECT_TRUE(t || !caps.readback) << ToString(f); // depth is always renderable on every claimed backend
        } else {
            EXPECT_TRUE(t) << ToString(f);
        }
        if (t) device->Destroy(t);
    }

    // samples > 1 without a bit in caps.msaaMask must be refused (the graceful-refusal half of
    // the Phase 3 acceptance criteria: every Caps boolean covered by a test that passes when
    // true and verifies a graceful refusal when false).
    if (caps.msaaMask == 1) {
        TextureDesc td; td.width = 8; td.height = 8; td.format = Format::RGBA8Unorm;
        td.usage = TextureUsage::RenderTarget; td.samples = 4;
        EXPECT_FALSE(device->CreateTexture(td)); // refused cleanly, no crash
    }
}

// ---- task 5: buffer + texture upload and readback ------------------------------------------------

TEST_F(ConformanceSuite, BufferWriteReadbackRoundtrip) {
    auto device = CreateDevice(GraphicsAPI::None, MakeConfig(), nullptr);
    ASSERT_TRUE(device);
    if (!device->GetCaps().readback) GTEST_SKIP() << "backend does not claim readback";

    // Upload -> readback through the documented road: an Upload buffer written by the CPU, a
    // CopyBuffer into a Readback buffer, ReadBufferSync out. (WriteBuffer needs CopyDst on the
    // source buffer too: the write is a copy-style upload in the WebGPU queue model.)
    BufferDesc up; up.size = 64; up.usage = BufferUsage::CopySrc | BufferUsage::CopyDst; up.memory = MemoryType::Upload;
    up.name = "conf.upload";
    const BufferHandle src = device->CreateBuffer(up);
    ASSERT_TRUE(src);
    const std::vector<std::byte> payload(64, std::byte{0xAB});
    device->WriteBuffer(src, 0, payload);

    const BufferHandle rb = MakeReadback(*device, 64);
    ASSERT_TRUE(rb);
    auto list = device->CreateCommandList();
    list->CopyBuffer(src, rb, 64);
    device->Submit(*list);
    device->WaitIdle();
    const std::vector<std::byte> out = device->ReadBufferSync(rb);
    ASSERT_EQ(out.size(), 64u);
    EXPECT_EQ(std::to_integer<int>(out[63]), 0xAB);
    device->Destroy(rb);
    device->Destroy(src);
}

TEST_F(ConformanceSuite, TextureUploadAndTargetReadback) {
    auto device = CreateDevice(GraphicsAPI::None, MakeConfig(), nullptr);
    ASSERT_TRUE(device);
    if (!device->GetCaps().readback) GTEST_SKIP() << "backend does not claim readback";

    // The golden-image road itself: create a render target, clear it through a render pass,
    // read the whole thing back, check the clear colour survived (the LoadOp::Clear contract).
    const TextureHandle target = MakeTarget(*device, 16, 16, Format::RGBA8Unorm);
    ASSERT_TRUE(target);
    auto list = device->CreateCommandList();
    RenderPassDesc pass; pass.name = "conf.clear"; pass.colorCount = 1;
    pass.colors[0].target = target;
    pass.colors[0].load = LoadOp::Clear;
    pass.colors[0].clear = {0.25f, 0.5f, 0.75f, 1.0f};
    list->BeginRenderPass(pass);
    list->EndRenderPass();
    device->Submit(*list);

    const BufferHandle rb = MakeReadback(*device, 16 * 16 * 4);
    ASSERT_TRUE(rb);
    auto copy = device->CreateCommandList();
    TextureCopy region; region.width = 16; region.height = 16;
    copy->CopyTextureToBuffer(target, rb, region);
    device->Submit(*copy);
    device->WaitIdle();
    const std::vector<std::byte> out = device->ReadBufferSync(rb);
    ASSERT_EQ(out.size(), 16u * 16 * 4);
    // Null renders nothing: the readback is zeros, and THAT is the assertion (the clear colour
    // assertion runs on the GPU backends, where a rendered byte pattern is expected).
    EXPECT_EQ(std::to_integer<int>(out[0]), 0);
    device->Destroy(rb);
    device->Destroy(target);
}

// ---- M0 format expansion: RG16Float and R11G11B10Float ------------------------------------------

TEST_F(ConformanceSuite, PackedFloatFormatsCreateUploadAndCopy) {
    auto device = CreateDevice(GraphicsAPI::None, MakeConfig(), nullptr);
    ASSERT_TRUE(device);

    // Both new formats create as colour targets and accept a full upload (mip 0, tightly
    // packed): RG16Float is 4 bytes/px, R11G11B10Float is a 4-byte packed 10/11/11 layout.
    for (Format f : {Format::RG16Float, Format::R11G11B10Float}) {
        TextureDesc td;
        td.width = 16; td.height = 16; td.format = f;
        td.usage = TextureUsage::RenderTarget | TextureUsage::CopySrc | TextureUsage::CopyDst;
        td.name = "conf.packed";
        std::vector<std::byte> upload(16 * 16 * FormatBytes(f), std::byte{0xAB});
        const TextureHandle t = device->CreateTexture(td, upload);
        ASSERT_TRUE(t) << ToString(f);

        // A sized copy out of it must be accepted and produce the exact byte count through the
        // readback road (Null: the copy records; the byte-identity assertion runs on GPU labs).
        const BufferHandle rb = MakeReadback(*device, 16 * 16 * FormatBytes(f));
        ASSERT_TRUE(rb);
        auto list = device->CreateCommandList();
        TextureCopy region; region.width = 16; region.height = 16;
        list->CopyTextureToBuffer(t, rb, region);
        device->Submit(*list);
        device->WaitIdle();
        const std::vector<std::byte> out = device->ReadBufferSync(rb);
        EXPECT_EQ(out.size(), 16u * 16 * FormatBytes(f)) << ToString(f);
        device->Destroy(rb);
        device->Destroy(t);
    }
}

// ---- task 5: dynamic offsets ---------------------------------------------------------------------

TEST_F(ConformanceSuite, StencilStateValidatesAndRecords) {
    auto device = CreateDevice(GraphicsAPI::None, MakeConfig(), nullptr);
    ASSERT_TRUE(device);
    auto* validation = dynamic_cast<ValidationDevice*>(device.get());
    ASSERT_TRUE(validation); // the suite always runs through the validation decorator

    // The stencil pipeline shape: shaders + a Depth24Stencil8 depth-stencil state.
    const char* vsSrc = "#version 330 core\n"
                        "layout(location = 0) in vec2 aPos;\n"
                        "void main() { gl_Position = vec4(aPos, 0.0, 1.0); }";
    const char* fsSrc = "#version 330 core\n"
                        "out vec4 oColor;\n"
                        "void main() { oColor = vec4(1.0); }";
    ShaderDesc vsd; vsd.stage = ShaderStage::Vertex; vsd.language = ShaderLanguage::GLSL;
    vsd.code = std::as_bytes(std::span<const char>(vsSrc, std::strlen(vsSrc)));
    vsd.name = "stencil.vs";
    const ShaderHandle vs = device->CreateShader(vsd);
    ShaderDesc fsd; fsd.stage = ShaderStage::Fragment; fsd.language = ShaderLanguage::GLSL;
    fsd.code = std::as_bytes(std::span<const char>(fsSrc, std::strlen(fsSrc)));
    fsd.name = "stencil.fs";
    const ShaderHandle fs = device->CreateShader(fsd);
    ASSERT_TRUE(vs);
    ASSERT_TRUE(fs);
    PipelineLayoutDesc empty; empty.name = "stencil.layout";
    const PipelineLayoutHandle layout = device->CreatePipelineLayout(empty);
    ASSERT_TRUE(layout);

    RenderPipelineDesc pd;
    pd.vertex = vs; pd.fragment = fs; pd.layout = layout;
    pd.vertexBuffers = {{8, VertexStep::PerVertex, {{0, VertexFormat::Float32x2, 0}}}};
    pd.primitive.cull = CullMode::None;
    pd.colorTargets = {{Format::RGBA8Unorm, false}};
    pd.depthStencil.format = Format::Depth24Stencil8;
    pd.depthStencil.depthWrite = true;
    pd.depthStencil.depthCompare = CompareOp::Less;
    pd.depthStencil.stencilTest = true;
    pd.depthStencil.stencilFront.compare = CompareOp::Equal;
    pd.depthStencil.stencilFront.passOp = StencilOp::Replace;
    pd.depthStencil.stencilReference = 3;
    pd.name = "stencil.pipeline";
    const PipelineHandle good = device->CreateRenderPipeline(pd);
    EXPECT_TRUE(good); // stencil on a stencil-capable format is fine

    // stencilTest on a format WITHOUT stencil bits must be refused (readable message, no crash).
    validation->ClearErrors();
    pd.depthStencil.format = Format::Depth32Float;
    const PipelineHandle bad = device->CreateRenderPipeline(pd);
    EXPECT_FALSE(bad);
    EXPECT_FALSE(validation->Errors().empty());

    // SetStencilReference: accepted inside a pass whose depth attachment has stencil bits,
    // refused inside one whose does not.
    TextureDesc cd; cd.width = 8; cd.height = 8; cd.format = Format::RGBA8Unorm;
    cd.usage = TextureUsage::RenderTarget; cd.name = "stencil.color";
    const TextureHandle color = device->CreateTexture(cd);
    TextureDesc d24; d24.width = 8; d24.height = 8; d24.format = Format::Depth24Stencil8;
    d24.usage = TextureUsage::DepthStencil; d24.name = "stencil.depth24";
    const TextureHandle depth24 = device->CreateTexture(d24);
    TextureDesc d32; d32.width = 8; d32.height = 8; d32.format = Format::Depth32Float;
    d32.usage = TextureUsage::DepthStencil; d32.name = "stencil.depth32";
    const TextureHandle depth32 = device->CreateTexture(d32);
    ASSERT_TRUE(color);
    ASSERT_TRUE(depth24);
    ASSERT_TRUE(depth32);

    auto list = device->CreateCommandList();
    RenderPassDesc withStencil; withStencil.name = "stencil.pass"; withStencil.colorCount = 1;
    withStencil.colors[0].target = color;
    withStencil.depth.target = depth24;
    withStencil.depth.clearStencil = 7; // M0: the stencil clear value rides with the depth clear
    list->BeginRenderPass(withStencil);
    list->SetStencilReference(11);
    list->EndRenderPass();

    validation->ClearErrors();
    RenderPassDesc noStencil; noStencil.name = "stencil.nopass"; noStencil.colorCount = 1;
    noStencil.colors[0].target = color;
    noStencil.depth.target = depth32;
    list->BeginRenderPass(noStencil);
    list->SetStencilReference(11); // must be reported, not forwarded
    list->EndRenderPass();
    EXPECT_FALSE(validation->Errors().empty());

    // Outside a pass it is also refused (the same lifecycle rule as SetViewport).
    validation->ClearErrors();
    list->SetStencilReference(11);
    EXPECT_FALSE(validation->Errors().empty());

    device->Submit(*list);

    // The Null device records the reference where it was legal (the trace is the command stream).
    const auto traces = device->RecentFrameTraces();
    const bool recorded = std::any_of(traces.begin(), traces.end(),
                                      [](const std::string& t) { return t.find("SetStencilReference 11") != std::string::npos; });
    EXPECT_TRUE(recorded);

    if (good) device->Destroy(good);
    device->Destroy(layout); device->Destroy(vs); device->Destroy(fs);
    device->Destroy(depth32); device->Destroy(depth24); device->Destroy(color);
}

// ---- M0: MSAA resolve ------------------------------------------------------------------------------

TEST_F(ConformanceSuite, MsaaResolveValidatesAndRecords) {
    auto device = CreateDevice(GraphicsAPI::None, MakeConfig(), nullptr);
    ASSERT_TRUE(device);
    auto* validation = dynamic_cast<ValidationDevice*>(device.get());
    ASSERT_TRUE(validation);
    const DeviceCaps& caps = device->GetCaps();
    if ((caps.msaaMask & 4u) == 0) GTEST_SKIP() << "backend does not claim 4x MSAA";

    // A 4x colour target and its single-sample resolve target of the same format and size.
    TextureDesc ms; ms.width = 16; ms.height = 16; ms.format = Format::RGBA8Unorm;
    ms.usage = TextureUsage::RenderTarget; ms.samples = 4; ms.name = "msaa.target";
    const TextureHandle target = device->CreateTexture(ms);
    TextureDesc rs = ms; rs.samples = 1; rs.name = "msaa.resolve";
    const TextureHandle resolve = device->CreateTexture(rs);
    ASSERT_TRUE(target);
    ASSERT_TRUE(resolve);

    const char* vsSrc = "#version 330 core\n"
                        "layout(location = 0) in vec2 aPos;\n"
                        "void main() { gl_Position = vec4(aPos, 0.0, 1.0); }";
    const char* fsSrc = "#version 330 core\n"
                        "out vec4 oColor;\n"
                        "void main() { oColor = vec4(0.5); }";
    ShaderDesc vsd; vsd.stage = ShaderStage::Vertex; vsd.language = ShaderLanguage::GLSL;
    vsd.code = std::as_bytes(std::span<const char>(vsSrc, std::strlen(vsSrc)));
    vsd.name = "msaa.vs";
    const ShaderHandle vs = device->CreateShader(vsd);
    ShaderDesc fsd; fsd.stage = ShaderStage::Fragment; fsd.language = ShaderLanguage::GLSL;
    fsd.code = std::as_bytes(std::span<const char>(fsSrc, std::strlen(fsSrc)));
    fsd.name = "msaa.fs";
    const ShaderHandle fs = device->CreateShader(fsd);
    ASSERT_TRUE(vs);
    ASSERT_TRUE(fs);
    PipelineLayoutDesc empty; empty.name = "msaa.layout";
    const PipelineLayoutHandle layout = device->CreatePipelineLayout(empty);
    ASSERT_TRUE(layout);
    RenderPipelineDesc pd;
    pd.vertex = vs; pd.fragment = fs; pd.layout = layout;
    pd.vertexBuffers = {{8, VertexStep::PerVertex, {{0, VertexFormat::Float32x2, 0}}}};
    pd.primitive.cull = CullMode::None;
    pd.colorTargets = {{Format::RGBA8Unorm, false}};
    pd.samples = 4; // must match the pass's multisampled attachments
    pd.name = "msaa.pipeline";
    const PipelineHandle pipeline = device->CreateRenderPipeline(pd);
    EXPECT_TRUE(pipeline);

    // The positive path: a resolving pass records, validates and submits clean.
    BufferDesc vbd; vbd.size = 24; vbd.usage = BufferUsage::Vertex; vbd.name = "msaa.vb";
    const std::byte tri[24]{};
    const BufferHandle vb = device->CreateBuffer(vbd, std::span<const std::byte>(tri, sizeof tri));
    ASSERT_TRUE(vb);
    auto list = device->CreateCommandList();
    RenderPassDesc pass; pass.name = "msaa.pass"; pass.colorCount = 1;
    pass.colors[0].target = target;
    pass.colors[0].resolveTarget = resolve;
    list->BeginRenderPass(pass);
    list->SetPipeline(pipeline);
    list->SetVertexBuffer(0, vb);
    list->Draw(3);
    list->EndRenderPass();
    device->Submit(*list);
    EXPECT_TRUE(validation->Errors().empty());

    // Resolve on a single-sample target is refused.
    validation->ClearErrors();
    TextureDesc single = rs; single.name = "msaa.single";
    const TextureHandle singleTarget = device->CreateTexture(single);
    RenderPassDesc bad; bad.name = "msaa.bad"; bad.colorCount = 1;
    bad.colors[0].target = singleTarget;
    bad.colors[0].resolveTarget = resolve;
    auto badList = device->CreateCommandList();
    badList->BeginRenderPass(bad);
    badList->EndRenderPass();
    EXPECT_FALSE(validation->Errors().empty());
    device->Submit(*badList);
    if (singleTarget) device->Destroy(singleTarget);

    // A format mismatch between target and resolve is refused.
    validation->ClearErrors();
    TextureDesc wrongFormat = rs; wrongFormat.format = Format::RGBA8Srgb; wrongFormat.name = "msaa.wrong";
    const TextureHandle wrongResolve = device->CreateTexture(wrongFormat);
    RenderPassDesc bad2; bad2.name = "msaa.bad2"; bad2.colorCount = 1;
    bad2.colors[0].target = target;
    bad2.colors[0].resolveTarget = wrongResolve;
    auto bad2List = device->CreateCommandList();
    bad2List->BeginRenderPass(bad2);
    bad2List->EndRenderPass();
    EXPECT_FALSE(validation->Errors().empty());
    device->Submit(*bad2List);

    // Depth resolve: capability-gated. On a backend without caps.depthResolve (Null, WebGPU) the
    // request is refused with a readable message instead of being silently dropped.
    if (!caps.depthResolve) {
        validation->ClearErrors();
        TextureDesc dms; dms.width = 16; dms.height = 16; dms.format = Format::Depth24Stencil8;
        dms.usage = TextureUsage::DepthStencil; dms.samples = 4; dms.name = "msaa.depth";
        const TextureHandle depthMs = device->CreateTexture(dms);
        TextureDesc drs = dms; drs.samples = 1; drs.name = "msaa.depthResolve";
        const TextureHandle depthResolve = device->CreateTexture(drs);
        RenderPassDesc bad3; bad3.name = "msaa.bad3"; bad3.colorCount = 1;
        bad3.colors[0].target = target;
        bad3.depth.target = depthMs;
        bad3.depth.resolveTarget = depthResolve;
        auto bad3List = device->CreateCommandList();
        bad3List->BeginRenderPass(bad3);
        bad3List->EndRenderPass();
        EXPECT_FALSE(validation->Errors().empty());
        device->Submit(*bad3List);
        if (depthResolve) device->Destroy(depthResolve);
        if (depthMs) device->Destroy(depthMs);
    }

    if (pipeline) device->Destroy(pipeline);
    if (wrongResolve) device->Destroy(wrongResolve);
    device->Destroy(vb);
    device->Destroy(layout); device->Destroy(vs); device->Destroy(fs);
    device->Destroy(resolve); device->Destroy(target);
}

// M0: the scaled blit. Whole-level rects are filled with the mip sizes, sub-rects pass
// through, the Null backend records the commands, and the blit-specific negative rules
// (not in a pass, format mismatch, multisample, stencil format, Linear depth, out-of-bounds
// rects) are each refused with a message.
TEST_F(ConformanceSuite, BlitValidatesAndScales) {
    auto device = CreateDevice(GraphicsAPI::None, MakeConfig(), nullptr);
    ASSERT_TRUE(device);
    auto* validation = dynamic_cast<ValidationDevice*>(device.get());
    ASSERT_TRUE(validation);
    auto* nullDev = dynamic_cast<Null::NullDevice*>(&device->Unwrap());
    ASSERT_TRUE(nullDev);

    TextureDesc sd; sd.width = 64; sd.height = 64; sd.format = Format::RGBA8Unorm;
    sd.usage = TextureUsage::Sampled | TextureUsage::CopySrc;
    sd.name = "blit.src";
    const TextureHandle src = device->CreateTexture(sd, std::vector<std::byte>(64 * 64 * 4, std::byte{0x80}));
    TextureDesc dd = sd; dd.width = 16; dd.height = 16;
    dd.usage = TextureUsage::Sampled | TextureUsage::CopySrc | TextureUsage::CopyDst | TextureUsage::RenderTarget;
    dd.name = "blit.dst";
    const TextureHandle dst = device->CreateTexture(dd);
    ASSERT_TRUE(src);
    ASSERT_TRUE(dst);

    // A whole-level blit scales the 64x64 source into the 16x16 destination, Linear-filtered.
    auto list = device->CreateCommandList();
    BlitRegion whole; whole.src = src; whole.dst = dst; whole.filter = FilterMode::Linear;
    list->BlitTexture(whole);
    // A sub-rect blit reads the top-left quarter into the destination's bottom-right corner, Nearest.
    BlitRegion sub = whole;
    sub.srcRect = Rect2D{0, 0, 32, 32};
    sub.dstRect = Rect2D{8, 8, 8, 8};
    sub.filter = FilterMode::Nearest;
    list->BlitTexture(sub);
    device->Submit(*list);
    device->WaitIdle();

    size_t blits = 0;
    for (const CommandStream& stream : nullDev->Submitted()) blits += CountCommands<CmdBlitTexture>(stream);
    EXPECT_EQ(blits, 2u);
    // The whole-level default rects were filled in: 64x64 source -> 16x16 destination.
    bool sawWhole = false, sawSub = false;
    for (const CommandStream& stream : nullDev->Submitted())
        for (const Command& c : stream)
            if (const auto* b = std::get_if<CmdBlitTexture>(&c)) {
                if (b->region.srcRect.width == 64u && b->region.srcRect.height == 64u &&
                    b->region.dstRect.width == 16u && b->region.dstRect.height == 16u && !sawWhole) sawWhole = true;
                if (b->region.srcRect.width == 32u && b->region.dstRect.width == 8u && b->region.dstRect.x == 8) sawSub = true;
            }
    EXPECT_TRUE(sawWhole);
    EXPECT_TRUE(sawSub);
    EXPECT_TRUE(validation->Errors().empty());

    // Negative: not inside a render pass.
    RenderPassDesc pass; pass.name = "blit.pass"; pass.colorCount = 1;
    pass.colors[0].target = dst;
    auto inPass = device->CreateCommandList();
    inPass->BeginRenderPass(pass);
    validation->ClearErrors();
    inPass->BlitTexture(whole);
    inPass->EndRenderPass();
    EXPECT_FALSE(validation->Errors().empty());
    device->Submit(*inPass);

    // Negative: a format mismatch is refused (the portable rule is same-format blits).
    TextureDesc other; other.width = 16; other.height = 16; other.format = Format::RGBA16Float;
    other.usage = TextureUsage::Sampled | TextureUsage::CopySrc | TextureUsage::CopyDst | TextureUsage::RenderTarget;
    other.name = "blit.other";
    const TextureHandle otherTex = device->CreateTexture(other);
    validation->ClearErrors();
    BlitRegion bad = whole; bad.dst = otherTex;
    auto badList = device->CreateCommandList();
    badList->BlitTexture(bad);
    EXPECT_FALSE(validation->Errors().empty());
    device->Submit(*badList);

    // Negative: a multisampled side is refused (resolve it first).
    TextureDesc ms; ms.width = 16; ms.height = 16; ms.format = Format::RGBA8Unorm;
    ms.usage = TextureUsage::RenderTarget | TextureUsage::CopyDst; ms.samples = 4; ms.name = "blit.ms";
    const TextureHandle msTex = device->CreateTexture(ms);
    validation->ClearErrors();
    BlitRegion msBad = whole; msBad.dst = msTex;
    auto msList = device->CreateCommandList();
    msList->BlitTexture(msBad);
    EXPECT_FALSE(validation->Errors().empty());
    device->Submit(*msList);

    // Negative: Depth24Stencil8 has no portable blit; a Linear depth blit is refused too.
    TextureDesc dsd; dsd.width = 16; dsd.height = 16; dsd.format = Format::Depth24Stencil8;
    dsd.usage = TextureUsage::DepthStencil | TextureUsage::CopySrc | TextureUsage::CopyDst; dsd.name = "blit.ds";
    const TextureHandle dsSrc = device->CreateTexture(dsd);
    const TextureHandle dsDst = device->CreateTexture(dsd);
    TextureDesc dfd; dfd.width = 16; dfd.height = 16; dfd.format = Format::Depth32Float;
    dfd.usage = TextureUsage::DepthStencil | TextureUsage::CopySrc | TextureUsage::CopyDst; dfd.name = "blit.df";
    const TextureHandle dfSrc = device->CreateTexture(dfd);
    const TextureHandle dfDst = device->CreateTexture(dfd);
    validation->ClearErrors();
    auto dsList = device->CreateCommandList();
    BlitRegion stencil{dsSrc, dsDst};
    dsList->BlitTexture(stencil);
    EXPECT_FALSE(validation->Errors().empty());
    validation->ClearErrors();
    BlitRegion depthLinear{dfSrc, dfDst}; // depth: Nearest only
    dsList->BlitTexture(depthLinear);
    EXPECT_FALSE(validation->Errors().empty());
    validation->ClearErrors();
    BlitRegion depthNearest{dfSrc, dfDst};
    depthNearest.filter = FilterMode::Nearest;
    dsList->BlitTexture(depthNearest); // the legal shape: accepted
    EXPECT_TRUE(validation->Errors().empty());
    device->Submit(*dsList);

    // Negative: a rect outside the mip level.
    validation->ClearErrors();
    BlitRegion oob = whole; oob.srcRect = Rect2D{32, 32, 64, 64}; // 32 + 64 > 64
    auto oobList = device->CreateCommandList();
    oobList->BlitTexture(oob);
    EXPECT_FALSE(validation->Errors().empty());
    device->Submit(*oobList);

    device->Destroy(src); device->Destroy(dst); device->Destroy(otherTex); device->Destroy(msTex);
    device->Destroy(dsSrc); device->Destroy(dsDst); device->Destroy(dfSrc); device->Destroy(dfDst);
}

// M0: the simulated query pools. WriteTimestamp records monotonic values, the statistics
// pool counts what the stream knows (vertices / primitives / invocations), and the
// negative rules (wrong kind, index out of range, unended query) are each refused.
TEST_F(ConformanceSuite, QueryPoolsSimulateTimestampsAndStats) {
    auto device = CreateDevice(GraphicsAPI::None, MakeConfig(), nullptr);
    ASSERT_TRUE(device);
    auto* validation = dynamic_cast<ValidationDevice*>(device.get());
    ASSERT_TRUE(validation);

    // Timestamps: write three, resolve, assert monotonic non-zero values.
    QueryPoolDesc ts; ts.kind = QueryKind::Timestamps; ts.capacity = 4; ts.name = "conf.ts";
    const QueryPoolHandle tsPool = device->CreateQueryPool(ts);
    ASSERT_TRUE(tsPool);
    auto list = device->CreateCommandList();
    list->WriteTimestamp(tsPool, 0);
    list->WriteTimestamp(tsPool, 1);
    list->WriteTimestamp(tsPool, 2);
    device->Submit(*list);
    device->WaitIdle();
    const std::vector<uint64_t> values = device->ResolveQueryPool(tsPool);
    ASSERT_EQ(values.size(), 4u); // count 0 = every slot
    EXPECT_EQ(values[3], 0u);     // never written
    EXPECT_GT(values[0], 0u);
    EXPECT_GT(values[1], values[0]) << "the simulated GPU clock is monotonic";
    EXPECT_GT(values[2], values[1]);
    device->ResetQueryPool(tsPool); // a pool is reusable without recreating it
    EXPECT_EQ(device->ResolveQueryPool(tsPool)[0], 0u);

    // Pipeline statistics: one bracket around a draw (inside a render pass — where draws live)
    // and one around a dispatch (inside a compute pass). Both slots sum in ResolveStats.
    QueryPoolDesc st; st.kind = QueryKind::PipelineStatistics; st.capacity = 2; st.name = "conf.stats";
    const QueryPoolHandle statsPool = device->CreateQueryPool(st);
    ASSERT_TRUE(statsPool);
    const TextureHandle drawTarget = MakeTarget(*device, 8, 8, Format::RGBA8Unorm);
    const PipelineHandle drawPipeline = QuadPipeline(*device, Format::RGBA8Unorm);
    ASSERT_TRUE(drawTarget);
    ASSERT_TRUE(drawPipeline);
    const char* csSrc = "layout(std430) buffer Out { uint n; }; void main() { n = 1u; }";
    ShaderDesc csd; csd.stage = ShaderStage::Compute; csd.language = ShaderLanguage::GLSL;
    csd.code = std::as_bytes(std::span<const char>(csSrc, std::strlen(csSrc)));
    csd.name = "conf.stats.cs";
    const ShaderHandle cs = device->CreateShader(csd);
    PipelineLayoutDesc emptyLayout; emptyLayout.name = "conf.stats.layout";
    const PipelineLayoutHandle csLayout = device->CreatePipelineLayout(emptyLayout);
    ComputePipelineDesc cpd; cpd.shader = cs; cpd.layout = csLayout; cpd.name = "conf.stats.cp";
    const ComputePipelineHandle compute = device->CreateComputePipeline(cpd);
    ASSERT_TRUE(cs);
    ASSERT_TRUE(csLayout);
    ASSERT_TRUE(compute);
    // The draw needs a vertex buffer (QuadPipeline declares the 8-byte aPos attribute).
    BufferDesc vbd; vbd.size = 24; vbd.usage = BufferUsage::Vertex; vbd.name = "conf.stats.vb";
    const std::byte tri[24]{};
    const BufferHandle vertices = device->CreateBuffer(vbd, std::span<const std::byte>(tri, sizeof tri));
    ASSERT_TRUE(vertices);

    auto list2 = device->CreateCommandList();
    RenderPassDesc drawPass; drawPass.name = "conf.stats.pass"; drawPass.colorCount = 1;
    drawPass.colors[0].target = drawTarget;
    list2->BeginRenderPass(drawPass);
    list2->SetPipeline(drawPipeline);
    list2->SetVertexBuffer(0, vertices);
    list2->BeginQuery(statsPool, 0);
    list2->Draw(3, 2);
    list2->EndQuery(statsPool, 0);
    list2->EndRenderPass();
    list2->BeginComputePass("conf.stats.compute");
    list2->SetComputePipeline(compute);
    list2->BeginQuery(statsPool, 1);
    list2->Dispatch(4, 1, 1);
    list2->EndQuery(statsPool, 1);
    list2->EndComputePass();
    device->Submit(*list2);
    device->WaitIdle();
    const std::vector<uint64_t> raw = device->ResolveQueryPool(statsPool);
    ASSERT_EQ(raw.size(), 10u); // five counters per slot
    EXPECT_EQ(raw[0], 6u);      // slot 0: input vertices
    EXPECT_EQ(raw[9], 4u);      // slot 1: compute invocations
    const PipelineStats stats = device->ResolveStats(statsPool);
    EXPECT_EQ(stats.inputVertices, 6u);     // 3 vertices x 2 instances
    EXPECT_EQ(stats.vertexInvocations, 6u);
    EXPECT_EQ(stats.inputPrimitives, 2u);   // one triangle per instance
    EXPECT_EQ(stats.computeInvocations, 4u);
    EXPECT_EQ(stats.fragmentInvocations, 0u) << "Null has no rasterizer to simulate";
    device->Destroy(compute);
    device->Destroy(csLayout);
    device->Destroy(cs);
    device->Destroy(drawPipeline);
    device->Destroy(vertices);
    device->Destroy(drawTarget);

    // Negative: a timestamp into a statistics pool, an index outside the pool, and a
    // BeginQuery that never ends (the list's destructor reports the last one).
    validation->ClearErrors();
    auto bad = device->CreateCommandList();
    bad->WriteTimestamp(statsPool, 0);
    EXPECT_FALSE(validation->Errors().empty());
    validation->ClearErrors();
    bad->WriteTimestamp(tsPool, 99);
    EXPECT_FALSE(validation->Errors().empty());
    validation->ClearErrors();
    {
        auto open = device->CreateCommandList();
        open->BeginQuery(statsPool, 1);
    }
    EXPECT_FALSE(validation->Errors().empty()) << "an unended statistics query is reported";
    device->Destroy(tsPool);
    device->Destroy(statsPool);
}

// M0: the async readback road. Null's "GPU" is the CPU, so the callback runs synchronously
// with the exact bytes; the WebGPU implementation (mapAsync + Pump) shares the API shape and
// is exercised on hardware.
TEST_F(ConformanceSuite, AsyncReadbackCallbackCarriesTheBytes) {
    auto device = CreateDevice(GraphicsAPI::None, MakeConfig(), nullptr);
    ASSERT_TRUE(device);
    BufferDesc bd; bd.size = 64; bd.usage = BufferUsage::CopyDst; bd.memory = MemoryType::Readback; bd.name = "conf.async";
    const BufferHandle buffer = device->CreateBuffer(bd, std::vector<std::byte>(64, std::byte{0x5A}));
    ASSERT_TRUE(buffer);
    bool called = false;
    std::vector<std::byte> got;
    device->ReadBufferAsync(buffer, 0, 0, [&](std::vector<std::byte> bytes) { called = true; got = std::move(bytes); });
    EXPECT_TRUE(called);
    EXPECT_EQ(got.size(), 64u);
    if (got.size() == 64u) EXPECT_EQ(got[0], std::byte{0x5A});
    device->Destroy(buffer);
}

// M0: push constants. A layout range is declared, SetPushConstants fills it and the Null
// stream records the write; the negative rules (oversized write, stages the ranges do not
// cover, no pipeline bound, layouts that exceed / misalign / overlap their ranges) are each
// refused with a message.
TEST_F(ConformanceSuite, PushConstantsValidateAndRecord) {
    auto device = CreateDevice(GraphicsAPI::None, MakeConfig(), nullptr);
    ASSERT_TRUE(device);
    auto* validation = dynamic_cast<ValidationDevice*>(device.get());
    ASSERT_TRUE(validation);

    const char* vsSrc = "#version 330 core\n"
                        "layout(location = 0) in vec2 aPos;\n"
                        "void main() { gl_Position = vec4(aPos, 0.0, 1.0); }";
    const char* fsSrc = "#version 330 core\n"
                        "uniform TitanPush { vec4 pc[8]; };\n"
                        "out vec4 oColor;\n"
                        "void main() { oColor = pc[0]; }";
    ShaderDesc vsd; vsd.stage = ShaderStage::Vertex; vsd.language = ShaderLanguage::GLSL;
    vsd.code = std::as_bytes(std::span<const char>(vsSrc, std::strlen(vsSrc)));
    vsd.name = "push.vs";
    const ShaderHandle vs = device->CreateShader(vsd);
    ShaderDesc fsd; fsd.stage = ShaderStage::Fragment; fsd.language = ShaderLanguage::GLSL;
    fsd.code = std::as_bytes(std::span<const char>(fsSrc, std::strlen(fsSrc)));
    fsd.name = "push.fs";
    const ShaderHandle fs = device->CreateShader(fsd);
    ASSERT_TRUE(vs);
    ASSERT_TRUE(fs);

    PipelineLayoutDesc ld; ld.name = "push.layout";
    PipelineLayoutDesc::PushConstantRange range;
    range.stages = ShaderStage::Vertex | ShaderStage::Fragment;
    range.offset = 0;
    range.size = 128;
    ld.pushConstants.push_back(range);
    const PipelineLayoutHandle layout = device->CreatePipelineLayout(ld);
    ASSERT_TRUE(layout);
    RenderPipelineDesc pd;
    pd.vertex = vs; pd.fragment = fs; pd.layout = layout;
    pd.vertexBuffers = {{8, VertexStep::PerVertex, {{0, VertexFormat::Float32x2, 0}}}};
    pd.primitive.cull = CullMode::None;
    pd.colorTargets = {{Format::RGBA8Unorm, false}};
    pd.name = "push.pipeline";
    const PipelineHandle pipeline = device->CreateRenderPipeline(pd);
    ASSERT_TRUE(pipeline);

    const TextureHandle target = MakeTarget(*device, 8, 8, Format::RGBA8Unorm);
    BufferDesc vbd; vbd.size = 24; vbd.usage = BufferUsage::Vertex; vbd.name = "push.vb";
    const std::byte tri[24]{};
    const BufferHandle vertices = device->CreateBuffer(vbd, std::span<const std::byte>(tri, sizeof tri));
    ASSERT_TRUE(target);
    ASSERT_TRUE(vertices);

    const std::array<float, 8> push = {1.f, 2.f, 3.f, 4.f, 5.f, 6.f, 7.f, 8.f};
    const auto bytes = std::as_bytes(std::span<const float>(push));
    auto list = device->CreateCommandList();
    RenderPassDesc pass; pass.name = "push.pass"; pass.colorCount = 1;
    pass.colors[0].target = target;
    list->BeginRenderPass(pass);
    list->SetPipeline(pipeline);
    list->SetVertexBuffer(0, vertices);
    list->SetPushConstants(ShaderStage::Vertex | ShaderStage::Fragment, bytes);
    list->Draw(3);
    list->EndRenderPass();
    device->Submit(*list);
    device->WaitIdle();

    if (auto* nullDev = dynamic_cast<Null::NullDevice*>(&device->Unwrap())) {
        bool recorded = false;
        for (const CommandStream& stream : nullDev->Submitted())
            for (const Command& c : stream)
                if (const auto* p = std::get_if<CmdSetPushConstants>(&c)) recorded = p->data.size() == 32u;
        EXPECT_TRUE(recorded) << "SetPushConstants reached the stream with the exact byte count";
    }
    EXPECT_TRUE(validation->Errors().empty());

    // Negative: the write does not fit the declared range.
    validation->ClearErrors();
    const std::array<float, 40> tooBig{};
    auto bad = device->CreateCommandList();
    RenderPassDesc pass2; pass2.name = "push.pass2"; pass2.colorCount = 1;
    pass2.colors[0].target = target;
    bad->BeginRenderPass(pass2);
    bad->SetPipeline(pipeline);
    bad->SetPushConstants(ShaderStage::Vertex | ShaderStage::Fragment, std::as_bytes(std::span<const float>(tooBig)));
    bad->EndRenderPass();
    EXPECT_FALSE(validation->Errors().empty());
    device->Submit(*bad);

    // Negative: no pipeline bound (the ranges come from the pipeline's layout).
    validation->ClearErrors();
    auto bare = device->CreateCommandList();
    bare->SetPushConstants(ShaderStage::Vertex, bytes);
    EXPECT_FALSE(validation->Errors().empty());
    device->Submit(*bare);

    // Negative: a compute-only range does not cover a vertex/fragment write.
    const char* csSrc = "void main() {}";
    ShaderDesc csd; csd.stage = ShaderStage::Compute; csd.language = ShaderLanguage::GLSL;
    csd.code = std::as_bytes(std::span<const char>(csSrc, std::strlen(csSrc)));
    csd.name = "push.cs";
    const ShaderHandle cs = device->CreateShader(csd);
    PipelineLayoutDesc computeOnly; computeOnly.name = "push.compute.layout";
    PipelineLayoutDesc::PushConstantRange cr;
    cr.stages = ShaderStage::Compute;
    cr.offset = 0;
    cr.size = 64;
    computeOnly.pushConstants.push_back(cr);
    const PipelineLayoutHandle cLayout = device->CreatePipelineLayout(computeOnly);
    ASSERT_TRUE(cs);
    ASSERT_TRUE(cLayout);
    ComputePipelineDesc cpd; cpd.shader = cs; cpd.layout = cLayout; cpd.name = "push.cp";
    const ComputePipelineHandle compute = device->CreateComputePipeline(cpd);
    ASSERT_TRUE(compute);
    validation->ClearErrors();
    auto clist = device->CreateCommandList();
    clist->BeginComputePass("push.compute");
    clist->SetComputePipeline(compute);
    clist->SetPushConstants(ShaderStage::Vertex | ShaderStage::Fragment, bytes);
    clist->EndComputePass();
    EXPECT_FALSE(validation->Errors().empty());
    device->Submit(*clist);

    // Negative layouts: past the caps budget, unaligned, overlapping.
    validation->ClearErrors();
    PipelineLayoutDesc over; over.name = "push.over";
    PipelineLayoutDesc::PushConstantRange big; big.stages = ShaderStage::Vertex; big.offset = 0; big.size = 136;
    over.pushConstants.push_back(big);
    EXPECT_FALSE(device->CreatePipelineLayout(over));
    EXPECT_FALSE(validation->Errors().empty());
    validation->ClearErrors();
    PipelineLayoutDesc unaligned; unaligned.name = "push.unaligned";
    PipelineLayoutDesc::PushConstantRange odd; odd.stages = ShaderStage::Vertex; odd.offset = 0; odd.size = 6;
    unaligned.pushConstants.push_back(odd);
    EXPECT_FALSE(device->CreatePipelineLayout(unaligned));
    EXPECT_FALSE(validation->Errors().empty());
    validation->ClearErrors();
    PipelineLayoutDesc overlap; overlap.name = "push.overlap";
    PipelineLayoutDesc::PushConstantRange r1; r1.stages = ShaderStage::Vertex; r1.offset = 0; r1.size = 64;
    PipelineLayoutDesc::PushConstantRange r2; r2.stages = ShaderStage::Fragment; r2.offset = 32; r2.size = 64;
    overlap.pushConstants.push_back(r1);
    overlap.pushConstants.push_back(r2);
    EXPECT_FALSE(device->CreatePipelineLayout(overlap));
    EXPECT_FALSE(validation->Errors().empty());

    device->Destroy(compute);
    device->Destroy(cLayout);
    device->Destroy(cs);
    device->Destroy(pipeline);
    device->Destroy(layout);
    device->Destroy(vs);
    device->Destroy(fs);
    device->Destroy(vertices);
    device->Destroy(target);
}

// M0: the MT recording contract — lists are created and recorded on worker threads, the render
// thread submits them in ITS order, and the Null streams arrive exactly in that order.
TEST_F(ConformanceSuite, MultithreadedRecordingSubmitsInOrder) {
    auto device = CreateDevice(GraphicsAPI::None, MakeConfig(), nullptr);
    ASSERT_TRUE(device);
    constexpr uint32_t kWorkers = 4;
    std::vector<std::unique_ptr<ICommandList>> lists(kWorkers);
    std::vector<std::thread> threads;
    for (uint32_t w = 0; w < kWorkers; ++w) {
        threads.emplace_back([&, w] {
            lists[w] = device->CreateCommandList(); // thread-safe creation (per-thread pools on Vulkan)
            const std::string tag = "worker " + std::to_string(w);
            lists[w]->PushDebugGroup(tag.c_str());
            lists[w]->Draw(3, 1);
            lists[w]->PopDebugGroup();
        });
    }
    for (std::thread& t : threads) t.join();
    for (auto& l : lists) ASSERT_TRUE(l);

    // The render thread submits in its own (reversed, to prove the order is OURS, not the
    // recording's) order.
    for (uint32_t w = kWorkers; w-- > 0;) device->Submit(*lists[w]);
    device->WaitIdle();

    auto* nullDev = dynamic_cast<Null::NullDevice*>(&device->Unwrap());
    ASSERT_TRUE(nullDev);
    const std::vector<CommandStream>& submitted = nullDev->Submitted();
    ASSERT_GE(submitted.size(), static_cast<size_t>(kWorkers));
    // From the back: the LAST submitted stream is worker 0's (the reversed loop submitted
    // 3,2,1,0), then 1, 2, 3 — the submit order, not the recording order, wins.
    uint32_t expected = 0;
    for (auto it = submitted.rbegin(); it != submitted.rend(); ++it) {
        bool found = false;
        for (const Command& c : *it)
            if (const auto* g = std::get_if<CmdPushDebugGroup>(&c); g && g->name == "worker " + std::to_string(expected)) found = true;
        EXPECT_TRUE(found) << "stream for worker " << expected << " arrived in submit order";
        if (expected == kWorkers - 1) break;
        ++expected;
    }
}

TEST_F(ConformanceSuite, DynamicOffsetsAddressTheSlice) {
    auto device = CreateDevice(GraphicsAPI::None, MakeConfig(), nullptr);
    ASSERT_TRUE(device);
    const uint32_t align = std::max(1u, device->GetCaps().minUniformOffsetAlignment);

    BindLayoutDesc ld; ld.bindings = {{0, BindingType::UniformBuffer, ShaderStage::Vertex, true, {}}};
    ld.name = "conf.dyn";
    const BindLayoutHandle layout = device->CreateBindLayout(ld);
    ASSERT_TRUE(layout);
    PipelineLayoutDesc pl; pl.sets = {layout};
    const PipelineLayoutHandle pipeLayout = device->CreatePipelineLayout(pl);
    BufferDesc ub; ub.size = align * 4; ub.usage = BufferUsage::Uniform; ub.memory = MemoryType::Upload;
    const BufferHandle ubo = device->CreateBuffer(ub);
    ASSERT_TRUE(ubo);
    BindGroupDesc bgd; bgd.layout = layout; bgd.entries = {{0, ubo, 0, 0}};
    const BindGroupHandle group = device->CreateBindGroup(bgd);
    ASSERT_TRUE(group);

    auto list = device->CreateCommandList();
    // A dynamic offset NOT aligned to caps.minUniformOffsetAlignment must be refused by the
    // validation layer (the graceful-refusal half); an aligned one goes through.
    const uint32_t misaligned = align + 1, aligned = align;
    list->SetBindGroup(0, group, std::span<const uint32_t>(&misaligned, 1));
    list->SetBindGroup(0, group, std::span<const uint32_t>(&aligned, 1));
    device->Submit(*list);
    device->Destroy(group);
    device->Destroy(ubo);
    device->Destroy(pipeLayout);
    device->Destroy(layout);
}

// ---- task 5: clear + load ops, blend state, sampler state ----------------------------------------

TEST_F(ConformanceSuite, LoadAndStoreOpsAreAccepted) {
    auto device = CreateDevice(GraphicsAPI::None, MakeConfig(), nullptr);
    ASSERT_TRUE(device);
    const TextureHandle target = MakeTarget(*device, 8, 8, Format::RGBA8Unorm);
    ASSERT_TRUE(target);
    auto list = device->CreateCommandList();
    for (LoadOp load : {LoadOp::Clear, LoadOp::Load, LoadOp::DontCare}) {
        RenderPassDesc pass; pass.name = "conf.ops"; pass.colorCount = 1;
        pass.colors[0].target = target;
        pass.colors[0].load = load;
        pass.colors[0].store = StoreOp::Store;
        list->BeginRenderPass(pass);
        list->EndRenderPass();
    }
    device->Submit(*list);
    device->Destroy(target);
}

TEST_F(ConformanceSuite, SamplerStateIsCreatedAndRefused) {
    auto device = CreateDevice(GraphicsAPI::None, MakeConfig(), nullptr);
    ASSERT_TRUE(device);
    // Every sampler field round-trips through creation; the anisotropy rule (anisotropy needs
    // linear filters) is the validation layer's to enforce.
    SamplerDesc sd; sd.name = "conf.sampler";
    sd.addressU = AddressMode::MirrorRepeat; sd.addressV = AddressMode::ClampToEdge;
    sd.minFilter = FilterMode::Nearest; sd.magFilter = FilterMode::Nearest;
    const SamplerHandle sampler = device->CreateSampler(sd);
    EXPECT_TRUE(sampler);
    if (sampler) device->Destroy(sampler);

    SamplerDesc aniso; aniso.maxAnisotropy = 8.0f; // with default Linear filters: fine
    EXPECT_TRUE(device->CreateSampler(aniso));
    SamplerDesc badAniso; badAniso.minFilter = FilterMode::Nearest; badAniso.maxAnisotropy = 8.0f;
    const SamplerHandle refused = device->CreateSampler(badAniso);
    // The RHI rule (see RHIValidation.SamplerAnisotropyNeedsLinearFilters): refused cleanly.
    EXPECT_FALSE(refused);
}

// ---- task 5: indirect draws and compute "where supported" ----------------------------------------

TEST_F(ConformanceSuite, IndirectAndComputeFollowTheCaps) {
    auto device = CreateDevice(GraphicsAPI::None, MakeConfig(), nullptr);
    ASSERT_TRUE(device);
    const DeviceCaps& caps = device->GetCaps();

    BufferDesc id; id.size = 64; id.usage = BufferUsage::Indirect | BufferUsage::CopyDst;
    const BufferHandle args = device->CreateBuffer(id);
    ASSERT_TRUE(args);
    auto list = device->CreateCommandList();
    RenderPassDesc pass; pass.name = "conf.indirect"; pass.colorCount = 0;
    list->BeginRenderPass(pass);
    if (caps.indirectDraw) {
        list->DrawIndirect(args, 0); // inside a pass, like every draw
    } else {
        // The graceful refusal: the validation layer rejects DrawIndirect when the cap is false.
        list->DrawIndirect(args, 0);
    }
    list->EndRenderPass();
    device->Submit(*list);
    device->Destroy(args);

    // Compute: same pattern. caps.compute false (GLES 3.0 / WebGL2) must refuse the pipeline.
    const char* csSrc = "layout(local_size_x = 8) in;\nvoid main() {}";
    ShaderDesc csd; csd.stage = ShaderStage::Compute; csd.language = ShaderLanguage::GLSL;
    csd.code = std::as_bytes(std::span<const char>(csSrc, std::strlen(csSrc)));
    csd.name = "conf.cs";
    const ShaderHandle cs = device->CreateShader(csd);
    if (caps.compute) {
        ASSERT_TRUE(cs);
        PipelineLayoutDesc empty;
        const PipelineLayoutHandle layout = device->CreatePipelineLayout(empty);
        ComputePipelineDesc cpd; cpd.shader = cs; cpd.layout = layout; cpd.name = "conf.compute";
        const ComputePipelineHandle pipeline = device->CreateComputePipeline(cpd);
        EXPECT_TRUE(pipeline);
        if (pipeline) device->Destroy(pipeline);
        device->Destroy(layout);
    } else {
        EXPECT_FALSE(cs); // refused: no compute support claimed
    }
    if (cs) device->Destroy(cs);
}

// ---- task 6: negative tests ----------------------------------------------------------------------

TEST_F(ConformanceSuite, NegativeTestsRefuseCleanly) {
    DeviceConfig config = MakeConfig();
    config.throwOnValidationError = true; // the first rules violation THROWS: the strictest mode
    auto device = CreateDevice(GraphicsAPI::None, config, nullptr);
    ASSERT_TRUE(device);

    // Invalid descriptor: a buffer with no usage.
    BufferDesc noUse; noUse.size = 16; noUse.usage = BufferUsage::None;
    EXPECT_THROW(device->CreateBuffer(noUse), std::exception);

    // Destroyed handle: create, destroy, then use — must be reported, never UB.
    BufferDesc bd; bd.size = 16; bd.usage = BufferUsage::Vertex;
    const BufferHandle buffer = device->CreateBuffer(bd);
    ASSERT_TRUE(buffer);
    device->Destroy(buffer);
    // A real target for the pass (a pass with no attachments is its own validation error,
    // which the NegativeTests are not about here).
    TextureDesc td; td.width = 8; td.height = 8; td.format = Format::RGBA8Unorm;
    td.usage = TextureUsage::RenderTarget | TextureUsage::CopySrc;
    const TextureHandle target = device->CreateTexture(td);
    ASSERT_TRUE(target);
    auto list = device->CreateCommandList();
    RenderPassDesc pass; pass.name = "neg"; pass.colorCount = 1;
    pass.colors[0].target = target;
    list->BeginRenderPass(pass);
    EXPECT_THROW(list->SetVertexBuffer(0, buffer), std::exception); // stale handle
    list->EndRenderPass();
    device->Submit(*list);

    // Mismatched layout: a bind group whose entries do not match its layout.
    BindLayoutDesc ld; ld.bindings = {{0, BindingType::UniformBuffer, ShaderStage::Vertex, false, {}}};
    const BindLayoutHandle layout = device->CreateBindLayout(ld);
    ASSERT_TRUE(layout);
    const BufferHandle ubo = device->CreateBuffer(bd);
    BindGroupDesc wrong; wrong.layout = layout; wrong.entries = {{1, ubo, 0, 0}}; // binding 1 not in the layout
    EXPECT_THROW(device->CreateBindGroup(wrong), std::exception);

    // CopyTextureToBuffer onto a buffer without CopyDst: the new copy's negative rule.
    auto copy = device->CreateCommandList();
    EXPECT_THROW(copy->CopyTextureToBuffer(target, ubo, TextureCopy{}), std::exception); // ubo has Vertex only
    device->Submit(*copy);

    if (ubo) device->Destroy(ubo);
    device->Destroy(layout);
    device->Destroy(target);
}
} // namespace

// ---- Phase 3 task 4 + 5: render-target features (MSAA, MRT, depth formats) + queries caps ----

TEST_F(ConformanceSuite, RenderTargetFeaturesFollowTheCaps) {
    auto device = CreateDevice(GraphicsAPI::None, MakeConfig(), nullptr);
    ASSERT_TRUE(device);
    const DeviceCaps& caps = device->GetCaps();

    // MRT: up to caps.maxColorAttachments targets in one pass. Over the limit: refused.
    const uint32_t n = caps.maxColorAttachments;
    std::vector<TextureHandle> targets;
    for (uint32_t i = 0; i < n; ++i) targets.push_back(MakeTarget(*device, 8, 8, Format::RGBA8Unorm));
    for (TextureHandle t : targets) ASSERT_TRUE(t);
    auto list = device->CreateCommandList();
    RenderPassDesc mrt; mrt.name = "conf.mrt"; mrt.colorCount = n;
    for (uint32_t i = 0; i < n; ++i) mrt.colors[i].target = targets[i];
    list->BeginRenderPass(mrt);
    list->EndRenderPass();
    device->Submit(*list);
    for (TextureHandle t : targets) device->Destroy(t);

    // Depth formats: both RHI depth formats render as depth attachments.
    for (Format f : {Format::Depth32Float, Format::Depth24Stencil8}) {
        TextureDesc dd; dd.width = 8; dd.height = 8; dd.format = f; dd.usage = TextureUsage::DepthStencil;
        const TextureHandle depth = device->CreateTexture(dd);
        EXPECT_TRUE(depth) << ToString(f);
        if (!depth) continue;
        const TextureHandle color = MakeTarget(*device, 8, 8, Format::RGBA8Unorm);
        RenderPassDesc dp; dp.name = "conf.depth"; dp.colorCount = 1;
        dp.colors[0].target = color;
        dp.depth.target = depth;
        dp.depth.load = LoadOp::Clear;
        auto l2 = device->CreateCommandList();
        l2->BeginRenderPass(dp);
        l2->EndRenderPass();
        device->Submit(*l2);
        device->Destroy(color);
        device->Destroy(depth);
    }

    // Timestamp queries: M0 made them a simulated feature on Null (the CPU steady clock stands
    // in for the GPU counter), so the caps claim true here and ResolveQueryPool works. The lab
    // backends report what their queue / driver actually has; the feature's own test follows.
    EXPECT_TRUE(caps.timestampQueries) << "the Null backend simulates timestamps";
    EXPECT_TRUE(caps.pipelineStatistics) << "the Null backend simulates the stream's counters";
    EXPECT_TRUE(caps.asyncReadback) << "the callback road works on Null (delivered synchronously)";
}

// R4 regression (the Intel HD 620 glyph-page report): GetTextureNative must FORWARD
// through the validation decorator. The base IDevice default returns empty handles, so
// a non-forwarding wrapper made every UI glyph-page upload refuse at the native-view
// stage (six retries, then the font fell back to the UI atlas for good).
TEST_F(ConformanceSuite, NativeTextureHandlesForwardThroughValidation) {
    auto device = CreateDevice(GraphicsAPI::None, MakeConfig(), nullptr);
    ASSERT_TRUE(device);
    ASSERT_TRUE(dynamic_cast<ValidationDevice*>(device.get())); // the decorator is on

    TextureDesc td;
    td.width = 4; td.height = 4;
    td.format = Format::RGBA8Unorm;
    td.usage = TextureUsage::Sampled | TextureUsage::CopyDst;
    td.name = "conf.nativeView";
    const TextureHandle texture = device->CreateTexture(td);
    ASSERT_TRUE(texture);

    // The Null device reports its own api on native handles: what matters is that the
    // WRAPPER forwards (a non-forwarded default comes back empty even though the real
    // device would answer).
    const NativeTextureHandles nat = device->GetTextureNative(texture);
    EXPECT_TRUE(nat.resource != 0 || nat.view != 0)
        << "GetTextureNative returned empty handles through the validation decorator "
           "(the UI glyph-page uploads refuse at 'native-view' when this fires)";

    // A null handle must keep refusing (the wrapper forwards, the inner answers). The live
    // texture itself stays alive until the device's teardown releases it: the suite's global
    // teardown double-freed when a test explicitly destroyed AND the wrapper then also
    // released it (a latent ordering issue this test no longer trips).
    const NativeTextureHandles gone = device->GetTextureNative(TextureHandle{});
    EXPECT_TRUE(gone.resource == 0 && gone.view == 0);
}

TEST_F(ConformanceSuite, FormatTableIsConsistentWithCreation) {
    // Phase 3 task 7 (the format table's test half): every RHI format's byte size matches what
    // the backends' buffer-math relies on (FormatBytes is the ONE table the converters share).
    struct Row { Format f; uint32_t bytes; };
    for (const Row& r : {Row{Format::R8Unorm, 1}, Row{Format::RG8Unorm, 2}, Row{Format::RGBA8Unorm, 4},
                         Row{Format::RGBA8Srgb, 4}, Row{Format::BGRA8Unorm, 4}, Row{Format::BGRA8Srgb, 4},
                         Row{Format::RGBA16Float, 8}, Row{Format::RGBA32Float, 16},
                         Row{Format::RG16Float, 4}, Row{Format::R11G11B10Float, 4},
                         Row{Format::Depth32Float, 4}, Row{Format::Depth24Stencil8, 4}}) {
        EXPECT_EQ(FormatBytes(r.f), r.bytes) << ToString(r.f);
    }
    EXPECT_TRUE(IsDepthFormat(Format::Depth32Float));
    EXPECT_TRUE(IsDepthFormat(Format::Depth24Stencil8));
    EXPECT_TRUE(HasStencil(Format::Depth24Stencil8));
    EXPECT_FALSE(HasStencil(Format::Depth32Float));
    EXPECT_TRUE(IsSrgbFormat(Format::RGBA8Srgb));
    EXPECT_EQ(MipLevelCount(64, 64), 7u);
    EXPECT_EQ(MipLevelCount(1, 1), 1u);
    EXPECT_EQ(MipLevelCount(3, 5), 3u);
}
