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

#include <cstring>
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
#include "SolarSim.hpp"

namespace {

    constexpr const char* kShader = R"wgsl(
struct V {
    @builtin(position) position: vec4f,
    @location(0) uv: vec2f,
    @location(1) color: vec4f,
    @location(2) light: vec4f,
    @location(3) params: vec4f,
};

@vertex fn vs(@builtin(vertex_index) index: u32, @location(0) rect: vec4f, @location(1) color: vec4f,
              @location(2) light: vec4f, @location(3) params: vec4f) -> V {
    var corners = array<vec2f, 6>(vec2f(-1.0, -1.0), vec2f(1.0, -1.0), vec2f(1.0, 1.0),
                                  vec2f(-1.0, -1.0), vec2f(1.0, 1.0), vec2f(-1.0, 1.0));
    let corner = corners[index];
    var out: V;
    out.position = vec4f(rect.xy + corner * rect.zw, 0.0, 1.0);
    out.uv = corner;
    out.color = color;
    out.light = light;
    out.params = params;
    return out;
}

fn noise(p: vec3f) -> f32 {
    return sin(p.x * 3.1 + sin(p.y * 4.3)) * sin(p.y * 3.7 + sin(p.z * 5.1)) * sin(p.z * 2.9 + sin(p.x * 4.7));
}

// Colors are premultiplied: alpha 0 with a color adds light (the glows).
@fragment fn fs(v: V) -> @location(0) vec4f {
    let r = length(v.uv);
    let edge = fwidth(r);
    let kind = i32(v.light.w + 0.5);

    if (kind == 0) {
        let a = v.color.a * clamp(1.0 - r * r, 0.0, 1.0);
        return vec4f(v.color.rgb * a, a);
    }
    if (kind == 3) {
        let t = v.params.z;
        let p = vec3f(v.uv * 14.0, t * 0.4);
        let disc = 1.0 - smoothstep(0.31 - edge, 0.31 + edge, r);
        let surface = vec3f(1.0, 0.78, 0.32) + vec3f(0.14, 0.10, 0.02) * (noise(p) + noise(p * 2.3));
        let glow = v.color.rgb * pow(clamp(1.0 - r, 0.0, 1.0), 2.6) * (1.25 + 0.06 * sin(t * 1.7));
        return vec4f(surface * disc + glow * (1.0 - disc), disc);
    }

    let coverage = 1.0 - smoothstep(1.0 - edge, 1.0 + edge, r);
    let n = vec3f(v.uv, sqrt(max(1.0 - r * r, 0.0)));
    let spin = v.params.z;
    let p = vec3f(n.x * cos(spin) + n.z * sin(spin), n.y, n.z * cos(spin) - n.x * sin(spin));
    let day = max(dot(n, v.light.xyz), 0.0);
    let rim = pow(1.0 - n.z, 2.5);
    var color: vec3f;

    if (kind == 2) {
        let height = noise(p * 1.3 + 2.0) + 0.5 * noise(p * 2.9) + 0.25 * noise(p * 6.1);
        let land = smoothstep(0.05, 0.12, height);
        var ground = mix(v.color.rgb, mix(vec3f(0.18, 0.50, 0.20), vec3f(0.62, 0.52, 0.30), clamp(height, 0.0, 1.0)), land);
        ground = mix(ground, vec3f(0.95), smoothstep(0.82, 0.9, abs(p.y)));
        let clouds = smoothstep(0.2, 0.75, noise(p * 2.2 + 5.0) + 0.5 * noise(p * 4.7));
        ground = mix(ground, vec3f(1.0), clouds * 0.75);
        let cities = land * step(0.55, noise(p * 14.0)) * (1.0 - smoothstep(0.0, 0.15, day));
        color = ground * (0.05 + day) + vec3f(1.0, 0.75, 0.35) * cities * 0.8
              + vec3f(0.25, 0.55, 1.0) * rim * (0.15 + day);
    } else {
        let warp = noise(p * 2.0 + v.params.w);
        let stripes = sin(p.y * v.params.y + warp * 2.0);
        let speckle = noise(p * 4.0 + v.params.w * 3.0);
        let surface = v.color.rgb * (1.0 + v.params.x * (stripes + speckle));
        color = surface * (0.05 + day) + v.color.rgb * rim * day * 0.4;
    }
    return vec4f(color * coverage, coverage);
}
)wgsl";

    struct App {
        SDL_Window* window = nullptr;
        std::unique_ptr<rhi::NativeWindow> surface;
        std::unique_ptr<rhi::IDevice> device;
        std::unique_ptr<rhi::ISwapchain> swapchain;
        std::unique_ptr<rhi::ICommandList> commands;
        rhi::ShaderHandle vs, fs;
        rhi::PipelineLayoutHandle layout;
        rhi::PipelineHandle pipeline;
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

        rhi::ShaderDesc shader;
        shader.language = rhi::ShaderLanguage::WGSL;
        shader.code = std::as_bytes(std::span(kShader, std::strlen(kShader)));
        shader.stage = rhi::ShaderStage::Vertex;
        shader.entryPoint = "vs";
        app.vs = app.device->CreateShader(shader);
        shader.stage = rhi::ShaderStage::Fragment;
        shader.entryPoint = "fs";
        app.fs = app.device->CreateShader(shader);
        app.layout = app.device->CreatePipelineLayout(rhi::PipelineLayoutDesc{});

        rhi::VertexLayout stream;
        stream.stride = sizeof(solar::Sprite);
        stream.step = rhi::VertexStep::PerInstance;
        for (uint32_t i = 0; i < 4; ++i)
            stream.attributes.push_back({i, rhi::VertexFormat::Float32x4, i * 4 * uint32_t(sizeof(float))});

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
        pipeline.vertexBuffers = {stream};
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
        app.commands->SetVertexBuffer(0, app.instances);
        app.commands->Draw(6, uint32_t(sprites.size()));
        app.commands->EndRenderPass();
        app.device->Submit(*app.commands);
        app.swapchain->Present();
        app.device->EndFrame();
    }

    void Destroy(App& app) {
        if (app.device) {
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
