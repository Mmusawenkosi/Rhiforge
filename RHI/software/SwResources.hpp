// SPDX-License-Identifier: Apache-2.0
// Software backend - the resource records the device owns (the "GPU memory" is ordinary heap memory) and the handle pools
// the device and the command executor share.
#pragma once

#include <cstddef>
#include <string>
#include <vector>

#include "RHI/Descriptors.hpp"
#include "RHI/HandlePool.hpp"
#include "RHI/software/SoftwareShader.hpp"

namespace rhi::Software {
    struct SwBuffer {
        BufferDesc desc;
        std::string name;
        std::vector<std::byte> data;
    };

    // One mip level of one array layer. Colour textures keep their bytes in `color` (the format's own layout, tightly packed
    // rows); depth textures keep float depth in `depth` and, for Depth24Stencil8, the stencil bits in `stencil`.
    struct SwSubresource {
        uint32_t width = 0, height = 0;
        std::vector<std::byte> color;
        std::vector<float> depth;
        std::vector<uint8_t> stencil;
    };

    struct SwTexture {
        TextureDesc desc;
        std::string name;
        uint32_t slices = 1;           // array layers (1 for a plain 2D texture)
        std::vector<SwSubresource> subs; // [mip * slices + slice]
        SwSubresource& Sub(uint32_t mip, uint32_t slice) { return subs[static_cast<size_t>(mip) * slices + slice]; }
        const SwSubresource& Sub(uint32_t mip, uint32_t slice) const { return subs[static_cast<size_t>(mip) * slices + slice]; }
        bool IsDepth() const { return IsDepthFormat(desc.format); }
    };

    struct SwSampler { SamplerDesc desc; };
    struct SwShader {
        ShaderStage stage = ShaderStage::None;
        std::string name;
        VertexProgram vs;
        FragmentProgram fs;
        ComputeProgram cs;
    };
    struct SwBindLayout { BindLayoutDesc desc; std::string name; };
    struct SwPipelineLayout { PipelineLayoutDesc desc; std::string name; };
    struct SwBindGroup { BindGroupDesc desc; std::string name; };
    struct SwPipeline {
        RenderPipelineDesc desc;
        std::string name;
        VertexProgram vs;
        FragmentProgram fs;
        bool hasFragment = false;
    };
    struct SwComputePipeline {
        ComputePipelineDesc desc;
        std::string name;
        ComputeProgram cs;
    };
    struct SwQueryPool {
        QueryPoolDesc desc;
        std::string name;
        std::vector<uint64_t> timestamps;
        std::vector<PipelineStats> stats;
        std::vector<uint8_t> written;
    };

    struct SwPools {
        HandlePool<BufferTag, SwBuffer> buffers;
        HandlePool<TextureTag, SwTexture> textures;
        HandlePool<SamplerTag, SwSampler> samplers;
        HandlePool<ShaderTag, SwShader> shaders;
        HandlePool<BindLayoutTag, SwBindLayout> bindLayouts;
        HandlePool<PipelineLayoutTag, SwPipelineLayout> pipelineLayouts;
        HandlePool<BindGroupTag, SwBindGroup> bindGroups;
        HandlePool<PipelineTag, SwPipeline> pipelines;
        HandlePool<ComputePipelineTag, SwComputePipeline> computePipelines;
        HandlePool<QueryPoolTag, SwQueryPool> queryPools;
    };
}
