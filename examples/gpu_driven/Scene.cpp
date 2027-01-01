#include "Scene.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>

// stb_image is included here so that CMake picks the copy; tiny_gltf.h would take the one beside it.
#define STB_IMAGE_IMPLEMENTATION
#include <stb_image.h>

#define TINYGLTF_IMPLEMENTATION
#define TINYGLTF_NO_STB_IMAGE_WRITE
#define TINYGLTF_NO_INCLUDE_STB_IMAGE
#include <tiny_gltf.h>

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

    Mat Local(const tinygltf::Node& node) {
        Mat m = Identity();
        if (node.matrix.size() == 16) { // glTF stores columns
            for (int i = 0; i < 4; ++i)
                for (int j = 0; j < 4; ++j) m[i * 4 + j] = static_cast<float>(node.matrix[j * 4 + i]);
            return m;
        }
        const auto at = [](const std::vector<double>& v, size_t i, float fallback) {
            return i < v.size() ? static_cast<float>(v[i]) : fallback;
        };
        const float x = at(node.rotation, 0, 0), y = at(node.rotation, 1, 0), z = at(node.rotation, 2, 0), w = at(node.rotation, 3, 1);
        const float s[3] = {at(node.scale, 0, 1), at(node.scale, 1, 1), at(node.scale, 2, 1)};
        const float r[9] = {1 - 2 * (y * y + z * z), 2 * (x * y - z * w),     2 * (x * z + y * w),
                            2 * (x * y + z * w),     1 - 2 * (x * x + z * z), 2 * (y * z - x * w),
                            2 * (x * z - y * w),     2 * (y * z + x * w),     1 - 2 * (x * x + y * y)};
        for (int i = 0; i < 3; ++i) {
            for (int j = 0; j < 3; ++j) m[i * 4 + j] = r[i * 3 + j] * s[j];
            m[i * 4 + 3] = at(node.translation, i, 0);
        }
        return m;
    }

    // Start and stride of an accessor, after checking it has the expected type.
    const unsigned char* Data(const tinygltf::Model& model, int index, int type, int componentType, size_t& stride) {
        const auto& accessor = model.accessors.at(index);
        if (accessor.type != type || (componentType && accessor.componentType != componentType) || accessor.bufferView < 0
            || accessor.sparse.isSparse)
            throw std::runtime_error("unsupported accessor layout (sparse or quantized data)");
        const auto& view = model.bufferViews.at(accessor.bufferView);
        stride = static_cast<size_t>(accessor.ByteStride(view));
        return model.buffers.at(view.buffer).data.data() + view.byteOffset + accessor.byteOffset;
    }

    struct Primitive { uint32_t indexCount, firstIndex; int32_t baseVertex; uint32_t material; float lo[3], hi[3]; };

    Primitive Append(Scene& scene, const tinygltf::Model& model, const tinygltf::Primitive& source) {
        const int position = source.attributes.at("POSITION");
        const size_t count = model.accessors.at(position).count;
        Primitive out{0, static_cast<uint32_t>(scene.indices.size()), static_cast<int32_t>(scene.vertices.size()),
                      static_cast<uint32_t>(source.material + 1), {1e30f, 1e30f, 1e30f}, {-1e30f, -1e30f, -1e30f}};
        const size_t base = scene.vertices.size();
        scene.vertices.resize(base + count, Vertex{{0, 0, 0}, {0, 1, 0}, {0, 0}});
        const auto read = [&](const char* name, int type, float* (*field)(Vertex&), int components) {
            const auto found = source.attributes.find(name);
            if (found == source.attributes.end()) return;
            size_t stride = 0;
            const unsigned char* data = Data(model, found->second, type, TINYGLTF_COMPONENT_TYPE_FLOAT, stride);
            for (size_t i = 0; i < count; ++i)
                std::memcpy(field(scene.vertices[base + i]), data + i * stride, components * sizeof(float));
        };
        read("POSITION", TINYGLTF_TYPE_VEC3, [](Vertex& v) { return v.position; }, 3);
        read("NORMAL", TINYGLTF_TYPE_VEC3, [](Vertex& v) { return v.normal; }, 3);
        read("TEXCOORD_0", TINYGLTF_TYPE_VEC2, [](Vertex& v) { return v.uv; }, 2);
        for (size_t i = 0; i < count; ++i)
            for (int a = 0; a < 3; ++a) {
                out.lo[a] = std::min(out.lo[a], scene.vertices[base + i].position[a]);
                out.hi[a] = std::max(out.hi[a], scene.vertices[base + i].position[a]);
            }

        if (source.indices < 0) {
            for (size_t i = 0; i < count; ++i) scene.indices.push_back(static_cast<uint32_t>(i));
        } else {
            const auto& accessor = model.accessors.at(source.indices);
            size_t stride = 0;
            const unsigned char* data = Data(model, source.indices, TINYGLTF_TYPE_SCALAR, 0, stride);
            for (size_t i = 0; i < accessor.count; ++i) {
                uint32_t value = 0; // little-endian: a narrower index fills the low bytes
                std::memcpy(&value, data + i * stride, tinygltf::GetComponentSizeInBytes(accessor.componentType));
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

    tinygltf::Model model;
    tinygltf::TinyGLTF loader;
    std::string error, warning;
    const bool ok = path.ends_with(".glb") ? loader.LoadBinaryFromFile(&model, &error, &warning, path)
                                           : loader.LoadASCIIFromFile(&model, &error, &warning, path);
    if (!ok) throw std::runtime_error("cannot load " + path + ": " + error);

    Scene scene;
    scene.images.push_back({1, 1, {255, 255, 255, 255}});
    for (const auto& image : model.images) {
        const bool usable = image.component == 4 && image.bits == 8 && !image.image.empty();
        scene.images.push_back(usable ? Image{static_cast<uint32_t>(image.width), static_cast<uint32_t>(image.height), image.image}
                                      : scene.images[0]);
    }
    scene.materials.push_back({});
    for (const auto& source : model.materials) {
        Material m;
        const auto& pbr = source.pbrMetallicRoughness;
        for (int i = 0; i < 4; ++i) m.color[i] = static_cast<float>(pbr.baseColorFactor[i]);
        const int texture = pbr.baseColorTexture.index;
        if (texture >= 0 && model.textures.at(texture).source >= 0)
            m.texture = static_cast<uint32_t>(model.textures[texture].source + 1);
        scene.materials.push_back(m);
    }

    std::vector<std::vector<Primitive>> meshes;
    for (const auto& mesh : model.meshes) {
        meshes.emplace_back();
        for (const auto& primitive : mesh.primitives)
            if (primitive.mode == TINYGLTF_MODE_TRIANGLES || primitive.mode == -1)
                meshes.back().push_back(Append(scene, model, primitive));
    }

    const auto visit = [&](const auto& self, int index, const Mat& parent, int depth) -> void {
        if (depth > 64) throw std::runtime_error("node tree too deep");
        const auto& node = model.nodes.at(index);
        const Mat world = Mul(parent, Local(node));
        if (node.mesh >= 0)
            for (const Primitive& p : meshes.at(node.mesh)) Place(scene, p, world);
        for (int child : node.children) self(self, child, world, depth + 1);
    };
    if (!model.scenes.empty())
        for (int root : model.scenes.at(std::max(model.defaultScene, 0)).nodes) visit(visit, root, Identity(), 0);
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
