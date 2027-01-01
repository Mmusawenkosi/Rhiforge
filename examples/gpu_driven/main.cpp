// GPU-driven renderer: compute frustum culling writes the indirect draws. Backends with
// indirect-count and texture-array support render them in one multi-draw call.
//
//   gpu_driven [model.gltf|model.glb] [copies-per-axis] [vulkan|d3d12|d3d11|opengl|webgpu]
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <windowsx.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>

#include "RHI/CommandList.hpp"
#include "RHI/Device.hpp"
#include "RHI/Log.hpp"
#include "RHI/ShaderPack.hpp"
#include "RHI/SurfaceDesc.hpp"
#include "RHI/Swapchain.hpp"
#include "Scene.hpp"

namespace {
    constexpr uint32_t kFrames = 3; // at least as many as the backend keeps in flight

#ifndef WGL_CONTEXT_MAJOR_VERSION_ARB
#define WGL_CONTEXT_MAJOR_VERSION_ARB 0x2091
#define WGL_CONTEXT_MINOR_VERSION_ARB 0x2092
#define WGL_CONTEXT_PROFILE_MASK_ARB 0x2094
#define WGL_CONTEXT_CORE_PROFILE_BIT_ARB 0x00000001
#endif

    struct Camera { float viewProj[4][4]; float planes[6][4]; uint32_t objectCount, useFirstInstance, pad[2]; };
    struct FlyCamera {
        float position[3]{};
        float yaw = 0.0f;
        float pitch = 0.0f;
        float moveSpeed = 1.0f;
        bool looking = false;
        bool switchBackend = false;
        WINDOWPLACEMENT placement{}; // carried over to the next backend's window
    };

    struct Win32GLContext {
        HWND window = nullptr;
        HDC dc = nullptr;
        HGLRC context = nullptr;
        HMODULE opengl32 = nullptr;

        ~Win32GLContext() {
            if (context) {
                wglMakeCurrent(nullptr, nullptr);
                wglDeleteContext(context);
            }
            if (dc && window) ReleaseDC(window, dc);
            if (opengl32) FreeLibrary(opengl32);
        }

        bool Create(const rhi::GLContextDesc& requested) {
            if (!dc) dc = GetDC(window);
            if (!dc) return false;
            if (!GetPixelFormat(dc)) {
                PIXELFORMATDESCRIPTOR pfd{};
                pfd.nSize = sizeof(pfd);
                pfd.nVersion = 1;
                pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
                pfd.iPixelType = PFD_TYPE_RGBA;
                pfd.cColorBits = 32;
                pfd.cDepthBits = 24;
                pfd.cStencilBits = 8;
                pfd.iLayerType = PFD_MAIN_PLANE;
                const int format = ChoosePixelFormat(dc, &pfd);
                if (!format || !SetPixelFormat(dc, format, &pfd)) return false;
            }

            HGLRC bootstrap = wglCreateContext(dc);
            if (!bootstrap || !wglMakeCurrent(dc, bootstrap)) {
                if (bootstrap) wglDeleteContext(bootstrap);
                return false;
            }
            using CreateContextAttribs = HGLRC(WINAPI*)(HDC, HGLRC, const int*);
            const auto createAttribs = reinterpret_cast<CreateContextAttribs>(
                wglGetProcAddress("wglCreateContextAttribsARB"));
            int major = requested.major, minor = requested.minor;
            if (major < 4 || (major == 4 && minor < 3)) {
                major = 4;
                minor = 3;
            }
            const int attributes[] = {
                WGL_CONTEXT_MAJOR_VERSION_ARB, major,
                WGL_CONTEXT_MINOR_VERSION_ARB, minor,
                WGL_CONTEXT_PROFILE_MASK_ARB, WGL_CONTEXT_CORE_PROFILE_BIT_ARB,
                0};
            HGLRC modern = createAttribs ? createAttribs(dc, nullptr, attributes) : nullptr;
            wglMakeCurrent(nullptr, nullptr);
            wglDeleteContext(bootstrap);
            if (!modern || !wglMakeCurrent(dc, modern)) {
                if (modern) wglDeleteContext(modern);
                return false;
            }
            context = modern;
            return true;
        }

        void* GetProcAddress(const char* name) {
            const PROC proc = wglGetProcAddress(name);
            const uintptr_t value = reinterpret_cast<uintptr_t>(proc);
            if (proc && value > 3 && value != UINTPTR_MAX) return reinterpret_cast<void*>(proc);
            if (!opengl32) opengl32 = LoadLibraryW(L"opengl32.dll");
            return opengl32 ? reinterpret_cast<void*>(::GetProcAddress(opengl32, name)) : nullptr;
        }

        void SetSwapInterval(int interval) {
            using SwapInterval = BOOL(WINAPI*)(int);
            const auto swapInterval = reinterpret_cast<SwapInterval>(GetProcAddress("wglSwapIntervalEXT"));
            if (swapInterval) swapInterval(interval);
        }

        void SwapBuffers() {
            if (dc) ::SwapBuffers(dc);
        }
    };

    LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
        if (message == WM_NCCREATE) {
            const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lparam);
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
        }
        auto* camera = reinterpret_cast<FlyCamera*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        switch (message) {
            case WM_KEYDOWN:
                if (camera && wparam == VK_F2 && !(lparam & (1LL << 30))) {
                    camera->switchBackend = true;
                    return 0;
                }
                break;
            case WM_RBUTTONDOWN:
                if (camera) {
                    camera->looking = true;
                    SetCapture(window);
                    RECT client{};
                    GetClientRect(window, &client);
                    POINT center{(client.right - client.left) / 2, (client.bottom - client.top) / 2};
                    ClientToScreen(window, &center);
                    SetCursorPos(center.x, center.y);
                }
                return 0;
            case WM_RBUTTONUP:
                if (camera) camera->looking = false;
                if (GetCapture() == window) ReleaseCapture();
                return 0;
            case WM_MOUSEMOVE:
                if (camera && camera->looking) {
                    RECT client{};
                    GetClientRect(window, &client);
                    POINT center{(client.right - client.left) / 2, (client.bottom - client.top) / 2};
                    const int dx = GET_X_LPARAM(lparam) - center.x;
                    const int dy = GET_Y_LPARAM(lparam) - center.y;
                    camera->yaw += dx * 0.0025f;
                    camera->pitch = std::clamp(camera->pitch - dy * 0.0025f, -1.55f, 1.55f);
                    ClientToScreen(window, &center);
                    SetCursorPos(center.x, center.y);
                    return 0;
                }
                break;
            case WM_SETCURSOR:
                if (camera && camera->looking) {
                    SetCursor(nullptr);
                    return TRUE;
                }
                break;
            case WM_KILLFOCUS:
                if (camera) camera->looking = false;
                if (GetCapture() == window) ReleaseCapture();
                break;
            case WM_CAPTURECHANGED:
                if (camera) camera->looking = false;
                break;
            case WM_DESTROY:
                if (camera) PostQuitMessage(0); // detached windows are destroyed by a backend switch
                return 0;
        }
        return DefWindowProcW(window, message, wparam, lparam);
    }

    HWND MakeWindow(FlyCamera& camera) {
        WNDCLASSW wc{};
        wc.lpfnWndProc = WindowProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        wc.lpszClassName = L"RhiGpuDriven";
        RegisterClassW(&wc);
        HWND window = CreateWindowExW(0, wc.lpszClassName, L"RhiForge: GPU driven", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                                      CW_USEDEFAULT, CW_USEDEFAULT, 1280, 720, nullptr, nullptr, wc.hInstance, &camera);
        if (!window) throw std::runtime_error("cannot create a window");
        return window;
    }

    // One window per backend: an HWND takes a pixel format only once, and after a DXGI flip-model
    // swapchain (D3D11 / D3D12) OpenGL presents to it are no longer shown.
    struct BackendWindow {
        HWND& window;
        FlyCamera& camera;

        BackendWindow(HWND& target, FlyCamera& state) : window(target), camera(state) {
            window = MakeWindow(camera);
            if (camera.placement.length) SetWindowPlacement(window, &camera.placement);
            SetForegroundWindow(window);
        }

        ~BackendWindow() {
            camera.looking = false;
            if (IsWindow(window)) {
                camera.placement.length = sizeof(camera.placement);
                GetWindowPlacement(window, &camera.placement);
                SetWindowLongPtrW(window, GWLP_USERDATA, 0);
                DestroyWindow(window);
            }
            window = nullptr;
        }
    };

    Camera MakeCamera(const FlyCamera& camera, float aspect, uint32_t objects,
                      bool clipDepthZeroToOne, bool clipYDown, bool useFirstInstance) {
        const float cosPitch = std::cos(camera.pitch);
        const float forward[3] = {std::sin(camera.yaw) * cosPitch, std::sin(camera.pitch),
                                  -std::cos(camera.yaw) * cosPitch};
        const float back[3] = {-forward[0], -forward[1], -forward[2]};
        const float right[3] = {std::cos(camera.yaw), 0, std::sin(camera.yaw)};
        const float up[3] = {back[1] * right[2] - back[2] * right[1], back[2] * right[0] - back[0] * right[2],
                             back[0] * right[1] - back[1] * right[0]};
        const float f = 1.7f, zn = 0.05f, zf = camera.moveSpeed * 80.0f;
        const float view[4][4] = {
            {right[0], right[1], right[2], -(right[0] * camera.position[0] + right[1] * camera.position[1] + right[2] * camera.position[2])},
            {up[0], up[1], up[2], -(up[0] * camera.position[0] + up[1] * camera.position[1] + up[2] * camera.position[2])},
            {back[0], back[1], back[2], -(back[0] * camera.position[0] + back[1] * camera.position[1] + back[2] * camera.position[2])},
            {0, 0, 0, 1}};
        const float depthScale = clipDepthZeroToOne ? zf / (zn - zf) : (zf + zn) / (zn - zf);
        const float depthOffset = clipDepthZeroToOne ? zn * zf / (zn - zf) : 2.0f * zn * zf / (zn - zf);
        const float proj[4][4] = {{f / aspect, 0, 0, 0}, {0, clipYDown ? -f : f, 0, 0},
                                  {0, 0, depthScale, depthOffset}, {0, 0, -1, 0}};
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
            c.planes[4][j] = clipDepthZeroToOne ? c.viewProj[2][j] : w + c.viewProj[2][j];
            c.planes[5][j] = w - c.viewProj[2][j];
        }
        for (auto& p : c.planes) {
            const float length = std::sqrt(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
            for (float& v : p) v /= length;
        }
        c.objectCount = objects;
        c.useFirstInstance = useFirstInstance ? 1u : 0u;
        return c;
    }

    void UpdateFlyCamera(FlyCamera& camera, HWND window, float deltaSeconds) {
        if (GetForegroundWindow() != window) return;
        const auto down = [](int key) { return (GetAsyncKeyState(key) & 0x8000) != 0; };
        const float forward = static_cast<float>(down('W')) - static_cast<float>(down('S'));
        const float right = static_cast<float>(down('D')) - static_cast<float>(down('A'));
        const float vertical = static_cast<float>(down('E')) - static_cast<float>(down('Q'));
        float move[3] = {
            std::sin(camera.yaw) * forward + std::cos(camera.yaw) * right,
            vertical,
            -std::cos(camera.yaw) * forward + std::sin(camera.yaw) * right};
        const float length = std::sqrt(move[0] * move[0] + move[1] * move[1] + move[2] * move[2]);
        if (length > 0.0f) {
            const float speed = camera.moveSpeed * (down(VK_SHIFT) ? 4.0f : 1.0f);
            for (int i = 0; i < 3; ++i) camera.position[i] += move[i] / length * speed * deltaSeconds;
        }
    }

    const wchar_t* BackendName(rhi::GraphicsAPI api) {
        switch (api) {
            case rhi::GraphicsAPI::Vulkan: return L"Vulkan";
            case rhi::GraphicsAPI::D3D12: return L"D3D12";
            case rhi::GraphicsAPI::D3D11: return L"D3D11";
            case rhi::GraphicsAPI::OpenGL: return L"OpenGL";
            case rhi::GraphicsAPI::WebGPU: return L"WebGPU";
            default: return L"Unknown";
        }
    }

    template<class T>
    rhi::BufferHandle Upload(rhi::IDevice& device, const std::vector<T>& data, rhi::BufferUsage usage, const char* name) {
        const auto bytes = std::as_bytes(std::span(data));
        return device.CreateBuffer({.size = bytes.size(), .usage = usage, .name = name}, bytes);
    }

    bool Run(const std::string& path, uint32_t copies, const std::filesystem::path& shaders,
             rhi::GraphicsAPI api, HWND& hwnd, FlyCamera& flyCamera, bool& cameraInitialized) {
        Scene scene = LoadScene(path);
        Replicate(scene, copies);
        const auto objectCount = static_cast<uint32_t>(scene.objects.size());
        const auto textureCount = static_cast<uint32_t>(scene.images.size());
        for (const Object& o : scene.objects)
            if (o.material >= scene.materials.size() || scene.materials[o.material].texture >= textureCount)
                throw std::runtime_error("object refers to an invalid material texture");
        // Objects sharing a texture are adjacent, so each texture needs only one multi-draw.
        std::ranges::stable_sort(scene.objects, {}, [&](const Object& o) { return scene.materials[o.material].texture; });
        std::vector<uint32_t> objectTextures(objectCount);
        for (uint32_t i = 0; i < objectCount; ++i) objectTextures[i] = scene.materials[scene.objects[i].material].texture;
        float distance = 1.0f;
        for (const Object& o : scene.objects)
            distance = std::max(distance, std::sqrt(o.sphere[0] * o.sphere[0] + o.sphere[1] * o.sphere[1] + o.sphere[2] * o.sphere[2]) + o.sphere[3]);
        distance *= 1.2f; // close enough that the outer objects leave the frustum

        if (!cameraInitialized) {
            flyCamera.position[1] = distance * std::sin(0.35f);
            flyCamera.position[2] = distance * std::cos(0.35f);
            flyCamera.pitch = -0.35f;
            flyCamera.moveSpeed = std::max(1.0f, distance * 0.35f);
            cameraInitialized = true;
        }
        const BackendWindow windowOwner(hwnd, flyCamera); // outlives the GL context and the device
        Win32GLContext glContext;
        glContext.window = hwnd;
        SetWindowTextW(hwnd, (std::wstring(L"RhiForge: GPU driven (") + BackendName(api) + L")").c_str());
        rhi::SurfaceDesc surface;
        surface.native = {rhi::NativeHandles::Kind::Win32, hwnd, GetModuleHandleW(nullptr)};
        surface.pixelSize = [hwnd] {
            RECT r{};
            GetClientRect(hwnd, &r);
            return rhi::Extent2D{static_cast<uint32_t>(r.right), static_cast<uint32_t>(r.bottom)};
        };
        surface.vulkanInstanceExtensions = {"VK_KHR_surface", "VK_KHR_win32_surface"};
        surface.gl.createContext = [&glContext](const rhi::GLContextDesc& desc) { return glContext.Create(desc); };
        surface.gl.setSwapInterval = [&glContext](int interval) { glContext.SetSwapInterval(interval); };
        surface.gl.swapBuffers = [&glContext] { glContext.SwapBuffers(); };
        surface.gl.getProcAddress = [&glContext](const char* name) { return glContext.GetProcAddress(name); };
        const auto window = rhi::MakeNativeWindow(surface);

        rhi::DeviceConfig config;
        config.enableValidation = true;
        config.vsync = true;
        const auto device = rhi::CreateDevice(api, config, window.get());
        const auto caps = device->GetCaps();
        const bool d3d12 = api == rhi::GraphicsAPI::D3D12;
        if (!caps.compute || !caps.storageBuffers || !caps.indirectDraw)
            throw std::runtime_error("GPU-driven rendering requires compute shaders, storage buffers, and indexed indirect draws");
        const uint32_t textureCapacity = d3d12 ? 256u : std::min(256u, caps.maxBindlessResources);
        const bool useTextureArray =
            (d3d12 && textureCount <= textureCapacity)
            || (api == rhi::GraphicsAPI::Vulkan && caps.bindless && textureCapacity > 0 && textureCount <= textureCapacity);
        const bool useGroupedDraw = !useTextureArray && caps.multiDrawIndirect;
        const bool useFirstInstance = useGroupedDraw || (useTextureArray && caps.indirectFirstInstance);
        const bool useMultiDraw = useTextureArray && useFirstInstance && caps.indirectCount;

        const auto swapchain = device->CreateSwapchain(window.get(), {.preferredFormat = rhi::Format::BGRA8Srgb});

        const auto cull = rhi::ShaderProgram::LoadFile(*device, (shaders / "cull.rshader").string());
        const char* meshShader = useTextureArray ? (d3d12 ? "mesh_d3d12.rshader" : "mesh.rshader") : "mesh_single_texture.rshader";
        const auto mesh = rhi::ShaderProgram::LoadFile(*device, (shaders / meshShader).string(),
                                                       {.bindlessCapacity = useTextureArray && !d3d12 ? textureCapacity : 0});
        const auto cullPipeline = cull.CreateComputePipeline("cull");
        if (!cullPipeline) throw std::runtime_error("failed to create GPU-driven culling pipeline");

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
        if (!pipeline) throw std::runtime_error("failed to create GPU-driven mesh pipeline");

        std::vector<uint32_t> ids(objectCount);
        for (uint32_t i = 0; i < objectCount; ++i) ids[i] = i;
        const auto vertices = Upload(*device, scene.vertices, rhi::BufferUsage::Vertex, "vertices");
        const auto indices = Upload(*device, scene.indices, rhi::BufferUsage::Index, "indices");
        const auto idStream = Upload(*device, ids, rhi::BufferUsage::Vertex, "object ids");
        const auto objects = Upload(*device, scene.objects, rhi::BufferUsage::Storage, "objects");
        const size_t objectBytes = scene.objects.size() * sizeof(Object);
        const size_t materialBytes = scene.materials.size() * sizeof(Material);
        std::vector<uint32_t> sceneData((objectBytes + materialBytes) / sizeof(uint32_t));
        auto* sceneDataBytes = reinterpret_cast<std::byte*>(sceneData.data());
        std::memcpy(sceneDataBytes, scene.objects.data(), objectBytes);
        std::memcpy(sceneDataBytes + objectBytes, scene.materials.data(), materialBytes);
        const auto meshScene = Upload(*device, sceneData, rhi::BufferUsage::Storage, "mesh scene data");

        const auto sampler = device->CreateSampler({});
        std::vector<rhi::TextureHandle> textures;
        textures.reserve(textureCount);
        for (uint32_t i = 0; i < textureCount; ++i) {
            const Image& image = scene.images[i];
            textures.push_back(device->CreateTexture(
                {.width = image.width, .height = image.height, .format = rhi::Format::RGBA8Srgb,
                 .usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::CopyDst, .name = "base color"},
                std::as_bytes(std::span(image.rgba))));
        }
        rhi::BindGroupHandle textureTable;
        std::vector<rhi::BindGroupHandle> textureGroups;
        if (useTextureArray) {
            rhi::BindGroupDesc table;
            table.layout = mesh.SetLayout(1);
            if (!d3d12) table.variableCountEntries = textureCount;
            table.entries.push_back({.binding = 0, .sampler = sampler});
            for (uint32_t i = 0; i < textureCount; ++i) {
                rhi::BindGroupEntry entry;
                entry.binding = 1;
                entry.arrayElement = i;
                entry.texture = textures[i];
                table.entries.push_back(entry);
            }
            textureTable = device->CreateBindGroup(table);
        } else {
            textureGroups.reserve(textureCount);
            for (const auto texture : textures) {
                rhi::BindGroupDesc group;
                group.layout = mesh.SetLayout(1);
                group.entries.push_back({.binding = 1, .sampler = sampler});
                group.entries.push_back({.binding = 0, .texture = texture});
                textureGroups.push_back(device->CreateBindGroup(group));
            }
        }
        rhi::BufferHandle count;
        if (useMultiDraw) {
            // The draw count never changes: culled draws have instanceCount 0.
            count = Upload(*device, std::vector<uint32_t>{objectCount}, rhi::BufferUsage::Indirect, "draw count");
        }

        struct Frame { rhi::BufferHandle camera, draws; rhi::BindGroupHandle cull, mesh; } frames[kFrames];
        for (Frame& f : frames) {
            f.camera = device->CreateBuffer({.size = sizeof(Camera), .usage = rhi::BufferUsage::Uniform | rhi::BufferUsage::CopyDst, .name = "camera"}, {});
            f.draws = device->CreateBuffer({.size = objectCount * sizeof(rhi::DrawIndexedIndirectArgs),
                                            .usage = rhi::BufferUsage::Storage | rhi::BufferUsage::Indirect, .name = "draws"}, {});
            f.cull = cull.CreateBindGroup("camera", {{"camera", f.camera}, {"objects", objects}, {"draws", f.draws}});
            f.mesh = mesh.CreateBindGroup("camera", {{"camera", f.camera}, {"sceneData", meshScene}});
        }

        const auto commands = device->CreateCommandList();
        rhi::TextureHandle depth;
        uint32_t width = 0, height = 0;
        std::printf("%u objects, %u textures (%s, %s)\n", objectCount, textureCount,
                    useTextureArray ? "texture array" : "per-draw textures",
                    useMultiDraw ? "multi-draw indirect" : useGroupedDraw ? "multi-draw indirect per texture" : "per-object indirect");

        auto fpsWindowStart = std::chrono::steady_clock::now();
        auto previousFrameStart = fpsWindowStart;
        uint32_t framesSinceTitleUpdate = 0;
        for (uint64_t frameNumber = 0;; ++frameNumber) {
            MSG message;
            while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
                if (message.message == WM_QUIT) { device->WaitIdle(); return false; }
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
            if (flyCamera.switchBackend) {
                flyCamera.switchBackend = false;
                device->WaitIdle();
                return true;
            }
            const auto frameStart = std::chrono::steady_clock::now();
            const float deltaSeconds = std::min(
                std::chrono::duration<float>(frameStart - previousFrameStart).count(), 0.1f);
            previousFrameStart = frameStart;
            UpdateFlyCamera(flyCamera, hwnd, deltaSeconds);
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
            const Camera camera = MakeCamera(flyCamera, static_cast<float>(width) / height, objectCount,
                                             caps.clipDepthZeroToOne, caps.clipYDown, useFirstInstance);
            device->WriteBuffer(frame.camera, 0, std::as_bytes(std::span(&camera, 1)));

            commands->BeginComputePass("frustum culling");
            commands->SetComputePipeline(cullPipeline);
            commands->SetBindGroup(0, frame.cull);
            commands->Dispatch((objectCount + 63) / 64, 1, 1);
            commands->EndComputePass();

            rhi::RenderPassDesc pass;
            pass.colorCount = 1;
            pass.colors[0].target = back->texture;
            pass.colors[0].clear = {0.02f, 0.02f, 0.03f, 1.0f};
            pass.depth.target = depth;
            commands->BeginRenderPass(pass);
            commands->SetPipeline(pipeline);
            commands->SetBindGroup(0, frame.mesh);
            commands->SetVertexBuffer(0, vertices);
            commands->SetIndexBuffer(indices, rhi::IndexType::UInt32);
            if (useTextureArray) commands->SetBindGroup(1, textureTable);
            if (useMultiDraw) {
                commands->SetVertexBuffer(1, idStream);
                commands->DrawIndexedIndirectCount(frame.draws, count, objectCount, 0, 0);
            } else if (useGroupedDraw) {
                commands->SetVertexBuffer(1, idStream);
                for (uint32_t first = 0, end = 0; first < objectCount; first = end) {
                    while (end < objectCount && objectTextures[end] == objectTextures[first]) ++end;
                    commands->SetBindGroup(1, textureGroups[objectTextures[first]]);
                    commands->MultiDrawIndexedIndirect(frame.draws, end - first,
                                                       uint64_t(first) * sizeof(rhi::DrawIndexedIndirectArgs));
                }
            } else {
                for (uint32_t i = 0; i < objectCount; ++i) {
                    if (!useTextureArray) commands->SetBindGroup(1, textureGroups[objectTextures[i]]);
                    commands->SetVertexBuffer(1, idStream, useFirstInstance ? 0 : uint64_t(i) * sizeof(uint32_t));
                    commands->DrawIndexedIndirect(frame.draws, uint64_t(i) * sizeof(rhi::DrawIndexedIndirectArgs));
                }
            }
            commands->EndRenderPass();

            device->Submit(*commands);
            swapchain->Present();
            device->EndFrame();

            ++framesSinceTitleUpdate;
            const auto now = std::chrono::steady_clock::now();
            const std::chrono::duration<double> elapsed = now - fpsWindowStart;
            if (elapsed.count() >= 1.0) {
                const auto fps = static_cast<uint32_t>(std::lround(framesSinceTitleUpdate / elapsed.count()));
                const std::wstring title = std::wstring(L"RhiForge: GPU driven (") + BackendName(api)
                    + L") - " + std::to_wstring(fps) + L" FPS";
                SetWindowTextW(hwnd, title.c_str());
                fpsWindowStart = now;
                framesSinceTitleUpdate = 0;
            }
        }
    }
}

int main(int argc, char** argv) {
    try {
        if (argc > 4) throw std::runtime_error("usage: gpu_driven [model.gltf|model.glb] [copies-per-axis] [vulkan|d3d12|d3d11|opengl|webgpu]");
        const std::string backend = argc > 3 ? argv[3] : "vulkan";
        const std::array<rhi::GraphicsAPI, 5> apis = {
            rhi::GraphicsAPI::Vulkan, rhi::GraphicsAPI::D3D12, rhi::GraphicsAPI::D3D11,
            rhi::GraphicsAPI::OpenGL, rhi::GraphicsAPI::WebGPU};
        const auto requested = std::ranges::find_if(apis, [&](rhi::GraphicsAPI api) {
            return backend == (api == rhi::GraphicsAPI::Vulkan ? "vulkan"
                : api == rhi::GraphicsAPI::D3D12 ? "d3d12"
                : api == rhi::GraphicsAPI::D3D11 ? "d3d11"
                : api == rhi::GraphicsAPI::OpenGL ? "opengl" : "webgpu");
        });
        if (requested == apis.end())
            throw std::runtime_error("backend must be vulkan, d3d12, d3d11, opengl, or webgpu");
        size_t backendIndex = static_cast<size_t>(requested - apis.begin());
        const std::string path = argc > 1 ? argv[1] : "resources/models/chest/metal_tool_chest_2k.gltf";
        const int copies = argc > 2 ? std::atoi(argv[2]) : 10;
        const auto shaders = std::filesystem::path(argv[0]).parent_path() / "shaders";
        const uint32_t safeCopies = static_cast<uint32_t>(std::clamp(copies, 1, 40));
        HWND hwnd = nullptr;
        FlyCamera camera;
        bool cameraInitialized = false;
        bool running = true;
        while (running) {
            bool switched = false;
            bool started = false;
            for (size_t attempt = 0; attempt < apis.size(); ++attempt) {
                const size_t candidate = (backendIndex + attempt) % apis.size();
                try {
                    backendIndex = candidate;
                    switched = Run(path, safeCopies, shaders, apis[candidate], hwnd, camera, cameraInitialized);
                    started = true;
                    if (!switched) running = false;
                    else backendIndex = (candidate + 1) % apis.size();
                    break;
                } catch (const std::exception& error) {
                    std::fprintf(stderr, "gpu_driven (%ls): %s\n", BackendName(apis[candidate]), error.what());
                }
            }
            if (!started) throw std::runtime_error("no backend could start the GPU-driven example");
        }
        if (hwnd && IsWindow(hwnd)) DestroyWindow(hwnd);
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "gpu_driven: %s\n", e.what());
        return 1;
    }
}
