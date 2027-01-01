// SPDX-License-Identifier: Apache-2.0
#include "RHI/slang/GlslEmitter.hpp"

#include <algorithm>
#include <cstring>
#include <map>
#include <stdexcept>

#include <spirv_cross/spirv_glsl.hpp>

namespace rhi::slangc {
    namespace {
        using Slot = std::pair<uint32_t, uint32_t>; // (set, binding): the order the backend binds in

        std::string Join(const std::map<Slot, std::string>& names) {
            std::string out;
            for (const auto& [slot, name] : names) out += (out.empty() ? "" : ",") + name;
            return out;
        }

        std::string Emit(const std::vector<uint32_t>& words, const char* stage, const std::string& entry, uint32_t version, bool es) {
            spirv_cross::CompilerGLSL glsl(words);
            const auto model = !std::strcmp(stage, "vert") ? spv::ExecutionModelVertex
                             : !std::strcmp(stage, "frag") ? spv::ExecutionModelFragment : spv::ExecutionModelGLCompute;
            glsl.set_entry_point(entry, model);
            auto options = glsl.get_common_options();
            options.version = version;
            options.es = es;
            options.enable_420pack_extension = false;
            options.emit_push_constant_as_uniform_buffer = true;
            glsl.set_common_options(options);
            const auto active = glsl.get_active_interface_variables();
            auto resources = glsl.get_shader_resources(active);
            glsl.set_enabled_interface_variables(active);

            const auto slot = [&glsl](uint32_t id) {
                return Slot{glsl.get_decoration(id, spv::DecorationDescriptorSet), glsl.get_decoration(id, spv::DecorationBinding)};
            };
            // GL 3.3 links the stages by name: name both sides after the location.
            auto& varyings = model == spv::ExecutionModelVertex ? resources.stage_outputs : resources.stage_inputs;
            if (model != spv::ExecutionModelGLCompute)
                for (const auto& v : varyings)
                    glsl.set_name(v.id, "rhi_v" + std::to_string(glsl.get_decoration(v.id, spv::DecorationLocation)));
            for (const auto& push : resources.push_constant_buffers) glsl.set_name(push.base_type_id, "TitanPush");

            glsl.build_combined_image_samplers();
            std::map<Slot, std::string> blocks, samplers, storages;
            for (const auto& combined : glsl.get_combined_image_samplers()) {
                const Slot at = slot(combined.image_id);
                const std::string name = "rhi_t" + std::to_string(at.first) + "_" + std::to_string(at.second);
                if (!samplers.emplace(at, name).second) throw std::runtime_error("a texture is used with more than one sampler");
                glsl.set_name(combined.combined_id, name);
            }
            for (const auto& block : resources.uniform_buffers) blocks[slot(block.id)] = glsl.get_name(block.base_type_id);
            for (const auto& block : resources.storage_buffers) storages[slot(block.id)] = glsl.get_name(block.base_type_id);

            // WebGL 1 binds attributes through a "//@loc n" comment after each declaration.
            std::vector<std::pair<std::string, uint32_t>> attributes;
            if (version == 100 && model == spv::ExecutionModelVertex)
                for (const auto& input : resources.stage_inputs) {
                    const uint32_t location = glsl.get_decoration(input.id, spv::DecorationLocation);
                    attributes.emplace_back("rhi_a" + std::to_string(location), location);
                    glsl.set_name(input.id, attributes.back().first);
                }
            std::string text = glsl.compile();
            for (const auto& [attribute, location] : attributes) {
                const size_t at = text.find(" " + attribute + ";");
                if (at != std::string::npos) text.insert(at + attribute.size() + 2, " //@loc " + std::to_string(location));
            }
            // The backend numbers storage blocks in declaration order: that must be (set, binding) order.
            size_t previous = 0;
            for (const auto& [at, name] : storages) {
                const size_t found = text.find(" " + name);
                if (found == std::string::npos || found < previous)
                    throw std::runtime_error("declare storage buffers in (set, binding) order for OpenGL");
                previous = found;
            }
            std::string line = "\n// titan-gl-slots:";
            if (!blocks.empty()) line += " blocks=" + Join(blocks);
            if (!samplers.empty()) line += " samplers=" + Join(samplers);
            return text + line + "\n";
        }
    }

    void ReadStorageFormats(const std::string& spirv, ShaderPack& pack) {
        std::vector<uint32_t> words(spirv.size() / 4);
        std::memcpy(words.data(), spirv.data(), words.size() * 4);
        const spirv_cross::Compiler reflection(words);
        const spirv_cross::ShaderResources resources = reflection.get_shader_resources();
        for (ShaderPack::Resource& r : pack.resources) {
            if (r.kind != ShaderPack::Kind::StorageTexture) continue;
            bool found = false;
            for (const auto& image : resources.storage_images) {
                if (reflection.get_decoration(image.id, spv::DecorationDescriptorSet) != r.set
                    || reflection.get_decoration(image.id, spv::DecorationBinding) != r.binding) continue;
                switch (reflection.get_type(image.base_type_id).image.format) {
                    case spv::ImageFormatRgba8: r.storageFormat = Format::RGBA8Unorm; break;
                    case spv::ImageFormatRgba16f: r.storageFormat = Format::RGBA16Float; break;
                    case spv::ImageFormatRgba32f: r.storageFormat = Format::RGBA32Float; break;
                    default: throw std::runtime_error("'" + r.name + "': declare [format(\"rgba8\")], rgba16f or rgba32f");
                }
                found = true;
            }
            if (!found) throw std::runtime_error("'" + r.name + "': the storage texture is never written");
        }
    }

    void EmitGlsl(const std::string& spirv, const std::vector<std::pair<const char*, std::string>>& stages, ShaderPack& pack) {
        std::vector<uint32_t> words(spirv.size() / 4);
        std::memcpy(words.data(), spirv.data(), words.size() * 4);
        const bool modern = pack.IsCompute() || std::ranges::any_of(pack.resources, [](const ShaderPack::Resource& r) {
            return r.kind == ShaderPack::Kind::Storage;
        });
        for (const bool es : {false, true}) {
            const uint32_t version = modern ? (es ? 310 : 430) : (es ? 300 : 330);
            const std::string target = "glsl" + std::to_string(version) + (es ? "es" : "");
            for (const auto& [stage, entry] : stages)
                pack.blobs.push_back({target, stage, "main", Emit(words, stage, entry, version, es)});
        }
        if (!modern && pack.resources.empty()) // WebGL 1: attributes and varyings only, for now
            for (const auto& [stage, entry] : stages)
                pack.blobs.push_back({"glsl100es", stage, "main", Emit(words, stage, entry, 100, true)});
    }
}
