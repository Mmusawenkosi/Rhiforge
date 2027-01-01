// SPDX-License-Identifier: Apache-2.0
#include "RHI/ShaderPack.hpp"

#include <algorithm>
#include <charconv>
#include <fstream>
#include <iterator>
#include <sstream>

#include "RHI/Error.hpp"

namespace rhi {
    namespace {
        [[noreturn]] void Fail(const std::string& what) { throw Error(ErrorCode::ShaderCompileFailed, "shader pack: " + what); }

        constexpr uint32_t kMaxSets = 8;

        bool Has(const std::string& stages, char c) { return stages.find(c) != std::string::npos; }

        VertexFormat ParseFormat(const std::string& s) {
            if (s == "float1") return VertexFormat::Float32;
            if (s == "float2") return VertexFormat::Float32x2;
            if (s == "float3") return VertexFormat::Float32x3;
            if (s == "float4") return VertexFormat::Float32x4;
            if (s == "uint1") return VertexFormat::UInt32;
            Fail("unknown vertex format '" + s + "'");
        }

        ShaderPack::Kind ParseKind(const std::string& s) {
            if (s == "uniform") return ShaderPack::Kind::Uniform;
            if (s == "storage") return ShaderPack::Kind::Storage;
            if (s == "texture") return ShaderPack::Kind::Texture;
            if (s == "depth") return ShaderPack::Kind::Depth;
            if (s == "sampler") return ShaderPack::Kind::Sampler;
            if (s == "image") return ShaderPack::Kind::StorageTexture;
            Fail("unknown resource kind '" + s + "'");
        }

        bool InBlock(const std::string& name, std::string_view block) {
            return name == block || (name.size() > block.size() && name.starts_with(block) && name[block.size()] == '_');
        }
    }

    ShaderPack ShaderPack::Parse(std::span<const std::byte> bytes) {
        const std::string_view all(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        const size_t end = all.find("\nend\n");
        const bool known = all.starts_with("RSHADER 1\n") || all.starts_with("RSHADER 2\n");
        if (!known || end == std::string_view::npos) Fail("not an RSHADER 1 or 2 file");
        const std::string_view body = all.substr(end + 5);

        ShaderPack pack;
        std::istringstream head{std::string(all.substr(0, end))};
        std::string line;
        std::getline(head, line); // the magic
        while (std::getline(head, line)) {
            std::istringstream in(line);
            std::string tag;
            in >> tag;
            if (tag == "res") {
                Resource r;
                std::string kind, stages;
                in >> r.set >> r.binding >> kind >> stages >> r.name;
                if (!in || r.set >= kMaxSets) Fail("bad line: " + line);
                r.kind = ParseKind(kind);
                if (Has(stages, 'v')) r.stages = r.stages | ShaderStage::Vertex;
                if (Has(stages, 'f')) r.stages = r.stages | ShaderStage::Fragment;
                if (Has(stages, 'c')) r.stages = r.stages | ShaderStage::Compute;
                pack.resources.push_back(std::move(r));
            } else if (tag == "dim") {
                uint32_t set = 0, binding = 0;
                std::string dim;
                in >> set >> binding >> dim;
                const auto found = std::ranges::find_if(pack.resources, [&](const Resource& r) { return r.set == set && r.binding == binding; });
                if (!in || found == pack.resources.end()) Fail("bad line: " + line);
                if (dim == "2darray") found->viewDimension = TextureViewDimension::D2Array;
                else if (dim == "cube") found->viewDimension = TextureViewDimension::Cube;
                else if (dim == "3d") found->viewDimension = TextureViewDimension::D3;
                else Fail("bad line: " + line);
            } else if (tag == "count" || tag == "format") {
                uint32_t set = 0, binding = 0;
                std::string value;
                in >> set >> binding >> value;
                const auto found = std::ranges::find_if(pack.resources, [&](const Resource& r) { return r.set == set && r.binding == binding; });
                if (!in || found == pack.resources.end()) Fail("bad line: " + line);
                if (tag == "count") {
                    std::istringstream number(value);
                    if (!(number >> found->count) || found->count > 1024) Fail("bad line: " + line);
                } else if (value == "rgba8") found->storageFormat = Format::RGBA8Unorm;
                else if (value == "rgba16f") found->storageFormat = Format::RGBA16Float;
                else if (value == "rgba32f") found->storageFormat = Format::RGBA32Float;
                else Fail("bad line: " + line);
            } else if (tag == "vin") {
                VertexInput v;
                std::string format;
                in >> v.location >> format >> v.name;
                if (!in) Fail("bad line: " + line);
                v.format = ParseFormat(format);
                pack.vertexInputs.push_back(std::move(v));
            } else if (tag == "threads") {
                in >> pack.threads[0] >> pack.threads[1] >> pack.threads[2];
                if (!in || !pack.threads[0] || !pack.threads[1] || !pack.threads[2]) Fail("bad line: " + line);
            } else if (tag == "push") {
                in >> pack.pushSize;
                if (!in) Fail("bad line: " + line);
            } else if (tag == "blob") {
                Blob b;
                uint64_t offset = 0, size = 0;
                in >> b.target >> b.stage >> b.entry >> offset >> size;
                if (!in || offset > body.size() || size > body.size() - offset) Fail("truncated or bad line: " + line);
                b.data = std::string(body.substr(static_cast<size_t>(offset), static_cast<size_t>(size)));
                pack.blobs.push_back(std::move(b));
            } else {
                Fail("unknown line: " + line);
            }
        }
        std::ranges::sort(pack.vertexInputs, {}, &VertexInput::location);
        return pack;
    }

    const ShaderPack::Blob* ShaderPack::Find(std::string_view target, std::string_view stage) const {
        for (const Blob& b : blobs)
            if (b.target == target && (b.stage == stage || b.stage == "all")) return &b;
        return nullptr;
    }

    // The no-tear layout contract. Byte-exact on the fields that bind groups, pipelines
    // and the push-constant block were built from; deliberately blind to the blob bytes.
    bool ShaderPack::LayoutCompatible(const ShaderPack& newer) const {
        if (pushSize != newer.pushSize || IsCompute() != newer.IsCompute()) return false;
        if (resources.size() != newer.resources.size() || vertexInputs.size() != newer.vertexInputs.size()) return false;
        for (size_t i = 0; i < resources.size(); ++i) {
            const Resource& a = resources[i];
            const Resource& b = newer.resources[i];
            if (a.set != b.set || a.binding != b.binding || a.kind != b.kind ||
                a.stages != b.stages || a.name != b.name || a.viewDimension != b.viewDimension || a.count != b.count
                || a.storageFormat != b.storageFormat) return false;
        }
        for (size_t i = 0; i < vertexInputs.size(); ++i) {
            const VertexInput& a = vertexInputs[i];
            const VertexInput& b = newer.vertexInputs[i];
            if (a.location != b.location || a.format != b.format || a.name != b.name) return false;
        }
        return true;
    }

    // The backend-target selection Load and Reload share: which pack flavor this device runs.
    void SelectTarget(GraphicsAPI api, bool openglES, std::string& target, ShaderLanguage& language) {
        switch (api) {
            case GraphicsAPI::None:
            case GraphicsAPI::Software: // ignores the bytes and runs the program registered under options.name
            case GraphicsAPI::Vulkan: target = "spirv"; language = ShaderLanguage::SPIRV; break;
            case GraphicsAPI::D3D11:
            case GraphicsAPI::D3D12: target = "hlsl"; language = ShaderLanguage::HLSL; break;
            case GraphicsAPI::WebGPU: target = "wgsl"; language = ShaderLanguage::WGSL; break;
            case GraphicsAPI::OpenGL:
                target = openglES ? "glsl300es" : "glsl330";
                language = openglES ? ShaderLanguage::GLSL_ES : ShaderLanguage::GLSL;
                break;
            case GraphicsAPI::WebGL1: target = "glsl100es"; language = ShaderLanguage::GLSL_ES; break;
            default: Fail("this backend cannot run .rshader packs");
        }
    }

    // The device-object build Load and Reload share: shaders, bind layouts and the pipeline
    // layout for `pack`. Every failure throws BEFORE the caller swaps anything, which is what
    // keeps a reload tear-free.
    void BuildDeviceObjects(IDevice& device, const ShaderPack& pack, const ShaderLoadOptions& options,
                            ShaderHandle& outVertex, ShaderHandle& outFragment, ShaderHandle& outCompute,
                            std::vector<BindLayoutHandle>& outSets, PipelineLayoutHandle& outLayout) {
        std::string target;
        ShaderLanguage language{};
        SelectTarget(device.GetAPI(), options.openglES, target, language);

        const auto create = [&](ShaderStage stage, const char* stageName) {
            const ShaderPack::Blob* blob = pack.Find(target, stageName);
            ShaderLanguage used = language;
            // Precompiled DXIL, when the pack has it, goes to D3D12 (bytecode travels on the SPIRV tag).
            if (device.GetAPI() == GraphicsAPI::D3D12)
                if (const ShaderPack::Blob* dxil = pack.Find("dxil", stageName)) { blob = dxil; used = ShaderLanguage::SPIRV; }
            // Packs with storage buffers or compute carry GL 4.3 / ES 3.1 sources instead of 3.3 / 3.0.
            if (!blob && target == "glsl330") blob = pack.Find("glsl430", stageName);
            if (!blob && target == "glsl300es") blob = pack.Find("glsl310es", stageName);
            if (!blob) Fail("no " + target + " " + stageName + " shader in the pack");
            ShaderDesc d;
            d.stage = stage;
            d.language = used;
            d.code = std::as_bytes(std::span(blob->data.data(), blob->data.size()));
            // One SPIR-V / WGSL module holds both entry points: its blob names them "vertex,fragment".
            std::string entry = blob->entry;
            if (const size_t comma = entry.find(','); comma != std::string::npos)
                entry = stage == ShaderStage::Vertex ? entry.substr(0, comma) : entry.substr(comma + 1);
            d.entryPoint = entry.c_str();
            d.name = options.name;
            const ShaderHandle handle = device.CreateShader(d);
            if (!handle) Fail("the device rejected the " + std::string(stageName) + " shader");
            return handle;
        };
        if (pack.IsCompute()) {
            if (!device.GetCaps().compute) Fail("this device has no compute support");
            outCompute = create(ShaderStage::Compute, "comp");
        } else {
            outVertex = create(ShaderStage::Vertex, "vert");
            outFragment = create(ShaderStage::Fragment, "frag");
        }

        uint32_t setCount = 0;
        for (const auto& r : pack.resources) setCount = std::max(setCount, r.set + 1);
        PipelineLayoutDesc layout;
        layout.name = options.name;
        for (uint32_t set = 0; set < setCount; ++set) {
            BindLayoutDesc desc;
            desc.name = options.name;
            for (const auto& r : pack.resources) {
                if (r.set != set) continue;
                BindingDesc b;
                b.binding = r.binding;
                b.visibility = r.stages;
                b.viewDimension = r.viewDimension;
                b.count = r.count;
                if (r.count == 0) { // unsized in the shader: a bindless table
                    if (!device.GetCaps().bindless) Fail("'" + r.name + "' needs bindless textures (caps.bindless)");
                    b.count = options.bindlessCapacity;
                    b.variableCount = b.partiallyBound = b.updateAfterBind = true;
                }
                b.storageFormat = r.storageFormat;
                switch (r.kind) {
                    case ShaderPack::Kind::Uniform: b.type = BindingType::UniformBuffer; break;
                    case ShaderPack::Kind::Storage: b.type = BindingType::StorageBuffer; break;
                    case ShaderPack::Kind::Texture: b.type = BindingType::SampledTexture; break;
                    case ShaderPack::Kind::Depth: b.type = BindingType::SampledTexture; b.sampleType = TextureSampleType::Depth; break;
                    case ShaderPack::Kind::Sampler: b.type = BindingType::Sampler; break;
                    case ShaderPack::Kind::StorageTexture: b.type = BindingType::StorageTexture; break;
                }
                b.dynamicOffset = std::ranges::find(options.dynamicBuffers, r.name) != options.dynamicBuffers.end();
                desc.bindings.push_back(b);
            }
            const BindLayoutHandle handle = device.CreateBindLayout(desc);
            if (!handle) Fail("the device rejected bind set " + std::to_string(set));
            outSets.push_back(handle);
        }
        layout.sets = outSets;
        if (pack.pushSize) layout.pushConstants.push_back({pack.IsCompute() ? ShaderStage::Compute : ShaderStage::Vertex | ShaderStage::Fragment,
                                                       0, pack.pushSize});
        outLayout = device.CreatePipelineLayout(layout);
        if (!outLayout) Fail("the device rejected the pipeline layout");
    }

    ShaderProgram ShaderProgram::Load(IDevice& device, std::span<const std::byte> bytes, const ShaderLoadOptions& options) {
        ShaderProgram p; // releases whatever was created if anything below throws
        p.m_device = &device;
        p.m_pack = ShaderPack::Parse(bytes);
        BuildDeviceObjects(device, p.m_pack, options, p.m_vertex, p.m_fragment, p.m_compute, p.m_sets, p.m_layout);
        return p;
    }

    ShaderProgram ShaderProgram::LoadFile(IDevice& device, const std::string& path, const ShaderLoadOptions& options) {
        std::ifstream file(path, std::ios::binary);
        if (!file) Fail("cannot open " + path);
        const std::string data{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
        return Load(device, std::as_bytes(std::span(data.data(), data.size())), options);
    }

    // The editor hot-reload road. Parse -> layout check -> build the new device objects
    // (any throw above leaves *this untouched) -> swap handles -> destroy the old objects last,
    // so no frame ever observes a half-swapped program.
    void ShaderProgram::Reload(std::span<const std::byte> bytes, const ShaderLoadOptions& options) {
        if (!m_device) Fail("the program is empty");
        ShaderPack newer = ShaderPack::Parse(bytes);
        if (!m_pack.LayoutCompatible(newer)) {
            Fail("hot reload refused: the new pack's layout differs (bind groups / pipelines would be invalid) - "
                 "recreate the program instead");
        }
        ShaderHandle newVertex, newFragment, newCompute;
        std::vector<BindLayoutHandle> newSets;
        PipelineLayoutHandle newLayout;
        BuildDeviceObjects(*m_device, newer, options, newVertex, newFragment, newCompute, newSets, newLayout);

        const ShaderHandle oldVertex = m_vertex, oldFragment = m_fragment, oldCompute = m_compute;
        const std::vector<BindLayoutHandle> oldSets = std::move(m_sets);
        const PipelineLayoutHandle oldLayout = m_layout;
        m_pack = std::move(newer);
        m_vertex = newVertex;
        m_fragment = newFragment;
        m_compute = newCompute;
        m_sets = std::move(newSets);
        m_layout = newLayout;

        if (oldLayout) m_device->Destroy(oldLayout);
        for (const BindLayoutHandle set : oldSets) m_device->Destroy(set);
        if (oldVertex) m_device->Destroy(oldVertex);
        if (oldFragment) m_device->Destroy(oldFragment);
        if (oldCompute) m_device->Destroy(oldCompute);
    }

    ShaderProgram& ShaderProgram::operator=(ShaderProgram&& o) noexcept {
        if (this == &o) return *this;
        Release();
        m_device = o.m_device; m_pack = std::move(o.m_pack); m_vertex = o.m_vertex; m_fragment = o.m_fragment; m_compute = o.m_compute;
        m_sets = std::move(o.m_sets); m_layout = o.m_layout;
        o.m_device = nullptr; o.m_vertex = {}; o.m_fragment = {}; o.m_compute = {}; o.m_sets.clear(); o.m_layout = {};
        return *this;
    }

    void ShaderProgram::Release() {
        if (!m_device) return;
        if (m_layout) m_device->Destroy(m_layout);
        for (const BindLayoutHandle set : m_sets) m_device->Destroy(set);
        if (m_vertex) m_device->Destroy(m_vertex);
        if (m_fragment) m_device->Destroy(m_fragment);
        if (m_compute) m_device->Destroy(m_compute);
        m_device = nullptr;
    }

    PipelineHandle ShaderProgram::CreatePipeline(RenderPipelineDesc desc) const {
        if (!m_device) Fail("the program is empty");
        if (m_pack.IsCompute()) Fail("a compute pack needs CreateComputePipeline");
        desc.vertex = m_vertex;
        desc.fragment = m_fragment;
        desc.layout = m_layout;
        if (desc.vertexBuffers.empty() && !m_pack.vertexInputs.empty()) {
            VertexLayout buffer;
            for (const auto& in : m_pack.vertexInputs) {
                buffer.attributes.push_back({in.location, in.format, buffer.stride});
                buffer.stride += VertexFormatBytes(in.format);
            }
            desc.vertexBuffers.push_back(std::move(buffer));
        }
        return m_device->CreateRenderPipeline(desc);
    }

    ComputePipelineHandle ShaderProgram::CreateComputePipeline(const char* name) const {
        if (!m_device || !m_pack.IsCompute()) Fail("not a compute program");
        return m_device->CreateComputePipeline({.shader = m_compute, .layout = m_layout, .name = name});
    }

    uint32_t ShaderProgram::SetIndex(std::string_view block) const {
        for (const auto& r : m_pack.resources)
            if (InBlock(r.name, block)) return r.set;
        Fail("no resource block named '" + std::string(block) + "'");
    }

    BindGroupHandle ShaderProgram::CreateBindGroup(std::string_view block, std::initializer_list<ShaderBinding> entries) const {
        const uint32_t set = SetIndex(block);
        BindGroupDesc desc;
        desc.layout = m_sets.at(set);
        for (const ShaderBinding& e : entries) {
            const std::string qualified = std::string(block) + "_" + std::string(e.name);
            const ShaderPack::Resource* found = nullptr;
            for (const auto& r : m_pack.resources) {
                if (r.set != set) continue;
                if (r.name == qualified) { found = &r; break; }
                if (r.name == e.name) found = &r;
            }
            if (!found) Fail("'" + std::string(e.name) + "' is not in block '" + std::string(block) + "'");
            const bool isBuffer = found->kind == ShaderPack::Kind::Uniform || found->kind == ShaderPack::Kind::Storage;
            const bool isTexture = found->kind == ShaderPack::Kind::Texture || found->kind == ShaderPack::Kind::Depth;
            if (isBuffer ? !e.buffer : isTexture ? !e.texture : !e.sampler) Fail("wrong or null resource for '" + std::string(e.name) + "'");
            BindGroupEntry entry;
            entry.binding = found->binding;
            entry.buffer = e.buffer;
            entry.texture = e.texture;
            entry.sampler = e.sampler;
            desc.entries.push_back(entry);
        }
        return m_device->CreateBindGroup(desc);
    }
}
