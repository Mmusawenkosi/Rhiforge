// SPDX-License-Identifier: Apache-2.0
// Solar system: SDL3 window, sdl3webgpu surface, RhiForge WebGPU. Browser first, runs on desktop too.
#define SDL_MAIN_HANDLED
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <webgpu/webgpu.h>

#if RHIFORGE_HAS_SDL3WEBGPU
    #include "sdl3webgpu.h"
#endif
#if defined(__EMSCRIPTEN__)
    #include <emscripten.h>
#endif

#include <ctime>
#include <exception>
#include <memory>
#include <span>
#include <stdexcept>

#include "RHI/CommandList.hpp"
#include "RHI/Device.hpp"
#include "RHI/Log.hpp"
#include "RHI/SurfaceDesc.hpp"
#include "RHI/Swapchain.hpp"
#include "SlangShaders.hpp"
#include "SolarShaderPack.hpp"
#include "SolarSim.hpp"

namespace {

    struct App {
        SDL_Window* window = nullptr;
        std::unique_ptr<rhi::NativeWindow> surface;
        std::unique_ptr<rhi::IDevice> device;
        std::unique_ptr<rhi::ISwapchain> swapchain;
        std::unique_ptr<rhi::ICommandList> commands;
        rhi::ShaderHandle vs, fs;
        rhi::PipelineLayoutHandle layout;
        rhi::PipelineHandle pipeline;
        rhi::BufferHandle corners;
        rhi::BufferHandle instances;

        solar::Scene scene;
        solar::Camera camera;
        double days = 0, daysPerSecond = 8, seconds = 0;
        Uint64 last = 0;
        double hudTimer = 1;
        int width = 0, height = 0;
        bool paused = false, dragging = false, running = true;

        rhi::Extent2D PixelSize() const {
            int w = 0, h = 0;
            SDL_GetWindowSizeInPixels(window, &w, &h);
            return {uint32_t(w), uint32_t(h)};
        }
    };

    double Today() { return (double(std::time(nullptr)) - 946728000.0) / 86400.0; }   // days since J2000

    void Create(App& app) {
        rhi::SurfaceDesc desc;
        desc.pixelSize = [&app] { return app.PixelSize(); };
#if defined(__EMSCRIPTEN__)
        desc.native.kind = rhi::NativeHandles::Kind::WebCanvas;
        desc.native.canvas = "#canvas";
#endif
#if RHIFORGE_HAS_SDL3WEBGPU
        desc.createWebGPUSurface = [&app](void* instance) -> void* {
            return SDL_GetWGPUSurface(static_cast<WGPUInstance>(instance), app.window);
        };
#endif
        app.surface = rhi::MakeNativeWindow(std::move(desc));

        rhi::DeviceConfig config;
        config.enableValidation = true;
        app.device = rhi::CreateDevice(rhi::GraphicsAPI::WebGPU, config, app.surface.get());
        app.device->BeginFrame();

        rhi::SwapchainDesc swap;
        swap.preferredFormat = rhi::Format::BGRA8Unorm;
        app.swapchain = app.device->CreateSwapchain(app.surface.get(), swap);

        if (!examples::CreateShaders(*app.device, app.device->GetAPI(), std::span(SolarShaderPack),
                                     "solar", app.vs, app.fs))
            throw std::runtime_error("cannot create Slang solar-system shaders");
        app.layout = app.device->CreatePipelineLayout(rhi::PipelineLayoutDesc{});

        constexpr float kCorners[] = {-1, -1, 1, -1, 1, 1, -1, -1, 1, 1, -1, 1};
        app.corners = app.device->CreateBuffer(
            {.size = sizeof(kCorners), .usage = rhi::BufferUsage::Vertex, .name = "quad corners"},
            std::as_bytes(std::span(kCorners)));

        rhi::VertexLayout corners;
        corners.stride = 2 * sizeof(float);
        corners.attributes = {{0, rhi::VertexFormat::Float32x2, 0}};

        rhi::VertexLayout stream;
        stream.stride = sizeof(solar::Sprite);
        stream.step = rhi::VertexStep::PerInstance;
        for (uint32_t i = 0; i < 4; ++i)
            stream.attributes.push_back({i + 1, rhi::VertexFormat::Float32x4, i * 4 * uint32_t(sizeof(float))});

        rhi::ColorTargetState target;
        target.format = app.swapchain->GetFormat();
        target.blendEnable = true;
        target.srcColor = rhi::BlendFactor::One;
        target.dstColor = rhi::BlendFactor::OneMinusSrcAlpha;
        target.srcAlpha = rhi::BlendFactor::One;
        target.dstAlpha = rhi::BlendFactor::OneMinusSrcAlpha;

        rhi::RenderPipelineDesc pipeline;
        pipeline.vertex = app.vs;
        pipeline.fragment = app.fs;
        pipeline.layout = app.layout;
        pipeline.vertexBuffers = {corners, stream};
        pipeline.primitive.cull = rhi::CullMode::None;
        pipeline.colorTargets = {target};
        pipeline.name = "solar";
        app.pipeline = app.device->CreateRenderPipeline(pipeline);
        if (!app.pipeline) throw std::runtime_error("pipeline creation failed");

        rhi::BufferDesc buffer;
        buffer.size = solar::Scene::kMaxSprites * sizeof(solar::Sprite);
        buffer.usage = rhi::BufferUsage::Vertex | rhi::BufferUsage::CopyDst;
        buffer.memory = rhi::MemoryType::GpuOnly;
        buffer.name = "sprites";
        app.instances = app.device->CreateBuffer(buffer);
        app.commands = app.device->CreateCommandList();
        app.device->EndFrame();
        app.days = Today();
        app.last = SDL_GetTicksNS();
    }

    void Key(App& app, SDL_Keycode key) {
        if (key >= SDLK_0 && key <= SDLK_8) {
            app.camera.focus = int(key - SDLK_0);
            app.camera.distance = app.camera.focus ? 14.0f : 72.0f;
        }
        else if (key == SDLK_SPACE) app.paused = !app.paused;
        else if (key == SDLK_UP) app.daysPerSecond = SDL_clamp(app.daysPerSecond * 2, -4096.0, 4096.0);
        else if (key == SDLK_DOWN) app.daysPerSecond = SDL_clamp(app.daysPerSecond / 2, -4096.0, 4096.0);
        else if (key == SDLK_R) app.daysPerSecond = -app.daysPerSecond;
        else if (key == SDLK_O) app.camera.orbits = !app.camera.orbits;
        else if (key == SDLK_T) app.days = Today();
#if !defined(__EMSCRIPTEN__)
        else if (key == SDLK_ESCAPE) app.running = false;
#endif
    }

    void ShowStatus(App& app) {
        char date[32], text[160];
        solar::DateText(app.days, date, sizeof(date));
        const char* focus = app.camera.focus ? solar::kPlanets[size_t(app.camera.focus - 1)].name : "Sun";
        if (app.paused) SDL_snprintf(text, sizeof(text), "%s  |  paused  |  %s", date, focus);
        else SDL_snprintf(text, sizeof(text), "%s  |  %g days/s  |  %s", date, app.daysPerSecond, focus);
#if defined(__EMSCRIPTEN__)
        EM_ASM({ const hud = document.getElementById('status'); if (hud) hud.textContent = UTF8ToString($0); }, text);
#else
        SDL_SetWindowTitle(app.window, text);
#endif
    }

    void Frame(App& app) {
        SDL_Event event;
        while (SDL_PollEvent(&event)) {
            if (event.type == SDL_EVENT_QUIT) app.running = false;
            else if (event.type == SDL_EVENT_KEY_DOWN) Key(app, event.key.key);
            else if (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN) app.dragging = true;
            else if (event.type == SDL_EVENT_MOUSE_BUTTON_UP) app.dragging = false;
            else if (event.type == SDL_EVENT_MOUSE_MOTION && app.dragging) {
                app.camera.yaw += event.motion.xrel * 0.006f;
                app.camera.pitch = SDL_clamp(app.camera.pitch + event.motion.yrel * 0.006f, -1.55f, 1.55f);
            } else if (event.type == SDL_EVENT_MOUSE_WHEEL && event.wheel.y != 0) {
                app.camera.distance = SDL_clamp(app.camera.distance * (event.wheel.y > 0 ? 0.88f : 1.14f), 4.0f, 250.0f);
            }
        }

        const Uint64 now = SDL_GetTicksNS();
        const double dt = SDL_min(double(now - app.last) * 1e-9, 0.1);
        app.last = now;
        app.seconds += dt;
        if (!app.paused) app.days += dt * app.daysPerSecond;
        if ((app.hudTimer += dt) > 0.2) { app.hudTimer = 0; ShowStatus(app); }

        const rhi::Extent2D size = app.PixelSize();
        if (size.IsZero()) return;
        app.device->BeginFrame();
        if (int(size.width) != app.width || int(size.height) != app.height) {
            app.width = int(size.width);
            app.height = int(size.height);
            app.swapchain->Resize(size.width, size.height);
        }
        const auto back = app.swapchain->Acquire();
        if (!back) { app.device->EndFrame(); return; }

        app.scene.Build(app.days, app.seconds, app.camera, app.width, app.height);
        const auto& sprites = app.scene.Sprites();
        app.device->WriteBuffer(app.instances, 0, std::as_bytes(std::span(sprites)));

        rhi::RenderPassDesc pass;
        pass.colors[0] = rhi::ColorAttachment{back->texture, {}, rhi::LoadOp::Clear, rhi::StoreOp::Store,
                                              {0.012f, 0.016f, 0.035f, 1.0f}};
        pass.colorCount = 1;
        pass.name = "solar";
        app.commands->BeginRenderPass(pass);
        app.commands->SetPipeline(app.pipeline);
        app.commands->SetVertexBuffer(0, app.corners);
        app.commands->SetVertexBuffer(1, app.instances);
        app.commands->Draw(6, uint32_t(sprites.size()));
        app.commands->EndRenderPass();
        app.device->Submit(*app.commands);
        app.swapchain->Present();
        app.device->EndFrame();
    }

    void Destroy(App& app) {
        if (app.device) {
            app.device->Destroy(app.corners);
            app.device->Destroy(app.instances);
            app.device->Destroy(app.pipeline);
            app.device->Destroy(app.layout);
            app.device->Destroy(app.fs);
            app.device->Destroy(app.vs);
            app.commands.reset();
            app.swapchain.reset();
            app.device.reset();
        }
        app.surface.reset();
    }
}

int main(int, char**) {
    SDL_SetMainReady();
    rhi::SetLogSink([](rhi::LogLevel level, std::string_view message) {
        SDL_Log("[rhi %s] %.*s", rhi::LogLevelName(level), int(message.size()), message.data());
    });
    if (!SDL_Init(SDL_INIT_VIDEO)) { SDL_Log("SDL_Init failed: %s", SDL_GetError()); return 1; }

    static App app;   // outlives main() in the browser
    app.window = SDL_CreateWindow("Solar system", 1280, 720, SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (!app.window) { SDL_Log("SDL_CreateWindow failed: %s", SDL_GetError()); return 1; }
    try {
        Create(app);
    } catch (const std::exception& error) {
        SDL_Log("cannot start: %s", error.what());
#if defined(__EMSCRIPTEN__)
        EM_ASM({ document.getElementById('status').textContent = 'Cannot start WebGPU: ' + UTF8ToString($0); }, error.what());
#else
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Solar system", error.what(), app.window);
#endif
        return 1;
    }

#if defined(__EMSCRIPTEN__)
    emscripten_set_main_loop_arg([](void* state) { Frame(*static_cast<App*>(state)); }, &app, 0, false);
#else
    while (app.running) Frame(app);
    Destroy(app);
    SDL_DestroyWindow(app.window);
    SDL_Quit();
#endif
    return 0;
}
