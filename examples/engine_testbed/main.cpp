#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <string>
#include <thread>
#include "RHI/GpuInfo.hpp"
#include "RHI/Log.hpp"
#include "RHI/Swapchain.hpp"
#include "RHI/software/SoftwareSettings.hpp"
#include "platform/Platform.hpp"
#include "profile/FpsCounter.hpp"
#include "profile/Profiler.hpp"
#include "render/Overlay.hpp"
#include "scenes/Registry.hpp"
#include "test/Image.hpp"
#include "test/TestRunner.hpp"

#if defined(__EMSCRIPTEN__)
#include <emscripten.h>
EM_ASYNC_JS(void, NextBrowserFrame, (), { await new Promise(requestAnimationFrame); });
#endif

namespace {
    int g_errors = 0; // any RHI error (validation included) fails the run

    struct Options {
#if defined(__EMSCRIPTEN__)
        rhi::GraphicsAPI api = rhi::GraphicsAPI::WebGPU;
#else
        rhi::GraphicsAPI api = rhi::GraphicsAPI::OpenGL;
#endif
        int width = 1280, height = 720, frames = 0; // frames 0 = until quit (headless: 120)
        bool headless = false, vsync = false, overlay = true, validation = false;
        float scale = 1.0f;
        std::string screenshot, scene = "clear_triangle";
        std::string test; // empty = play
        std::string references = TESTBED_REFERENCE_DIR, output = "testbed-output";
        int tolerance = 2;
        bool list = false, update = false, corrupt = false, gpuInfo = false;
        std::string bench, json = "run.json", trace;
        int warmup = 60, count = 0;
    };
    constexpr const char* kUsage =
        "testbed [--backend software|null|vulkan|d3d12|d3d11|opengl|webgpu|webgl1] [--size WxH] [--frames N] [--headless] [--vsync]\n"
        "        [--sw-scale 0..1 (0 = adaptive)] [--no-overlay] [--validation] [--screenshot out.ppm]\n"
        "        [--list] [--scene name]\n"
        "testbed --gpu-info [--backend name]   (the full capability report, on stdout)\n"
        "testbed --test all|name [--backend software|null|vulkan|...] [--tolerance 0..255] [--references dir]\n"
        "        [--out dir] [--update-references] [--corrupt-pixel]\n"
        "testbed --bench scene [--frames 600] [--warmup 60] [--count N] [--out run.json] [--trace t.json]\n";

    Options Parse(int argc, char** argv) {
        Options o;
        for (int i = 1; i < argc; ++i) {
            const std::string a = argv[i];
            const auto value = [&]() -> std::string {
                if (i + 1 >= argc) throw std::runtime_error(a + " needs a value");
                return argv[++i];
            };
            if (a == "--backend") {
                const auto v = value();
                if (v == "software") o.api = rhi::GraphicsAPI::Software;
                else if (v == "null") o.api = rhi::GraphicsAPI::None;
                else if (v == "vulkan") o.api = rhi::GraphicsAPI::Vulkan;
                else if (v == "d3d12") o.api = rhi::GraphicsAPI::D3D12;
                else if (v == "d3d11") o.api = rhi::GraphicsAPI::D3D11;
                else if (v == "opengl") o.api = rhi::GraphicsAPI::OpenGL;
                else if (v == "webgpu") o.api = rhi::GraphicsAPI::WebGPU;
                else if (v == "webgl1") o.api = rhi::GraphicsAPI::WebGL1;
                else throw std::runtime_error("unknown backend " + v);
            }
            else if (a == "--size") {
                if (std::sscanf(value().c_str(), "%dx%d", &o.width, &o.height) != 2 || o.width < 1 || o.height < 1 || o.width > 8192 || o.height > 8192)
                    throw std::runtime_error("--size wants WxH, 1..8192");
            }
            else if (a == "--frames") o.frames = std::atoi(value().c_str());
            else if (a == "--sw-scale") o.scale = static_cast<float>(std::atof(value().c_str()));
            else if (a == "--screenshot") o.screenshot = value();
            else if (a == "--headless") o.headless = true;
            else if (a == "--scene") o.scene = value();
            else if (a == "--list") o.list = true;
            else if (a == "--gpu-info") o.gpuInfo = true;
            else if (a == "--test") o.test = value();
            else if (a == "--references") o.references = value();
            else if (a == "--out") o.output = o.json = value();
            else if (a == "--bench") o.bench = value();
            else if (a == "--trace") o.trace = value();
            else if (a == "--warmup") o.warmup = std::max(0, std::atoi(value().c_str()));
            else if (a == "--count") o.count = std::clamp(std::atoi(value().c_str()), 0, 100000);
            else if (a == "--tolerance") {
                const std::string v = value();
                if (v.empty() || v.size() > 3 || v.find_first_not_of("0123456789") != std::string::npos || std::stoi(v) > 255)
                    throw std::runtime_error("--tolerance wants 0..255");
                o.tolerance = std::stoi(v);
            }
            else if (a == "--update-references") o.update = true;
            else if (a == "--corrupt-pixel") o.corrupt = true;
            else if (a == "--vsync") o.vsync = true;
            else if (a == "--no-overlay") o.overlay = false;
            else if (a == "--validation") o.validation = true;
            else throw std::runtime_error("unknown option " + a);
        }
        if (o.test.empty() && (o.update || o.corrupt)) throw std::runtime_error("that option needs --test");
        if (!o.bench.empty()) {
            o.scene = o.bench;
            o.overlay = false;
            o.vsync = false;
            if (o.validation) throw std::runtime_error("do not benchmark with --validation");
            if (o.frames <= 0) o.frames = 600;
            o.frames += o.warmup;
        }
        if (o.headless && o.frames <= 0) o.frames = 120;
        return o;
    }

    // Every DeviceCaps field, in the report's "key : value" layout (tools/compare_caps.py reads it).
    std::string FormatCaps(const rhi::DeviceCaps& caps) {
        std::string out = "\n  -- DeviceCaps --\n";
        const auto line = [&](const char* name, uint32_t value) { out += std::string("    ") + name + " : " + std::to_string(value) + "\n"; };
#define CAP(field) line(#field, static_cast<uint32_t>(caps.field))
        CAP(clipDepthZeroToOne);
        CAP(clipYDown);
        CAP(minUniformOffsetAlignment);
        CAP(maxTexture2D);
        CAP(maxColorAttachments);
        CAP(maxBindGroups);
        CAP(msaaMask);
        CAP(depthResolve);
        CAP(copyRowPitchAlignment);
        CAP(compute);
        CAP(sampledDepth);
        CAP(storageBuffers);
        CAP(storageTextures);
        CAP(instancing);
        CAP(anisotropy);
        CAP(timestampQueries);
        CAP(pipelineStatistics);
        CAP(asyncReadback);
        CAP(maxPushConstantsSize);
        CAP(indirectDraw);
        CAP(indirectFirstInstance);
        CAP(readback);
        CAP(maxComputeWorkGroupCount);
        CAP(textureCompressionBC);
        CAP(textureCompressionASTC);
        CAP(asyncCompute);
        CAP(timelineSemaphore);
        CAP(pipelineLibraries);
        CAP(multiview);
        CAP(storageInputOutput16);
        CAP(bufferDeviceAddress);
        CAP(dynamicRendering);
        CAP(synchronization2);
        CAP(hostImageCopy);
        CAP(bindless);
        CAP(maxBindlessResources);
        CAP(indirectCount);
        CAP(dispatchIndirect);
        CAP(fragmentShadingRate);
        CAP(rayTracing);
        CAP(meshShaders);
        CAP(memoryBudget);
        CAP(sparseResidency);
        CAP(hdr10Output);
#undef CAP
        out += "    apiVersion : " + std::to_string(caps.apiVersion >> 22) + "." + std::to_string((caps.apiVersion >> 12) & 0x3ff) + "\n";
        return out;
    }

    int Run(const Options& o) {
        using namespace testbed;
        using Clock = std::chrono::steady_clock;
        if (o.list) {
            for (const SceneEntry& entry : Scenes()) std::printf("%s\n", entry.name);
            return 0;
        }
        if (o.gpuInfo) {
            std::unique_ptr<Platform> hidden; // as in test mode
            if (o.api != rhi::GraphicsAPI::Software && o.api != rhi::GraphicsAPI::None)
                hidden = CreateWindowPlatform(320, 180, false, o.api, true);
            auto device = rhi::CreateDevice(o.api, {}, hidden ? hidden->Window() : nullptr);
            std::printf("%s\n%s", rhi::FormatGpuInfo(device->GetGpuInfo(), true).c_str(), FormatCaps(device->GetCaps()).c_str());
            return 0;
        }
        if (!o.test.empty()) {
            std::unique_ptr<Platform> hidden;
            // D3D and OpenGL cannot create a device without a window, so every GPU backend gets a hidden one.
            // Vulkan tests run headless too, so they work in builds without SDL.
            if (o.api != rhi::GraphicsAPI::Software && o.api != rhi::GraphicsAPI::None && o.api != rhi::GraphicsAPI::Vulkan)
                hidden = CreateWindowPlatform(320, 180, false, o.api, true);
            return RunTests({.api = o.api, .scene = o.test, .window = hidden ? hidden->Window() : nullptr, .references = o.references, .output = o.output,
                             .tolerance = o.tolerance, .update = o.update, .corruptPixel = o.corrupt}, g_errors);
        }
        const SceneEntry* entry = nullptr;
        for (const SceneEntry& s : Scenes())
            if (o.scene == s.name) entry = &s;
        if (!entry) throw std::runtime_error("no scene called " + o.scene);
        std::unique_ptr<Platform> platform;
        if (!o.headless) platform = CreateWindowPlatform(o.width, o.height, o.vsync, o.api);

#if !defined(__EMSCRIPTEN__)
        auto software = rhi::Software::GetSettings();
        software.renderScale = o.scale; // the library default is adaptive, which would distort FPS
        rhi::Software::SetSettings(software);
#endif

        rhi::DeviceConfig config;
        config.enableValidation = o.validation;
        config.vsync = o.vsync; // some backends (WebGPU) read it here, not from the swapchain
        auto device = rhi::CreateDevice(o.api, config, platform ? platform->Window() : nullptr);
        rhi::Format format = rhi::Format::BGRA8Unorm;
        std::unique_ptr<rhi::ISwapchain> swapchain;
        if (platform && o.api != rhi::GraphicsAPI::None) {
            swapchain = device->CreateSwapchain(platform->Window(), {.preferredFormat = format, .vsync = o.vsync});
            format = swapchain->GetFormat();
        }
        Context context{*device, format, o.api};

        auto scene = entry->make();
        std::string why;
        if (!scene->Supported(device->GetCaps(), why)) { std::printf("%s: skipped: %s\n", scene->Name(), why.c_str()); return 0; }
        scene->SetCount(o.count);
        scene->Setup(context);
        Overlay overlay;
        overlay.Setup(*device, o.api, format);

        // Null has nothing to show, and headless has no window: both render into their own texture.
        rhi::TextureHandle offscreen;
        rhi::Extent2D size{static_cast<uint32_t>(o.width), static_cast<uint32_t>(o.height)};
        if (!swapchain)
            offscreen = device->CreateTexture({.width = size.width, .height = size.height, .format = format,
                                               .usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::CopySrc,
                                               .name = "testbed.offscreen"}, {});

        auto commands = device->CreateCommandList();
        FpsCounter fps;
        constexpr double kStep = 1.0 / 60.0;
        double accumulator = 0;
        auto previous = Clock::now();
        std::string text = "FPS 0";
        rhi::TextureHandle last = offscreen;
        rhi::Extent2D lastSize = size;
        int frame = 0;
        std::unique_ptr<Profiler> profiler;
        if (!o.bench.empty()) profiler = std::make_unique<Profiler>(*device, o.warmup);

        while ((o.frames <= 0 || frame < o.frames) && (!platform || platform->Poll())) {
            const auto now = Clock::now();
            const double elapsed = std::chrono::duration<double>(now - previous).count();
            previous = now;
            if (frame > 0 && fps.Tick(elapsed)) {
                char line[64];
                std::snprintf(line, sizeof(line), "FPS %.0f  %.2f MS", fps.Fps(), fps.Ms());
                text = line;
                if (platform) platform->SetTitle(std::string("Testbed | ") + rhi::ToString(o.api) + " | " + text);
            }
            if (o.headless) scene->Update(kStep); // one step per frame: repeatable
            else {
                accumulator += std::min(elapsed, 0.25);
                for (; accumulator >= kStep; accumulator -= kStep) scene->Update(kStep);
            }

            rhi::TextureHandle target = offscreen;
            device->BeginFrame();
            if (swapchain) {
                const auto pixels = platform->PixelSize();
                // Only on a real change: resizing can rebuild every back buffer.
                if (pixels.width && pixels.height && (pixels.width != size.width || pixels.height != size.height))
                    swapchain->Resize(pixels.width, pixels.height);
                const auto back = pixels.width && pixels.height ? swapchain->Acquire() : std::nullopt;
                if (!back) { // minimised: do not spin, and do not count it as a frame
                    device->EndFrame();
#if defined(__EMSCRIPTEN__)
                    NextBrowserFrame();
#else
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
#endif
                    continue;
                }
                target = back->texture;
                size = {back->width, back->height};
            }
            if (profiler) profiler->BeginFrame(*commands, frame);
            scene->Render(context, *commands, target);
            if (profiler) profiler->EndPass(*commands);
            if (o.overlay) overlay.Draw(*device, *commands, target, size, text);
            device->Submit(*commands);
            if (swapchain) swapchain->Present();
            device->EndFrame();
            if (profiler) profiler->EndFrame(std::chrono::duration<double, std::milli>(Clock::now() - now).count());
            last = target;
            lastSize = size;
            ++frame;
#if defined(__EMSCRIPTEN__)
            NextBrowserFrame(); // the browser presents, and drives the loop, between frames
#endif
        }

        device->WaitIdle();
        if (profiler) {
            profiler->Write({o.scene, rhi::ToString(o.api), size.width, size.height, o.warmup, o.count}, o.json, o.trace);
            profiler.reset();
        }
        if (!o.screenshot.empty() && frame > 0) WritePpm(o.screenshot, ReadImage(*device, last, lastSize));
        std::printf("%s: %d frames on %s\n", scene->Name(), frame, rhi::ToString(o.api));
        swapchain.reset();
        commands.reset();
        overlay.Teardown(*device);
        scene->Teardown(context);
        if (offscreen.IsValid()) device->Destroy(offscreen);
        device.reset(); // before the window
        if (g_errors) { std::fprintf(stderr, "testbed: %d RHI errors\n", g_errors); return 1; }
        return 0;
    }
}

int main(int argc, char** argv) {
    rhi::SetLogSink([](rhi::LogLevel level, std::string_view message) {
        if (level == rhi::LogLevel::Error) ++g_errors;
        std::fprintf(stderr, "[rhi %s] %.*s\n", rhi::LogLevelName(level), static_cast<int>(message.size()), message.data());
    });
    try {
        return Run(Parse(argc, argv));
    } catch (const std::exception& e) {
        std::fprintf(stderr, "testbed: %s\n%s", e.what(), kUsage);
        return 1;
    }
}
