#include "Scene.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string_view>

#define STB_IMAGE_IMPLEMENTATION
#include <stb_image.h>
#include "tiny_gltf_v3.h"

namespace {
    using Mat = std::array<float, 16>; // row-major, column vectors

    Mat Identity() { return {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}; }

    Mat Mul(const Mat& a, const Mat& b) {
        Mat r{};
        for (int i = 0; i < 4; ++i)
            for (int j = 0; j < 4; ++j)
                for (int k = 0; k < 4; ++k) r[i * 4 + j] += a[i * 4 + k] * b[k * 4 + j];
        return r;
    }

    Mat Local(const tg3_node& node) {
        Mat m = Identity();
        if (node.has_matrix) { // glTF stores columns
            for (int i = 0; i < 4; ++i)
                for (int j = 0; j < 4; ++j) m[i * 4 + j] = static_cast<float>(node.matrix[j * 4 + i]);
            return m;
        }
        const float x = static_cast<float>(node.rotation[0]), y = static_cast<float>(node.rotation[1]),
                    z = static_cast<float>(node.rotation[2]), w = static_cast<float>(node.rotation[3]);
        const float s[3] = {static_cast<float>(node.scale[0]), static_cast<float>(node.scale[1]),
                            static_cast<float>(node.scale[2])};
        const float r[9] = {1 - 2 * (y * y + z * z), 2 * (x * y - z * w),     2 * (x * z + y * w),
                            2 * (x * y + z * w),     1 - 2 * (x * x + z * z), 2 * (y * z - x * w),
                            2 * (x * z - y * w),     2 * (y * z + x * w),     1 - 2 * (x * x + y * y)};
        for (int i = 0; i < 3; ++i) {
            for (int j = 0; j < 3; ++j) m[i * 4 + j] = r[i * 3 + j] * s[j];
            m[i * 4 + 3] = static_cast<float>(node.translation[i]);
        }
        return m;
    }

    const unsigned char* Data(const tg3_model& model, int index, int type, int componentType, size_t& stride) {
        if (index < 0 || static_cast<uint32_t>(index) >= model.accessors_count)
            throw std::runtime_error("accessor index out of range");
        const tg3_accessor& accessor = model.accessors[index];
        if (accessor.type != type || (componentType && accessor.component_type != componentType)
            || accessor.buffer_view < 0 || accessor.sparse.is_sparse)
            throw std::runtime_error("unsupported accessor layout (sparse or quantized data)");
        const tg3_buffer_view& view = model.buffer_views[accessor.buffer_view];
        const tg3_buffer& buffer = model.buffers[view.buffer];
        const int32_t componentSize = tg3_component_size(accessor.component_type);
        const int32_t componentCount = tg3_num_components(accessor.type);
        const int32_t byteStride = tg3_accessor_byte_stride(&accessor, &view);
        if (componentSize <= 0 || componentCount <= 0 || byteStride < componentSize * componentCount
            || view.byte_offset > buffer.data.count || accessor.byte_offset > view.byte_length
            || accessor.byte_offset > buffer.data.count - view.byte_offset)
            throw std::runtime_error("invalid accessor byte range");
        stride = static_cast<size_t>(byteStride);
        return buffer.data.data + view.byte_offset + accessor.byte_offset;
    }

    struct Primitive { uint32_t indexCount, firstIndex; int32_t baseVertex; uint32_t material; float lo[3], hi[3]; };

    int Attribute(const tg3_primitive& primitive, const char* name) {
        for (uint32_t i = 0; i < primitive.attributes_count; ++i)
            if (tg3_str_equals_cstr(primitive.attributes[i].key, name)) return primitive.attributes[i].value;
        return -1;
    }

    Primitive Append(Scene& scene, const tg3_model& model, const tg3_primitive& source) {
        const int position = Attribute(source, "POSITION");
        if (position < 0 || static_cast<uint32_t>(position) >= model.accessors_count)
            throw std::runtime_error("primitive has no valid POSITION accessor");
        const size_t count = static_cast<size_t>(model.accessors[position].count);
        Primitive out{0, static_cast<uint32_t>(scene.indices.size()), static_cast<int32_t>(scene.vertices.size()),
                      static_cast<uint32_t>(source.material + 1), {1e30f, 1e30f, 1e30f}, {-1e30f, -1e30f, -1e30f}};
        const size_t base = scene.vertices.size();
        scene.vertices.resize(base + count, Vertex{{0, 0, 0}, {0, 1, 0}, {0, 0}});
        const auto read = [&](const char* name, int type, float* (*field)(Vertex&), int components) {
            const int accessorIndex = Attribute(source, name);
            if (accessorIndex < 0) return;
            size_t stride = 0;
            const unsigned char* data = Data(model, accessorIndex, type, TG3_COMPONENT_TYPE_FLOAT, stride);
            for (size_t i = 0; i < count; ++i)
                std::memcpy(field(scene.vertices[base + i]), data + i * stride, components * sizeof(float));
        };
        read("POSITION", TG3_TYPE_VEC3, [](Vertex& v) { return v.position; }, 3);
        read("NORMAL", TG3_TYPE_VEC3, [](Vertex& v) { return v.normal; }, 3);
        read("TEXCOORD_0", TG3_TYPE_VEC2, [](Vertex& v) { return v.uv; }, 2);
        for (size_t i = 0; i < count; ++i)
            for (int a = 0; a < 3; ++a) {
                out.lo[a] = std::min(out.lo[a], scene.vertices[base + i].position[a]);
                out.hi[a] = std::max(out.hi[a], scene.vertices[base + i].position[a]);
            }

        if (source.indices < 0) {
            for (size_t i = 0; i < count; ++i) scene.indices.push_back(static_cast<uint32_t>(i));
        } else {
            const auto& accessor = model.accessors[source.indices];
            size_t stride = 0;
            const unsigned char* data = Data(model, source.indices, TG3_TYPE_SCALAR, 0, stride);
            for (size_t i = 0; i < accessor.count; ++i) {
                uint32_t value = 0; // little-endian: a narrower index fills the low bytes
                const int32_t componentSize = tg3_component_size(accessor.component_type);
                if (componentSize != 1 && componentSize != 2 && componentSize != 4)
                    throw std::runtime_error("unsupported index component type");
                std::memcpy(&value, data + i * stride, static_cast<size_t>(componentSize));
                if (value >= count) throw std::runtime_error("index out of range");
                scene.indices.push_back(value);
            }
        }
        out.indexCount = static_cast<uint32_t>(scene.indices.size()) - out.firstIndex;
        return out;
    }

    void Place(Scene& scene, const Primitive& p, const Mat& world) {
        Object o;
        std::memcpy(o.rows, world.data(), sizeof(o.rows));
        float center[3], radius = 0, scale = 0;
        for (int a = 0; a < 3; ++a) {
            center[a] = (p.lo[a] + p.hi[a]) * 0.5f;
            radius += (p.hi[a] - center[a]) * (p.hi[a] - center[a]);
            scale += world[a * 4] * world[a * 4] + world[a * 4 + 1] * world[a * 4 + 1] + world[a * 4 + 2] * world[a * 4 + 2];
        }
        for (int a = 0; a < 3; ++a)
            o.sphere[a] = world[a * 4] * center[0] + world[a * 4 + 1] * center[1] + world[a * 4 + 2] * center[2] + world[a * 4 + 3];
        o.sphere[3] = std::sqrt(radius) * std::sqrt(scale); // conservative under any scale
        o.indexCount = p.indexCount;
        o.firstIndex = p.firstIndex;
        o.baseVertex = p.baseVertex;
        o.material = p.material;
        scene.objects.push_back(o);
    }

    std::vector<uint8_t> PercentDecode(std::string_view value) {
        const auto hex = [](char c) -> int {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            if (c >= 'A' && c <= 'F') return c - 'A' + 10;
            return -1;
        };
        std::vector<uint8_t> bytes;
        for (size_t i = 0; i < value.size(); ++i) {
            if (value[i] != '%') {
                bytes.push_back(static_cast<uint8_t>(value[i]));
                continue;
            }
            if (i + 2 >= value.size()) throw std::runtime_error("invalid percent-encoded image URI");
            const int high = hex(value[i + 1]), low = hex(value[i + 2]);
            if (high < 0 || low < 0) throw std::runtime_error("invalid percent-encoded image URI");
            bytes.push_back(static_cast<uint8_t>((high << 4) | low));
            i += 2;
        }
        return bytes;
    }

    std::vector<uint8_t> Base64Decode(std::string_view value) {
        const auto decode = [](char c) -> int {
            if (c >= 'A' && c <= 'Z') return c - 'A';
            if (c >= 'a' && c <= 'z') return c - 'a' + 26;
            if (c >= '0' && c <= '9') return c - '0' + 52;
            if (c == '+') return 62;
            if (c == '/') return 63;
            return -1;
        };
        std::string compact;
        for (char c : value)
            if (c != ' ' && c != '\t' && c != '\r' && c != '\n') compact.push_back(c);
        if (compact.size() % 4 != 0) throw std::runtime_error("invalid base64 image URI");

        std::vector<uint8_t> bytes;
        bytes.reserve(compact.size() / 4 * 3);
        for (size_t i = 0; i < compact.size(); i += 4) {
            const bool last = i + 4 == compact.size();
            const int a = decode(compact[i]), b = decode(compact[i + 1]);
            const int c = compact[i + 2] == '=' ? -2 : decode(compact[i + 2]);
            const int d = compact[i + 3] == '=' ? -2 : decode(compact[i + 3]);
            if (a < 0 || b < 0 || c == -1 || d == -1 || (!last && (c == -2 || d == -2))
                || (c == -2 && d != -2))
                throw std::runtime_error("invalid base64 image URI");
            bytes.push_back(static_cast<uint8_t>((a << 2) | (b >> 4)));
            if (c >= 0) {
                bytes.push_back(static_cast<uint8_t>((b << 4) | (c >> 2)));
                if (d >= 0) bytes.push_back(static_cast<uint8_t>((c << 6) | d));
            }
        }
        return bytes;
    }

    std::vector<uint8_t> ReadFileBytes(const std::filesystem::path& path) {
        std::ifstream file(path, std::ios::binary | std::ios::ate);
        if (!file) throw std::runtime_error("cannot open image " + path.string());
        const std::streamoff size = file.tellg();
        if (size < 0 || static_cast<uint64_t>(size) > std::numeric_limits<size_t>::max()
            || static_cast<uint64_t>(size) > static_cast<uint64_t>(std::numeric_limits<std::streamsize>::max()))
            throw std::runtime_error("image file is too large: " + path.string());
        std::vector<uint8_t> bytes(static_cast<size_t>(size));
        file.seekg(0);
        if (!bytes.empty() && !file.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())))
            throw std::runtime_error("cannot read image " + path.string());
        return bytes;
    }

    std::vector<uint8_t> ImageBytes(const tg3_model& model, const tg3_image& image,
                                   const std::filesystem::path& baseDirectory) {
        if (image.buffer_view >= 0) {
            const tg3_buffer_view& view = model.buffer_views[image.buffer_view];
            const tg3_span_u8 data = model.buffers[view.buffer].data;
            if (view.byte_offset > data.count || view.byte_length > data.count - view.byte_offset
                || view.byte_length > std::numeric_limits<size_t>::max() || !data.data || !view.byte_length)
                throw std::runtime_error("invalid image buffer view");
            const auto* first = data.data + view.byte_offset;
            return std::vector<uint8_t>(first, first + static_cast<size_t>(view.byte_length));
        }
        if (!image.uri.data || !image.uri.len) throw std::runtime_error("glTF image has no URI or buffer view");

        const std::string_view uri(image.uri.data, image.uri.len);
        if (uri.starts_with("data:")) {
            const size_t comma = uri.find(',');
            if (comma == std::string_view::npos) throw std::runtime_error("invalid image data URI");
            const std::string_view metadata = uri.substr(0, comma);
            const std::string_view payload = uri.substr(comma + 1);
            return metadata.ends_with(";base64") ? Base64Decode(payload) : PercentDecode(payload);
        }
        const std::vector<uint8_t> decoded = PercentDecode(uri);
        const std::string imagePath(decoded.begin(), decoded.end());
        if (imagePath.find('\0') != std::string::npos)
            throw std::runtime_error("invalid NUL byte in image URI");
        const std::u8string utf8Path(reinterpret_cast<const char8_t*>(imagePath.data()), imagePath.size());
        const std::filesystem::path relativePath(utf8Path);
        if (relativePath.is_absolute() || relativePath.has_root_name() || relativePath.has_root_directory())
            throw std::runtime_error("absolute image URIs are not supported");
        for (const auto& component : relativePath)
            if (component == "..") throw std::runtime_error("image URI escapes the model directory");
        return ReadFileBytes(baseDirectory / relativePath);
    }

    Image DecodeImage(const std::vector<uint8_t>& bytes) {
        if (bytes.size() > static_cast<size_t>(std::numeric_limits<int>::max()))
            throw std::runtime_error("encoded image is too large");
        int width = 0, height = 0, components = 0;
        stbi_uc* decoded = stbi_load_from_memory(bytes.data(), static_cast<int>(bytes.size()),
                                                 &width, &height, &components, STBI_rgb_alpha);
        if (!decoded)
            throw std::runtime_error(std::string("cannot decode glTF image: ")
                                     + (stbi_failure_reason() ? stbi_failure_reason() : "unknown image format"));
        std::unique_ptr<stbi_uc, decltype(&stbi_image_free)> pixels(decoded, stbi_image_free);
        if (width <= 0 || height <= 0)
            throw std::runtime_error("invalid decoded image dimensions");
        const uint64_t pixelCount = static_cast<uint64_t>(width) * static_cast<uint64_t>(height);
        if (pixelCount > std::numeric_limits<size_t>::max() / 4)
            throw std::runtime_error("decoded image is too large");
        const size_t pixelBytes = static_cast<size_t>(pixelCount) * 4;
        return {static_cast<uint32_t>(width), static_cast<uint32_t>(height),
                std::vector<uint8_t>(pixels.get(), pixels.get() + pixelBytes)};
    }

    struct ParsedModel {
        tg3_model value{};
        ~ParsedModel() { tg3_model_free(&value); }
    };

    struct ParseErrors {
        tg3_error_stack value{};
        ParseErrors() { tg3_error_stack_init(&value); }
        ~ParseErrors() { tg3_error_stack_free(&value); }
    };

    Scene Cube() {
        Scene scene;
        Image checker{8, 8, {}};
        for (int i = 0; i < 64; ++i) {
            const bool on = ((i % 8) + (i / 8)) % 2;
            for (int v : {on ? 240 : 40, on ? 160 : 90, on ? 60 : 200, 255}) checker.rgba.push_back(static_cast<uint8_t>(v));
        }
        scene.images = {Image{1, 1, {255, 255, 255, 255}}, checker};
        scene.materials = {Material{}, Material{{1, 1, 1, 1}, 1}};
        Primitive p{36, 0, 0, 1, {-0.5f, -0.5f, -0.5f}, {0.5f, 0.5f, 0.5f}};
        for (int face = 0; face < 6; ++face) {
            const int axis = face / 2, u = (axis + 1) % 3, v = (axis + 2) % 3;
            const float sign = face % 2 ? -0.5f : 0.5f;
            for (int corner = 0; corner < 4; ++corner) {
                Vertex vertex{};
                vertex.uv[0] = static_cast<float>(corner & 1);
                vertex.uv[1] = static_cast<float>(corner >> 1);
                vertex.position[axis] = sign;
                vertex.position[u] = vertex.uv[0] - 0.5f;
                vertex.position[v] = vertex.uv[1] - 0.5f;
                vertex.normal[axis] = sign * 2;
                scene.vertices.push_back(vertex);
            }
            for (uint32_t i : {0u, 1u, 2u, 2u, 1u, 3u}) scene.indices.push_back(face * 4 + i);
        }
        Place(scene, p, Identity());
        return scene;
    }
}

Scene LoadScene(const std::string& path) {
    if (path.empty()) return Cube();

    if (path.size() > std::numeric_limits<uint32_t>::max())
        throw std::runtime_error("glTF path is too long");
    ParsedModel parsed;
    ParseErrors errors;
    tg3_parse_options options;
    tg3_parse_options_init(&options);
    const tg3_error_code result = tg3_parse_file(&parsed.value, &errors.value, path.c_str(),
                                                 static_cast<uint32_t>(path.size()), &options);
    if (result != TG3_OK) {
        std::string message = "cannot load " + path;
        for (uint32_t i = 0; i < errors.value.count; ++i) {
            const tg3_error_entry& error = errors.value.entries[i];
            if (error.message) message += "\n" + std::string(error.message);
        }
        throw std::runtime_error(message);
    }
    const tg3_model& model = parsed.value;

    Scene scene;
    scene.images.push_back({1, 1, {255, 255, 255, 255}});
    const std::filesystem::path baseDirectory = std::filesystem::path(path).parent_path();
    for (uint32_t i = 0; i < model.images_count; ++i)
        scene.images.push_back(DecodeImage(ImageBytes(model, model.images[i], baseDirectory)));

    scene.materials.push_back({});
    for (uint32_t i = 0; i < model.materials_count; ++i) {
        const tg3_material& source = model.materials[i];
        Material m;
        const tg3_pbr_metallic_roughness& pbr = source.pbr_metallic_roughness;
        for (int channel = 0; channel < 4; ++channel)
            m.color[channel] = static_cast<float>(pbr.base_color_factor[channel]);
        const int texture = pbr.base_color_texture.index;
        if (texture >= 0) {
            const int image = model.textures[texture].source;
            if (image >= 0) m.texture = static_cast<uint32_t>(image + 1);
        }
        scene.materials.push_back(m);
    }

    std::vector<std::vector<Primitive>> meshes;
    for (uint32_t i = 0; i < model.meshes_count; ++i) {
        const tg3_mesh& mesh = model.meshes[i];
        meshes.emplace_back();
        for (uint32_t j = 0; j < mesh.primitives_count; ++j) {
            const tg3_primitive& primitive = mesh.primitives[j];
            if (primitive.mode == TG3_MODE_TRIANGLES || primitive.mode == -1)
                meshes.back().push_back(Append(scene, model, primitive));
        }
    }

    const auto visit = [&](const auto& self, int index, const Mat& parent, int depth) -> void {
        if (depth > 64) throw std::runtime_error("node tree too deep");
        if (index < 0 || static_cast<uint32_t>(index) >= model.nodes_count)
            throw std::runtime_error("node index out of range");
        const tg3_node& node = model.nodes[index];
        const Mat world = Mul(parent, Local(node));
        if (node.mesh >= 0) {
            if (static_cast<uint32_t>(node.mesh) >= meshes.size())
                throw std::runtime_error("node mesh index out of range");
            for (const Primitive& p : meshes[node.mesh]) Place(scene, p, world);
        }
        for (uint32_t i = 0; i < node.children_count; ++i)
            self(self, node.children[i], world, depth + 1);
    };
    if (model.scenes_count) {
        const int sceneIndex = model.default_scene < 0 ? 0 : model.default_scene;
        if (static_cast<uint32_t>(sceneIndex) >= model.scenes_count)
            throw std::runtime_error("default scene index out of range");
        const tg3_scene& activeScene = model.scenes[sceneIndex];
        for (uint32_t i = 0; i < activeScene.nodes_count; ++i)
            visit(visit, activeScene.nodes[i], Identity(), 0);
    }
    if (scene.objects.empty()) throw std::runtime_error("the file has no triangle meshes in its scene");
    return scene;
}

void Replicate(Scene& scene, uint32_t n) {
    float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
    for (const Object& o : scene.objects)
        for (int a = 0; a < 3; ++a) {
            lo[a] = std::min(lo[a], o.sphere[a] - o.sphere[3]);
            hi[a] = std::max(hi[a], o.sphere[a] + o.sphere[3]);
        }
    const std::vector<Object> base = scene.objects;
    scene.objects.clear();
    for (uint32_t i = 0; i < n * n * n; ++i) {
        const uint32_t cell[3] = {i % n, i / n % n, i / (n * n)};
        for (Object o : base) {
            for (int a = 0; a < 3; ++a) {
                const float offset = (static_cast<float>(cell[a]) - (n - 1) * 0.5f) * (hi[a] - lo[a]) * 1.2f;
                o.rows[a][3] += offset;
                o.sphere[a] += offset;
            }
            scene.objects.push_back(o);
        }
    }
}
