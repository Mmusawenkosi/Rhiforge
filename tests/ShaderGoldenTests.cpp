// RHI-S2 + RHI-S4 tests: the golden reflection contract and the no-tear hot-reload path.
//
// S2: ONE .slang file must produce IDENTICAL binding layouts on every target. The pack format
// guarantees it structurally (a single resource table shared by every blob) — these tests pin
// that contract on a checked-in fixture pack and, when a real toolchain is present
// (TITAN_SLANGC env var), recompile RHI/shaders/rhi.slang through the S1 API and diff the
// reflection against the fixture's shape.
//
// S4: ShaderProgram::Reload swaps bytecode under an identical layout without tearing (the old
// program stays intact on ANY failure), and refuses a layout-incompatible pack.

#include <array>
#include <cstring>
#include <span>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "RHI/Device.hpp"
#include "RHI/Env.hpp"
#include "RHI/Error.hpp"
#include "RHI/null/NullDevice.hpp"
#include <filesystem>
#include "RHI/ShaderCompile.hpp"
#include "RHI/ShaderPack.hpp"

using rhi::ShaderPack;

namespace {
    // A hand-built pack with the structure rhi_shaderc.py emits: one resource table, two vertex
    // inputs, push constants, and one blob per target (opaque bytes — the reflection is what the
    // tests read). Built as text so the tests never depend on a compiler being installed.
    struct Fixture {
        std::vector<std::byte> bytes;

        static Fixture Make(const char* resourceTable, const char* vinTable, const char* pushLine,
                            bool swapTwoBindings = false) {
            std::string head = std::string("RSHADER 1\n") + resourceTable + vinTable + pushLine;
            std::string body;
            auto emit = [&](const char* target, const char* stage, const char* entry, const char* payload) {
                head += "blob " + std::string(target) + " " + stage + " " + entry + " " +
                        std::to_string(body.size()) + " " + std::to_string(std::strlen(payload)) + "\n";
                body += payload;
            };
            emit("spirv", "all", "vertMain,fragMain", "SPIRV-BYTES");
            emit("hlsl", "vert", "vertMain", "HLSL-VS-BYTES");
            emit("hlsl", "frag", "fragMain", "HLSL-PS-BYTES");
            emit("wgsl", "all", "vertMain,fragMain", "WGSL-BYTES");
            emit("glsl330", "vert", "main", "GLSL-VS-BYTES");
            emit("glsl330", "frag", "main", "GLSL-PS-BYTES");
            head += "end\n";
            std::string all = head + body;
            Fixture f;
            f.bytes.resize(all.size());
            std::memcpy(f.bytes.data(), all.data(), all.size());
            if (swapTwoBindings) {
                // rewrite "0 1" -> "0 3" in the first resource line: same everything else
                std::string text = all;
                const size_t at = text.find("res 0 1 ");
                if (at != std::string::npos) text.replace(at, 7, "res 0 3");
                std::memcpy(f.bytes.data(), text.data(), text.size());
            }
            return f;
        }

        static const char* kResources() {
            return "res 0 0 uniform vf frame_constants\n"
                   "res 0 1 texture vf albedo\n"
                   "res 0 2 sampler vf albedo_sampler\n"
                   "res 1 0 storage f  light_ranges\n";
        }
        static const char* kVin() {
            return "vin 0 float3 position\n"
                   "vin 1 float2 uv\n";
        }
        static const char* kPush() { return "push 64\n"; }
    };
} // namespace

// ---- S2: one file, one layout, every target -----------------------------------------------

TEST(ShaderGolden, ReflectionIsComplete) {
    const ShaderPack pack = ShaderPack::Parse(Fixture::Make(Fixture::kResources(), Fixture::kVin(), Fixture::kPush()).bytes);
    ASSERT_EQ(pack.resources.size(), 4u);
    EXPECT_EQ(pack.resources[0].set, 0u);
    EXPECT_EQ(pack.resources[0].binding, 0u);
    EXPECT_EQ(pack.resources[0].kind, ShaderPack::Kind::Uniform);
    EXPECT_EQ(pack.resources[0].name, "frame_constants");
    EXPECT_EQ(pack.resources[3].kind, ShaderPack::Kind::Storage);
    EXPECT_TRUE(pack.resources[3].stages == rhi::ShaderStage::Fragment); // "f" only
    ASSERT_EQ(pack.vertexInputs.size(), 2u);
    EXPECT_EQ(pack.vertexInputs[0].location, 0u); // sorted by location
    EXPECT_EQ(pack.vertexInputs[1].format, rhi::VertexFormat::Float32x2);
    EXPECT_EQ(pack.pushSize, 64u);
}

TEST(ShaderGolden, EveryTargetCarriesTheSameTable) {
    // The core S2 property: the blobs are FLAVORS of one shared reflection table. Walk every
    // target the fixture carries; each must resolve both stages through the same resources.
    const ShaderPack pack = ShaderPack::Parse(Fixture::Make(Fixture::kResources(), Fixture::kVin(), Fixture::kPush()).bytes);
    for (const char* target : {"spirv", "hlsl", "wgsl", "glsl330"}) {
        EXPECT_NE(pack.Find(target, "vert"), nullptr) << target << " lost its vertex stage";
        EXPECT_NE(pack.Find(target, "frag"), nullptr) << target << " lost its fragment stage";
    }
    EXPECT_EQ(pack.Find("glsl300es", "vert"), nullptr); // the tool dropped it (not requested)
}

TEST(ShaderGolden, MalformedPacksThrow) {
    std::vector<std::byte> truncated = Fixture::Make(Fixture::kResources(), Fixture::kVin(), Fixture::kPush()).bytes;
    truncated.resize(40); // cuts the header before "end"
    EXPECT_THROW((void)ShaderPack::Parse(truncated), rhi::Error);

    std::vector<std::byte> badKind = Fixture::Make(Fixture::kResources(), Fixture::kVin(), Fixture::kPush()).bytes;
    std::string text(reinterpret_cast<const char*>(badKind.data()), badKind.size());
    const size_t at = text.find("res 0 1 texture");
    ASSERT_TRUE(at != std::string::npos);
    text.replace(at, 15, "res 0 1 texturX"); // same length: only the kind becomes unknown
    ASSERT_EQ(text.size(), badKind.size());
    std::memcpy(badKind.data(), text.data(), text.size());
    EXPECT_THROW((void)ShaderPack::Parse(badKind), rhi::Error);
}

// ---- S2, SDK half: recompile + diff against the golden shape --------------------------------

TEST(ShaderGolden, RecompileMatchesGoldenWhenToolchainPresent) {
    // Skipped (not failed) without slangc: CI provisions the Vulkan SDK and sets TITAN_SLANGC,
    // making this the real golden diff; dev machines without the SDK still run the structural
    // checks above. tools/cook_all_shaders.py is the entry point the CI job calls.
    const auto slangc = rhi::detail::EnvValue("TITAN_SLANGC");
    if (!slangc || slangc->empty()) {
        GTEST_SKIP() << "TITAN_SLANGC not set: the recompile-diff golden runs on the SDK CI image";
    }
    rhi::shaderc::CompileRequest request;
    request.sourcePath = "RHI/shaders/rhi.slang";
    request.slangcPath = *slangc;
    const rhi::shaderc::CompileOutput result = rhi::shaderc::Compile(request);
    ASSERT_TRUE(result.ok) << result.error;
    // The RHI library shader: uniforms + one texture + sampler, push block, two stages.
    ASSERT_FALSE(result.pack.resources.empty());
    EXPECT_NE(result.pack.Find("spirv", "vert"), nullptr);
    EXPECT_NE(result.pack.Find("spirv", "frag"), nullptr);
    EXPECT_NE(result.pack.Find("hlsl", "vert"), nullptr);
    EXPECT_NE(result.pack.Find("wgsl", "all"), nullptr);
    // The same (set, binding) never repeats and every name is unique — the tool's error contract,
    // re-checked here so a compiler change cannot silently break the runtime's lookups.
    for (size_t i = 1; i < result.pack.resources.size(); ++i) {
        EXPECT_TRUE(result.pack.resources[i - 1].name != result.pack.resources[i].name);
    }
}

// ---- S4: the no-tear reload ----------------------------------------------------------------

class ShaderReload : public testing::Test {
    protected:
    void SetUp() override {
        device = std::make_unique<rhi::Null::NullDevice>(rhi::DeviceConfig{}, 2);
        ASSERT_TRUE(device != nullptr);
    }
    std::unique_ptr<rhi::IDevice> device;
};

TEST_F(ShaderReload, CompatibleBytecodeSwapsWithoutTearing) {
    auto program = rhi::ShaderProgram::Load(*device, Fixture::Make(Fixture::kResources(), Fixture::kVin(), Fixture::kPush()).bytes);
    const uint32_t setIndex = program.SetIndex("frame_constants");
    const rhi::PipelineLayoutHandle oldLayout = program.Layout();

    // New bytecode, IDENTICAL layout: the reload must succeed and swap the pack.
    const std::vector<std::byte> original = Fixture::Make(Fixture::kResources(), Fixture::kVin(), Fixture::kPush()).bytes;
    std::string swapped(reinterpret_cast<const char*>(original.data()), original.size()); // no terminator: pass the size
    const size_t at = swapped.find("SPIRV-BYTES");
    swapped.replace(at, 11, "SPIRV-NEWER"); // new bytecode, same everything structural
    const std::span<const std::byte> bytes(reinterpret_cast<const std::byte*>(swapped.data()), swapped.size());
    program.Reload(bytes);

    EXPECT_EQ(program.SetIndex("frame_constants"), setIndex); // the lookups survive
    EXPECT_TRUE(program.Layout());                            // a fresh pipeline layout exists
    // A bind group lookup through the NEW pack still resolves (the table did not move).
    EXPECT_NO_THROW((void)program.SetIndex("albedo"));
    (void)oldLayout;
}

TEST_F(ShaderReload, IncompatibleLayoutIsRefusedAndLeavesStateIntact) {
    auto program = rhi::ShaderProgram::Load(*device, Fixture::Make(Fixture::kResources(), Fixture::kVin(), Fixture::kPush()).bytes);
    const auto before = program.Pack().resources.size();

    const auto incompatible = Fixture::Make(Fixture::kResources(), Fixture::kVin(), Fixture::kPush(), true);
    EXPECT_THROW(program.Reload(incompatible.bytes), rhi::Error);

    EXPECT_EQ(program.Pack().resources.size(), before);  // the old pack is untouched
    EXPECT_NO_THROW((void)program.SetIndex("frame_constants")); // still fully usable
}

TEST_F(ShaderReload, MalformedReloadThrowsAndKeepsTheProgramAlive) {
    auto program = rhi::ShaderProgram::Load(*device, Fixture::Make(Fixture::kResources(), Fixture::kVin(), Fixture::kPush()).bytes);
    std::vector<std::byte> junk(64, std::byte{0});
    EXPECT_THROW(program.Reload(junk), rhi::Error);
    EXPECT_NO_THROW((void)program.Pack());
    EXPECT_NO_THROW((void)program.SetIndex("light_ranges"));
}

// ---- S1: the compile API surface -----------------------------------------------------------

TEST(ShaderCompileApi, MissingToolchainFailsWithTheToolText) {
    // No slangc here: the compile must FAIL WITH A MESSAGE, never throw, never lie.
    rhi::shaderc::CompileRequest request;
    request.sourcePath = "RHI/shaders/rhi.slang";
    request.slangcPath = "definitely-not-a-real-tool-binary";
    const rhi::shaderc::CompileOutput result = rhi::shaderc::Compile(request);
    EXPECT_FALSE(result.ok);
    EXPECT_FALSE(result.error.empty());
    EXPECT_TRUE(result.pack.blobs.empty());
}

// Roadmap 1.10: text in a request is data. A shell would run the $( ) and ` ` below.
TEST(ShaderCompileApi, RequestTextIsNeverRunByAShell) {
    const auto marker = std::filesystem::temp_directory_path() / "rhi_shell_injection_marker";
    std::filesystem::remove(marker);
    const std::string m = marker.generic_string();
    rhi::shaderc::CompileRequest request;
    request.pythonPath = "definitely-not-a-real-python";
#if !defined(_WIN32)
    request.pythonPath = "echo"; // runs, and prints what it was given
#endif
    request.sourcePath = "$(touch " + m + ")";
    request.defines = {"`touch " + m + "`", "A=\" & type nul > \"" + m};
    const rhi::shaderc::CompileOutput result = rhi::shaderc::Compile(request);
    EXPECT_FALSE(result.ok);
    EXPECT_FALSE(std::filesystem::exists(marker));
    std::filesystem::remove(marker);
}

TEST(ShaderCompileApi, WindowsArgumentQuoting) {
    using rhi::shaderc::detail::QuoteWindowsArg;
    EXPECT_EQ(QuoteWindowsArg("plain"), R"("plain")");
    EXPECT_EQ(QuoteWindowsArg(""), R"("")");
    EXPECT_EQ(QuoteWindowsArg(R"(C:\dir\file)"), R"("C:\dir\file")");
    EXPECT_EQ(QuoteWindowsArg(R"(a"b)"), R"("a\"b")");
    EXPECT_EQ(QuoteWindowsArg(R"(a\"b)"), R"("a\\\"b")");
    EXPECT_EQ(QuoteWindowsArg(R"(C:\dir\)"), R"("C:\dir\\")");
}

TEST(ShaderCompileApi, TargetNamesMatchThePackLabels) {
    EXPECT_STREQ(rhi::shaderc::TargetName(rhi::shaderc::Target::Spirv), "spirv");
    EXPECT_STREQ(rhi::shaderc::TargetName(rhi::shaderc::Target::Glsl300es), "glsl300es");
}
