// SPDX-License-Identifier: Apache-2.0
#pragma once

// GLSL ES 1.00 source reflection for the WebGL 1.0 backend. Pure text processing (no GL calls),
// so the unit tests pin it without a context.
//
// WebGL 1.0 has no uniform blocks, no layout(location=) and no layout(binding=). The RHI's
// binding model is therefore carried by a small authoring convention in the *_es1 shaders:
//
//   //@ubo FrameData                    <- a "uniform block": the plain uniforms up to //@endubo
//   uniform mat4 viewProj;                 are laid out with the std140 rules, in declaration order
//   //@endubo
//
//   //@skip 896                          <- inside a block: advance the std140 offset (bytes) without
//                                           declaring anything (an array the shader never reads)
//   attribute vec3 aPos;  //@loc 0       <- vertex input at the RHI vertex layout's `location`
//   attribute float titan_VertexID;      <- gl_VertexID emulation (bound to a reserved location)
//   uniform sampler2D baseColor;         <- samplers: same declaration-order rule as the GL backend
//
// The K-th block (declaration order across the vertex then the fragment source, de-duplicated by
// name, "TitanPush" excluded) is the K-th UniformBuffer binding of the pipeline layout; the
// K-th sampler is the K-th SampledTexture binding. TitanPush is the emulated push-constant block.

#include <cstdint>
#include <string>
#include <vector>

#include "RHI/webgl1/GL1Convert.hpp"

namespace rhi::Gl1 {
    struct UniformMember {
        std::string name;
        UniformKind kind = UniformKind::Unsupported;
        uint32_t arrayCount = 1;   // declared array length (1 for a plain member)
        bool isArray = false;      // declared with [] (array elements use the vec4-rounded std140 stride)
        uint32_t offset = 0;       // std140 byte offset inside the block
        int32_t location = -1;     // filled after link (glGetUniformLocation); -1 = optimised out
    };

    struct UniformBlock {
        std::string name;
        uint32_t size = 0;                 // std140 size, rounded up to 16
        bool isPush = false;               // the emulated TitanPush block
        std::vector<UniformMember> members;
    };

    struct AttribDecl {
        std::string name;
        int32_t location = -1;
        bool isVertexId = false;
    };

    struct ShaderReflection {
        std::vector<UniformBlock> blocks;       // push block included (flagged), in first-declaration order
        std::vector<std::string> samplers;      // sampler2D / samplerCube names, first-declaration order
        std::vector<AttribDecl> attribs;
        std::string error;                      // non-empty: a malformed //@ubo / unsupported member type
    };

    // Reflects the stage sources of ONE program in stage order (vertex first).
    ShaderReflection ReflectGlsl1(const std::vector<std::string>& sources);

    // Offset math exposed for the tests: advances `offset` for one member and returns its start.
    uint32_t Std140Place(uint32_t& offset, UniformKind kind, bool isArray, uint32_t arrayCount);
}
