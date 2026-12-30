// SPDX-License-Identifier: Apache-2.0
// D3D11 backend: resource creation / destruction, cached views, texture uploads.

#include "RHI/d3d11/D3D11Shared.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "RHI/Log.hpp"

namespace rhi::Dx11 {
    // ---- buffers ---------------------------------------------------------------------------------
    // Every GPU-visible buffer is a DEFAULT-usage resource updated with UpdateSubresource (in command
    // order, so queue-ordered by construction); Readback buffers are STAGING so the CPU can map them.
    BufferHandle D3D11Device::CreateBuffer(const BufferDesc& desc, std::span<const std::byte> initialData) {
        DeviceImpl& impl = *m_impl;
        if (desc.size == 0 || desc.size > 0x7FFFFF00ull) {
            RHI_LOG_ERROR("D3D11: CreateBuffer '{}': size {} is out of range", desc.name, desc.size);
            return {};
        }
        const bool readback = desc.memory == MemoryType::Readback;
        const bool storage = Any(desc.usage & BufferUsage::Storage);
        const bool indirect = Any(desc.usage & BufferUsage::Indirect);
        const bool uniform = Any(desc.usage & BufferUsage::Uniform);

        BufferRec rec;
        rec.size = desc.size;
        rec.usage = desc.usage;
        rec.memory = desc.memory;
        rec.name = desc.name ? desc.name : "";
        uint64_t alloc = desc.size;

        D3D11_BUFFER_DESC bd{};
        if (readback) {
            bd.Usage = D3D11_USAGE_STAGING;
            bd.CPUAccessFlags = D3D11_CPU_ACCESS_READ | D3D11_CPU_ACCESS_WRITE;
        } else {
            bd.Usage = D3D11_USAGE_DEFAULT;
            if (Any(desc.usage & BufferUsage::Vertex)) bd.BindFlags |= D3D11_BIND_VERTEX_BUFFER;
            if (Any(desc.usage & BufferUsage::Index)) bd.BindFlags |= D3D11_BIND_INDEX_BUFFER;
            if (uniform) {
                alloc = AlignUp11(desc.size, 256); // a bound range is a multiple of 16 constants (256 bytes)
                if (impl.cbDirect && !storage) {   // a structured buffer cannot also be a constant buffer
                    bd.BindFlags |= D3D11_BIND_CONSTANT_BUFFER;
                    rec.constantDirect = true;
                }
            }
            if (storage) {
                if (impl.featureLevel < D3D_FEATURE_LEVEL_11_0) {
                    RHI_LOG_ERROR("D3D11: CreateBuffer '{}': storage buffers need feature level 11_0", rec.name);
                    return {};
                }
                bd.BindFlags |= D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
                alloc = AlignUp11(alloc, 4);
                if (indirect) { // GPU-written draw arguments: raw (ByteAddressBuffer) + DRAWINDIRECT_ARGS
                    bd.MiscFlags |= D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
                    rec.rawView = true;
                } else {        // StructuredBuffer<uint> / RWStructuredBuffer<uint> (the light-cluster list)
                    bd.MiscFlags |= D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
                    bd.StructureByteStride = 4;
                    rec.structuredView = true;
                }
            }
            if (indirect) {
                if (impl.featureLevel < D3D_FEATURE_LEVEL_11_0) {
                    RHI_LOG_ERROR("D3D11: CreateBuffer '{}': indirect buffers need feature level 11_0", rec.name);
                    return {};
                }
                bd.MiscFlags |= D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS;
            }
        }
        bd.ByteWidth = static_cast<UINT>(alloc);
        rec.allocSize = alloc;

        // The runtime reads ByteWidth bytes from pSysMem: pad a short initial blob with zeros.
        std::vector<std::byte> padded;
        D3D11_SUBRESOURCE_DATA init{};
        const bool hasInit = !initialData.empty();
        if (hasInit || rec.constantDirect) {
            padded.assign(alloc, std::byte{0});
            if (hasInit) std::memcpy(padded.data(), initialData.data(), (std::min<uint64_t>)(initialData.size(), desc.size));
            init.pSysMem = padded.data();
        }
        const HRESULT hr = impl.device->CreateBuffer(&bd, init.pSysMem ? &init : nullptr, &rec.buffer);
        if (FAILED(hr)) {
            RHI_LOG_ERROR("D3D11: CreateBuffer '{}' ({} bytes) failed (HRESULT 0x{:08X})", rec.name, alloc, static_cast<unsigned>(hr));
            return {};
        }
        impl.SetName(rec.buffer.Get(), rec.name.c_str());
        if (rec.constantDirect) rec.shadow = std::move(padded);
        return impl.buffers.Allocate(std::move(rec));
    }

    ID3D11ShaderResourceView* DeviceImpl::BufferSrv(BufferRec& rec, uint64_t offset, uint64_t size) {
        if (!rec.buffer || !(rec.structuredView || rec.rawView)) return nullptr;
        const uint64_t bytes = size ? size : rec.size - (std::min)(offset, rec.size);
        const uint64_t first = offset / 4, count = (std::min)(bytes, rec.allocSize - (std::min)(offset, rec.allocSize)) / 4;
        if (count == 0) return nullptr;
        const uint64_t key = (first << 32) | count;
        if (auto it = rec.srvs.find(key); it != rec.srvs.end()) return it->second.Get();
        D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
        if (rec.rawView) {
            sd.Format = DXGI_FORMAT_R32_TYPELESS;
            sd.ViewDimension = D3D11_SRV_DIMENSION_BUFFEREX;
            sd.BufferEx.FirstElement = static_cast<UINT>(first);
            sd.BufferEx.NumElements = static_cast<UINT>(count);
            sd.BufferEx.Flags = D3D11_BUFFEREX_SRV_FLAG_RAW;
        } else {
            sd.Format = DXGI_FORMAT_UNKNOWN;
            sd.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
            sd.Buffer.FirstElement = static_cast<UINT>(first);
            sd.Buffer.NumElements = static_cast<UINT>(count);
        }
        ComPtr<ID3D11ShaderResourceView> view;
        if (FAILED(device->CreateShaderResourceView(rec.buffer.Get(), &sd, &view))) return nullptr;
        return rec.srvs.emplace(key, std::move(view)).first->second.Get();
    }

    ID3D11UnorderedAccessView* DeviceImpl::BufferUav(BufferRec& rec, uint64_t offset, uint64_t size) {
        if (!rec.buffer || !(rec.structuredView || rec.rawView)) return nullptr;
        const uint64_t bytes = size ? size : rec.size - (std::min)(offset, rec.size);
        const uint64_t first = offset / 4, count = (std::min)(bytes, rec.allocSize - (std::min)(offset, rec.allocSize)) / 4;
        if (count == 0) return nullptr;
        const uint64_t key = (first << 32) | count;
        if (auto it = rec.uavs.find(key); it != rec.uavs.end()) return it->second.Get();
        D3D11_UNORDERED_ACCESS_VIEW_DESC ud{};
        ud.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
        ud.Buffer.FirstElement = static_cast<UINT>(first);
        ud.Buffer.NumElements = static_cast<UINT>(count);
        if (rec.rawView) { ud.Format = DXGI_FORMAT_R32_TYPELESS; ud.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW; }
        else ud.Format = DXGI_FORMAT_UNKNOWN;
        ComPtr<ID3D11UnorderedAccessView> view;
        if (FAILED(device->CreateUnorderedAccessView(rec.buffer.Get(), &ud, &view))) return nullptr;
        return rec.uavs.emplace(key, std::move(view)).first->second.Get();
    }

    ID3D11Buffer* DeviceImpl::PushBuffer(uint32_t index) {
        if (index >= pushBuffers.size()) return nullptr;
        if (!pushBuffers[index]) {
            D3D11_BUFFER_DESC bd{};
            bd.ByteWidth = kPushBufferBytes;
            bd.Usage = D3D11_USAGE_DYNAMIC;
            bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
            bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            if (FAILED(device->CreateBuffer(&bd, nullptr, &pushBuffers[index]))) return nullptr;
            SetName(pushBuffers[index].Get(), "titan.pushConstants");
        }
        return pushBuffers[index].Get();
    }

    ID3D11Buffer* DeviceImpl::ScratchCb(uint32_t slot, uint32_t bytes) {
        if (slot >= scratchCbs.size()) return nullptr;
        bytes = static_cast<uint32_t>((std::min<uint64_t>)(AlignUp11((std::max)(bytes, 16u), 16), D3D11Abi::kMaxConstantBufferBytes));
        if (!scratchCbs[slot] || scratchCbBytes[slot] < bytes) {
            const uint32_t capacity = static_cast<uint32_t>((std::min<uint64_t>)(AlignUp11(bytes, 256), D3D11Abi::kMaxConstantBufferBytes));
            D3D11_BUFFER_DESC bd{};
            bd.ByteWidth = capacity;
            bd.Usage = D3D11_USAGE_DEFAULT;
            bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
            ComPtr<ID3D11Buffer> fresh;
            if (FAILED(device->CreateBuffer(&bd, nullptr, &fresh))) return nullptr;
            SetName(fresh.Get(), "titan.cbScratch");
            scratchCbs[slot] = std::move(fresh);
            scratchCbBytes[slot] = capacity;
        }
        return scratchCbs[slot].Get();
    }

    // ---- textures --------------------------------------------------------------------------------
    TextureHandle D3D11Device::CreateTexture(const TextureDesc& desc, std::span<const std::byte> initialData) {
        DeviceImpl& impl = *m_impl;
        const char* name = desc.name ? desc.name : "";
        const uint32_t typed = ToDxgiFormat11(desc.format);
        if (typed == D3D11Abi::kFormatUnknown || desc.width == 0 || desc.height == 0) {
            RHI_LOG_ERROR("D3D11: CreateTexture '{}': unsupported format or empty extent", name);
            return {};
        }
        const uint32_t maxDim = m_caps.maxTexture2D;
        if (desc.width > maxDim || desc.height > maxDim) {
            RHI_LOG_ERROR("D3D11: CreateTexture '{}': {}x{} exceeds the feature level's {} limit", name, desc.width, desc.height, maxDim);
            return {};
        }
        const bool depthFormat = IsDepthFormat(desc.format);
        const bool compressed = IsCompressedFormat(desc.format);
        const bool sampled = Any(desc.usage & TextureUsage::Sampled);
        const bool renderTarget = Any(desc.usage & TextureUsage::RenderTarget);
        const bool depthStencil = Any(desc.usage & TextureUsage::DepthStencil);
        const bool storage = Any(desc.usage & TextureUsage::Storage);
        const bool copySrc = Any(desc.usage & TextureUsage::CopySrc);
        const uint32_t samples = (std::max)(1u, desc.samples);
        const bool volume = desc.dimension == TextureViewDimension::D3;
        const bool cube = desc.dimension == TextureViewDimension::Cube;
        const bool array = desc.dimension == TextureViewDimension::D2Array || cube;
        if (samples > 1 && (volume || array || compressed || storage || !((m_caps.msaaMask & samples) != 0))) {
            RHI_LOG_ERROR("D3D11: CreateTexture '{}': {}x multisampling is not available for this texture / device", name, samples);
            return {};
        }
        if (storage && !m_caps.storageTextures) {
            RHI_LOG_ERROR("D3D11: CreateTexture '{}': storage textures need typed UAV stores (feature level 11_0 + driver support)", name);
            return {};
        }

        TextureRec rec;
        rec.width = desc.width;
        rec.height = desc.height;
        rec.format = desc.format;
        rec.usage = desc.usage;
        rec.dimension = desc.dimension;
        rec.samples = samples;
        rec.name = name;
        rec.depth = volume ? (std::max)(1u, desc.depth) : 1u;
        rec.arrayLayers = array ? (std::max)(1u, desc.arrayLayers) : 1u;
        rec.mipLevels = samples > 1 ? 1u : (std::max)(1u, desc.mipLevels);

        const bool needSrv = sampled || copySrc || (samples > 1 && depthStencil);
        const bool autoMips = rec.mipLevels > 1 && sampled && !depthFormat && !compressed && !volume; // mips are generated by blits
        UINT bind = 0;
        if (needSrv) bind |= D3D11_BIND_SHADER_RESOURCE;
        if (renderTarget || autoMips) bind |= D3D11_BIND_RENDER_TARGET;
        if (depthStencil) bind |= D3D11_BIND_DEPTH_STENCIL;
        if (storage) bind |= D3D11_BIND_UNORDERED_ACCESS;
        const DXGI_FORMAT resFormat = static_cast<DXGI_FORMAT>(ToDxgiResourceFormat11(desc.format, depthStencil));

        HRESULT hr;
        if (volume) {
            D3D11_TEXTURE3D_DESC td{};
            td.Width = desc.width; td.Height = desc.height; td.Depth = rec.depth;
            td.MipLevels = rec.mipLevels; td.Format = resFormat; td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = bind;
            ComPtr<ID3D11Texture3D> tex;
            hr = impl.device->CreateTexture3D(&td, nullptr, &tex);
            if (SUCCEEDED(hr)) rec.resource = tex;
        } else {
            D3D11_TEXTURE2D_DESC td{};
            td.Width = desc.width; td.Height = desc.height; td.MipLevels = rec.mipLevels; td.ArraySize = rec.arrayLayers;
            td.Format = resFormat; td.SampleDesc.Count = samples; td.SampleDesc.Quality = 0;
            td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = bind;
            td.MiscFlags = cube ? D3D11_RESOURCE_MISC_TEXTURECUBE : 0;
            ComPtr<ID3D11Texture2D> tex;
            hr = impl.device->CreateTexture2D(&td, nullptr, &tex);
            if (SUCCEEDED(hr)) rec.resource = tex;
        }
        if (FAILED(hr)) {
            RHI_LOG_ERROR("D3D11: CreateTexture '{}' ({}x{}, {} mips) failed (HRESULT 0x{:08X})", name, desc.width, desc.height, rec.mipLevels, static_cast<unsigned>(hr));
            return {};
        }
        impl.SetName(rec.resource.Get(), name);

        // ---- views ---------------------------------------------------------------------------------
        if (needSrv) {
            D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
            sd.Format = static_cast<DXGI_FORMAT>(ToDxgiSrvFormat11(desc.format));
            if (volume) { sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE3D; sd.Texture3D.MipLevels = rec.mipLevels; }
            else if (cube && rec.arrayLayers == 6) { sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBE; sd.TextureCube.MipLevels = rec.mipLevels; }
            else if (cube) { sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBEARRAY; sd.TextureCubeArray.MipLevels = rec.mipLevels; sd.TextureCubeArray.NumCubes = rec.arrayLayers / 6; }
            else if (array) { sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY; sd.Texture2DArray.MipLevels = rec.mipLevels; sd.Texture2DArray.ArraySize = rec.arrayLayers; }
            else if (samples > 1) sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DMS;
            else { sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D; sd.Texture2D.MipLevels = rec.mipLevels; }
            if (FAILED(impl.device->CreateShaderResourceView(rec.resource.Get(), &sd, &rec.srv))) {
                RHI_LOG_ERROR("D3D11: CreateTexture '{}': the shader-resource view failed", name);
                return {};
            }
        }
        if (renderTarget && !depthFormat) {
            D3D11_RENDER_TARGET_VIEW_DESC rd{};
            rd.Format = static_cast<DXGI_FORMAT>(typed);
            if (volume) { rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE3D; rd.Texture3D.WSize = rec.depth; }
            else if (array) { rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DARRAY; rd.Texture2DArray.ArraySize = 1; }
            else if (samples > 1) rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DMS;
            else rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
            if (FAILED(impl.device->CreateRenderTargetView(rec.resource.Get(), &rd, &rec.rtv))) {
                RHI_LOG_ERROR("D3D11: CreateTexture '{}': the render-target view failed", name);
                return {};
            }
        }
        if (depthStencil) rec.dsvs.resize(rec.arrayLayers);
        if (storage) {
            rec.uavs.resize(rec.mipLevels);
            for (uint32_t mip = 0; mip < rec.mipLevels; ++mip) {
                D3D11_UNORDERED_ACCESS_VIEW_DESC ud{};
                ud.Format = static_cast<DXGI_FORMAT>(typed);
                if (volume) { ud.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE3D; ud.Texture3D.MipSlice = mip; ud.Texture3D.WSize = (std::max)(1u, rec.depth >> mip); }
                else if (array) { ud.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2DARRAY; ud.Texture2DArray.MipSlice = mip; ud.Texture2DArray.ArraySize = rec.arrayLayers; }
                else { ud.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D; ud.Texture2D.MipSlice = mip; }
                if (FAILED(impl.device->CreateUnorderedAccessView(rec.resource.Get(), &ud, &rec.uavs[mip]))) {
                    RHI_LOG_ERROR("D3D11: CreateTexture '{}': the unordered-access view of mip {} failed", name, mip);
                    return {};
                }
            }
        }
        rec.srvMips.resize(rec.mipLevels);
        rec.rtvMips.resize(rec.mipLevels);

        if (!initialData.empty()) {
            std::lock_guard lock(impl.ctxMutex); // UpdateSubresource uses the (single-threaded) immediate context
            impl.UploadTextureMip(rec, 0, initialData, "CreateTexture");
        }
        return impl.textures.Allocate(std::move(rec));
    }

    ID3D11DepthStencilView* DeviceImpl::TextureDsv(TextureRec& rec, uint32_t layer) {
        if (!rec.resource || rec.dsvs.empty() || layer >= rec.dsvs.size()) return nullptr;
        if (!rec.dsvs[layer]) {
            D3D11_DEPTH_STENCIL_VIEW_DESC dd{};
            dd.Format = static_cast<DXGI_FORMAT>(ToDxgiFormat11(rec.format));
            if (rec.arrayLayers > 1 || rec.dimension != TextureViewDimension::D2) {
                dd.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DARRAY;
                dd.Texture2DArray.FirstArraySlice = layer;
                dd.Texture2DArray.ArraySize = 1;
            } else {
                dd.ViewDimension = rec.samples > 1 ? D3D11_DSV_DIMENSION_TEXTURE2DMS : D3D11_DSV_DIMENSION_TEXTURE2D;
            }
            if (FAILED(device->CreateDepthStencilView(rec.resource.Get(), &dd, &rec.dsvs[layer]))) return nullptr;
        }
        return rec.dsvs[layer].Get();
    }

    ID3D11ShaderResourceView* DeviceImpl::TextureSrvMip(TextureRec& rec, uint32_t mip) {
        if (!rec.resource || mip >= rec.srvMips.size() || rec.dimension != TextureViewDimension::D2 || rec.samples > 1) return nullptr;
        if (!rec.srvMips[mip]) {
            D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
            sd.Format = static_cast<DXGI_FORMAT>(ToDxgiSrvFormat11(rec.format));
            sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
            sd.Texture2D.MostDetailedMip = mip;
            sd.Texture2D.MipLevels = 1;
            if (FAILED(device->CreateShaderResourceView(rec.resource.Get(), &sd, &rec.srvMips[mip]))) return nullptr;
        }
        return rec.srvMips[mip].Get();
    }

    ID3D11RenderTargetView* DeviceImpl::TextureRtvMip(TextureRec& rec, uint32_t mip) {
        if (!rec.resource || mip >= rec.rtvMips.size() || rec.dimension != TextureViewDimension::D2 || rec.samples > 1) return nullptr;
        if (!rec.rtvMips[mip]) {
            D3D11_RENDER_TARGET_VIEW_DESC rd{};
            rd.Format = static_cast<DXGI_FORMAT>(ToDxgiFormat11(rec.format));
            rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
            rd.Texture2D.MipSlice = mip;
            if (FAILED(device->CreateRenderTargetView(rec.resource.Get(), &rd, &rec.rtvMips[mip]))) return nullptr;
        }
        return rec.rtvMips[mip].Get();
    }

    bool DeviceImpl::UploadTextureMip(TextureRec& rec, uint32_t mip, std::span<const std::byte> data, const char* what) {
        if (rec.samples > 1 || IsDepthFormat(rec.format) || rec.swapchainImage) {
            RHI_LOG_WARN("D3D11: {} '{}': multisampled / depth / swapchain images cannot be written from the CPU", what, rec.name);
            return false;
        }
        const uint32_t mw = (std::max)(1u, rec.width >> mip), mh = (std::max)(1u, rec.height >> mip);
        const uint64_t rowPitch = FormatRowPitch(rec.format, mw);
        const uint64_t sliceBytes = FormatBytesForExtent(rec.format, mw, mh);
        if (rec.dimension == TextureViewDimension::D3) {
            const uint32_t slices = (std::max)(1u, rec.depth >> mip);
            if (data.size() != sliceBytes * slices) {
                RHI_LOG_WARN("D3D11: {} '{}': mip {} needs {} bytes ({}x{}x{}), got {}", what, rec.name, mip, sliceBytes * slices, mw, mh, slices, data.size());
                return false;
            }
            ctx->UpdateSubresource(rec.resource.Get(), CalcSubresource11(mip, 0, rec.mipLevels), nullptr, data.data(),
                                   static_cast<UINT>(rowPitch), static_cast<UINT>(sliceBytes));
            return true;
        }
        uint32_t slices = rec.arrayLayers;
        if (data.size() == sliceBytes * slices) { /* every layer */ }
        else if (data.size() == sliceBytes) slices = 1; // layer 0 only
        else {
            RHI_LOG_WARN("D3D11: {} '{}': mip {} needs {} bytes per layer ({}x{}, {} layers), got {}", what, rec.name, mip, sliceBytes, mw, mh, rec.arrayLayers, data.size());
            return false;
        }
        for (uint32_t s = 0; s < slices; ++s)
            ctx->UpdateSubresource(rec.resource.Get(), CalcSubresource11(mip, s, rec.mipLevels), nullptr, data.data() + s * sliceBytes,
                                   static_cast<UINT>(rowPitch), 0);
        return true;
    }

    TextureHandle DeviceImpl::RegisterSwapchainImage(ID3D11Texture2D* backBuffer, uint32_t width, uint32_t height, Format format) {
        TextureRec rec;
        rec.resource = backBuffer;
        rec.width = width;
        rec.height = height;
        rec.format = format;
        rec.usage = TextureUsage::RenderTarget | TextureUsage::CopySrc;
        rec.name = "swapchain.backBuffer";
        rec.swapchainImage = true;
        if (FAILED(device->CreateRenderTargetView(backBuffer, nullptr, &rec.rtv))) return {};
        rec.srvMips.resize(1);
        rec.rtvMips.resize(1);
        return textures.Allocate(std::move(rec));
    }

    void DeviceImpl::UnregisterSwapchainImage(TextureHandle image) { textures.Free(image); }

    // ---- samplers / layouts / groups -----------------------------------------------------------------
    SamplerHandle D3D11Device::CreateSampler(const SamplerDesc& desc) {
        const bool aniso = desc.maxAnisotropy > 1.0f;
        D3D11_SAMPLER_DESC sd{};
        sd.Filter = static_cast<D3D11_FILTER>(ToD3D11Filter(desc.minFilter, desc.magFilter, desc.mipFilter, aniso));
        sd.AddressU = static_cast<D3D11_TEXTURE_ADDRESS_MODE>(ToD3D11Address(desc.addressU));
        sd.AddressV = static_cast<D3D11_TEXTURE_ADDRESS_MODE>(ToD3D11Address(desc.addressV));
        sd.AddressW = sd.AddressV;
        sd.MaxAnisotropy = aniso ? static_cast<UINT>(std::clamp(std::lround(desc.maxAnisotropy), 1l, 16l)) : 1u;
        sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
        sd.MinLOD = 0.0f;
        sd.MaxLOD = D3D11_FLOAT32_MAX;
        SamplerRec rec;
        rec.name = desc.name ? desc.name : "";
        if (FAILED(m_impl->device->CreateSamplerState(&sd, &rec.state))) {
            RHI_LOG_ERROR("D3D11: CreateSampler '{}' failed", rec.name);
            return {};
        }
        m_impl->SetName(rec.state.Get(), rec.name.c_str());
        return m_impl->samplers.Allocate(std::move(rec));
    }

    BindLayoutHandle D3D11Device::CreateBindLayout(const BindLayoutDesc& desc) {
        BindLayoutRec rec;
        rec.bindings = desc.bindings;
        rec.name = desc.name ? desc.name : "";
        return m_impl->bindLayouts.Allocate(std::move(rec));
    }

    PipelineLayoutHandle D3D11Device::CreatePipelineLayout(const PipelineLayoutDesc& desc) {
        if (desc.pushConstants.size() > kMaxPushRanges) {
            RHI_LOG_ERROR("D3D11: CreatePipelineLayout '{}': {} push-constant ranges (max {})", desc.name, desc.pushConstants.size(), kMaxPushRanges);
            return {};
        }
        PipelineLayoutRec rec;
        rec.sets = desc.sets;
        rec.pushConstants = desc.pushConstants;
        rec.name = desc.name ? desc.name : "";
        return m_impl->pipelineLayouts.Allocate(std::move(rec));
    }

    BindGroupHandle D3D11Device::CreateBindGroup(const BindGroupDesc& desc) {
        BindGroupRec rec;
        rec.layout = desc.layout;
        rec.entries = desc.entries;
        rec.name = desc.name ? desc.name : "";
        return m_impl->bindGroups.Allocate(std::move(rec));
    }

    ShaderHandle D3D11Device::CreateShader(const ShaderDesc& desc) {
        if (desc.language != ShaderLanguage::HLSL && desc.language != ShaderLanguage::SPIRV) {
            RHI_LOG_ERROR("D3D11: CreateShader '{}': the backend takes HLSL text (or DXBC bytecode on the SPIRV tag), not {}", desc.name, static_cast<int>(desc.language));
            return {};
        }
        ShaderRec rec;
        rec.stage = desc.stage;
        rec.language = desc.language;
        rec.code.assign(desc.code.begin(), desc.code.end());
        rec.entryPoint = desc.entryPoint ? desc.entryPoint : "main";
        rec.name = desc.name ? desc.name : "";
        return m_impl->shaders.Allocate(std::move(rec));
    }

    // ---- destruction -----------------------------------------------------------------------------------
    // The runtime keeps a resource alive while the context still references it, so releasing a record
    // is safe even if a list in flight bound it; the lock keeps a Destroy from racing a replay.
    void D3D11Device::Destroy(BufferHandle h) { std::lock_guard lock(m_impl->ctxMutex); m_impl->buffers.Free(h); }
    void D3D11Device::Destroy(TextureHandle h) { std::lock_guard lock(m_impl->ctxMutex); m_impl->textures.Free(h); }
    void D3D11Device::Destroy(SamplerHandle h) { m_impl->samplers.Free(h); }
    void D3D11Device::Destroy(ShaderHandle h) { m_impl->shaders.Free(h); }
    void D3D11Device::Destroy(BindLayoutHandle h) { m_impl->bindLayouts.Free(h); }
    void D3D11Device::Destroy(PipelineLayoutHandle h) { m_impl->pipelineLayouts.Free(h); }
    void D3D11Device::Destroy(BindGroupHandle h) { m_impl->bindGroups.Free(h); }
    void D3D11Device::Destroy(PipelineHandle h) { std::lock_guard lock(m_impl->ctxMutex); m_impl->pipelines.Free(h); }
    void D3D11Device::Destroy(ComputePipelineHandle h) { std::lock_guard lock(m_impl->ctxMutex); m_impl->computePipelines.Free(h); }
}
