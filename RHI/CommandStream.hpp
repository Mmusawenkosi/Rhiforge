// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <string>
#include <variant>
#include <vector>

#include "RHI/Descriptors.hpp"

namespace rhi {
    // A recorded command list as plain data. The Null backend produces it (tests assert on it) and
    // the OpenGL backend will replay it at Submit time.
    struct CmdBeginRenderPass { RenderPassDesc desc; };
    struct CmdEndRenderPass {};
    struct CmdSetPipeline { PipelineHandle pipeline; };
    struct CmdSetBindGroup { uint32_t set = 0; BindGroupHandle group; std::vector<uint32_t> dynamicOffsets; };
    struct CmdSetVertexBuffer { uint32_t slot = 0; BufferHandle buffer; uint64_t offset = 0; };
    struct CmdSetIndexBuffer { BufferHandle buffer; IndexType type = IndexType::UInt32; uint64_t offset = 0; };
    struct CmdSetViewport { Viewport viewport; };
    struct CmdSetScissor { Rect2D rect; };
    struct CmdSetStencilReference { uint32_t reference = 0; };
    struct CmdDraw { uint32_t vertexCount = 0, instanceCount = 1, firstVertex = 0, firstInstance = 0; };
    struct CmdDrawIndexed { uint32_t indexCount = 0, instanceCount = 1, firstIndex = 0; int32_t baseVertex = 0; uint32_t firstInstance = 0; };
    struct CmdDrawIndirect { BufferHandle argsBuffer; uint64_t offset = 0; };
    struct CmdDrawIndexedIndirect { BufferHandle argsBuffer; uint64_t offset = 0; };
    // Phase 2: device-side count / dispatch args
    struct CmdDrawIndirectCount { BufferHandle argsBuffer; BufferHandle countBuffer; uint32_t maxDraws = 0; uint64_t argsOffset = 0, countOffset = 0; };
    struct CmdDrawIndexedIndirectCount { BufferHandle argsBuffer; BufferHandle countBuffer; uint32_t maxDraws = 0; uint64_t argsOffset = 0, countOffset = 0; };
    struct CmdBeginComputePass { std::string name; }; // the name is copied (like the render-pass names)
    struct CmdEndComputePass {};
    struct CmdSetComputePipeline { ComputePipelineHandle pipeline; };
    struct CmdDispatch { uint32_t x = 1, y = 1, z = 1; };
    struct CmdDispatchIndirect { BufferHandle argsBuffer; uint64_t offset = 0; };
    struct CmdCopyBuffer { BufferHandle src, dst; uint64_t size = 0, srcOffset = 0, dstOffset = 0; };
    struct CmdCopyBufferToTexture { BufferHandle src; TextureHandle dst; TextureCopy copy; };
    struct CmdCopyTextureToBuffer { TextureHandle src; BufferHandle dst; TextureCopy copy; };
    struct CmdCopyTextureToTexture { TextureCopyRegion region; };
    struct CmdBlitTexture { BlitRegion region; };
    struct CmdWriteTimestamp { QueryPoolHandle pool; uint32_t index = 0; };
    struct CmdBeginQuery { QueryPoolHandle pool; uint32_t index = 0; };
    struct CmdEndQuery { QueryPoolHandle pool; uint32_t index = 0; };
    struct CmdSetPushConstants { ShaderStage stages = ShaderStage::None; std::vector<std::byte> data; };
    struct CmdGenerateMipmaps { TextureHandle texture; };
    struct CmdPushDebugGroup { std::string name; };
    struct CmdPopDebugGroup {};
    struct CmdNative {};

    using Command = std::variant<CmdBeginRenderPass, CmdEndRenderPass, CmdSetPipeline, CmdSetBindGroup, CmdSetVertexBuffer,
                                 CmdSetIndexBuffer, CmdSetViewport, CmdSetScissor, CmdSetStencilReference, CmdDraw, CmdDrawIndexed,
                                 CmdDrawIndirect, CmdDrawIndexedIndirect,
                                 CmdDrawIndirectCount, CmdDrawIndexedIndirectCount,
                                 CmdBeginComputePass, CmdEndComputePass,
                                 CmdSetComputePipeline, CmdDispatch, CmdDispatchIndirect, CmdCopyBuffer, CmdCopyBufferToTexture,
                                 CmdCopyTextureToBuffer, CmdCopyTextureToTexture, CmdBlitTexture, CmdGenerateMipmaps,
                                 CmdWriteTimestamp, CmdBeginQuery, CmdEndQuery, CmdSetPushConstants,
                                 CmdPushDebugGroup, CmdPopDebugGroup, CmdNative>;
    using CommandStream = std::vector<Command>;

    template <typename T>
    size_t CountCommands(const CommandStream& s) {
        size_t n = 0;
        for (const Command& c : s) n += std::holds_alternative<T>(c) ? 1 : 0;
        return n;
    }
}
