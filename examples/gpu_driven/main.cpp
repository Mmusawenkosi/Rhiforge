// GPU-driven renderer on the Vulkan backend: compute frustum culling writes the indirect
// draws, one multi-draw renders them all, and textures come from a bindless array.
//
//   gpu_driven [model.gltf|model.glb] [copies-per-axis]
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <stdexcept>

#include "RHI/CommandList.hpp"
#include "RHI/Device.hpp"
#include "RHI/Log.hpp"
#include "RHI/ShaderPack.hpp"
#include "RHI/SurfaceDesc.hpp"
#include "RHI/Swapchain.hpp"
#include "Scene.hpp"

namespace {
    constexpr uint32_t kFrames = 3; // at least as many as the backend keeps in flight

    struct Camera { float viewProj[4][4]; float planes[6][4]; uint32_t objectCount, pad[3]; };

    LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
        if (message == WM_DESTROY) { PostQuitMessage(0); return 0; }
        return DefWindowProcW(window, message, wparam, lparam);
    }

    HWND MakeWindow() {
        WNDCLASSW wc{};
        wc.lpfnWndProc = WindowProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        wc.lpszClassName = L"RhiGpuDriven";
        RegisterClassW(&wc);
        HWND window = CreateWindowExW(0, wc.lpszClassName, L"RhiForge: GPU driven", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                                      CW_USEDEFAULT, CW_USEDEFAULT, 1280, 720, nullptr, nullptr, wc.hInstance, nullptr);
        if (!window) throw std::runtime_error("cannot create a window");
        return window;
    }

    // Camera on a circle around the origin, looking at it. Y is flipped for Vulkan, depth is 0..1.
    Camera MakeCamera(float angle, float distance, float aspect, uint32_t objects) {
        const float height = 0.35f;
        const float back[3] = {std::sin(angle) * std::cos(height), std::sin(height), std::cos(angle) * std::cos(height)};
        const float right[3] = {std::cos(angle), 0, -std::sin(angle)};
        const float up[3] = {back[1] * right[2] - back[2] * right[1], back[2] * right[0] - back[0] * right[2],
                             back[0] * right[1] - back[1] * right[0]};
        const float f = 1.7f, zn = distance * 0.01f, zf = distance * 4.0f;
        float view[4][4] = {{right[0], right[1], right[2], 0}, {up[0], up[1], up[2], 0},
                            {back[0], back[1], back[2], -distance}, {0, 0, 0, 1}};
        const float proj[4][4] = {{f / aspect, 0, 0, 0}, {0, -f, 0, 0}, {0, 0, zf / (zn - zf), zn * zf / (zn - zf)}, {0, 0, -1, 0}};
        Camera c{};
        for (int i = 0; i < 4; ++i)
            for (int j = 0; j < 4; ++j)
                for (int k = 0; k < 4; ++k) c.viewProj[i][j] += proj[i][k] * view[k][j];
        for (int j = 0; j < 4; ++j) {
            const float w = c.viewProj[3][j];
            c.planes[0][j] = w + c.viewProj[0][j];
            c.planes[1][j] = w - c.viewProj[0][j];
            c.planes[2][j] = w + c.viewProj[1][j];
            c.planes[3][j] = w - c.viewProj[1][j];
            c.planes[4][j] = c.viewProj[2][j];
            c.planes[5][j] = w - c.viewProj[2][j];
        }
        for (auto& p : c.planes) {
            const float length = std::sqrt(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
            for (float& v : p) v /= length;
        }
        c.objectCount = objects;
        return c;
    }

    template<class T>
    rhi::BufferHandle Upload(rhi::IDevice& device, const std::vector<T>& data, rhi::BufferUsage usage, const char* name) {
        const auto bytes = std::as_bytes(std::span(data));
        return device.CreateBuffer({.size = bytes.size(), .usage = usage, .name = name}, bytes);
    }

    void Run(const std::string& path, uint32_t copies, const std::filesystem::path& shaders) {
        Scene scene = LoadScene(path);
        Replicate(scene, copies);
        const auto objectCount = static_cast<uint32_t>(scene.objects.size());
        const auto textureCount = static_cast<uint32_t>(scene.images.size());
        float distance = 1.0f;
        for (const Object& o : scene.objects)
            distance = std::max(distance, std::sqrt(o.sphere[0] * o.sphere[0] + o.sphere[1] * o.sphere[1] + o.sphere[2] * o.sphere[2]) + o.sphere[3]);
        distance *= 1.2f; // close enough that the outer objects leave the frustum

        const HWND hwnd = MakeWindow();
        rhi::SurfaceDesc surface;
        surface.native = {rhi::NativeHandles::Kind::Win32, hwnd, GetModuleHandleW(nullptr)};
        surface.pixelSize = [hwnd] {
            RECT r{};
            GetClientRect(hwnd, &r);
            return rhi::Extent2D{static_cast<uint32_t>(r.right), static_cast<uint32_t>(r.bottom)};
        };
        surface.vulkanInstanceExtensions = {"VK_KHR_surface", "VK_KHR_win32_surface"};
        const auto window = rhi::MakeNativeWindow(surface);

        rhi::DeviceConfig config;
        config.enableValidation = true;
        config.vsync = true;
        const auto device = rhi::CreateDevice(rhi::GraphicsAPI::Vulkan, config, window.get());
        const auto caps = device->GetCaps();
        if (!caps.bindless || !caps.indirectCount || !caps.compute)
            throw std::runtime_error("this GPU lacks bindless textures, indirect count or compute");
        if (textureCount > 256) throw std::runtime_error("more than 255 images: raise bindlessCapacity");

        const auto swapchain = device->CreateSwapchain(window.get(), {.preferredFormat = rhi::Format::BGRA8Srgb});

        const auto cull = rhi::ShaderProgram::LoadFile(*device, (shaders / "cull.rshader").string());
        const auto mesh = rhi::ShaderProgram::LoadFile(*device, (shaders / "mesh.rshader").string(), {.bindlessCapacity = 256});
        const auto cullPipeline = cull.CreateComputePipeline("cull");

        rhi::RenderPipelineDesc pipe;
        pipe.vertexBuffers = {
            {sizeof(Vertex), rhi::VertexStep::PerVertex, {{0, rhi::VertexFormat::Float32x3, 0},
                                                          {1, rhi::VertexFormat::Float32x3, 12},
                                                          {2, rhi::VertexFormat::Float32x2, 24}}},
            {sizeof(uint32_t), rhi::VertexStep::PerInstance, {{3, rhi::VertexFormat::UInt32, 0}}}};
        pipe.primitive.cull = rhi::CullMode::None;
        pipe.depthStencil.format = rhi::Format::Depth32Float;
        pipe.depthStencil.depthWrite = true;
        pipe.depthStencil.depthCompare = rhi::CompareOp::Less;
        pipe.colorTargets = {{swapchain->GetFormat()}};
        const auto pipeline = mesh.CreatePipeline(pipe);

        std::vector<uint32_t> ids(objectCount);
        for (uint32_t i = 0; i < objectCount; ++i) ids[i] = i;
        const auto vertices = Upload(*device, scene.vertices, rhi::BufferUsage::Vertex, "vertices");
        const auto indices = Upload(*device, scene.indices, rhi::BufferUsage::Index, "indices");
        const auto idStream = Upload(*device, ids, rhi::BufferUsage::Vertex, "object ids");
        const auto objects = Upload(*device, scene.objects, rhi::BufferUsage::Storage, "objects");
        const auto materials = Upload(*device, scene.materials, rhi::BufferUsage::Storage, "materials");
        // The draw count never changes: culled draws have instanceCount 0.
        const auto count = Upload(*device, std::vector<uint32_t>{objectCount}, rhi::BufferUsage::Indirect, "draw count");

        const auto sampler = device->CreateSampler({});
        rhi::BindGroupDesc table;
        table.layout = mesh.SetLayout(1);
        table.variableCountEntries = textureCount;
        for (uint32_t i = 0; i < textureCount; ++i) {
            const Image& image = scene.images[i];
            rhi::BindGroupEntry entry;
            entry.binding = 0;
            entry.arrayElement = i;
            entry.texture = device->CreateTexture(
                {.width = image.width, .height = image.height, .format = rhi::Format::RGBA8Srgb,
                 .usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst, .name = "base color"},
                std::as_bytes(std::span(image.rgba)));
            table.entries.push_back(entry);
        }
        const auto textureTable = device->CreateBindGroup(table);

        struct Frame { rhi::BufferHandle camera, draws; rhi::BindGroupHandle cull, mesh; } frames[kFrames];
        for (Frame& f : frames) {
            f.camera = device->CreateBuffer({.size = sizeof(Camera), .usage = rhi::BufferUsage::Uniform | rhi::BufferUsage::CopyDst, .name = "camera"}, {});
            f.draws = device->CreateBuffer({.size = objectCount * sizeof(rhi::DrawIndexedIndirectArgs),
                                            .usage = rhi::BufferUsage::Storage | rhi::BufferUsage::Indirect, .name = "draws"}, {});
            f.cull = cull.CreateBindGroup("camera", {{"camera", f.camera}, {"objects", objects}, {"draws", f.draws}});
            f.mesh = mesh.CreateBindGroup("camera", {{"camera", f.camera}, {"objects", objects},
                                                     {"materials", materials}, {"linearSampler", sampler}});
        }

        const auto commands = device->CreateCommandList();
        rhi::TextureHandle depth;
        uint32_t width = 0, height = 0;
        std::printf("%u objects, %u textures\n", objectCount, textureCount);

        for (uint64_t frameNumber = 0;; ++frameNumber) {
            MSG message;
            while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
                if (message.message == WM_QUIT) { device->WaitIdle(); return; }
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
            const rhi::Extent2D size = surface.pixelSize();
            if (!size.width || !size.height) { Sleep(10); continue; }
            if (size.width != width || size.height != height) {
                device->WaitIdle();
                swapchain->Resize(size.width, size.height);
                if (depth) device->Destroy(depth);
                width = size.width;
                height = size.height;
                depth = device->CreateTexture({.width = width, .height = height, .format = rhi::Format::Depth32Float,
                                               .usage = rhi::TextureUsage::DepthStencil, .name = "depth"}, {});
            }

            device->BeginFrame();
            const auto back = swapchain->Acquire();
            if (!back) { device->EndFrame(); Sleep(10); continue; }

            const Frame& frame = frames[frameNumber % kFrames];
            const Camera camera = MakeCamera(frameNumber * 0.005f, distance, static_cast<float>(width) / height, objectCount);
            device->WriteBuffer(frame.camera, 0, std::as_bytes(std::span(&camera, 1)));

            commands->BeginComputePass("cull");
            commands->SetComputePipeline(cullPipeline);
            commands->SetBindGroup(cull.SetIndex("camera"), frame.cull);
            commands->Dispatch((objectCount + 63) / 64);
            commands->EndComputePass();

            rhi::RenderPassDesc pass;
            pass.colorCount = 1;
            pass.colors[0].target = back->texture;
            pass.colors[0].clear = {0.02f, 0.02f, 0.03f, 1.0f};
            pass.depth.target = depth;
            commands->BeginRenderPass(pass);
            commands->SetPipeline(pipeline);
            commands->SetBindGroup(0, frame.mesh);
            commands->SetBindGroup(1, textureTable);
            commands->SetVertexBuffer(0, vertices);
            commands->SetVertexBuffer(1, idStream);
            commands->SetIndexBuffer(indices, rhi::IndexType::UInt32);
            commands->DrawIndexedIndirectCount(frame.draws, count, objectCount);
            commands->EndRenderPass();

            device->Submit(*commands);
            swapchain->Present();
            device->EndFrame();
        }
    }
}

int main(int argc, char** argv) {
    try {
        const std::string path = argc > 1 ? argv[1] : "resources/models/chest/metal_tool_chest_2k.gltf";
        const int copies = argc > 2 ? std::atoi(argv[2]) : 10;
        Run(path, static_cast<uint32_t>(std::clamp(copies, 1, 40)),
            std::filesystem::path(argv[0]).parent_path() / "shaders"); // built next to the executable
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "gpu_driven: %s\n", e.what());
        return 1;
    }
}
