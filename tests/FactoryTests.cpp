// RhiForge factory contract: rhi::CreateDevice / IsApiAvailable / AvailableApis, the rhi::Error policy, and the
// validation message handler. These assert the RULES, not which backends a build contains, so they hold in every
// configuration (this target links the Null-only library; a full build satisfies the same rules).

#include <algorithm>
#include <optional>
#include <set>
#include <stdexcept>
#include <utility>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "RHI/Device.hpp"
#include "RHI/Error.hpp"
#include "RHI/Log.hpp"
#include "RHI/Validation.hpp"

using namespace rhi;

namespace {
    constexpr GraphicsAPI kAllApis[] = {GraphicsAPI::None, GraphicsAPI::Vulkan, GraphicsAPI::OpenGL, GraphicsAPI::WebGPU,
                                        GraphicsAPI::D3D12, GraphicsAPI::WebGL1, GraphicsAPI::D3D11, GraphicsAPI::Software};

    // Runs CreateDevice with no window and reports the rhi::Error code it threw (nullopt = it did not throw).
    std::optional<ErrorCode> CodeOfCreate(GraphicsAPI api) {
        try {
            (void)CreateDevice(api, {}, nullptr);
        } catch (const Error& e) {
            return e.Code();
        }
        return std::nullopt;
    }
}

TEST(Factory, NullBackendIsAlwaysThere) {
    EXPECT_TRUE(IsApiAvailable(GraphicsAPI::None));
    auto device = CreateDevice(GraphicsAPI::None, {}, nullptr);
    ASSERT_TRUE(device);
    EXPECT_EQ(device->GetAPI(), GraphicsAPI::None);
}

TEST(Factory, AvailableApisAgreesWithIsApiAvailable) {
    const std::vector<GraphicsAPI> apis = AvailableApis();
    ASSERT_FALSE(apis.empty());
    EXPECT_EQ(apis.front(), GraphicsAPI::None) << "Null comes first";
    EXPECT_EQ(std::set<GraphicsAPI>(apis.begin(), apis.end()).size(), apis.size()) << "no duplicates";
    for (const GraphicsAPI api : kAllApis) {
        const bool listed = std::find(apis.begin(), apis.end(), api) != apis.end();
        EXPECT_EQ(listed, IsApiAvailable(api)) << ToString(api);
    }
}

TEST(Factory, TheOldNameStillWorks) {
    for (const GraphicsAPI api : kAllApis) EXPECT_EQ(IsBackendAvailable(api), IsApiAvailable(api));
}

TEST(Factory, AnApiThatIsNotBuiltThrowsBackendNotBuilt) {
    for (const GraphicsAPI api : kAllApis) {
        if (IsApiAvailable(api)) continue;
        const auto code = CodeOfCreate(api);
        ASSERT_TRUE(code.has_value()) << ToString(api) << " is not built, so CreateDevice must throw";
        EXPECT_EQ(*code, ErrorCode::BackendNotBuilt) << ToString(api);
    }
}

TEST(Factory, ABuiltApiNeverReportsBackendNotBuilt) {
    for (const GraphicsAPI api : kAllApis) {
        if (!IsApiAvailable(api)) continue;
        const auto code = CodeOfCreate(api);
        // Null succeeds; the others need a window or a GPU, but the answer is never "this API does not exist".
        if (code) EXPECT_NE(*code, ErrorCode::BackendNotBuilt) << ToString(api);
    }
}

TEST(Factory, ABackendThatNeedsAWindowSaysSo) {
    for (const GraphicsAPI api : {GraphicsAPI::OpenGL, GraphicsAPI::WebGL1, GraphicsAPI::WebGPU, GraphicsAPI::D3D12, GraphicsAPI::D3D11}) {
        if (!IsApiAvailable(api)) continue;
        const auto code = CodeOfCreate(api);
        ASSERT_TRUE(code.has_value()) << ToString(api);
        EXPECT_EQ(*code, ErrorCode::WindowRequired) << ToString(api);
    }
}

TEST(Error, IsAStdRuntimeErrorCarryingACode) {
    try {
        throw Error(ErrorCode::NoCompatibleDevice, "no adapter");
    } catch (const std::runtime_error& e) { // existing catch sites keep working
        EXPECT_STREQ(e.what(), "no adapter");
        const auto* typed = dynamic_cast<const Error*>(&e);
        ASSERT_TRUE(typed != nullptr);
        EXPECT_EQ(typed->Code(), ErrorCode::NoCompatibleDevice);
    }
}

TEST(Error, EveryCodeHasADistinctName) {
    std::set<std::string> names;
    for (const ErrorCode code : {ErrorCode::Unknown, ErrorCode::BackendNotBuilt, ErrorCode::NoCompatibleDevice, ErrorCode::WindowRequired,
                                 ErrorCode::DeviceCreationFailed, ErrorCode::SwapchainFailed, ErrorCode::OutOfMemory,
                                 ErrorCode::ShaderCompileFailed, ErrorCode::ValidationFailed}) {
        names.insert(ErrorCodeName(code));
    }
    EXPECT_EQ(names.size(), 9u);
}

TEST(Validation, TheHandlerInConfigReceivesEveryMessage) {
    std::vector<std::string> seen;
    DeviceConfig config;
    config.enableValidation = true;
    config.validationHandler = [&](const std::string& message) { seen.push_back(message); };
    auto device = CreateDevice(GraphicsAPI::None, config, nullptr);
    ASSERT_TRUE(device);
    (void)device->CreateBuffer({}); // size 0: a validation error, an invalid handle
    ASSERT_EQ(seen.size(), 1u);
    EXPECT_NE(seen[0].find("CreateBuffer"), std::string::npos);
}

TEST(Validation, WithoutAHandlerMessagesGoToTheLogSink) {
    std::vector<std::pair<LogLevel, std::string>> logged;
    SetLogSink([&](LogLevel level, std::string_view message) { logged.emplace_back(level, std::string(message)); });
    DeviceConfig config;
    config.enableValidation = true;
    auto device = CreateDevice(GraphicsAPI::None, config, nullptr);
    (void)device->CreateBuffer({});
    SetLogSink({});
    ASSERT_EQ(logged.size(), 1u);
    EXPECT_EQ(logged[0].first, LogLevel::Error);
    EXPECT_EQ(logged[0].second.rfind("RHI validation: ", 0), 0u) << logged[0].second;
}

TEST(Validation, ThrowOnValidationErrorThrowsATypedError) {
    DeviceConfig config;
    config.enableValidation = true;
    config.throwOnValidationError = true;
    config.validationHandler = [](const std::string&) {};
    auto device = CreateDevice(GraphicsAPI::None, config, nullptr);
    try {
        (void)device->CreateBuffer({});
        FAIL() << "expected a throw";
    } catch (const Error& e) {
        EXPECT_EQ(e.Code(), ErrorCode::ValidationFailed);
    }
}
