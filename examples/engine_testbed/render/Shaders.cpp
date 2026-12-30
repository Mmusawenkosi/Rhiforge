#include "render/Shaders.hpp"
#include <span>
#include <stdexcept>
#include "../common/SlangShaders.hpp"
#include "kTestbedPack.hpp" // generated from shaders/triangle.slang
#if !defined(__EMSCRIPTEN__)
#include "RHI/software/SoftwareShader.hpp"
#endif

namespace testbed {
    rhi::PipelineHandle CreateColorPipeline(rhi::IDevice& device, rhi::GraphicsAPI api, rhi::Format target,
                                            const DepthOptions& depth) {
#if !defined(__EMSCRIPTEN__)
        using namespace rhi::Software;
        static const bool registered = [] {
            RegisterProgram("tb_color", VertexProgram{[](const ResourceAccess&, const VertexInput& in, VertexOutput& out) {
                out.position = in.attribute[0];
                out.varying[0] = in.attribute[1];
            }, 1});
            FragmentProgram fs;
            fs.fn = [](const ResourceAccess&, const FragmentInput& in, FragmentOutput& out) { out.color[0] = in.varying[0]; };
            fs.varyings = 1;
            fs.usesDerivatives = false;
            RegisterProgram("tb_color", fs);
            return true;
        }();
        (void)registered;
#endif

        rhi::ShaderHandle vertex, fragment;
        if (!examples::CreateShaders(device, api, kTestbedPack, "tb_color", vertex, fragment))
            throw std::runtime_error("no shader for this backend in the testbed pack");

        rhi::RenderPipelineDesc desc;
        desc.vertex = vertex;
        desc.fragment = fragment;
        desc.layout = device.CreatePipelineLayout({});
        desc.vertexBuffers = {{.stride = 6 * sizeof(float),
                               .attributes = {{0, rhi::VertexFormat::Float32x3, 0},
                                              {1, rhi::VertexFormat::Float32x3, 3 * sizeof(float)}}}};
        desc.primitive.cull = rhi::CullMode::None;
        desc.colorTargets = {{.format = target}};
        desc.name = "testbed.color";
        if (depth.format != rhi::Format::Undefined)
            desc.depthStencil = {.format = depth.format, .depthWrite = depth.write, .depthCompare = depth.compare};
        desc.samples = depth.samples;
        const auto pipeline = device.CreateRenderPipeline(desc);
        if (!pipeline.IsValid()) throw std::runtime_error("cannot create the colour pipeline");
        return pipeline;
    }
}
