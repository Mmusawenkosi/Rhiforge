// SPDX-License-Identifier: Apache-2.0
#pragma once

// The Direct3D 11 RHI backend (Windows-only; the CMake gating keeps it out of other builds and
// the factories never construct it elsewhere). It follows the repo's backend pattern: IDevice on
// generational handle pools, an ISwapchain over the window's HWND, an ICommandList, and pure
// RHI -> API tables in D3D11Convert.hpp / D3D11BindingPlan.hpp (unit-tested on every OS).
//
// What makes D3D11 different from the D3D12 backend, and how it is handled:
//
//  * IMMEDIATE context, no queues / fences / barriers / descriptor heaps. Command lists RECORD a
//    plain-data command vector (any thread, like the GL backend) and Submit REPLAYS it on the
//    immediate context under the device's context mutex. D3D11 deferred contexts are not used: only
//    some drivers implement them natively and their state-restore rules are a trap.
//  * No register spaces, no root signatures: the HLSL 5.1 files the D3D12 backend compiles are
//    reused verbatim - D3D11BindingPlan.hpp flattens `register(b0, space1)` into per-stage slots
//    at pipeline creation (the shader TEXT is rewritten, then compiled for SM5.0 / SM4.x).
//  * Dynamic uniform offsets use ID3D11DeviceContext1::*SetConstantBuffers1 when the driver offers
//    constant-buffer offsetting + partial updates; otherwise the bound range is copied into a
//    small scratch constant buffer per draw (TITAN_D3D11_CB_COPY=1 forces that path for bisecting).
//  * Uploads are queue-ordered by construction (UpdateSubresource runs in command order on the one
//    context), so WriteBuffer / WriteTexture are visible to every command of any list submitted after
//    them - and, as the RHI promises, to commands recorded before the write.
//  * Hazards (a texture still bound as SRV while it becomes a render target) are avoided by
//    unbinding all SRVs at pass begin and all targets at pass end, which the RHI's "state resets
//    at every BeginRenderPass" rule allows.
//
// The colour regime is the as-is one (see D3D11Convert.hpp): B8G8R8A8_UNORM back buffer,
// IsSrgbEncoded() == false.
//
// Honest scope: written against the documented D3D11 contract but, like the D3D12 backend when
// it landed, not yet run on real drivers from the environment it was authored in. The pure parts
// (conversion tables, slot plan, HLSL remap) have unit tests; D3D11SmokeTests covers the device.

#include "RHI/Caps.hpp"
#include "RHI/Device.hpp"
#include "RHI/Handle.hpp"

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace rhi::Dx11 {
    struct DeviceImpl; // the D3D11-heavy state (D3D11Shared.hpp, Windows only)

    // The factory entry the RHI / renderer factories call (throws when D3D11 is not there).
    std::unique_ptr<IDevice> CreateD3D11Device(const DeviceConfig& config, NativeWindow& window);

    class D3D11Device final : public IDevice {
        public:
        D3D11Device(const DeviceConfig& config, NativeWindow* window);
        ~D3D11Device() override;

        // Diagnostics for tests / CI: is the debug layer live, and how many ERROR / CORRUPTION
        // messages has it reported so far.
        bool HasDebugLayer() const;
        uint64_t DebugErrorCount();
        // Flags the device lost (once) if the driver removed it.
        void CheckDeviceRemoved();
        // Compiled-shader cache hits since the device was created (tests).
        uint64_t ShaderCacheHits() const;

        GraphicsAPI GetAPI() const override { return GraphicsAPI::D3D11; }
        const DeviceCaps& GetCaps() const override { return m_caps; }
        GpuInfo GetGpuInfo() const override;
        NativeDeviceHandles GetNativeHandles() const override;
        NativeTextureHandles GetTextureNative(TextureHandle texture) const override;

        BufferHandle CreateBuffer(const BufferDesc& desc, std::span<const std::byte> initialData) override;
        TextureHandle CreateTexture(const TextureDesc& desc, std::span<const std::byte> initialData) override;
        SamplerHandle CreateSampler(const SamplerDesc& desc) override;
        ShaderHandle CreateShader(const ShaderDesc& desc) override;
        BindLayoutHandle CreateBindLayout(const BindLayoutDesc& desc) override;
        PipelineLayoutHandle CreatePipelineLayout(const PipelineLayoutDesc& desc) override;
        BindGroupHandle CreateBindGroup(const BindGroupDesc& desc) override;
        PipelineHandle CreateRenderPipeline(const RenderPipelineDesc& desc) override;
        ComputePipelineHandle CreateComputePipeline(const ComputePipelineDesc& desc) override;

        void Destroy(BufferHandle) override;
        void Destroy(TextureHandle) override;
        void Destroy(SamplerHandle) override;
        void Destroy(ShaderHandle) override;
        void Destroy(BindLayoutHandle) override;
        void Destroy(PipelineLayoutHandle) override;
        void Destroy(BindGroupHandle) override;
        void Destroy(PipelineHandle) override;
        void Destroy(ComputePipelineHandle) override;
        void Destroy(QueryPoolHandle) override;

        void WriteBuffer(BufferHandle buffer, uint64_t offset, std::span<const std::byte> data) override;
        void WriteTexture(TextureHandle texture, std::span<const std::byte> data) override;
        void WriteTextureMip(TextureHandle texture, uint32_t mip, std::span<const std::byte> data) override;

        std::vector<std::byte> ReadBufferSync(BufferHandle buffer, uint64_t offset = 0, uint64_t size = 0) override;

        MemoryBudget GetMemoryBudget() const override;
        DeviceStats GetStats() const override;
        std::vector<std::string> DescribeLiveResources() const override;
        bool IsDeviceLost() const override;
        void InjectDeviceLossForTesting() override;

        QueryPoolHandle CreateQueryPool(const QueryPoolDesc& desc) override;
        std::vector<uint64_t> ResolveQueryPool(QueryPoolHandle, uint32_t firstQuery = 0, uint32_t count = 0) override;
        void ResetQueryPool(QueryPoolHandle) override;

        std::unique_ptr<ICommandList> CreateCommandList() override;
        std::unique_ptr<ISwapchain> CreateSwapchain(NativeWindow* window, const SwapchainDesc& desc) override;

        void BeginFrame() override;
        void Submit(ICommandList& commands) override;
        bool SubmitBatch(std::vector<ICommandList*>& lists) override;
        void EndFrame() override;
        void WaitIdle() override;

        uint32_t FramesInFlight() const override { return 3; }
        uint64_t FrameIndex() const override { return m_frameIndex; }

        // ---- backend-private surface (the .cpp files of this directory) ------------------------
        DeviceImpl& Impl() { return *m_impl; }
        const DeviceImpl& Impl() const { return *m_impl; }
        void MarkDeviceLost() { m_deviceLost = true; }

        private:
        DeviceCaps m_caps;
        std::unique_ptr<DeviceImpl> m_impl;
        uint64_t m_frameIndex = 0;
        bool m_deviceLost = false;
    };
}
