// SPDX-License-Identifier: Apache-2.0
// Android shell: SDL3 window, audio and lifecycle; RhiForge on Vulkan or OpenGL ES.
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <SDL3/SDL_vulkan.h>

#include <cstring>
#include <exception>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

#include "RHI/CommandList.hpp"
#include "RHI/Device.hpp"
#include "RHI/Log.hpp"
#include "RHI/SurfaceDesc.hpp"
#include "RHI/Swapchain.hpp"
#include "Pong.hpp"
#include "Shaders.hpp"

namespace {

    constexpr size_t kMaxVertices = 60000;

    struct Gfx {
        rhi::GraphicsAPI api = rhi::GraphicsAPI::Vulkan;
        SDL_Window* window = nullptr;
        SDL_GLContext gl = nullptr;
        std::unique_ptr<rhi::NativeWindow> surface;
        std::unique_ptr<rhi::IDevice> device;
        std::unique_ptr<rhi::ISwapchain> swapchain;
        std::unique_ptr<rhi::ICommandList> commands;
        rhi::ShaderHandle vs, fs;
        rhi::PipelineLayoutHandle layout;
        rhi::PipelineHandle pipeline;
        std::vector<rhi::BufferHandle> vertices;   // one per frame in flight
        size_t frame = 0;
        int width = 0, height = 0;
    };

    struct App {
        Gfx gfx;
        pong::Game game;
        pong::Synth synth;
        SDL_AudioStream* audio = nullptr;
        std::vector<pong::Vertex> vertices;
        std::string statePath;
        bool running = true, foreground = true, surfaceLost = false;
        Uint64 last = 0;
    };

    rhi::Extent2D PixelSize(SDL_Window* window) {
        int w = 0, h = 0;
        SDL_GetWindowSizeInPixels(window, &w, &h);
        return {uint32_t(w), uint32_t(h)};
    }

    void DestroyGfx(Gfx& g) {
        if (g.device) {
            for (rhi::BufferHandle b : g.vertices) g.device->Destroy(b);
            if (g.pipeline) g.device->Destroy(g.pipeline);
            if (g.layout) g.device->Destroy(g.layout);
            if (g.fs) g.device->Destroy(g.fs);
            if (g.vs) g.device->Destroy(g.vs);
        }
        g.commands.reset();
        g.swapchain.reset();
        g.device.reset();
        g.surface.reset();
        if (g.gl) SDL_GL_DestroyContext(g.gl);
        if (g.window) SDL_DestroyWindow(g.window);
        g = Gfx{};
    }

    void BuildGfx(Gfx& g, rhi::GraphicsAPI api) {
        g.api = api;
        const bool vulkan = api == rhi::GraphicsAPI::Vulkan;
        if (!vulkan) {
            SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
            SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
            SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
        }
        g.window = SDL_CreateWindow("Rhiforge Pong", 1280, 720,
                                    SDL_WINDOW_FULLSCREEN | (vulkan ? SDL_WINDOW_VULKAN : SDL_WINDOW_OPENGL));
        if (!g.window) throw std::runtime_error(SDL_GetError());

        rhi::SurfaceDesc desc;
        desc.pixelSize = [&g] { return PixelSize(g.window); };
        if (vulkan) {
            Uint32 count = 0;
            const char* const* names = SDL_Vulkan_GetInstanceExtensions(&count);
            if (!names) throw std::runtime_error(SDL_GetError());
            desc.vulkanInstanceExtensions.assign(names, names + count);
            desc.createVulkanSurface = [&g](rhi::VulkanInstanceHandle instance, rhi::VulkanSurfaceHandle* out) {
                VkSurfaceKHR surface{};
                if (!SDL_Vulkan_CreateSurface(g.window, static_cast<VkInstance>(instance), nullptr, &surface)) return false;
                static_assert(sizeof(surface) == sizeof(*out), "VkSurfaceKHR is 64-bit on every ABI");
                std::memcpy(out, &surface, sizeof(surface));
                return true;
            };
        } else {
            desc.gl.createContext = [&g](const rhi::GLContextDesc&) {
                if (!g.gl) g.gl = SDL_GL_CreateContext(g.window);
                return g.gl && SDL_GL_MakeCurrent(g.window, g.gl);
            };
            desc.gl.setSwapInterval = [](int interval) { SDL_GL_SetSwapInterval(interval); };
            desc.gl.swapBuffers = [&g] { SDL_GL_SwapWindow(g.window); };
            desc.gl.getProcAddress = [](const char* name) { return reinterpret_cast<void*>(SDL_GL_GetProcAddress(name)); };
        }
        g.surface = rhi::MakeNativeWindow(std::move(desc));

        rhi::DeviceConfig config;
        g.device = rhi::CreateDevice(api, config, g.surface.get());
        g.device->BeginFrame();
        rhi::SwapchainDesc swap;
        swap.preferredFormat = rhi::Format::RGBA8Unorm;   // not sRGB: both backends show the same colors
        g.swapchain = g.device->CreateSwapchain(g.surface.get(), swap);

        rhi::ShaderDesc shader;
        shader.entryPoint = "main";
        shader.language = vulkan ? rhi::ShaderLanguage::SPIRV : rhi::ShaderLanguage::GLSL;
        shader.stage = rhi::ShaderStage::Vertex;
        shader.code = vulkan ? std::as_bytes(std::span(pong::shaders::kVertexSpirv))
                             : std::as_bytes(std::span(pong::shaders::kVertexEs, std::strlen(pong::shaders::kVertexEs)));
        g.vs = g.device->CreateShader(shader);
        shader.stage = rhi::ShaderStage::Fragment;
        shader.code = vulkan ? std::as_bytes(std::span(pong::shaders::kFragmentSpirv))
                             : std::as_bytes(std::span(pong::shaders::kFragmentEs, std::strlen(pong::shaders::kFragmentEs)));
        g.fs = g.device->CreateShader(shader);
        g.layout = g.device->CreatePipelineLayout(rhi::PipelineLayoutDesc{});

        rhi::VertexLayout stream;
        stream.stride = sizeof(pong::Vertex);
        stream.attributes = {{0, rhi::VertexFormat::Float32x3, 0},
                             {1, rhi::VertexFormat::Float32x3, 3 * sizeof(float)}};
        rhi::RenderPipelineDesc pipeline;
        pipeline.vertex = g.vs;
        pipeline.fragment = g.fs;
        pipeline.layout = g.layout;
        pipeline.vertexBuffers = {stream};
        pipeline.primitive.cull = rhi::CullMode::None;
        pipeline.colorTargets = {{g.swapchain->GetFormat()}};
        g.pipeline = g.device->CreateRenderPipeline(pipeline);
        if (!g.pipeline) throw std::runtime_error("pipeline creation failed");

        for (uint32_t i = 0; i < g.device->FramesInFlight(); ++i) {
            rhi::BufferDesc buffer;
            buffer.size = kMaxVertices * sizeof(pong::Vertex);
            buffer.usage = rhi::BufferUsage::Vertex | rhi::BufferUsage::CopyDst;
            buffer.memory = rhi::MemoryType::Upload;
            g.vertices.push_back(g.device->CreateBuffer(buffer));
        }
        g.commands = g.device->CreateCommandList();
        g.device->EndFrame();
    }

    // Tries `wanted` first, then the other backend.
    bool StartGfx(App& app, rhi::GraphicsAPI wanted) {
        const rhi::GraphicsAPI other = wanted == rhi::GraphicsAPI::Vulkan ? rhi::GraphicsAPI::OpenGL : rhi::GraphicsAPI::Vulkan;
        for (const rhi::GraphicsAPI api : {wanted, other}) {
            try {
                BuildGfx(app.gfx, api);
                app.surfaceLost = false;
                app.game.rendererName = api == rhi::GraphicsAPI::Vulkan ? "VULKAN" : "OPENGL";
                SDL_Log("renderer: %s", rhi::ToString(api));
                return true;
            } catch (const std::exception& error) {
                SDL_Log("%s unavailable: %s", rhi::ToString(api), error.what());
                if (app.gfx.device) app.gfx.device->EndFrame();
                DestroyGfx(app.gfx);
            }
        }
        return false;
    }

    void SaveState(App& app) {
        const std::string text = app.game.Save() + (app.gfx.api == rhi::GraphicsAPI::Vulkan ? "\nvulkan" : "\nopengl");
        if (!SDL_SaveFile(app.statePath.c_str(), text.data(), text.size())) SDL_Log("save failed: %s", SDL_GetError());
    }

    rhi::GraphicsAPI LoadState(App& app) {
        size_t size = 0;
        void* data = SDL_LoadFile(app.statePath.c_str(), &size);
        if (!data) return rhi::GraphicsAPI::Vulkan;
        const std::string text(static_cast<const char*>(data), size);
        SDL_free(data);
        app.game.Load(text);
        return text.find("\nopengl") != std::string::npos ? rhi::GraphicsAPI::OpenGL : rhi::GraphicsAPI::Vulkan;
    }

    // Lifecycle events must be handled inside the watch: Android may stop the thread as soon as it returns.
    bool Lifecycle(void* userdata, SDL_Event* event) {
        App& app = *static_cast<App*>(userdata);
        switch (event->type) {
            case SDL_EVENT_WILL_ENTER_BACKGROUND:
                SDL_Log("lifecycle: entering background");
                app.foreground = false;
                app.game.Pause();
                SaveState(app);
                if (app.audio) SDL_PauseAudioStreamDevice(app.audio);
                if (app.gfx.swapchain) { app.gfx.swapchain->OnSurfaceLost(); app.surfaceLost = true; }
                break;
            case SDL_EVENT_DID_ENTER_BACKGROUND: SDL_Log("lifecycle: in background"); break;
            case SDL_EVENT_WILL_ENTER_FOREGROUND: SDL_Log("lifecycle: returning"); break;
            case SDL_EVENT_DID_ENTER_FOREGROUND:
                SDL_Log("lifecycle: foreground");
                app.foreground = true;
                app.last = SDL_GetTicksNS();
                if (app.audio) SDL_ResumeAudioStreamDevice(app.audio);
                break;
            case SDL_EVENT_LOW_MEMORY:
                SDL_Log("lifecycle: low memory");
                SaveState(app);
                app.vertices.clear();
                app.vertices.shrink_to_fit();
                break;
            case SDL_EVENT_TERMINATING:
                SDL_Log("lifecycle: terminating");
                SaveState(app);
                app.running = false;
                break;
            default: break;
        }
        return true;
    }

    void SDLCALL FeedAudio(void* userdata, SDL_AudioStream* stream, int needed, int) {
        App& app = *static_cast<App*>(userdata);
        float chunk[512];
        while (needed > 0) {
            const int frames = SDL_min(int(sizeof(chunk) / sizeof(float)), (needed + 3) / 4);
            app.synth.Render(chunk, frames);
            SDL_PutAudioStreamData(stream, chunk, frames * int(sizeof(float)));
            needed -= frames * int(sizeof(float));
        }
    }

    void Events(App& app) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            switch (e.type) {
                case SDL_EVENT_QUIT: app.running = false; break;
                case SDL_EVENT_FINGER_DOWN: app.game.TouchDown(int64_t(e.tfinger.fingerID), e.tfinger.x, e.tfinger.y); break;
                case SDL_EVENT_FINGER_MOTION: app.game.TouchMove(int64_t(e.tfinger.fingerID), e.tfinger.x, e.tfinger.y); break;
                case SDL_EVENT_FINGER_UP:
                case SDL_EVENT_FINGER_CANCELED: app.game.TouchUp(int64_t(e.tfinger.fingerID)); break;
                case SDL_EVENT_KEY_DOWN: if (e.key.scancode == SDL_SCANCODE_AC_BACK && !e.key.repeat) app.game.Back(); break;
                case SDL_EVENT_WINDOW_FOCUS_LOST: app.game.Pause(); break;
                case SDL_EVENT_RENDER_DEVICE_RESET: {          // SDL had to replace a lost GL context
                    SDL_Log("lifecycle: graphics context lost, rebuilding");
                    const rhi::GraphicsAPI api = app.gfx.api;
                    DestroyGfx(app.gfx);
                    if (!StartGfx(app, api)) app.running = false;
                    break;
                }
                default: break;
            }
        }
    }

    void Render(App& app) {
        Gfx& g = app.gfx;
        if (app.surfaceLost) {                      // Android may hand the window back a little later
            try {
                g.swapchain->OnSurfaceCreated();
                app.surfaceLost = !g.swapchain->HasSurface();
            } catch (const std::exception& error) {
                SDL_Log("surface not ready: %s", error.what());
            }
            if (app.surfaceLost) { SDL_Delay(100); return; }
        }
        const rhi::Extent2D size = PixelSize(g.window);
        if (size.IsZero()) { SDL_Delay(50); return; }
        app.game.SetAspect(float(size.width) / float(size.height));

        g.device->BeginFrame();
        if (int(size.width) != g.width || int(size.height) != g.height) {
            g.width = int(size.width);
            g.height = int(size.height);
            g.swapchain->Resize(size.width, size.height);
        }
        const auto back = g.swapchain->Acquire();
        if (!back) { g.device->EndFrame(); SDL_Delay(10); return; }

        app.game.Draw(app.vertices);
        if (app.vertices.size() > kMaxVertices) app.vertices.resize(kMaxVertices);
        if (g.device->GetCaps().clipYDown)
            for (pong::Vertex& v : app.vertices) v.y = -v.y;
        const rhi::BufferHandle buffer = g.vertices[g.frame++ % g.vertices.size()];
        g.device->WriteBuffer(buffer, 0, std::as_bytes(std::span(app.vertices)));

        rhi::RenderPassDesc pass;
        pass.colors[0] = rhi::ColorAttachment{back->texture, {}, rhi::LoadOp::Clear, rhi::StoreOp::Store,
                                              {0.03f, 0.04f, 0.08f, 1.0f}};
        pass.colorCount = 1;
        g.commands->BeginRenderPass(pass);
        g.commands->SetPipeline(g.pipeline);
        g.commands->SetVertexBuffer(0, buffer);
        g.commands->Draw(uint32_t(app.vertices.size()));
        g.commands->EndRenderPass();
        g.device->Submit(*g.commands);
        g.swapchain->Present();
        g.device->EndFrame();
    }
}

int main(int, char**) {
    SDL_SetHint(SDL_HINT_ANDROID_TRAP_BACK_BUTTON, "1");
    SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");
    SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight");
    rhi::SetLogSink([](rhi::LogLevel level, std::string_view message) {
        SDL_Log("[rhi %s] %.*s", rhi::LogLevelName(level), int(message.size()), message.data());
    });
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO)) { SDL_Log("SDL_Init: %s", SDL_GetError()); return 1; }

    static App app;
    char* pref = SDL_GetPrefPath("Rhiforge", "Pong");
    app.statePath = std::string(pref ? pref : "") + "state.txt";
    SDL_free(pref);
    const rhi::GraphicsAPI wanted = LoadState(app);
    if (!StartGfx(app, wanted)) {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Pong", "Neither Vulkan nor OpenGL ES 3.0 works here.", nullptr);
        SDL_Quit();
        return 1;
    }

    const SDL_AudioSpec spec{SDL_AUDIO_F32, 1, 48000};
    app.audio = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, FeedAudio, &app);
    if (app.audio) SDL_ResumeAudioStreamDevice(app.audio);
    else SDL_Log("no audio: %s", SDL_GetError());
    app.game.sound = [](pong::Sfx s, float pitch) {
        SDL_LockAudioStream(app.audio);          // the callback runs under this lock
        app.synth.Play(s, pitch);
        SDL_UnlockAudioStream(app.audio);
    };
    SDL_AddEventWatch(Lifecycle, &app);

    app.last = SDL_GetTicksNS();
    while (app.running && !app.game.quitRequested) {
        Events(app);
        if (!app.running) break;
        if (!app.foreground) { SDL_Delay(50); continue; }

        const Uint64 now = SDL_GetTicksNS();
        const float dt = float(SDL_min(double(now - app.last) * 1e-9, 0.05));
        app.last = now;
        app.game.Update(dt);
        SDL_LockAudioStream(app.audio);
        app.synth.sfxOn = app.game.sfxOn;
        app.synth.musicOn = app.game.musicOn && app.game.state != pong::Game::State::Paused;
        SDL_UnlockAudioStream(app.audio);

        if (app.game.switchRendererRequested) {
            app.game.switchRendererRequested = false;
            const rhi::GraphicsAPI next = app.gfx.api == rhi::GraphicsAPI::Vulkan ? rhi::GraphicsAPI::OpenGL
                                                                                  : rhi::GraphicsAPI::Vulkan;
            DestroyGfx(app.gfx);
            if (!StartGfx(app, next)) break;
            SaveState(app);
        }
        try {
            Render(app);
        } catch (const std::exception& error) {       // e.g. device lost: rebuild once, else give up
            SDL_Log("render failed: %s - rebuilding", error.what());
            const rhi::GraphicsAPI api = app.gfx.api;
            DestroyGfx(app.gfx);
            if (!StartGfx(app, api)) break;
        }
    }

    SaveState(app);
    SDL_RemoveEventWatch(Lifecycle, &app);
    if (app.audio) SDL_DestroyAudioStream(app.audio);
    DestroyGfx(app.gfx);
    SDL_Quit();
    return 0;
}
