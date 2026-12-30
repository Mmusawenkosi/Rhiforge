// SPDX-License-Identifier: Apache-2.0
// D3D11 backend: shader compilation, pipeline creation and the internal fullscreen pipeline.
//
// D3D11 has no pipeline-state object: a "pipeline" here is the bundle of shader objects and state
// objects the command list binds together, plus the BindingPlan that maps the RHI's (set, binding)
// addressing onto D3D11's flat per-stage slots. The HLSL the D3D12 backend consumes (SM5.1 with
// `register(bN, spaceM)`) is reused unchanged: its register clauses are flattened from the plan
// before the text is compiled for SM5.0 (SM4.x on feature level 10).

// HLSL generated from RHI/shaders/internal, one string per entry point.
#include <string_view>
#include "kInternalD3D11_vsMain.hpp"
#include "kInternalD3D11_psBlit.hpp"
#include "kInternalD3D11_psBlitDepth.hpp"
#include "kInternalD3D11_psResolveDepth.hpp"
#include "RHI/d3d11/D3D11Shared.hpp"

#include <algorithm>
#include <cstring>

#include "RHI/Log.hpp"

namespace rhi::Dx11 {
    namespace {
        // The compiled bytecode of one stage: from HLSL text (remapped, compiled, cached) or DXBC passed through.
        struct Bytecode {
            ComPtr<ID3DBlob> blob;
            const void* data = nullptr;
            size_t size = 0;
        };

        bool Prepare(DeviceImpl& impl, const ShaderRec& shader, ShaderStage stage, const BindingPlan& plan, Bytecode& out, const char* pipelineName) {
            if (shader.stage != stage) {
                RHI_LOG_ERROR("D3D11: pipeline '{}': shader '{}' is not a {} shader", pipelineName, shader.name, stage == ShaderStage::Vertex ? "vertex" : stage == ShaderStage::Fragment ? "fragment" : "compute");
                return false;
            }
            if (shader.language == ShaderLanguage::SPIRV) { // precompiled DXBC: slots must already be flat
                out.data = shader.code.data();
                out.size = shader.code.size();
                return out.size >= 4;
            }
            const std::string_view text(reinterpret_cast<const char*>(shader.code.data()), shader.code.size());
            const HlslRemapResult remapped = RemapHlslRegisters(text, plan);
            for (const std::string& u : remapped.unmapped)
                RHI_LOG_WARN("D3D11: pipeline '{}': shader '{}' declares register {} which the pipeline layout does not bind (spilled to an unused slot)", pipelineName, shader.name, u);
            std::string errors;
            if (!impl.CompileHlsl(remapped.text, shader.name.c_str(), shader.entryPoint.c_str(), ShaderProfile11(stage, impl.featureLevel), out.blob, errors)) {
                RHI_LOG_ERROR("D3D11: pipeline '{}': compiling '{}' ({}) failed:\n{}", pipelineName, shader.name, ShaderProfile11(stage, impl.featureLevel), errors);
                return false;
            }
            out.data = out.blob->GetBufferPointer();
            out.size = out.blob->GetBufferSize();
            return true;
        }

        BindingPlan MakePlan(DeviceImpl& impl, const PipelineLayoutRec& layout, std::vector<BindLayoutHandle>& setsOut) {
            std::vector<std::span<const BindingDesc>> sets;
            for (BindLayoutHandle h : layout.sets) {
                const BindLayoutRec* rec = impl.BindLayout(h);
                sets.push_back(rec ? std::span<const BindingDesc>(rec->bindings) : std::span<const BindingDesc>());
                setsOut.push_back(h);
            }
            SlotLimits limits;
            limits.uav = impl.featureLevel >= D3D11Abi::kFeatureLevel11_1 ? 64 : 8;
            return PlanBindings(sets, layout.pushConstants, limits);
        }

        void CollectStaticSamplers(DeviceImpl& impl, PipelineRec& rec) {
            for (const PlannedBinding& b : rec.plan.bindings) {
                if (b.cls != SlotClass::Sampler || !b.staticSampler.IsValid()) continue;
                SamplerRec* sampler = impl.Sampler(b.staticSampler);
                if (!sampler) continue;
                rec.staticSamplers.push_back({b.stages, b.slot, sampler->state});
            }
        }
    }

    bool DeviceImpl::CompileHlsl(const std::string& text, const char* name, const char* entry, const char* profile,
                                 ComPtr<ID3DBlob>& blob, std::string& errors) {
        const UINT flags = debugLayer ? (D3DCOMPILE_DEBUG | D3DCOMPILE_SKIP_OPTIMIZATION) : D3DCOMPILE_OPTIMIZATION_LEVEL3;
        const uint64_t key = HashText(profile, HashText(entry, HashText(text, flags)));
        const std::vector<std::byte> hit = cache.Find(key);
        if (!hit.empty() && SUCCEEDED(D3DCreateBlob(hit.size(), &blob))) {
            std::memcpy(blob->GetBufferPointer(), hit.data(), hit.size());
            return true;
        }
        blob.Reset();
        ComPtr<ID3DBlob> errorBlob;
        const HRESULT hr = D3DCompile(text.data(), text.size(), name, nullptr, nullptr, entry, profile, flags, 0, &blob, &errorBlob);
        if (FAILED(hr)) {
            errors = errorBlob ? std::string(static_cast<const char*>(errorBlob->GetBufferPointer()), errorBlob->GetBufferSize()) : "(no compiler output)";
            return false;
        }
        cache.Store(key, blob->GetBufferPointer(), blob->GetBufferSize());
        return true;
    }

    // ---- graphics pipelines -----------------------------------------------------------------------------
    PipelineHandle D3D11Device::CreateRenderPipeline(const RenderPipelineDesc& desc) {
        DeviceImpl& impl = *m_impl;
        const char* name = desc.name ? desc.name : "";
        const ShaderRec* vsShader = impl.Shader(desc.vertex);
        const ShaderRec* psShader = impl.Shader(desc.fragment); // optional: depth-only pipelines have none
        const PipelineLayoutRec* layout = impl.PipelineLayout(desc.layout);
        if (!vsShader || !layout) {
            RHI_LOG_ERROR("D3D11: CreateRenderPipeline '{}': needs a vertex shader and a pipeline layout", name);
            return {};
        }

        PipelineRec rec;
        rec.name = name;
        rec.layout = desc.layout;
        rec.plan = MakePlan(impl, *layout, rec.sets);
        if (!rec.plan.error.empty()) {
            RHI_LOG_ERROR("D3D11: CreateRenderPipeline '{}': the layout {}", name, rec.plan.error);
            return {};
        }

        Bytecode vsCode, psCode;
        if (!Prepare(impl, *vsShader, ShaderStage::Vertex, rec.plan, vsCode, name)) return {};
        if (psShader && !Prepare(impl, *psShader, ShaderStage::Fragment, rec.plan, psCode, name)) return {};
        if (FAILED(impl.device->CreateVertexShader(vsCode.data, vsCode.size, nullptr, &rec.vs))) {
            RHI_LOG_ERROR("D3D11: CreateRenderPipeline '{}': CreateVertexShader failed", name);
            return {};
        }
        if (psShader && FAILED(impl.device->CreatePixelShader(psCode.data, psCode.size, nullptr, &rec.ps))) {
            RHI_LOG_ERROR("D3D11: CreateRenderPipeline '{}': CreatePixelShader failed", name);
            return {};
        }

        // Input layout: every attribute is TEXCOORD<location> (the HLSL vertex inputs), one slot per buffer.
        std::vector<D3D11_INPUT_ELEMENT_DESC> elements;
        for (uint32_t slot = 0; slot < desc.vertexBuffers.size() && slot < kMaxVertexBuffers; ++slot) {
            const VertexLayout& vb = desc.vertexBuffers[slot];
            rec.strides[slot] = vb.stride;
            for (const VertexAttribute& a : vb.attributes) {
                D3D11_INPUT_ELEMENT_DESC e{};
                e.SemanticName = "TEXCOORD";
                e.SemanticIndex = a.location;
                e.Format = static_cast<DXGI_FORMAT>(ToDxgiVertexFormat11(a.format));
                e.InputSlot = slot;
                e.AlignedByteOffset = a.offset;
                e.InputSlotClass = static_cast<D3D11_INPUT_CLASSIFICATION>(ToD3D11InputStep(vb.step));
                e.InstanceDataStepRate = vb.step == VertexStep::PerInstance ? 1 : 0;
                elements.push_back(e);
            }
        }
        if (!elements.empty() &&
            FAILED(impl.device->CreateInputLayout(elements.data(), static_cast<UINT>(elements.size()), vsCode.data, vsCode.size, &rec.inputLayout))) {
            RHI_LOG_ERROR("D3D11: CreateRenderPipeline '{}': the vertex layout does not match the vertex shader's inputs", name);
            return {};
        }

        D3D11_RASTERIZER_DESC rs{};
        rs.FillMode = D3D11_FILL_SOLID;
        rs.CullMode = static_cast<D3D11_CULL_MODE>(ToD3D11Cull(desc.primitive.cull));
        rs.FrontCounterClockwise = desc.primitive.frontFace == FrontFace::CCW; // no projection flip: the RHI winding maps straight through
        rs.DepthClipEnable = TRUE;
        rs.ScissorEnable = TRUE;                   // every pass starts with a full-target scissor
        rs.MultisampleEnable = desc.samples > 1;
        if (FAILED(impl.device->CreateRasterizerState(&rs, &rec.raster))) return {};

        const DepthStencilState& ds = desc.depthStencil;
        D3D11_DEPTH_STENCIL_DESC dd{};
        dd.DepthEnable = ds.format != Format::Undefined;
        dd.DepthWriteMask = ds.depthWrite ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;
        dd.DepthFunc = static_cast<D3D11_COMPARISON_FUNC>(ToD3D11Compare(ds.depthCompare));
        dd.StencilEnable = ds.stencilTest;
        dd.StencilReadMask = static_cast<UINT8>(ds.stencilReadMask & 0xFF);
        dd.StencilWriteMask = static_cast<UINT8>(ds.stencilWriteMask & 0xFF);
        const auto face = [](const StencilFaceState& f) {
            D3D11_DEPTH_STENCILOP_DESC o{};
            o.StencilFailOp = static_cast<D3D11_STENCIL_OP>(ToD3D11StencilOp(f.failOp));
            o.StencilDepthFailOp = static_cast<D3D11_STENCIL_OP>(ToD3D11StencilOp(f.depthFailOp));
            o.StencilPassOp = static_cast<D3D11_STENCIL_OP>(ToD3D11StencilOp(f.passOp));
            o.StencilFunc = static_cast<D3D11_COMPARISON_FUNC>(ToD3D11Compare(f.compare));
            return o;
        };
        dd.FrontFace = face(ds.stencilFront);
        dd.BackFace = face(ds.stencilBack);
        if (FAILED(impl.device->CreateDepthStencilState(&dd, &rec.depthStencil))) return {};
        rec.stencilReference = ds.stencilReference;

        D3D11_BLEND_DESC bd{};
        bd.IndependentBlendEnable = desc.colorTargets.size() > 1;
        for (uint32_t i = 0; i < kMaxColorAttachments; ++i) {
            D3D11_RENDER_TARGET_BLEND_DESC& b = bd.RenderTarget[i];
            b.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
            b.SrcBlend = D3D11_BLEND_ONE; b.DestBlend = D3D11_BLEND_ZERO; b.BlendOp = D3D11_BLEND_OP_ADD;
            b.SrcBlendAlpha = D3D11_BLEND_ONE; b.DestBlendAlpha = D3D11_BLEND_ZERO; b.BlendOpAlpha = D3D11_BLEND_OP_ADD;
            if (i >= desc.colorTargets.size()) continue;
            const ColorTargetState& t = desc.colorTargets[i];
            b.BlendEnable = t.blendEnable;
            b.SrcBlend = static_cast<D3D11_BLEND>(ToD3D11Blend(t.srcColor));
            b.DestBlend = static_cast<D3D11_BLEND>(ToD3D11Blend(t.dstColor));
            b.BlendOp = static_cast<D3D11_BLEND_OP>(ToD3D11BlendOp(t.colorOp));
            b.SrcBlendAlpha = static_cast<D3D11_BLEND>(ToD3D11Blend(t.srcAlpha));
            b.DestBlendAlpha = static_cast<D3D11_BLEND>(ToD3D11Blend(t.dstAlpha));
            b.BlendOpAlpha = static_cast<D3D11_BLEND_OP>(ToD3D11BlendOp(t.alphaOp));
            b.RenderTargetWriteMask = static_cast<UINT8>(static_cast<uint8_t>(t.writeMask));
        }
        if (FAILED(impl.device->CreateBlendState(&bd, &rec.blend))) return {};

        rec.topology = ToD3D11Topology(desc.primitive.topology);
        CollectStaticSamplers(impl, rec);
        impl.SetName(rec.vs.Get(), name);
        if (rec.ps) impl.SetName(rec.ps.Get(), name);
        return impl.pipelines.Allocate(std::move(rec));
    }

    // ---- compute pipelines ----------------------------------------------------------------------------
    ComputePipelineHandle D3D11Device::CreateComputePipeline(const ComputePipelineDesc& desc) {
        DeviceImpl& impl = *m_impl;
        const char* name = desc.name ? desc.name : "";
        if (!m_caps.compute) {
            RHI_LOG_ERROR("D3D11: CreateComputePipeline '{}': compute shaders need feature level 11_0", name);
            return {};
        }
        const ShaderRec* shader = impl.Shader(desc.shader);
        const PipelineLayoutRec* layout = impl.PipelineLayout(desc.layout);
        if (!shader || !layout) {
            RHI_LOG_ERROR("D3D11: CreateComputePipeline '{}': needs a compute shader and a pipeline layout", name);
            return {};
        }
        PipelineRec rec;
        rec.compute = true;
        rec.name = name;
        rec.layout = desc.layout;
        rec.plan = MakePlan(impl, *layout, rec.sets);
        if (!rec.plan.error.empty()) {
            RHI_LOG_ERROR("D3D11: CreateComputePipeline '{}': the layout {}", name, rec.plan.error);
            return {};
        }
        Bytecode code;
        if (!Prepare(impl, *shader, ShaderStage::Compute, rec.plan, code, name)) return {};
        if (FAILED(impl.device->CreateComputeShader(code.data, code.size, nullptr, &rec.cs))) {
            RHI_LOG_ERROR("D3D11: CreateComputePipeline '{}': CreateComputeShader failed", name);
            return {};
        }
        CollectStaticSamplers(impl, rec);
        impl.SetName(rec.cs.Get(), name);
        return impl.computePipelines.Allocate(std::move(rec));
    }

    // ---- the internal fullscreen pipeline ----------------------------------------------------------------
    // Blits, mip generation and the depth resolve are all "draw a fullscreen triangle": one vertex
    // shader, three pixel shaders. Flat D3D11 registers (no spaces) because no layout is involved.
    static const char* InternalHlsl(const char* entry) {
        const std::string_view name = entry;
        const unsigned char* source = name == "vsMain"        ? kInternalD3D11_vsMain
                                    : name == "psBlit"        ? kInternalD3D11_psBlit
                                    : name == "psBlitDepth"   ? kInternalD3D11_psBlitDepth
                                                              : kInternalD3D11_psResolveDepth;
        return reinterpret_cast<const char*>(source);
    }

    bool DeviceImpl::EnsureInternal() {
        if (internal.ready) return true;
        const auto stage = [&](const char* entry, const char* profile, auto create, auto& out) -> bool {
            ComPtr<ID3DBlob> blob;
            std::string errors;
            if (!CompileHlsl(InternalHlsl(entry), "TitanInternalFullscreen", entry, profile, blob, errors)) {
                RHI_LOG_ERROR("D3D11: the internal fullscreen shader '{}' failed to compile:\n{}", entry, errors);
                return false;
            }
            return SUCCEEDED(create(blob->GetBufferPointer(), blob->GetBufferSize(), nullptr, &out));
        };
        const char* vsProfile = ShaderProfile11(ShaderStage::Vertex, featureLevel);
        const char* psProfile = ShaderProfile11(ShaderStage::Fragment, featureLevel);
        InternalGfx g;
        const bool ok =
            stage("vsMain", vsProfile, [&](auto... a) { return device->CreateVertexShader(a...); }, g.fullscreenVs) &&
            stage("psBlit", psProfile, [&](auto... a) { return device->CreatePixelShader(a...); }, g.blitPs) &&
            stage("psBlitDepth", psProfile, [&](auto... a) { return device->CreatePixelShader(a...); }, g.blitDepthPs) &&
            stage("psResolveDepth", psProfile, [&](auto... a) { return device->CreatePixelShader(a...); }, g.resolveDepthPs);
        if (!ok) return false;

        D3D11_RASTERIZER_DESC rs{};
        rs.FillMode = D3D11_FILL_SOLID; rs.CullMode = D3D11_CULL_NONE; rs.DepthClipEnable = TRUE; rs.ScissorEnable = TRUE;
        D3D11_BLEND_DESC bd{};
        bd.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE; bd.RenderTarget[0].DestBlend = D3D11_BLEND_ZERO; bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
        bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE; bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ZERO; bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
        bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        D3D11_DEPTH_STENCIL_DESC off{};
        off.DepthEnable = FALSE;
        D3D11_DEPTH_STENCIL_DESC always{};
        always.DepthEnable = TRUE; always.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL; always.DepthFunc = D3D11_COMPARISON_ALWAYS;
        D3D11_SAMPLER_DESC sd{};
        sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.ComparisonFunc = D3D11_COMPARISON_NEVER; sd.MaxLOD = D3D11_FLOAT32_MAX; sd.MaxAnisotropy = 1;
        D3D11_SAMPLER_DESC pointSd = sd;
        pointSd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
        sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        D3D11_BUFFER_DESC cb{};
        cb.ByteWidth = 16; cb.Usage = D3D11_USAGE_DYNAMIC; cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER; cb.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(device->CreateRasterizerState(&rs, &g.raster)) || FAILED(device->CreateBlendState(&bd, &g.noBlend)) ||
            FAILED(device->CreateDepthStencilState(&off, &g.depthOff)) || FAILED(device->CreateDepthStencilState(&always, &g.depthAlways)) ||
            FAILED(device->CreateSamplerState(&sd, &g.linearClamp)) || FAILED(device->CreateSamplerState(&pointSd, &g.pointClamp)) ||
            FAILED(device->CreateBuffer(&cb, nullptr, &g.paramsCb)))
            return false;
        g.ready = true;
        internal = std::move(g);
        return true;
    }
}
