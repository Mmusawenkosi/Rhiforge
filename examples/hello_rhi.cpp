// SPDX-License-Identifier: Apache-2.0
// RhiForge "hello": the smallest complete use of the library. No window, no GPU - it runs on the Null backend, which
// executes the API contract on the CPU, so the same calls work unchanged on Vulkan / D3D / GL once you hand
// CreateDevice a window (see RHI/SurfaceDesc.hpp).
//
//   1. ask which backends this build contains
//   2. create a device (with validation, so a misuse is reported instead of undefined behaviour)
//   3. create two buffers, record a copy, submit
//   4. read the result back (the Null backend can; real GPUs use a readback buffer)
//   5. show what validation says about a mistake, and what a failed creation looks like

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "RHI/Device.hpp"
#include "RHI/Error.hpp"
#include "RHI/Log.hpp"
#include "RHI/Version.hpp"
#include "RHI/null/NullDevice.hpp"

int main() {
    std::printf("RhiForge %s\n", RHI_VERSION_STRING);

    // 1. Which backends are compiled in? (Null is always there.)
    std::printf("backends:");
    for (const rhi::GraphicsAPI api : rhi::AvailableApis()) std::printf(" %s", rhi::ToString(api));
    std::printf("\n");

    // Everything the library reports goes through one sink. Route it anywhere (spdlog, a file, an in-game console).
    rhi::SetLogSink([](rhi::LogLevel level, std::string_view message) {
        std::printf("  [rhi %s] %.*s\n", rhi::LogLevelName(level), static_cast<int>(message.size()), message.data());
    });

    // 2. A device. enableValidation wraps it in the validation layer; Unwrap() reaches the real backend.
    rhi::DeviceConfig config;
    config.enableValidation = true;
    auto device = rhi::CreateDevice(rhi::GraphicsAPI::None, config, /*window*/ nullptr);

    // 3. Two buffers and a GPU-side copy between them.
    const std::vector<uint32_t> source = {1, 2, 3, 4, 5, 6, 7, 8};
    const uint64_t bytes = source.size() * sizeof(uint32_t);

    rhi::BufferDesc desc;
    desc.size = bytes;
    desc.usage = rhi::BufferUsage::CopySrc;
    desc.name = "source";
    const rhi::BufferHandle src = device->CreateBuffer(desc, std::as_bytes(std::span(source)));

    desc.usage = rhi::BufferUsage::CopyDst;
    desc.name = "destination";
    const rhi::BufferHandle dst = device->CreateBuffer(desc);

    device->BeginFrame();
    auto commands = device->CreateCommandList();
    commands->CopyBuffer(src, dst, bytes);
    device->Submit(*commands);
    device->EndFrame();

    // 4. Read it back. (Null keeps the bytes it was given; on a real GPU you copy into a readback buffer and map it.)
    auto& null = static_cast<rhi::Null::NullDevice&>(device->Unwrap());
    const std::vector<std::byte>* contents = null.BufferContents(dst);
    const bool copied = contents && contents->size() == bytes && std::memcmp(contents->data(), source.data(), bytes) == 0;
    std::printf("copy %s\n", copied ? "succeeded" : "did not run (the Null backend records, it does not copy)");

    // 5a. A mistake is reported by the validation layer, not by a crash: a zero-sized buffer.
    std::printf("creating a zero-sized buffer (a mistake):\n");
    const rhi::BufferHandle bad = device->CreateBuffer({});
    std::printf("  -> handle is %s\n", bad.IsValid() ? "valid (unexpected)" : "invalid, as documented");

    // 5b. A device that cannot be made is a typed exception with a code you can act on (fall back, ask the user, ...).
    try {
        (void)rhi::CreateDevice(rhi::GraphicsAPI::Vulkan, config, nullptr);
        std::printf("Vulkan: device created\n");
    } catch (const rhi::Error& error) {
        std::printf("Vulkan: %s - %s\n", rhi::ErrorCodeName(error.Code()), error.what());
    }
    return 0;
}
