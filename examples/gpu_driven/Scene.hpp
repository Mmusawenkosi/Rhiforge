#pragma once
// Loads a glTF / GLB file (tinyGLTF, images through stb_image) into flat GPU-friendly arrays.
#include <array>
#include <cstdint>
#include <string>
#include <vector>

struct Vertex { float position[3], normal[3], uv[2]; };
struct Image { uint32_t width = 1, height = 1; std::vector<uint8_t> rgba; };
struct Material { float color[4]{1, 1, 1, 1}; uint32_t texture = 0, pad[3]{}; };
struct Object {
    float rows[3][4]{};    // world matrix, top three rows
    float sphere[4]{};     // world-space center and radius
    uint32_t indexCount = 0, firstIndex = 0;
    int32_t baseVertex = 0;
    uint32_t material = 0;
};
struct Scene {
    std::vector<Vertex> vertices;
    std::vector<uint32_t> indices;
    std::vector<Image> images;       // images[0] is plain white
    std::vector<Material> materials; // materials[0] is the default
    std::vector<Object> objects;
};

// Throws std::runtime_error. An empty path gives a built-in textured cube.
Scene LoadScene(const std::string& path);
// Repeats every object on an n x n x n grid.
void Replicate(Scene& scene, uint32_t n);
