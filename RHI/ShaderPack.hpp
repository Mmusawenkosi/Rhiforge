// SPDX-License-Identifier: Apache-2.0
#pragma once

// Loads the .rshader packs written by rhi_slangc. The format is a text header, then the blob bytes:
//     RSHADER 2                                  (version 1 files still load)
//     res <set> <binding> <uniform|storage|texture|depth|sampler|image> <v|f|vf> <name>
//     dim <set> <binding> <2darray|cube|3d>   (after its res line; absent = 2D)
//     count <set> <binding> <n>                  (array length, 0 = unsized; absent = 1)
//     format <set> <binding> <rgba8|rgba16f|rgba32f>   (required for image: a write-only storage texture)
//     vin <location> <float1-4|uint1> <name>
//     push <bytes>
//     blob <target> <all|vert|frag|comp> <entry> <offset> <size>
//     end
// Blob offsets count from the first byte after the "end" line.
//
//     auto shader = rhi::ShaderProgram::LoadFile(*device, "shaders/tint.rshader");
//     auto group  = shader.CreateBindGroup("material", {{"tint", buffer}, {"albedo", texture}, {"samp", sampler}});
//     auto pipe   = shader.CreatePipeline(desc);   // desc needs only the colour / depth / raster state
//
// The program owns its shaders and layouts. Pipelines and bind groups belong to the caller.

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "RHI/Device.hpp"

namespace rhi {

    // The parsed file. Needs no device.
    struct ShaderPack {
        enum class Kind : uint8_t { Uniform, Storage, Texture, Depth, Sampler, StorageTexture };
        struct Resource { uint32_t set = 0, binding = 0; Kind kind = Kind::Uniform; ShaderStage stages = ShaderStage::None; std::string name; TextureViewDimension viewDimension = TextureViewDimension::D2; uint32_t count = 1; Format storageFormat = Format::RGBA8Unorm; };
        struct VertexInput { uint32_t location = 0; VertexFormat format = VertexFormat::Float32x3; std::string name; };
        struct Blob { std::string target, stage, entry, data; };

        std::vector<Resource> resources;
        std::vector<VertexInput> vertexInputs;
        std::vector<Blob> blobs;
        uint32_t pushSize = 0;
        uint32_t threads[3] = {0, 0, 0}; // compute workgroup size; 0 in a graphics pack
        bool IsCompute() const { return threads[0] != 0; }

        // Throws rhi::Error on a malformed or truncated file.
        static ShaderPack Parse(std::span<const std::byte> bytes);
        const Blob* Find(std::string_view target, std::string_view stage) const;

        // True when `newer` may replace this pack without invalidating the
        // program's bind groups or pipelines — an identical resource table (set, binding, kind,
        // name, stages), vertex inputs and push size. The BLOBS may differ freely: new bytecode
        // under the same layout is the whole point of a no-tear reload.
        bool LayoutCompatible(const ShaderPack& newer) const;
    };

    // One named entry of a bind group. `name` is the field name inside a ParameterBlock, or the full name.
    struct ShaderBinding {
        std::string_view name;
        BufferHandle buffer;
        TextureHandle texture;
        SamplerHandle sampler;
        ShaderBinding(std::string_view n, BufferHandle b) : name(n), buffer(b) {}
        ShaderBinding(std::string_view n, TextureHandle t) : name(n), texture(t) {}
        ShaderBinding(std::string_view n, SamplerHandle s) : name(n), sampler(s) {}
    };

    struct ShaderLoadOptions {
#if defined(__ANDROID__) || defined(__EMSCRIPTEN__)
        bool openglES = true;   // OpenGL backend only: take the GLSL ES 3.00 sources
#else
        bool openglES = false;
#endif
        std::vector<std::string> dynamicBuffers; // full resource names bound with a dynamic offset
        uint32_t bindlessCapacity = 256; // largest length of an unsized texture array
        const char* name = "";
    };

    class ShaderProgram {
        public:
        static ShaderProgram Load(IDevice& device, std::span<const std::byte> bytes, const ShaderLoadOptions& options = {});
        static ShaderProgram LoadFile(IDevice& device, const std::string& path, const ShaderLoadOptions& options = {});

        // re-parses `bytes` and swaps this program's shaders, bind layouts
        // and pipeline layout for the new pack's — the editor/tools path that recompiles and
        // swaps PSOs without tearing. Order matters: the new device objects are created FIRST, so
        // a malformed pack, an INCOMPATIBLE layout (LayoutCompatible == false: bind groups built
        // on the old table would be wrong) or a device-side rejection throws with *this fully
        // intact; only after every new object exists are the old ones destroyed and the handles
        // swapped. Pipelines the caller built keep their handles; call CreatePipeline again (and
        // re-create bind groups when the reload REORDERED anything — LayoutCompatible makes that
        // impossible).
        void Reload(std::span<const std::byte> bytes, const ShaderLoadOptions& options = {});

        ShaderProgram() = default;
        ShaderProgram(ShaderProgram&& other) noexcept { *this = static_cast<ShaderProgram&&>(other); }
        ShaderProgram& operator=(ShaderProgram&& other) noexcept;
        ShaderProgram(const ShaderProgram&) = delete;
        ShaderProgram& operator=(const ShaderProgram&) = delete;
        ~ShaderProgram() { Release(); }

        // Fills vertex, fragment and layout. If desc.vertexBuffers is empty, the vertex inputs are
        // assumed to be in ONE buffer, tightly packed in location order.
        PipelineHandle CreatePipeline(RenderPipelineDesc desc) const;
        // For a compute pack. Dispatch counts are workgroups of Pack().threads.
        ComputePipelineHandle CreateComputePipeline(const char* name = "") const;

        // `block` is a ParameterBlock name, or any resource name that identifies the set.
        BindGroupHandle CreateBindGroup(std::string_view block, std::initializer_list<ShaderBinding> entries) const;

        uint32_t SetIndex(std::string_view block) const; // the index for ICommandList::SetBindGroup
        PipelineLayoutHandle Layout() const { return m_layout; }
        BindLayoutHandle SetLayout(uint32_t set) const { return set < m_sets.size() ? m_sets[set] : BindLayoutHandle{}; }
        const ShaderPack& Pack() const { return m_pack; }

        private:
        void Release();

        IDevice* m_device = nullptr;
        ShaderPack m_pack;
        ShaderHandle m_vertex, m_fragment, m_compute;
        std::vector<BindLayoutHandle> m_sets;
        PipelineLayoutHandle m_layout;
    };
}
