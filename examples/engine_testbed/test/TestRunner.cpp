#include "test/TestRunner.hpp"
#include <cstdio>
#include <filesystem>
#include <stdexcept>
#include <string>
#include "RHI/Env.hpp"
#include "scenes/Registry.hpp"
#include "test/Image.hpp"
#include "test/InternalChecks.hpp"

namespace testbed {
    namespace {
        // Fixed so that results never depend on the command line or the machine's speed.
        constexpr rhi::Extent2D kSize{320, 180};
        constexpr int kFrames = 30;
        constexpr double kStep = 1.0 / 60.0;
        constexpr auto kFormat = rhi::Format::BGRA8Unorm;

        enum class Result { Pass, Fail, Skip };

        // TITAN_EXPECT_DEVICE=llvmpipe: a GPU backend run on any other device is a failure.
        void RequireExpectedDevice(const rhi::IDevice& device, rhi::GraphicsAPI api) {
            if (api == rhi::GraphicsAPI::None || api == rhi::GraphicsAPI::Software) return;
            const std::string expected = rhi::detail::EnvValue("TITAN_EXPECT_DEVICE").value_or("");
            if (expected.empty()) return;
            const std::string name = device.GetGpuInfo().deviceName;
            if (name.find(expected) == std::string::npos)
                throw std::runtime_error("TITAN_EXPECT_DEVICE=" + expected + " but got '" + name + "'");
        }

        Result RunScene(const SceneEntry& entry, const TestOptions& o, const int& errors) {
            namespace fs = std::filesystem;
            const int errorsBefore = errors;
            // A fresh device per scene, so one scene cannot affect the next.
            rhi::DeviceConfig config;
            config.enableValidation = true;
            auto device = rhi::CreateDevice(o.api, config, o.window);
            RequireExpectedDevice(*device, o.api);
            auto scene = entry.make();
            std::string why;
            if (!scene->Supported(device->GetCaps(), why)) {
                std::printf("SKIP %s: %s\n", entry.name, why.c_str());
                return Result::Skip;
            }
            Context context{*device, kFormat, o.api};
            scene->Setup(context);
            const auto target = device->CreateTexture({.width = kSize.width, .height = kSize.height, .format = kFormat,
                .usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::CopySrc, .name = "testbed.test"}, {});
            auto commands = device->CreateCommandList();
            for (int frame = 0; frame < kFrames; ++frame) {
                scene->Update(kStep);
                device->BeginFrame();
                scene->Render(context, *commands, target);
                device->Submit(*commands);
                device->EndFrame();
            }
            device->WaitIdle();
            const bool hasPixels = o.api != rhi::GraphicsAPI::None;
            Image actual;
            if (hasPixels) actual = ReadImage(*device, target, kSize);
            commands.reset();
            scene->Teardown(context);
            device->Destroy(target);
            scene.reset();
            device.reset(); // before counting: validation also reports problems at destruction

            if (errors != errorsBefore) {
                std::printf("FAIL %s: %d RHI errors\n", entry.name, errors - errorsBefore);
                return Result::Fail;
            }
            if (!hasPixels) {
                std::printf("SKIP %s: Null draws no pixels (API calls ran without errors)\n", entry.name);
                return Result::Skip;
            }

            if (o.corruptPixel) actual.rgb[actual.rgb.size() / 2] ^= 0x80;
            const std::string reference = (fs::path(o.references) / (std::string(entry.name) + ".ppm")).string();
            if (o.update) {
                fs::create_directories(o.references);
                WritePpm(reference, actual);
                std::printf("WROTE %s\n", reference.c_str());
                return Result::Pass;
            }
            Image expected, diff;
            const bool found = ReadPpm(reference, expected);
            const Difference d = found ? Compare(expected, actual, o.tolerance, &diff) : Difference{};
            if (found && d.Passed()) {
                std::printf("PASS %s (largest channel difference %d)\n", entry.name, d.worst);
                return Result::Pass;
            }
            fs::create_directories(o.output);
            const std::string base = (fs::path(o.output) / entry.name).string();
            WritePpm(base + ".actual.ppm", actual);
            if (!found) std::printf("FAIL %s: no readable reference at %s\n", entry.name, reference.c_str());
            else if (!d.sizeMatches) std::printf("FAIL %s: reference has a different size\n", entry.name);
            else {
                WritePpm(base + ".diff.ppm", diff);
                std::printf("FAIL %s: %llu pixels differ, largest channel difference %d\n", entry.name,
                            static_cast<unsigned long long>(d.pixels), d.worst);
            }
            std::printf("     images in %s\n", o.output.c_str());
            return Result::Fail;
        }
    }

    namespace {
        Result RunCheck(const Check& check, const TestOptions& o, const int& errors) {
            if (o.api == rhi::GraphicsAPI::None) {
                std::printf("SKIP %s: Null draws no pixels\n", check.name);
                return Result::Skip;
            }
            const int errorsBefore = errors;
            rhi::DeviceConfig config;
            config.enableValidation = true;
            auto device = rhi::CreateDevice(o.api, config, o.window);
            RequireExpectedDevice(*device, o.api);
            CheckContext context{*device, o.api, o.corruptPixel, {}};
            const CheckResult result = check.run(context);
            device.reset(); // before counting, as above
            if (result == CheckResult::Skip) {
                std::printf("SKIP %s: %s\n", check.name, context.why.c_str());
                return Result::Skip;
            }
            if (errors != errorsBefore) context.why += " (RHI errors logged)";
            if (result == CheckResult::Fail || errors != errorsBefore) {
                std::printf("FAIL %s: %s\n", check.name, context.why.c_str());
                return Result::Fail;
            }
            std::printf("PASS %s\n", check.name);
            return Result::Pass;
        }
    }

    int RunTests(const TestOptions& o, const int& errors) {
        if (o.update && o.api != rhi::GraphicsAPI::Software)
            throw std::runtime_error("references are written from the software backend only");
        if (o.update && o.corruptPixel) throw std::runtime_error("refusing to write a damaged reference");
        int counts[3] = {};
        bool matched = false;
        for (const SceneEntry& entry : Scenes()) {
            if (o.scene != "all" && o.scene != entry.name) continue;
            matched = true;
            try {
                ++counts[static_cast<int>(RunScene(entry, o, errors))];
            } catch (const std::exception& e) {
                std::printf("FAIL %s: %s\n", entry.name, e.what());
                ++counts[static_cast<int>(Result::Fail)];
            }
        }
        for (const Check& check : InternalChecks()) {
            if (o.update || (o.scene != "all" && o.scene != check.name)) continue;
            matched = true;
            try {
                ++counts[static_cast<int>(RunCheck(check, o, errors))];
            } catch (const std::exception& e) {
                std::printf("FAIL %s: %s\n", check.name, e.what());
                ++counts[static_cast<int>(Result::Fail)];
            }
        }
        if (!matched) throw std::runtime_error("no scene called " + o.scene);
        std::printf("%d passed, %d failed, %d skipped\n", counts[0], counts[1], counts[2]);
        return counts[1] ? 1 : 0;
    }
}
