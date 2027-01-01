// SPDX-License-Identifier: Apache-2.0
#include "RHI/slang/SlangCompiler.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iterator>
#include <stdexcept>

#include <slang-com-ptr.h>
#include <slang.h>

#include "RHI/slang/GlslEmitter.hpp"
#include "RHI/slang/PackWriter.hpp"

namespace rhi::slangc {
    namespace {
        using Slang::ComPtr;

        void Check(SlangResult result, slang::IBlob* diagnostics, const char* what) {
            if (SLANG_SUCCEEDED(result)) return;
            throw std::runtime_error(diagnostics ? static_cast<const char*>(diagnostics->getBufferPointer()) : what);
        }

        // 'material.albedo' -> 'material_albedo'.
        std::string Name(const char* raw) {
            std::string out = raw ? raw : "";
            for (char& c : out)
                if (!std::isalnum(static_cast<unsigned char>(c))) c = '_';
            return out;
        }

        void Reflect(slang::ProgramLayout& layout, ShaderStage stages, ShaderPack& pack) {
            using Kind = slang::TypeReflection::Kind;
            for (unsigned i = 0; i < layout.getParameterCount(); ++i) {
                slang::VariableLayoutReflection* var = layout.getParameterByIndex(i);
                slang::TypeLayoutReflection* type = var->getTypeLayout();
                const std::string name = Name(var->getName());
                if (var->getCategory() == slang::ParameterCategory::PushConstantBuffer) {
                    pack.pushSize = static_cast<uint32_t>((type->getElementTypeLayout()->getSize() + 3) & ~size_t{3});
                    if (pack.pushSize > 128) throw std::runtime_error("push constants exceed the portable 128 bytes");
                    continue;
                }
                ShaderPack::Resource r;
                r.name = name;
                r.binding = var->getBindingIndex();
                r.set = static_cast<uint32_t>(var->getBindingSpace());
                r.stages = stages;
                if (type->getKind() == Kind::Array) {
                    const size_t count = type->getElementCount();
                    type = type->getElementTypeLayout();
                    const bool sampled = type->getKind() == Kind::Resource && type->getResourceAccess() == SLANG_RESOURCE_ACCESS_READ
                        && (type->getResourceShape() & SLANG_RESOURCE_BASE_SHAPE_MASK) != SLANG_STRUCTURED_BUFFER
                        && (type->getResourceShape() & SLANG_RESOURCE_BASE_SHAPE_MASK) != SLANG_BYTE_ADDRESS_BUFFER;
                    if (!sampled) throw std::runtime_error("'" + name + "': only arrays of sampled textures are supported");
                    // Unsized (bindless) arrays report 0 or a huge sentinel, depending on the Slang version.
                    const bool unsized = count == 0 || count > (size_t{1} << 30);
                    if (!unsized && count > 1024) throw std::runtime_error("'" + name + "': fixed arrays are limited to 1024");
                    r.count = unsized ? 0 : static_cast<uint32_t>(count);
                }
                if (type->getKind() == Kind::ConstantBuffer) r.kind = ShaderPack::Kind::Uniform;
                else if (type->getKind() == Kind::SamplerState) r.kind = ShaderPack::Kind::Sampler;
                else if (type->getKind() == Kind::Resource) {
                    const auto shape = type->getResourceShape();
                    const auto base = shape & SLANG_RESOURCE_BASE_SHAPE_MASK;
                    if (base == SLANG_STRUCTURED_BUFFER || base == SLANG_BYTE_ADDRESS_BUFFER) r.kind = ShaderPack::Kind::Storage;
                    else if (type->getResourceAccess() != SLANG_RESOURCE_ACCESS_READ) {
                        if (type->getResourceAccess() != SLANG_RESOURCE_ACCESS_WRITE || shape != SLANG_TEXTURE_2D)
                            throw std::runtime_error("'" + name + "': storage textures must be write-only 2D (WTexture2D)");
                        if (stages != ShaderStage::Compute) throw std::runtime_error("'" + name + "': storage textures are compute-only");
                        r.kind = ShaderPack::Kind::StorageTexture; // format is filled in from the SPIR-V
                    }
                    else {
                        r.kind = (shape & SLANG_TEXTURE_SHADOW_FLAG) ? ShaderPack::Kind::Depth : ShaderPack::Kind::Texture;
                        const bool array = (shape & SLANG_TEXTURE_ARRAY_FLAG) != 0;
                        if (base == SLANG_TEXTURE_2D) r.viewDimension = array ? TextureViewDimension::D2Array : TextureViewDimension::D2;
                        else if (base == SLANG_TEXTURE_CUBE && !array) r.viewDimension = TextureViewDimension::Cube;
                        else if (base == SLANG_TEXTURE_3D) r.viewDimension = TextureViewDimension::D3;
                        else throw std::runtime_error("'" + name + "': 1D and cube-array textures are not supported");
                    }
                } else {
                    throw std::runtime_error("'" + name + "': ParameterBlock and loose uniforms are not supported yet");
                }
                if (r.set >= 8) throw std::runtime_error("'" + name + "': set must be below 8");
                for (const auto& other : pack.resources)
                    if (other.set == r.set && other.binding == r.binding)
                        throw std::runtime_error("'" + name + "' and '" + other.name + "' share a (set, binding)");
                pack.resources.push_back(std::move(r));
            }
        }

        // D3D binds vertex buffers by TEXCOORD<location>: the source must say so.
        void Semantics(slang::VariableLayoutReflection* var, const ShaderPack& pack) {
            if (var->getTypeLayout()->getKind() == slang::TypeReflection::Kind::Struct) {
                for (unsigned i = 0; i < var->getTypeLayout()->getFieldCount(); ++i) Semantics(var->getTypeLayout()->getFieldByIndex(i), pack);
                return;
            }
            const std::string name = Name(var->getName());
            for (const auto& in : pack.vertexInputs)
                if (in.name == name && (Name(var->getSemanticName()) != "TEXCOORD" || var->getSemanticIndex() != in.location))
                    throw std::runtime_error("vertex input '" + name + "' needs : TEXCOORD" + std::to_string(in.location));
        }

        void VertexInputs(slang::VariableLayoutReflection* var, unsigned base, ShaderPack& pack) {
            using Kind = slang::TypeReflection::Kind;
            const char* semantic = var->getSemanticName();
            if (semantic && (semantic[0] == 'S' || semantic[0] == 's') && (semantic[1] == 'V' || semantic[1] == 'v') && semantic[2] == '_') return;
            slang::TypeLayoutReflection* type = var->getTypeLayout();
            const unsigned location = base + static_cast<unsigned>(var->getOffset(slang::ParameterCategory::VaryingInput));
            if (type->getKind() == Kind::Struct) {
                for (unsigned i = 0; i < type->getFieldCount(); ++i) VertexInputs(type->getFieldByIndex(i), location, pack);
                return;
            }
            const bool vector = type->getKind() == Kind::Vector;
            const unsigned count = vector ? static_cast<unsigned>(type->getElementCount()) : 1;
            const auto scalar = type->getType()->getScalarType();
            ShaderPack::VertexInput input;
            input.location = location;
            input.name = Name(var->getName());
            if (scalar == slang::TypeReflection::ScalarType::Float32 && count >= 1 && count <= 4) {
                const VertexFormat formats[] = {VertexFormat::Float32, VertexFormat::Float32x2, VertexFormat::Float32x3, VertexFormat::Float32x4};
                input.format = formats[count - 1];
            } else if (scalar == slang::TypeReflection::ScalarType::UInt32 && count == 1) {
                input.format = VertexFormat::UInt32;
            } else {
                throw std::runtime_error("vertex input '" + input.name + "': use float, float2-4 or uint");
            }
            pack.vertexInputs.push_back(std::move(input));
        }

        struct Front {
            ComPtr<slang::ISession> session;
            ComPtr<slang::IComponentType> linked;
        };

        // Loads, checks and links the module for `formats`, with `extra` macros for that family of targets.
        Front Load(const Request& request, const std::string& source, std::vector<SlangCompileTarget> formats, const char* extra) {
            static ComPtr<slang::IGlobalSession> global; // expensive to create
            if (!global) Check(slang::createGlobalSession(global.writeRef()), nullptr, "cannot start Slang");

            std::vector<slang::TargetDesc> targets(formats.size());
            for (size_t i = 0; i < formats.size(); ++i) {
                targets[i].format = formats[i];
                if (formats[i] == SLANG_SPIRV) targets[i].profile = global->findProfile("spirv_1_4");
                if (formats[i] == SLANG_HLSL) targets[i].profile = global->findProfile("sm_5_1");
                if (formats[i] == SLANG_DXIL) targets[i].profile = global->findProfile("sm_6_0");
            }
            slang::CompilerOptionEntry options[] = {
                {slang::CompilerOptionName::EmitSpirvDirectly, {slang::CompilerOptionValueKind::Int, 1}},
                {slang::CompilerOptionName::VulkanUseEntryPointName, {slang::CompilerOptionValueKind::Int, 1}}};
            std::vector<const char*> paths;
            for (const auto& include : request.includes) paths.push_back(include.c_str());
            std::vector<std::pair<std::string, std::string>> split;
            for (const auto& define : request.defines) {
                const auto at = define.find('=');
                split.emplace_back(define.substr(0, at), at == std::string::npos ? "1" : define.substr(at + 1));
            }
            if (extra) split.emplace_back(extra, "1");
            std::vector<slang::PreprocessorMacroDesc> macros;
            for (const auto& [name, value] : split) macros.push_back({name.c_str(), value.c_str()});

            slang::SessionDesc desc{};
            desc.targets = targets.data();
            desc.targetCount = static_cast<SlangInt>(targets.size());
            desc.defaultMatrixLayoutMode = SLANG_MATRIX_LAYOUT_COLUMN_MAJOR; // as slangc does
            desc.searchPaths = paths.data();
            desc.searchPathCount = static_cast<SlangInt>(paths.size());
            desc.preprocessorMacros = macros.data();
            desc.preprocessorMacroCount = static_cast<SlangInt>(macros.size());
            desc.compilerOptionEntries = options;
            desc.compilerOptionEntryCount = 2;
            Front front;
            Check(global->createSession(desc, front.session.writeRef()), nullptr, "cannot create a Slang session");

            ComPtr<slang::IBlob> log;
            ComPtr<slang::IModule> module(front.session->loadModuleFromSourceString("rhi_module", request.sourcePath.c_str(),
                                                                                   source.c_str(), log.writeRef()));
            Check(module ? SLANG_OK : SLANG_FAIL, log, "cannot load the module");

            std::vector<std::pair<std::string, SlangStage>> wanted;
            if (!request.compute.empty()) wanted = {{request.compute, SLANG_STAGE_COMPUTE}};
            else wanted = {{request.vertex, SLANG_STAGE_VERTEX}, {request.fragment, SLANG_STAGE_FRAGMENT}};
            std::vector<ComPtr<slang::IEntryPoint>> entries(wanted.size());
            std::vector<slang::IComponentType*> parts{module.get()};
            for (size_t i = 0; i < wanted.size(); ++i) {
                ComPtr<slang::IBlob> why;
                Check(module->findAndCheckEntryPoint(wanted[i].first.c_str(), wanted[i].second, entries[i].writeRef(), why.writeRef()),
                      why, "entry point not found");
                parts.push_back(entries[i].get());
            }
            ComPtr<slang::IComponentType> composed;
            ComPtr<slang::IBlob> composeLog, linkLog;
            Check(front.session->createCompositeComponentType(parts.data(), static_cast<SlangInt>(parts.size()), composed.writeRef(),
                                                              composeLog.writeRef()), composeLog, "composition failed");
            Check(composed->link(front.linked.writeRef(), linkLog.writeRef()), linkLog, "link failed");
            return front;
        }

        std::string ModuleCode(const Front& front, int target) {
            ComPtr<slang::IBlob> code, log;
            Check(front.linked->getTargetCode(target, code.writeRef(), log.writeRef()), log, "code generation failed");
            return {static_cast<const char*>(code->getBufferPointer()), code->getBufferSize()};
        }
        std::string EntryCode(const Front& front, int entry, int target) {
            ComPtr<slang::IBlob> code, log;
            Check(front.linked->getEntryPointCode(entry, target, code.writeRef(), log.writeRef()), log, "code generation failed");
            return {static_cast<const char*>(code->getBufferPointer()), code->getBufferSize()};
        }

        // Throws unless target `target` puts every resource where SPIR-V (pack.resources) puts it.
        void Verify(const Front& front, int target, bool d3d, const ShaderPack& pack) {
            slang::ProgramLayout* layout = front.linked->getLayout(target);
            if (!layout) throw std::runtime_error("no reflection");
            const bool compute = pack.IsCompute();
            for (unsigned i = 0; i < layout->getParameterCount(); ++i) {
                slang::VariableLayoutReflection* var = layout->getParameterByIndex(i);
                const std::string name = Name(var->getName());
                for (const auto& r : pack.resources) {
                    if (r.name != name) continue;
                    const bool same = var->getBindingIndex() == r.binding && var->getBindingSpace() == r.set;
                    const bool uav = var->getCategory() == slang::ParameterCategory::UnorderedAccess;
                    const bool classOk = !d3d || (r.kind == ShaderPack::Kind::StorageTexture ? uav
                                         : r.kind != ShaderPack::Kind::Storage || uav == compute);
                    if (!same || !classOk) {
                        const char letter = r.kind == ShaderPack::Kind::Uniform ? 'b' : r.kind == ShaderPack::Kind::Sampler ? 's'
                                          : r.kind == ShaderPack::Kind::StorageTexture || (r.kind == ShaderPack::Kind::Storage && compute) ? 'u' : 't';
                        throw std::runtime_error("'" + name + "' needs " + (d3d ? std::string(": register(") + letter
                            + std::to_string(r.binding) + ", space" + std::to_string(r.set) + ")"
                            + (r.kind == ShaderPack::Kind::Storage ? (compute ? " and an RW buffer type" : " and a read-only buffer type") : "")
                            : "the same group/binding as SPIR-V"));
                    }
                }
            }
            if (d3d) {
                for (const auto& array : pack.resources) {
                    for (const auto& other : pack.resources) {
                        const bool srv = other.kind == ShaderPack::Kind::Texture || other.kind == ShaderPack::Kind::Depth
                                         || (other.kind == ShaderPack::Kind::Storage && !compute);
                        if (array.count > 1 && srv && other.set == array.set && other.binding > array.binding
                            && other.binding < array.binding + array.count)
                            throw std::runtime_error("'" + other.name + "' overlaps the registers of array '" + array.name + "'");
                    }
                }
            }
            if (!d3d || compute) return;
            slang::EntryPointReflection* vertex = layout->getEntryPointByIndex(0);
            for (unsigned i = 0; i < vertex->getParameterCount(); ++i) Semantics(vertex->getParameterByIndex(i), pack);
        }

        std::string Build(const Request& request, std::vector<std::string>& warnings) {
            const bool compute = !request.compute.empty();
            if (compute ? !request.vertex.empty() || !request.fragment.empty() : request.vertex.empty() || request.fragment.empty())
                throw std::runtime_error("give a compute entry point, or both a vertex and a fragment one");
            std::ifstream file(request.sourcePath, std::ios::binary);
            if (!file) throw std::runtime_error("cannot open " + request.sourcePath);
            const std::string source{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
            const std::string entryNames = compute ? request.compute : request.vertex + "," + request.fragment;
            const char* all = compute ? "comp" : "all";
            const std::vector<std::pair<const char*, std::string>> stages =
                compute ? std::vector<std::pair<const char*, std::string>>{{"comp", request.compute}}
                        : std::vector<std::pair<const char*, std::string>>{{"vert", request.vertex}, {"frag", request.fragment}};

            // SPIR-V: the reference layout.
            const Front vulkan = Load(request, source, {SLANG_SPIRV}, nullptr);
            const std::string spirv = ModuleCode(vulkan, 0);
            slang::ProgramLayout* layout = vulkan.linked->getLayout(0);
            if (!layout) throw std::runtime_error("no reflection from Slang");
            ShaderPack pack;
            Reflect(*layout, compute ? ShaderStage::Compute : ShaderStage::Vertex | ShaderStage::Fragment, pack);
            ReadStorageFormats(spirv, pack);
            if (compute) {
                SlangUInt size[3] = {};
                layout->getEntryPointByIndex(0)->getComputeThreadGroupSize(3, size);
                for (int i = 0; i < 3; ++i) pack.threads[i] = static_cast<uint32_t>(size[i]);
            } else {
                slang::EntryPointReflection* vertex = layout->getEntryPointByIndex(0);
                for (unsigned i = 0; i < vertex->getParameterCount(); ++i) VertexInputs(vertex->getParameterByIndex(i), 0, pack);
            }
            pack.blobs.push_back({"spirv", all, entryNames, spirv});

            const auto attempt = [&](const char* target, const auto& make) {
                const size_t before = pack.blobs.size();
                try {
                    make();
                } catch (const std::exception& e) {
                    pack.blobs.resize(before); // no half-written target
                    if (request.strict) throw std::runtime_error(std::string(target) + ": " + e.what());
                    warnings.push_back(std::string(target) + " left out: " + e.what());
                }
            };
            // D3D and WebGPU: row 0 of a render target is at the top (rhi.slang reads RHI_FLIP_V).
            attempt("hlsl", [&] {
                if (std::ranges::any_of(pack.resources, [](const ShaderPack::Resource& r) { return r.count == 0; }))
                    throw std::runtime_error("bindless arrays are Vulkan only");
                if (pack.pushSize) throw std::runtime_error("push constants are not checked for D3D yet");
                const Front d3d = Load(request, source, {SLANG_HLSL}, "RHI_FLIP_V");
                Verify(d3d, 0, true, pack);
                for (size_t i = 0; i < stages.size(); ++i)
                    pack.blobs.push_back({"hlsl", stages[i].first, stages[i].second, EntryCode(d3d, static_cast<int>(i), 0)});
            });
            if (request.dxil) attempt("dxil", [&] {
                if (std::ranges::any_of(pack.resources, [](const ShaderPack::Resource& r) { return r.count == 0; }))
                    throw std::runtime_error("bindless arrays are Vulkan only");
                if (pack.pushSize) throw std::runtime_error("push constants are not checked for D3D yet");
                const Front d3d = Load(request, source, {SLANG_DXIL}, "RHI_FLIP_V");
                Verify(d3d, 0, true, pack);
                for (size_t i = 0; i < stages.size(); ++i)
                    pack.blobs.push_back({"dxil", stages[i].first, stages[i].second, EntryCode(d3d, static_cast<int>(i), 0)});
            });
            attempt("wgsl", [&] {
                if (pack.pushSize) throw std::runtime_error("WGSL has no push constants");
                if (std::ranges::any_of(pack.resources, [](const ShaderPack::Resource& r) { return r.count != 1; }))
                    throw std::runtime_error("WebGPU has no texture binding arrays");
                for (size_t i = 0; i < pack.vertexInputs.size(); ++i) // Slang may renumber gaps in its WGSL
                    if (std::none_of(pack.vertexInputs.begin(), pack.vertexInputs.end(),
                                     [i](const ShaderPack::VertexInput& v) { return v.location == i; }))
                        throw std::runtime_error("vertex locations must be 0, 1, 2 ... without gaps");
                const Front web = Load(request, source, {SLANG_WGSL}, "RHI_FLIP_V");
                Verify(web, 0, false, pack);
                pack.blobs.push_back({"wgsl", all, entryNames, ModuleCode(web, 0)});
            });
            attempt("glsl", [&] {
                if (std::ranges::any_of(pack.resources, [](const ShaderPack::Resource& r) {
                        return r.count != 1 || r.kind == ShaderPack::Kind::StorageTexture;
                    }))
                    throw std::runtime_error("the OpenGL backend has no storage textures or texture arrays");
                const Front gl = Load(request, source, {SLANG_SPIRV}, "TARGET_GL");
                EmitGlsl(ModuleCode(gl, 0), stages, pack);
            });
            return WritePack(pack);
        }
    }

    Result Compile(const Request& request) {
        Result result;
        try {
            result.pack = Build(request, result.warnings);
            result.ok = true;
        } catch (const std::exception& e) {
            result.error = e.what();
        }
        return result;
    }
}
