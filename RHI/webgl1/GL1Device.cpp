// SPDX-License-Identifier: Apache-2.0
#include "RHI/Error.hpp"
#include "RHI/webgl1/GL1Device.hpp"

#include <chrono>
#include <algorithm>
#include <cstring>
#include <sstream>
#include <stdexcept>
#include <utility>

#if defined(__EMSCRIPTEN__) && !defined(RHI_GL_FAKE)
    #include <emscripten/html5.h>
#endif

#include "RHI/webgl1/GL1CommandList.hpp"
#include "RHI/webgl1/GL1Swapchain.hpp"
#include "RHI/Log.hpp"
#include "RHI/NativeWindow.hpp"

#if !defined(RHI_GL_FAKE) && !defined(RHI_GLES)
    #error "RHI/webgl1 is the browser (Emscripten) OpenGL ES 2.0 backend: build it with TITAN_ENABLE_WEBGL1 on an Emscripten toolchain (or against the fake GL)."
#endif

namespace rhi::Gl1 {
    namespace {
        const char* Name(const char* n) { return n ? n : ""; }

        // Prints a warning when one RHI call blocks the frame thread for a noticeable time. On phones a
        // synchronous shader compile + link (first use of a material) or a large texture upload is what
        // shows up as a hitch while the frame counter still reads 60.
        struct StallTimer {
            const char* what;
            const char* name;
            size_t bytes;
            std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
            ~StallTimer() {
                const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
                if (ms >= 4.0) RHI_LOG_WARN("WebGL1 RHI: {} '{}' blocked the frame thread for {:.1f} ms ({} bytes) - a hitch; create it before gameplay", what, name, ms, bytes);
            }
        };

        // Turns an extension on in the browser's context. Emscripten enables every supported
        // extension at context creation by default; asking again is idempotent and makes the
        // dependency explicit (and survives -sGL_... configurations that disable the default).
        void EnableExtension(const char* name) {
#if defined(__EMSCRIPTEN__) && !defined(RHI_GL_FAKE)
            emscripten_webgl_enable_extension(emscripten_webgl_get_current_context(), name);
#else
            (void)name;
#endif
        }

        GLuint CompileStage1(GLenum type, const std::string& source, const std::string& label) {
            const GLuint shader = RHI_GL_CALL(glCreateShader, type);
            const char* src = source.c_str();
            const GLint len = static_cast<GLint>(source.size());
            RHI_GL_CALL(glShaderSource, shader, 1, &src, &len);
            RHI_GL_CALL(glCompileShader, shader);
            GLint ok = 0;
            RHI_GL_CALL(glGetShaderiv, shader, GL_COMPILE_STATUS, &ok);
            if (!ok) {
                GLint logLen = 0;
                RHI_GL_CALL(glGetShaderiv, shader, GL_INFO_LOG_LENGTH, &logLen);
                std::vector<char> log(static_cast<size_t>(logLen > 1 ? logLen : 1));
                RHI_GL_CALL(glGetShaderInfoLog, shader, logLen, nullptr, log.data());
                RHI_GL_CALL(glDeleteShader, shader);
                throw rhi::Error(rhi::ErrorCode::ShaderCompileFailed, "WebGL1 shader compile error in " + label + ":\n" + (log.empty() ? "" : log.data()));
            }
            return shader;
        }

        // The fragment stage of a depth-only pipeline: a WebGL 1.0 program always needs one.
        const char* kEmptyFragment = "precision mediump float;\nvoid main() {}\n";

        // The fullscreen blit used by BlitTexture (ES 2.0 has no glBlitFramebuffer).
        const char* kBlitVertex =
            "attribute vec2 aPos;\n"
            "uniform vec4 uUv; // xy = scale, zw = offset (dst triangle space -> source uv)\n"
            "varying vec2 vUv;\n"
            "void main() {\n"
            "    gl_Position = vec4(aPos, 0.0, 1.0);\n"
            "    vUv = (aPos * 0.5 + 0.5) * uUv.xy + uUv.zw;\n"
            "}\n";
        const char* kBlitFragment =
            "precision mediump float;\n"
            "varying vec2 vUv;\n"
            "uniform sampler2D uSrc;\n"
            "void main() { gl_FragColor = texture2D(uSrc, vUv); }\n";
    }

    std::unique_ptr<IDevice> CreateGL1Device(const DeviceConfig& config, NativeWindow& window) {
        return std::make_unique<GL1Device>(config, window);
    }

    // -------------------------------------------------------------------------------------------- context
    GL1Device::GL1Device(const DeviceConfig& config, NativeWindow& window) : m_window(window) {
        CreateContext(config.vsync);
        FillCaps();
        RHI_LOG_INFO("WebGL1 RHI device: {} | {} | {}", m_vendor.empty() ? "?" : m_vendor, m_version.empty() ? "?" : m_version, m_renderer);
    }

    void GL1Device::CreateContext(bool vsync) {
        GLContextDesc ctx;
        ctx.vsync = vsync;
        ctx.esProfile = true;
        ctx.coreProfile = false;
        ctx.major = 2;  // SDL maps an ES 2.x request on Emscripten to a WebGL 1.0 context
        ctx.minor = 0;
        if (!m_window.CreateGLContext(ctx))
            throw rhi::Error(rhi::ErrorCode::NoCompatibleDevice, "Failed to create a WebGL 1.0 context. This browser or device has no WebGL support.");
        // ES 2.0 / WebGL 1.0 entry points come straight from the browser's GL library: nothing to load.
    }

    void GL1Device::FillCaps() {
        const auto str = [](GLenum name) {
            const GLubyte* s = RHI_GL_CALL(glGetString, name);
            return s ? std::string(reinterpret_cast<const char*>(s)) : std::string();
        };
        m_vendor = str(GL_VENDOR);
        m_renderer = str(GL_RENDERER);
        m_version = str(GL_VERSION);
        m_extensions = str(GL_EXTENSIONS);
        const auto has = [this](const char* n) { return m_extensions.find(n) != std::string::npos; };

        for (const char* e : {"ANGLE_instanced_arrays", "OES_element_index_uint", "WEBGL_depth_texture", "WEBGL_draw_buffers",
                              "OES_texture_half_float", "OES_texture_half_float_linear", "EXT_color_buffer_half_float",
                              "OES_texture_float", "OES_texture_float_linear", "WEBGL_color_buffer_float",
                              "OES_standard_derivatives", "EXT_blend_minmax", "EXT_texture_filter_anisotropic",
                              "WEBGL_compressed_texture_s3tc", "WEBGL_compressed_texture_astc"})
            if (has(e)) EnableExtension(e);

        Gl1Features& f = m_features;
        f.instancedArrays = has("ANGLE_instanced_arrays");
        f.uint32Indices = has("OES_element_index_uint");
        f.depthTexture = has("WEBGL_depth_texture");
        f.drawBuffers = has("WEBGL_draw_buffers");
        f.halfFloatTexture = has("OES_texture_half_float");
        f.halfFloatLinear = has("OES_texture_half_float_linear");
        f.colorBufferHalfFloat = has("EXT_color_buffer_half_float");
        f.floatTexture = has("OES_texture_float");
        f.floatLinear = has("OES_texture_float_linear");
        f.colorBufferFloat = has("WEBGL_color_buffer_float");
        f.standardDerivatives = has("OES_standard_derivatives");
        if (!f.standardDerivatives)
            RHI_LOG_WARN("WebGL1: no OES_standard_derivatives; MSDF text edges and flat-shaded lighting use fallbacks");
        f.blendMinMax = has("EXT_blend_minmax");
        f.anisotropy = has("EXT_texture_filter_anisotropic");
        f.s3tc = has("WEBGL_compressed_texture_s3tc");
        f.astc = has("WEBGL_compressed_texture_astc");

        GLint maxTex = 0, maxAttribs = 0;
        RHI_GL_CALL(glGetIntegerv, GL_MAX_TEXTURE_SIZE, &maxTex);
        RHI_GL_CALL(glGetIntegerv, GL_MAX_VERTEX_ATTRIBS, &maxAttribs);
        m_maxVertexAttribs = std::clamp<uint32_t>(maxAttribs > 0 ? static_cast<uint32_t>(maxAttribs) : 8u, 1u, GL1State::kMaxAttribs);

        m_caps.api = GraphicsAPI::WebGL1;
        m_caps.clipDepthZeroToOne = false;
        m_caps.clipYDown = false;
        m_caps.minUniformOffsetAlignment = 16; // the UBO emulation reads std140 slices by member: vec4 alignment is enough
        m_caps.maxTexture2D = maxTex > 0 ? static_cast<uint32_t>(maxTex) : 2048u;
        m_caps.maxColorAttachments = 1;
        if (f.drawBuffers) {
            GLint maxDraw = 1, maxAttach = 1;
            RHI_GL_CALL(glGetIntegerv, GL_MAX_DRAW_BUFFERS_WEBGL, &maxDraw);
            RHI_GL_CALL(glGetIntegerv, GL_MAX_COLOR_ATTACHMENTS_WEBGL, &maxAttach);
            m_caps.maxColorAttachments = std::clamp<uint32_t>(static_cast<uint32_t>(std::min(maxDraw, maxAttach)), 1u, kMaxColorAttachments);
        }
        m_caps.maxBindGroups = kMaxBindGroups;
        m_caps.msaaMask = 1;           // no multisampled textures (and the default framebuffer's antialias is not an RHI feature)
        m_caps.depthResolve = false;
        m_caps.copyRowPitchAlignment = 1;
        m_caps.compute = false;
        m_caps.storageBuffers = false;
        m_caps.sampledDepth = f.depthTexture;
        m_caps.instancing = f.instancedArrays;
        m_caps.anisotropy = f.anisotropy;
        m_caps.timestampQueries = false;   // EXT_disjoint_timer_query has a different API shape; not wired
        m_caps.pipelineStatistics = false;
        m_caps.asyncReadback = false;
        m_caps.maxPushConstantsSize = 128;
        m_caps.indirectDraw = false;
        m_caps.indirectFirstInstance = false;
        m_caps.readback = true;            // CPU shadow of readback buffers (gl.readPixels is synchronous in WebGL 1.0)
        m_caps.maxComputeWorkGroupCount = 0;
        // S3TC covers BC1 / BC3 only (no BC5 / BC7 in WebGL): the "BC family" flag stays false so the KTX2
        // consumer transcodes to RGBA8 as it does for any device without full BC. BC1 / BC3 textures are
        // still accepted when the extension is there. ASTC is all-or-nothing and matches the flag.
        m_caps.textureCompressionBC = false;
        m_caps.textureCompressionASTC = f.astc;
        m_caps.asyncCompute = false;
        m_caps.timelineSemaphore = false;
        m_caps.bindless = false;
        m_caps.maxBindlessResources = 0;

        if (!f.depthTexture)
            RHI_LOG_WARN("WebGL1: WEBGL_depth_texture is missing - shadow maps and the deferred path are unavailable (depth stays render-only)");

        // Uniform-precision rule of the shaders: highp in both stages. Warn when the fragment stage cannot.
        GLint range[2] = {0, 0}, precision = 0;
        RHI_GL_CALL(glGetShaderPrecisionFormat, GL_FRAGMENT_SHADER, GL_HIGH_FLOAT, range, &precision);
        if (precision == 0)
            RHI_LOG_WARN("WebGL1: this GPU has no highp float in fragment shaders; the *_es1 shaders' shared uniforms may fail to link");
        while (RHI_GL_CALL(glGetError) != GL_NO_ERROR) {} // probing must not leak an error into the first frame

        // ES 2.0 default state differs from the RHI's expectations in one place: tight 1-byte rows.
        RHI_GL_CALL(glPixelStorei, GL_UNPACK_ALIGNMENT, 1);
    }

    GpuInfo GL1Device::GetGpuInfo() const {
        GpuInfo info;
        info.api = GraphicsAPI::WebGL1;
        info.deviceName = m_renderer.empty() ? "unknown" : m_renderer;
        info.vendor = m_vendor.empty() ? "unknown" : m_vendor;
        info.deviceType = "not reported by WebGL";
        info.apiVersion = m_version;
        info.driver = "GLSL ES 1.00";
        {
            GpuPropertyGroup g{"Limits", {}};
            g.items.emplace_back("max texture size", std::to_string(m_caps.maxTexture2D));
            g.items.emplace_back("max vertex attribs", std::to_string(m_maxVertexAttribs));
            g.items.emplace_back("max colour attachments", std::to_string(m_caps.maxColorAttachments));
            info.propertyGroups.push_back(std::move(g));
        }
        {
            GpuFeatureGroup g{"WebGL 1.0 extensions the backend uses", {}};
            const Gl1Features& f = m_features;
            g.features.push_back({"ANGLE_instanced_arrays (hardware instancing, Tier 2)", f.instancedArrays, f.instancedArrays});
            g.features.push_back({"OES_element_index_uint (32-bit indices)", f.uint32Indices, f.uint32Indices});
            g.features.push_back({"WEBGL_depth_texture (sampled shadow maps)", f.depthTexture, f.depthTexture});
            g.features.push_back({"WEBGL_draw_buffers (MRT)", f.drawBuffers, f.drawBuffers});
            g.features.push_back({"OES_texture_half_float", f.halfFloatTexture, f.halfFloatTexture});
            g.features.push_back({"EXT_color_buffer_half_float (HDR targets)", f.colorBufferHalfFloat, f.colorBufferHalfFloat});
            g.features.push_back({"OES_texture_float", f.floatTexture, f.floatTexture});
            g.features.push_back({"OES_standard_derivatives (dFdx / fwidth)", f.standardDerivatives, f.standardDerivatives});
            g.features.push_back({"EXT_blend_minmax", f.blendMinMax, f.blendMinMax});
            g.features.push_back({"EXT_texture_filter_anisotropic", f.anisotropy, f.anisotropy});
            g.features.push_back({"WEBGL_compressed_texture_s3tc (BC1 / BC3)", f.s3tc, f.s3tc});
            g.features.push_back({"WEBGL_compressed_texture_astc", f.astc, f.astc});
            info.featureGroups.push_back(std::move(g));
        }
        std::istringstream in(m_extensions);
        std::string e;
        while (in >> e) info.otherExtensions.push_back(e);
        return info;
    }

    NativeDeviceHandles GL1Device::GetNativeHandles() const {
        NativeDeviceHandles h;
        h.api = GraphicsAPI::WebGL1;
        return h;
    }

    NativeTextureHandles GL1Device::GetTextureNative(TextureHandle texture) const {
        NativeTextureHandles out;
        const TextureRec* rec = m_textures.Get(texture);
        if (!rec || rec->texture == 0) return out;
        out.api = GraphicsAPI::WebGL1;
        out.resource = static_cast<uint64_t>(rec->texture);
        return out;
    }

    // -------------------------------------------------------------------------------------------- buffers
    BufferHandle GL1Device::CreateBuffer(const BufferDesc& d, std::span<const std::byte> initial) {
        if (HasFlag(d.usage, BufferUsage::Storage)) {
            RHI_LOG_ERROR("WebGL1 RHI: storage buffers do not exist in ES 2.0 ('{}')", Name(d.name));
            return {};
        }
        const bool vertex = HasFlag(d.usage, BufferUsage::Vertex);
        const bool index = HasFlag(d.usage, BufferUsage::Index);
        if (vertex && index) {
            RHI_LOG_ERROR("WebGL1 RHI: a buffer cannot be both a vertex and an index buffer (WebGL fixes a buffer's target at first bind) ('{}')", Name(d.name));
            return {};
        }
        if (d.memory == MemoryType::Readback && !HasFlag(d.usage, BufferUsage::CopyDst)) {
            RHI_LOG_ERROR("WebGL1 RHI: a readback buffer needs the CopyDst usage ('{}')", Name(d.name));
            return {};
        }
        if (initial.size() > d.size) {
            RHI_LOG_ERROR("WebGL1 RHI: initial data of buffer '{}' is larger than the buffer", Name(d.name));
            return {};
        }
        BufferRec rec;
        rec.size = d.size;
        rec.usage = d.usage;
        rec.memory = d.memory;
        rec.target = index ? GL_ELEMENT_ARRAY_BUFFER : GL_ARRAY_BUFFER;
        rec.hasShadow = HasFlag(d.usage, BufferUsage::Uniform) || HasFlag(d.usage, BufferUsage::CopySrc) ||
                        d.memory == MemoryType::Readback || (index && !m_features.uint32Indices);
        if (rec.hasShadow) {
            rec.shadow.assign(static_cast<size_t>(d.size), std::byte{0});
            if (!initial.empty()) std::memcpy(rec.shadow.data(), initial.data(), initial.size());
        }
        if ((vertex || index) && d.memory != MemoryType::Readback) {
            RHI_GL_CALL(glGenBuffers, 1, &rec.buffer);
            if (index) m_state.BindElementBuffer(rec.buffer); else m_state.BindArrayBuffer(rec.buffer);
            RHI_GL_CALL(glBufferData, rec.target, static_cast<GLsizeiptr>(d.size), nullptr,
                          d.memory == MemoryType::GpuOnly ? GL_STATIC_DRAW : GL_DYNAMIC_DRAW);
            if (!initial.empty())
                RHI_GL_CALL(glBufferSubData, rec.target, 0, static_cast<GLsizeiptr>(initial.size()), initial.data());
        }
        return m_buffers.Allocate(std::move(rec));
    }

    GLuint GL1Device::ResolveIndexBuffer(BufferRec& rec, IndexType type, GLenum& glType) {
        if (type == IndexType::UInt16 || m_features.uint32Indices) {
            glType = ToGl1(type);
            return rec.buffer;
        }
        if (!rec.hasShadow) return 0;
        if (!rec.index16 || rec.index16Version != rec.version) RebuildIndex16(rec);
        glType = GL_UNSIGNED_SHORT;
        return rec.index16Valid ? rec.index16 : 0;
    }

    void GL1Device::RebuildIndex16(BufferRec& rec) {
        // 32-bit indices without OES_element_index_uint: derive a 16-bit copy from the CPU shadow.
        rec.index16Version = rec.version;
        rec.index16Valid = true;
        std::vector<uint16_t> narrow(static_cast<size_t>(rec.size / 4));
        const auto* src = reinterpret_cast<const uint32_t*>(rec.shadow.data());
        for (size_t i = 0; i < narrow.size(); ++i) {
            if (src[i] > 0xFFFFu) { rec.index16Valid = false; break; }
            narrow[i] = static_cast<uint16_t>(src[i]);
        }
        if (!rec.index16) RHI_GL_CALL(glGenBuffers, 1, &rec.index16);
        m_state.BindElementBuffer(rec.index16);
        RHI_GL_CALL(glBufferData, GL_ELEMENT_ARRAY_BUFFER, static_cast<GLsizeiptr>(narrow.size() * sizeof(uint16_t)),
                      rec.index16Valid ? narrow.data() : nullptr, GL_DYNAMIC_DRAW);
        if (!rec.index16Valid)
            RHI_LOG_ERROR("WebGL1 RHI: a 32-bit index buffer holds an index >= 65536 and this context lacks OES_element_index_uint; draws from it are skipped");
    }

    void GL1Device::WriteBuffer(BufferHandle h, uint64_t offset, std::span<const std::byte> data) {
        BufferRec* b = m_buffers.Get(h);
        if (!b || data.empty() || offset + data.size() > b->size) return; // the validation layer reports it
        if (b->hasShadow) std::memcpy(b->shadow.data() + offset, data.data(), data.size());
        ++b->version;
        m_spikes.NoteBufferWrite(data.size());
        if (b->buffer) {
            if (b->target == GL_ELEMENT_ARRAY_BUFFER) m_state.BindElementBuffer(b->buffer); else m_state.BindArrayBuffer(b->buffer);
            RHI_GL_CALL(glBufferSubData, b->target, static_cast<GLintptr>(offset), static_cast<GLsizeiptr>(data.size()), data.data());
        }
    }

    std::vector<std::byte> GL1Device::ReadBufferSync(BufferHandle h, uint64_t offset, uint64_t size) {
        BufferRec* b = m_buffers.Get(h);
        if (!b || !b->hasShadow) return {}; // WebGL 1.0 cannot read a GPU buffer back: only shadowed buffers can
        const uint64_t end = size ? std::min<uint64_t>(offset + size, b->size) : b->size;
        if (offset >= end) return {};
        return std::vector<std::byte>(b->shadow.begin() + static_cast<ptrdiff_t>(offset), b->shadow.begin() + static_cast<ptrdiff_t>(end));
    }

    // -------------------------------------------------------------------------------------------- textures
    bool GL1Device::UploadLevel(TextureRec& rec, uint32_t level, uint32_t face, uint32_t x, uint32_t y, uint32_t w, uint32_t h,
                                const void* data, size_t bytes, bool sub) {
        const StallTimer stall{"texture upload", Name(rec.desc.name), bytes};
        m_spikes.NoteTextureUpload(bytes);
        m_state.BindTexture(0, rec.texture, rec.target);
        RHI_GL_CALL(glPixelStorei, GL_UNPACK_ALIGNMENT, 1);
        const GLenum target = rec.desc.dimension == TextureViewDimension::Cube ? static_cast<GLenum>(GL_TEXTURE_CUBE_MAP_POSITIVE_X + face) : GL_TEXTURE_2D;
        if (rec.format.compressed) {
            if (sub) return false; // WebGL 1.0 compressed sub-uploads need per-format block alignment rules: whole levels only
            RHI_GL_CALL(glCompressedTexImage2D, target, static_cast<GLint>(level), rec.format.format, static_cast<GLsizei>(w),
                          static_cast<GLsizei>(h), 0, static_cast<GLsizei>(bytes), data);
        } else if (sub) {
            RHI_GL_CALL(glTexSubImage2D, target, static_cast<GLint>(level), static_cast<GLint>(x), static_cast<GLint>(y),
                          static_cast<GLsizei>(w), static_cast<GLsizei>(h), rec.format.format, rec.format.type, data);
        } else {
            RHI_GL_CALL(glTexImage2D, target, static_cast<GLint>(level), static_cast<GLint>(rec.format.format), static_cast<GLsizei>(w),
                          static_cast<GLsizei>(h), 0, rec.format.format, rec.format.type, data);
        }
        return true;
    }

    bool GL1Device::AllocateTexture(TextureRec& rec, std::span<const std::byte> initial) {
        const TextureDesc& d = rec.desc;
        const char* name = Name(d.name);
        if (d.width == 0 || d.height == 0) { RHI_LOG_ERROR("WebGL1 RHI: texture '{}' has a zero extent", name); return false; }
        if (d.samples > 1) { RHI_LOG_ERROR("WebGL1 RHI: multisampled textures do not exist in WebGL 1.0 ('{}')", name); return false; }
        if (d.dimension == TextureViewDimension::D2Array || d.dimension == TextureViewDimension::D3) {
            RHI_LOG_ERROR("WebGL1 RHI: {} textures do not exist in WebGL 1.0 ('{}')", ToString(d.dimension), name);
            return false;
        }
        if (d.dimension == TextureViewDimension::Cube && d.arrayLayers != 6) {
            RHI_LOG_ERROR("WebGL1 RHI: cube textures must have exactly 6 layers (no cube arrays) ('{}')", name);
            return false;
        }
        if (d.width > m_caps.maxTexture2D || d.height > m_caps.maxTexture2D) {
            RHI_LOG_ERROR("WebGL1 RHI: texture '{}' ({}x{}) exceeds MAX_TEXTURE_SIZE {}", name, d.width, d.height, m_caps.maxTexture2D);
            return false;
        }
        rec.format = ToGl1TexFormat(d.format, m_features);
        const bool depthFormat = IsDepthFormat(d.format);
        // A depth / stencil image that is never sampled can live in a renderbuffer when the context has no depth textures.
        const bool renderbufferDepth = depthFormat && !m_features.depthTexture && !HasFlag(d.usage, TextureUsage::Sampled)
                                       && d.dimension == TextureViewDimension::D2;
        if (renderbufferDepth) {
            rec.format.supported = true;
            rec.format.depth = true;
            rec.format.stencil = HasStencil(d.format);
        }
        if (!rec.format.supported) {
            RHI_LOG_ERROR("WebGL1 RHI: format {} is not available in WebGL 1.0 on this context ('{}')", ToString(d.format), name);
            return false;
        }
        if (HasFlag(d.usage, TextureUsage::Storage)) { RHI_LOG_ERROR("WebGL1 RHI: storage textures do not exist ('{}')", name); return false; }
        if (HasFlag(d.usage, TextureUsage::RenderTarget)) {
            const bool ok = d.format == Format::RGBA8Unorm || d.format == Format::RGBA8Srgb || d.format == Format::BGRA8Unorm ||
                            d.format == Format::BGRA8Srgb ||
                            (d.format == Format::RGBA16Float && m_features.colorBufferHalfFloat) ||
                            (d.format == Format::RGBA32Float && m_features.colorBufferFloat);
            if (!ok) {
                RHI_LOG_ERROR("WebGL1 RHI: {} is not colour-renderable on this context ('{}')", ToString(d.format), name);
                return false;
            }
        }
        rec.npot = !IsPowerOfTwo(d.width) || !IsPowerOfTwo(d.height);
        rec.levels = (rec.npot || depthFormat) ? 1u : std::min(std::max(1u, d.mipLevels), MipLevelCount(d.width, d.height));
        rec.target = d.dimension == TextureViewDimension::Cube ? GL_TEXTURE_CUBE_MAP : GL_TEXTURE_2D;

        if (renderbufferDepth) {
            RHI_GL_CALL(glGenRenderbuffers, 1, &rec.renderbuffer);
            RHI_GL_CALL(glBindRenderbuffer, GL_RENDERBUFFER, rec.renderbuffer);
            RHI_GL_CALL(glRenderbufferStorage, GL_RENDERBUFFER, rec.format.stencil ? GL_DEPTH_STENCIL : GL_DEPTH_COMPONENT16,
                          static_cast<GLsizei>(d.width), static_cast<GLsizei>(d.height));
            if (!initial.empty()) RHI_LOG_WARN("WebGL1 RHI: initial data of depth texture '{}' ignored", name);
            return true;
        }

        const uint32_t faces = d.dimension == TextureViewDimension::Cube ? 6u : 1u;
        RHI_GL_CALL(glGenTextures, 1, &rec.texture);
        // Allocate every level now (the RHI's levels are immutable storage). Compressed levels need real
        // bytes in WebGL 1.0 (compressedTexImage2D takes no null), so they are allocated zero-filled.
        std::vector<std::byte> zeros;
        for (uint32_t level = 0; level < rec.levels; ++level) {
            const uint32_t w = std::max(1u, d.width >> level), h = std::max(1u, d.height >> level);
            size_t bytes = 0;
            const void* data = nullptr;
            if (rec.format.compressed) {
                bytes = static_cast<size_t>(FormatBytesForExtent(d.format, w, h));
                zeros.assign(bytes, std::byte{0});
                data = zeros.data();
            }
            for (uint32_t face = 0; face < faces; ++face) UploadLevel(rec, level, face, 0, 0, w, h, data, bytes, false);
        }
        if (!initial.empty()) {
            const size_t faceBytes = rec.format.compressed ? static_cast<size_t>(FormatBytesForExtent(d.format, d.width, d.height))
                                                            : static_cast<size_t>(d.width) * d.height * FormatBytes(d.format);
            if (initial.size() != faceBytes * faces) {
                RHI_LOG_ERROR("WebGL1 RHI: initial data of texture '{}' has the wrong size ({} != {})", name, initial.size(), faceBytes * faces);
                RHI_GL_CALL(glDeleteTextures, 1, &rec.texture);
                m_state.ForgetTexture(rec.texture);
                rec.texture = 0;
                return false;
            }
            for (uint32_t face = 0; face < faces; ++face)
                UploadLevel(rec, 0, face, 0, 0, d.width, d.height, initial.data() + face * faceBytes, faceBytes, false);
            if (rec.levels > 1 && !rec.format.compressed) RHI_GL_CALL(glGenerateMipmap, rec.target);
        }
        return true;
    }

    TextureHandle GL1Device::CreateTexture(const TextureDesc& d, std::span<const std::byte> initial) {
        TextureRec rec;
        rec.desc = d;
        if (!AllocateTexture(rec, initial)) return {};
        return m_textures.Allocate(std::move(rec));
    }

    TextureHandle GL1Device::RegisterBackBuffer(const TextureDesc& desc) {
        TextureRec rec;
        rec.desc = desc;
        rec.external = true;
        return m_textures.Allocate(std::move(rec));
    }

    void GL1Device::WriteTexture(TextureHandle h, std::span<const std::byte> data) {
        TextureRec* t = m_textures.Get(h);
        if (!t || t->external || !t->texture) return;
        const uint32_t faces = t->desc.dimension == TextureViewDimension::Cube ? 6u : 1u;
        const size_t faceBytes = t->format.compressed ? static_cast<size_t>(FormatBytesForExtent(t->desc.format, t->desc.width, t->desc.height))
                                                       : static_cast<size_t>(t->desc.width) * t->desc.height * FormatBytes(t->desc.format);
        if (data.size() != faceBytes * faces) return;
        for (uint32_t face = 0; face < faces; ++face)
            UploadLevel(*t, 0, face, 0, 0, t->desc.width, t->desc.height, data.data() + face * faceBytes, faceBytes, false);
        if (t->levels > 1 && !t->format.compressed) { m_state.BindTexture(0, t->texture, t->target); RHI_GL_CALL(glGenerateMipmap, t->target); }
    }

    void GL1Device::WriteTextureMip(TextureHandle h, uint32_t mip, std::span<const std::byte> data) {
        TextureRec* t = m_textures.Get(h);
        if (!t || t->external || !t->texture || mip >= t->levels) return;
        const uint32_t w = std::max(1u, t->desc.width >> mip), hgt = std::max(1u, t->desc.height >> mip);
        const uint32_t faces = t->desc.dimension == TextureViewDimension::Cube ? 6u : 1u;
        const size_t faceBytes = static_cast<size_t>(FormatBytesForExtent(t->desc.format, w, hgt));
        if (data.size() != faceBytes * faces) return;
        for (uint32_t face = 0; face < faces; ++face)
            UploadLevel(*t, mip, face, 0, 0, w, hgt, data.data() + face * faceBytes, faceBytes, false);
    }

    SamplerHandle GL1Device::CreateSampler(const SamplerDesc& d) {
        SamplerRec rec;
        rec.minFilter = d.minFilter; rec.magFilter = d.magFilter; rec.mipFilter = d.mipFilter;
        rec.addressU = d.addressU; rec.addressV = d.addressV;
        rec.maxAnisotropy = d.maxAnisotropy;
        return m_samplers.Allocate(rec);
    }

    // The sampler state of WebGL 1.0 lives on the TEXTURE: applied lazily, diffed against what GL holds.
    void GL1Device::ApplySampling(TextureRec& rec, const SamplerRec* s) {
        if (!rec.texture) return;
        SamplerRec def;
        if (!s) s = &def;
        const bool filterable = rec.format.filterable;
        const bool mips = rec.levels > 1;
        const GLenum min = filterable ? EffectiveMinFilter(s->minFilter, s->mipFilter, mips) : GL_NEAREST;
        const GLenum mag = (filterable && s->magFilter == FilterMode::Linear) ? GL_LINEAR : GL_NEAREST;
        // NPOT textures: CLAMP_TO_EDGE only (the WebGL 1.0 completeness rule); the mip filter is already collapsed (levels == 1).
        const GLenum wrapS = rec.npot ? static_cast<GLenum>(GL_CLAMP_TO_EDGE) : ToGl1(s->addressU);
        const GLenum wrapT = rec.npot ? static_cast<GLenum>(GL_CLAMP_TO_EDGE) : ToGl1(s->addressV);
        const float aniso = (m_features.anisotropy && mips && filterable) ? std::max(1.0f, std::min(s->maxAnisotropy, 16.0f)) : 1.0f;
        if (rec.appliedMin == min && rec.appliedMag == mag && rec.appliedWrapS == wrapS && rec.appliedWrapT == wrapT && rec.appliedAniso == aniso) {
            return;
        }
        if (rec.appliedMin != min) RHI_GL_CALL(glTexParameteri, rec.target, GL_TEXTURE_MIN_FILTER, static_cast<GLint>(min));
        if (rec.appliedMag != mag) RHI_GL_CALL(glTexParameteri, rec.target, GL_TEXTURE_MAG_FILTER, static_cast<GLint>(mag));
        if (rec.appliedWrapS != wrapS) RHI_GL_CALL(glTexParameteri, rec.target, GL_TEXTURE_WRAP_S, static_cast<GLint>(wrapS));
        if (rec.appliedWrapT != wrapT) RHI_GL_CALL(glTexParameteri, rec.target, GL_TEXTURE_WRAP_T, static_cast<GLint>(wrapT));
        if (rec.appliedAniso != aniso && m_features.anisotropy)
            RHI_GL_CALL(glTexParameterf, rec.target, GL_TEXTURE_MAX_ANISOTROPY_EXT, aniso);
        rec.appliedMin = min; rec.appliedMag = mag; rec.appliedWrapS = wrapS; rec.appliedWrapT = wrapT; rec.appliedAniso = aniso;
    }

    // -------------------------------------------------------------------------------------------- shaders, layouts, groups
    ShaderHandle GL1Device::CreateShader(const ShaderDesc& d) {
        if (d.language != ShaderLanguage::GLSL_ES) {
            RHI_LOG_ERROR("WebGL1 RHI: shader '{}' is {} - WebGL 1.0 compiles GLSL ES 1.00 only", Name(d.name), "not GLSL_ES");
            return {};
        }
        if (d.stage != ShaderStage::Vertex && d.stage != ShaderStage::Fragment) {
            RHI_LOG_ERROR("WebGL1 RHI: shader '{}' has no vertex / fragment stage (compute does not exist in ES 2.0)", Name(d.name));
            return {};
        }
        ShaderRec rec;
        rec.stage = d.stage;
        rec.source.assign(reinterpret_cast<const char*>(d.code.data()), d.code.size());
        if (rec.source.find("#version 300") != std::string::npos || rec.source.find("#version 3") != std::string::npos ||
            rec.source.find("layout (std140)") != std::string::npos || rec.source.find("layout(std140)") != std::string::npos) {
            RHI_LOG_ERROR("WebGL1 RHI: shader '{}' is GLSL ES 3.00 source; WebGL 1.0 needs the *_es1 (GLSL ES 1.00) variant", Name(d.name));
            return {};
        }
        // Real compilation happens at pipeline creation: GL links a program, and the reflection needs both stages.
        return m_shaders.Allocate(std::move(rec));
    }

    BindLayoutHandle GL1Device::CreateBindLayout(const BindLayoutDesc& d) {
        for (const BindingDesc& b : d.bindings) {
            if (b.type == BindingType::StorageTexture) {
                RHI_LOG_ERROR("WebGL1 RHI: bind layout '{}' declares a storage texture; ES 2.0 has none", Name(d.name));
                return {};
            }
            if (b.type == BindingType::StorageBuffer) {
                RHI_LOG_ERROR("WebGL1 RHI: bind layout '{}' declares a storage buffer; ES 2.0 has none", Name(d.name));
                return {};
            }
            if (b.count != 1 || b.variableCount) {
                RHI_LOG_ERROR("WebGL1 RHI: bind layout '{}' declares a binding array; not supported", Name(d.name));
                return {};
            }
            if (b.type == BindingType::SampledTexture &&
                (b.viewDimension == TextureViewDimension::D2Array || b.viewDimension == TextureViewDimension::D3)) {
                RHI_LOG_ERROR("WebGL1 RHI: bind layout '{}' declares a {} texture binding; ES 2.0 has only 2D and cube", Name(d.name), ToString(b.viewDimension));
                return {};
            }
        }
        return m_bindLayouts.Allocate(BindLayoutRec{d});
    }

    PipelineLayoutHandle GL1Device::CreatePipelineLayout(const PipelineLayoutDesc& d) {
        return m_pipelineLayouts.Allocate(PipelineLayoutRec{d});
    }

    BindGroupHandle GL1Device::CreateBindGroup(const BindGroupDesc& d) {
        BindGroupRec rec;
        rec.layout = d.layout;
        for (const BindGroupEntry& e : d.entries) rec.entries.push_back({e.binding, e.buffer, e.offset, e.size, e.texture, e.sampler});
        return m_bindGroups.Allocate(std::move(rec));
    }

    ComputePipelineHandle GL1Device::CreateComputePipeline(const ComputePipelineDesc& d) {
        RHI_LOG_ERROR("WebGL1 RHI: compute pipeline '{}' refused - there are no compute shaders in WebGL 1.0", Name(d.name));
        return {};
    }

    // Walks the layout like the OpenGL backend does (texture units in set / binding order, UBO slots paired with the
    // declared blocks in order) and resolves every uniform location against the linked program.
    bool GL1Device::AssignProgramSlots(PipelineRec& rec, const PipelineLayoutRec* layout, const ShaderReflection& refl) {
        m_state.UseProgram(rec.program);

        // Blocks: every declared block gets a BlockState with link-time member locations.
        std::vector<int32_t> normalBlocks; // indices of non-push blocks, declaration order
        for (const UniformBlock& b : refl.blocks) {
            BlockState bs;
            bs.block = b;
            for (UniformMember& m : bs.block.members)
                m.location = RHI_GL_CALL(glGetUniformLocation, rec.program, m.name.c_str());
            bs.last.assign(b.size, std::byte{0});
            const int32_t index = static_cast<int32_t>(rec.blocks.size());
            if (b.isPush) rec.pushBlock = index; else normalBlocks.push_back(index);
            rec.blocks.push_back(std::move(bs));
        }

        GLuint nextUnit = 0;
        SamplerHandle layoutSampler;
        size_t nextBlock = 0, nextSampler = 0;
        const GLuint maxUnits = 8; // MAX_TEXTURE_IMAGE_UNITS is >= 8 in ES 2.0; the engine's sets use far fewer
        if (layout) {
            for (uint32_t setIndex = 0; setIndex < layout->desc.sets.size(); ++setIndex) {
                const BindLayoutRec* bl = m_bindLayouts.Get(layout->desc.sets[setIndex]);
                if (!bl) continue;
                // A static sampler also covers the texture bindings of this and LATER sets (the frame set's sampler
                // filters the material set's textures), so it accumulates across the walk.
                for (const BindingDesc& b : bl->desc.bindings)
                    if (b.type == BindingType::Sampler && b.staticSampler) layoutSampler = b.staticSampler;
                for (const BindingDesc& b : bl->desc.bindings) {
                    SlotEntry s;
                    s.set = setIndex; s.binding = b.binding; s.type = b.type;
                    switch (b.type) {
                        case BindingType::UniformBuffer:
                            s.dynamic = b.dynamicOffset;
                            if (nextBlock < normalBlocks.size()) s.block = normalBlocks[nextBlock];
                            ++nextBlock;
                            break;
                        case BindingType::SampledTexture:
                            s.unit = nextUnit++;
                            s.staticSampler = layoutSampler;
                            if (nextSampler < refl.samplers.size()) {
                                const GLint loc = RHI_GL_CALL(glGetUniformLocation, rec.program, refl.samplers[nextSampler].c_str());
                                if (loc >= 0) RHI_GL_CALL(glUniform1i, loc, static_cast<GLint>(s.unit));
                            }
                            ++nextSampler;
                            break;
                        case BindingType::Sampler:
                            // A Sampler paired with the texture right before it rides that texture's unit; a static
                            // one (or one with no texture before it) just remembers the sampler.
                            s.pairedSampler = !b.staticSampler;
                            break;
                        default: break;
                    }
                    rec.slots.push_back(s);
                }
            }
        }
        if (nextUnit > maxUnits)
            RHI_LOG_WARN("WebGL1 RHI: pipeline uses {} texture units (WebGL 1.0 guarantees 8)", nextUnit);
        return true;
    }

    PipelineHandle GL1Device::CreateRenderPipeline(const RenderPipelineDesc& d) {
        const StallTimer stall{"pipeline compile + link", Name(d.name), 0};
        const ShaderRec* vs = m_shaders.Get(d.vertex);
        const ShaderRec* fs = m_shaders.Get(d.fragment);
        const char* name = Name(d.name);
        if (!vs) { RHI_LOG_ERROR("WebGL1 RHI: pipeline '{}' has no vertex shader", name); return {}; }
        if (d.samples > 1) { RHI_LOG_ERROR("WebGL1 RHI: pipeline '{}' asks for MSAA; ES 2.0 has none", name); return {}; }
        if (d.colorTargets.size() > m_caps.maxColorAttachments) {
            RHI_LOG_ERROR("WebGL1 RHI: pipeline '{}' writes {} colour targets; this context allows {}", name, d.colorTargets.size(), m_caps.maxColorAttachments);
            return {};
        }

        PipelineRec rec;
        rec.vertexLayouts = d.vertexBuffers;
        // Vertex input plan. Integer attributes do not exist in ES 2.0.
        for (uint32_t slot = 0; slot < d.vertexBuffers.size(); ++slot) {
            const VertexLayout& vl = d.vertexBuffers[slot];
            for (const VertexAttribute& a : vl.attributes) {
                if (ToGl1(a.format) == GL_NONE) {
                    RHI_LOG_ERROR("WebGL1 RHI: pipeline '{}' uses an integer vertex attribute (location {}); ES 2.0 has float attributes only", name, a.location);
                    return {};
                }
                if (a.location >= m_maxVertexAttribs) {
                    RHI_LOG_ERROR("WebGL1 RHI: pipeline '{}' uses attribute location {} but the context has {}", name, a.location, m_maxVertexAttribs);
                    return {};
                }
                if (vl.step == VertexStep::PerInstance && !m_features.instancedArrays) {
                    RHI_LOG_ERROR("WebGL1 RHI: pipeline '{}' has per-instance attributes but ANGLE_instanced_arrays is missing", name);
                    return {};
                }
                AttribPlan p;
                p.location = a.location; p.slot = slot;
                p.size = VertexComponents1(a.format);
                p.type = ToGl1(a.format);
                p.normalized = a.format == VertexFormat::Unorm8x4 ? GL_TRUE : GL_FALSE;
                p.offset = a.offset;
                p.divisor = vl.step == VertexStep::PerInstance ? 1u : 0u;
                p.stride = static_cast<GLsizei>(vl.stride);
                rec.attribs.push_back(p);
                rec.usedAttribMask |= 1u << a.location;
            }
        }

        const ShaderReflection refl = ReflectGlsl1({vs->source, fs ? fs->source : std::string()});
        if (!refl.error.empty()) {
            RHI_LOG_ERROR("WebGL1 RHI: pipeline '{}': {}", name, refl.error);
            return {};
        }

        GLuint vsId = 0, fsId = 0;
        try {
            vsId = CompileStage1(GL_VERTEX_SHADER, vs->source, std::string(name) + " (vertex)");
            fsId = CompileStage1(GL_FRAGMENT_SHADER, fs ? fs->source : std::string(kEmptyFragment), std::string(name) + " (fragment)");
        } catch (const std::exception& e) {
            if (vsId) RHI_GL_CALL(glDeleteShader, vsId);
            RHI_LOG_ERROR("{}", e.what());
            return {};
        }

        rec.program = RHI_GL_CALL(glCreateProgram);
        RHI_GL_CALL(glAttachShader, rec.program, vsId);
        RHI_GL_CALL(glAttachShader, rec.program, fsId);
        // ES 2.0 has no layout(location): the //@loc directives (and the reserved vertex-id slot) bind before link.
        for (const AttribDecl& a : refl.attribs) {
            if (a.isVertexId) {
                rec.usesVertexId = true;
                rec.vertexIdLocation = m_maxVertexAttribs - 1;
                if (rec.usedAttribMask & (1u << rec.vertexIdLocation)) {
                    RHI_LOG_ERROR("WebGL1 RHI: pipeline '{}': attribute location {} is reserved for gl_VertexID emulation", name, rec.vertexIdLocation);
                    RHI_GL_CALL(glDeleteShader, vsId); RHI_GL_CALL(glDeleteShader, fsId); RHI_GL_CALL(glDeleteProgram, rec.program);
                    return {};
                }
                RHI_GL_CALL(glBindAttribLocation, rec.program, rec.vertexIdLocation, a.name.c_str());
            } else if (a.location >= 0) {
                RHI_GL_CALL(glBindAttribLocation, rec.program, static_cast<GLuint>(a.location), a.name.c_str());
            }
        }
        RHI_GL_CALL(glLinkProgram, rec.program);
        RHI_GL_CALL(glDeleteShader, vsId);
        RHI_GL_CALL(glDeleteShader, fsId);
        GLint linked = 0;
        RHI_GL_CALL(glGetProgramiv, rec.program, GL_LINK_STATUS, &linked);
        if (!linked) {
            GLint logLen = 0;
            RHI_GL_CALL(glGetProgramiv, rec.program, GL_INFO_LOG_LENGTH, &logLen);
            std::vector<char> log(static_cast<size_t>(logLen > 1 ? logLen : 1));
            RHI_GL_CALL(glGetProgramInfoLog, rec.program, logLen, nullptr, log.data());
            RHI_LOG_ERROR("WebGL1 RHI: program link error in '{}':\n{}", name, log.data());
            RHI_GL_CALL(glDeleteProgram, rec.program);
            return {};
        }

        const PipelineLayoutRec* layout = m_pipelineLayouts.Get(d.layout);
        AssignProgramSlots(rec, layout, refl);

        // Fixed-function state.
        GL1State::Pipeline& s = rec.state;
        s.program = rec.program;
        s.topology = ToGl1(d.primitive.topology);
        s.cullMode = ToGl1(d.primitive.cull);
        s.frontFace = ToGl1(d.primitive.frontFace);
        const bool hasDepth = d.depthStencil.format != Format::Undefined;
        s.depthTest = hasDepth && !(d.depthStencil.depthCompare == CompareOp::Always && !d.depthStencil.depthWrite);
        s.depthWrite = hasDepth && d.depthStencil.depthWrite;
        s.depthFunc = ToGl1(d.depthStencil.depthCompare);
        s.stencilTest = hasDepth && HasStencil(d.depthStencil.format) && d.depthStencil.stencilTest;
        s.stencilFrontFunc = ToGl1(d.depthStencil.stencilFront.compare);
        s.stencilBackFunc = ToGl1(d.depthStencil.stencilBack.compare);
        s.stencilRef = d.depthStencil.stencilReference;
        s.stencilReadMask = d.depthStencil.stencilReadMask;
        s.stencilWriteMask = d.depthStencil.stencilWriteMask;
        s.stencilFrontSFail = ToGl1(d.depthStencil.stencilFront.failOp);
        s.stencilFrontDPFail = ToGl1(d.depthStencil.stencilFront.depthFailOp);
        s.stencilFrontDPPass = ToGl1(d.depthStencil.stencilFront.passOp);
        s.stencilBackSFail = ToGl1(d.depthStencil.stencilBack.failOp);
        s.stencilBackDPFail = ToGl1(d.depthStencil.stencilBack.depthFailOp);
        s.stencilBackDPPass = ToGl1(d.depthStencil.stencilBack.passOp);
        if (!d.colorTargets.empty()) {
            // ES 2.0 has ONE blend state for every attachment: target 0 drives it (the OpenGL backend does the same).
            const ColorTargetState& ct = d.colorTargets[0];
            s.blend = ct.blendEnable;
            s.srcColor = ToGl1(ct.srcColor); s.dstColor = ToGl1(ct.dstColor); s.colorOp = ToGl1(ct.colorOp, m_features.blendMinMax);
            s.srcAlpha = ToGl1(ct.srcAlpha); s.dstAlpha = ToGl1(ct.dstAlpha); s.alphaOp = ToGl1(ct.alphaOp, m_features.blendMinMax);
            s.writeMask = {static_cast<GLboolean>(HasFlag(ct.writeMask, ColorWriteMask::R) ? GL_TRUE : GL_FALSE),
                           static_cast<GLboolean>(HasFlag(ct.writeMask, ColorWriteMask::G) ? GL_TRUE : GL_FALSE),
                           static_cast<GLboolean>(HasFlag(ct.writeMask, ColorWriteMask::B) ? GL_TRUE : GL_FALSE),
                           static_cast<GLboolean>(HasFlag(ct.writeMask, ColorWriteMask::A) ? GL_TRUE : GL_FALSE)};
        } else {
            s.writeMask = {static_cast<GLboolean>(GL_FALSE), static_cast<GLboolean>(GL_FALSE), static_cast<GLboolean>(GL_FALSE), static_cast<GLboolean>(GL_FALSE)}; // depth-only pipeline
        }
        return m_pipelines.Allocate(std::move(rec));
    }

    // -------------------------------------------------------------------------------------------- uniform emulation
    namespace {
        // Reads `count` GL elements of a std140 member into a tight float / int array and uploads them.
        void UploadMember(const UniformMember& m, const std::byte* src) {
            const UniformLayoutInfo info = Std140Info(m.kind);
            const uint32_t count = m.arrayCount;
            const uint32_t stride = m.isArray ? info.stride : info.size;
            static thread_local std::vector<float> f;
            static thread_local std::vector<int32_t> iv;
            const auto gatherFloats = [&](uint32_t perElement) {
                f.assign(static_cast<size_t>(perElement) * count, 0.0f);
                for (uint32_t e = 0; e < count; ++e) {
                    const std::byte* base = src + static_cast<size_t>(e) * stride;
                    if (m.kind == UniformKind::Mat3) {
                        for (uint32_t col = 0; col < 3; ++col) std::memcpy(&f[e * 9 + col * 3], base + col * 16, 12);
                    } else if (m.kind == UniformKind::Mat2) {
                        for (uint32_t col = 0; col < 2; ++col) std::memcpy(&f[e * 4 + col * 2], base + col * 16, 8);
                    } else {
                        std::memcpy(&f[static_cast<size_t>(e) * perElement], base, perElement * 4);
                    }
                }
            };
            const auto gatherInts = [&](uint32_t perElement) {
                iv.assign(static_cast<size_t>(perElement) * count, 0);
                for (uint32_t e = 0; e < count; ++e) std::memcpy(&iv[static_cast<size_t>(e) * perElement], src + static_cast<size_t>(e) * stride, perElement * 4);
            };
            const GLint loc = m.location;
            const GLsizei n = static_cast<GLsizei>(count);
            switch (m.kind) {
                case UniformKind::Float: gatherFloats(1); RHI_GL_CALL(glUniform1fv, loc, n, f.data()); break;
                case UniformKind::Vec2: gatherFloats(2); RHI_GL_CALL(glUniform2fv, loc, n, f.data()); break;
                case UniformKind::Vec3: gatherFloats(3); RHI_GL_CALL(glUniform3fv, loc, n, f.data()); break;
                case UniformKind::Vec4: gatherFloats(4); RHI_GL_CALL(glUniform4fv, loc, n, f.data()); break;
                case UniformKind::Int: gatherInts(1); RHI_GL_CALL(glUniform1iv, loc, n, iv.data()); break;
                case UniformKind::IVec2: gatherInts(2); RHI_GL_CALL(glUniform2iv, loc, n, iv.data()); break;
                case UniformKind::IVec3: gatherInts(3); RHI_GL_CALL(glUniform3iv, loc, n, iv.data()); break;
                case UniformKind::IVec4: gatherInts(4); RHI_GL_CALL(glUniform4iv, loc, n, iv.data()); break;
                case UniformKind::Mat2: gatherFloats(4); RHI_GL_CALL(glUniformMatrix2fv, loc, n, GL_FALSE, f.data()); break;
                case UniformKind::Mat3: gatherFloats(9); RHI_GL_CALL(glUniformMatrix3fv, loc, n, GL_FALSE, f.data()); break;
                case UniformKind::Mat4: gatherFloats(16); RHI_GL_CALL(glUniformMatrix4fv, loc, n, GL_FALSE, f.data()); break;
                case UniformKind::Unsupported: break;
            }
        }
    }

    void GL1Device::UploadBlock(PipelineRec& pipe, BlockState& state, const std::byte* data, uint64_t available) {
        // The program must be current for glUniform*: SetPipeline already made it so; a stray call here would be a backend bug.
        (void)pipe;
        for (const UniformMember& m : state.block.members) {
            if (m.location < 0) continue; // optimised out by the GLSL compiler
            const UniformLayoutInfo info = Std140Info(m.kind);
            const uint32_t stride = m.isArray ? info.stride : info.size;
            const uint64_t bytes = m.isArray ? static_cast<uint64_t>(stride) * (m.arrayCount - 1) + info.size : info.size;
            if (m.offset + bytes > available) continue; // the bound range is smaller than the block: leave the tail untouched
            const std::byte* src = data + m.offset;
            // Upload at most the bytes the member really reads: compare against the last upload.
            const size_t cmpBytes = static_cast<size_t>(bytes);
            if (state.valid && std::memcmp(state.last.data() + m.offset, src, cmpBytes) == 0) continue;
            UploadMember(m, src);
            std::memcpy(state.last.data() + m.offset, src, cmpBytes);
        }
        state.valid = true;
    }

    // -------------------------------------------------------------------------------------------- framebuffers, helpers
    GLuint GL1Device::FboFor(const std::vector<TextureHandle>& colors, TextureHandle depth) {
        std::vector<uint32_t> key;
        for (TextureHandle c : colors) key.push_back(c.value);
        key.push_back(0xFFFFFFFFu);
        key.push_back(depth.value);
        const auto it = m_fbos.find(key);
        if (it != m_fbos.end()) return it->second.fbo;

        FboRec fr;
        RHI_GL_CALL(glGenFramebuffers, 1, &fr.fbo);
        m_state.BindFramebuffer(fr.fbo);
        std::vector<GLenum> drawList;
        uint32_t w = 0, h = 0;
        for (size_t i = 0; i < colors.size() && i < m_caps.maxColorAttachments; ++i) {
            const TextureRec* t = m_textures.Get(colors[i]);
            if (!t || !t->texture) continue;
            const GLenum att = GL_COLOR_ATTACHMENT0 + static_cast<GLenum>(i);
            RHI_GL_CALL(glFramebufferTexture2D, GL_FRAMEBUFFER, att, t->target == GL_TEXTURE_CUBE_MAP ? static_cast<GLenum>(GL_TEXTURE_CUBE_MAP_POSITIVE_X) : static_cast<GLenum>(GL_TEXTURE_2D), t->texture, 0);
            drawList.push_back(att);
            w = t->desc.width; h = t->desc.height;
        }
        if (const TextureRec* t = m_textures.Get(depth)) {
            const GLenum att = t->format.stencil ? static_cast<GLenum>(GL_DEPTH_STENCIL_ATTACHMENT) : static_cast<GLenum>(GL_DEPTH_ATTACHMENT);
            if (t->texture) RHI_GL_CALL(glFramebufferTexture2D, GL_FRAMEBUFFER, att, GL_TEXTURE_2D, t->texture, 0);
            else if (t->renderbuffer) RHI_GL_CALL(glFramebufferRenderbuffer, GL_FRAMEBUFFER, att, GL_RENDERBUFFER, t->renderbuffer);
            if (!w) { w = t->desc.width; h = t->desc.height; }
        }
        if (drawList.size() > 1 && m_features.drawBuffers)
            RHI_GL_CALL(glDrawBuffers, static_cast<GLsizei>(drawList.size()), drawList.data());

        GLenum status = RHI_GL_CALL(glCheckFramebufferStatus, GL_FRAMEBUFFER);
        if (status != GL_FRAMEBUFFER_COMPLETE && drawList.empty() && w && h) {
            // A depth-only framebuffer is incomplete on some WebGL 1.0 implementations (ANGLE / D3D): give it a throwaway colour buffer.
            GLuint rb = 0;
            RHI_GL_CALL(glGenRenderbuffers, 1, &rb);
            RHI_GL_CALL(glBindRenderbuffer, GL_RENDERBUFFER, rb);
            RHI_GL_CALL(glRenderbufferStorage, GL_RENDERBUFFER, GL_RGBA4, static_cast<GLsizei>(w), static_cast<GLsizei>(h));
            RHI_GL_CALL(glFramebufferRenderbuffer, GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb);
            fr.ownedRenderbuffers.push_back(rb);
            status = RHI_GL_CALL(glCheckFramebufferStatus, GL_FRAMEBUFFER);
        }
        if (status != GL_FRAMEBUFFER_COMPLETE)
            RHI_LOG_ERROR("WebGL1 RHI: framebuffer incomplete (0x{:X}); the attachment combination is not renderable on this context", static_cast<unsigned>(status));
        m_fbos.emplace(std::move(key), fr);
        return fr.fbo;
    }

    void GL1Device::DropFbos() {
        for (auto& [_, fr] : m_fbos) {
            m_state.ForgetFramebuffer(fr.fbo);
            RHI_GL_CALL(glDeleteFramebuffers, 1, &fr.fbo);
            for (GLuint rb : fr.ownedRenderbuffers) RHI_GL_CALL(glDeleteRenderbuffers, 1, &rb);
        }
        m_fbos.clear();
    }

    GLuint GL1Device::VertexIdBuffer(uint32_t count) {
        if (count > (1u << 22)) return 0; // 4M vertices (16 MB) is far beyond any non-buffer draw
        if (m_vertexIdBuffer && count <= m_vertexIdCapacity) return m_vertexIdBuffer;
        uint32_t cap = std::max(m_vertexIdCapacity ? m_vertexIdCapacity * 2u : 1024u, count);
        std::vector<float> ids(cap);
        for (uint32_t i = 0; i < cap; ++i) ids[i] = static_cast<float>(i);
        if (!m_vertexIdBuffer) RHI_GL_CALL(glGenBuffers, 1, &m_vertexIdBuffer);
        m_state.BindArrayBuffer(m_vertexIdBuffer);
        RHI_GL_CALL(glBufferData, GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(cap * sizeof(float)), ids.data(), GL_STATIC_DRAW);
        m_vertexIdCapacity = cap;
        return m_vertexIdBuffer;
    }

    GLuint GL1Device::BlitTriangleBuffer() {
        if (!m_blitTriangle) {
            const float tri[6] = {-1.0f, -1.0f, 3.0f, -1.0f, -1.0f, 3.0f};
            RHI_GL_CALL(glGenBuffers, 1, &m_blitTriangle);
            m_state.BindArrayBuffer(m_blitTriangle);
            RHI_GL_CALL(glBufferData, GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(sizeof(tri)), tri, GL_STATIC_DRAW);
        }
        return m_blitTriangle;
    }

    GLuint GL1Device::BlitProgram(GLint& uvLocation) {
        if (!m_blitProgram) {
            try {
                const GLuint vs = CompileStage1(GL_VERTEX_SHADER, kBlitVertex, "blit (vertex)");
                const GLuint fs = CompileStage1(GL_FRAGMENT_SHADER, kBlitFragment, "blit (fragment)");
                const GLuint p = RHI_GL_CALL(glCreateProgram);
                RHI_GL_CALL(glAttachShader, p, vs);
                RHI_GL_CALL(glAttachShader, p, fs);
                RHI_GL_CALL(glBindAttribLocation, p, 0, "aPos");
                RHI_GL_CALL(glLinkProgram, p);
                RHI_GL_CALL(glDeleteShader, vs);
                RHI_GL_CALL(glDeleteShader, fs);
                GLint ok = 0;
                RHI_GL_CALL(glGetProgramiv, p, GL_LINK_STATUS, &ok);
                if (!ok) { RHI_GL_CALL(glDeleteProgram, p); RHI_LOG_ERROR("WebGL1 RHI: the internal blit program failed to link"); return 0; }
                m_blitProgram = p;
                m_state.UseProgram(p);
                m_blitUvLocation = RHI_GL_CALL(glGetUniformLocation, p, "uUv");
                const GLint srcLoc = RHI_GL_CALL(glGetUniformLocation, p, "uSrc");
                RHI_GL_CALL(glUniform1i, srcLoc, 0);
            } catch (const std::exception& e) {
                RHI_LOG_ERROR("{}", e.what());
                return 0;
            }
        }
        uvLocation = m_blitUvLocation;
        return m_blitProgram;
    }

    // -------------------------------------------------------------------------------------------- deletion, frame
    void GL1Device::DeleteNow(const BufferRec& r) {
        if (r.buffer) { m_state.ForgetBuffer(r.buffer); RHI_GL_CALL(glDeleteBuffers, 1, &r.buffer); }
        if (r.index16) { m_state.ForgetBuffer(r.index16); RHI_GL_CALL(glDeleteBuffers, 1, &r.index16); }
    }

    void GL1Device::DeleteNow(const TextureRec& r) {
        if (r.texture) { m_state.ForgetTexture(r.texture); RHI_GL_CALL(glDeleteTextures, 1, &r.texture); }
        if (r.renderbuffer) RHI_GL_CALL(glDeleteRenderbuffers, 1, &r.renderbuffer);
    }

    void GL1Device::DeleteNow(const PipelineRec& r) {
        if (r.program) {
            if (m_state.BoundProgram() == r.program) m_state.UseProgram(0);
            RHI_GL_CALL(glDeleteProgram, r.program);
        }
    }

    GL1Device::~GL1Device() {
        DropFbos();
        if (m_vertexIdBuffer) RHI_GL_CALL(glDeleteBuffers, 1, &m_vertexIdBuffer);
        if (m_blitTriangle) RHI_GL_CALL(glDeleteBuffers, 1, &m_blitTriangle);
        if (m_blitProgram) RHI_GL_CALL(glDeleteProgram, m_blitProgram);
        m_buffers.ForEach([this](BufferHandle, BufferRec& r) { DeleteNow(r); });
        m_textures.ForEach([this](TextureHandle, TextureRec& r) { DeleteNow(r); });
        m_pipelines.ForEach([this](PipelineHandle, PipelineRec& r) { DeleteNow(r); });
        // The GL context itself belongs to the window.
    }

    DeviceStats GL1Device::GetStats() const {
        DeviceStats s;
        s.buffers = m_buffers.Size();
        s.textures = m_textures.Size();
        s.samplers = m_samplers.Size();
        s.shaders = m_shaders.Size();
        s.bindLayouts = m_bindLayouts.Size();
        s.pipelineLayouts = m_pipelineLayouts.Size();
        s.bindGroups = m_bindGroups.Size();
        s.pipelines = m_pipelines.Size();
        s.frameIndex = m_frameIndex;
        m_buffers.ForEach([&](BufferHandle, const BufferRec& r) { s.bufferBytes += r.size; });
        m_textures.ForEach([&](TextureHandle, const TextureRec& r) {
            if (!r.external) s.textureBytes += FormatBytesForExtent(r.desc.format, r.desc.width, r.desc.height) * r.levels;
        });
        return s;
    }

    std::vector<std::string> GL1Device::DescribeLiveResources() const {
        std::vector<std::string> out;
        m_buffers.ForEach([&](BufferHandle, const BufferRec& r) { out.push_back("buffer " + std::to_string(r.size) + " B"); });
        m_textures.ForEach([&](TextureHandle, const TextureRec& r) {
            if (!r.external) out.push_back(std::string("texture ") + Name(r.desc.name) + " " + std::to_string(r.desc.width) + "x" + std::to_string(r.desc.height));
        });
        return out;
    }

    std::unique_ptr<ICommandList> GL1Device::CreateCommandList() { return std::make_unique<GL1CommandList>(*this); }
    std::unique_ptr<ISwapchain> GL1Device::CreateSwapchain(NativeWindow*, const SwapchainDesc& desc) { return std::make_unique<GL1Swapchain>(*this, desc); }

    void GL1Device::BeginFrame() {
        m_spikes.Begin();
        ++m_frameIndex;
        m_state.BeginFrameCounters();
#if defined(__EMSCRIPTEN__) && !defined(RHI_GL_FAKE)
        if (emscripten_is_webgl_context_lost(emscripten_webgl_get_current_context())) m_contextLost = true;
#endif
    }

    void GL1Device::Submit(ICommandList& commands) {
        auto& list = static_cast<GL1CommandList&>(commands);
        const size_t commandCount = list.CommandCount(); // Replay() consumes the list, so count BEFORE it runs
        const auto replayStart = FrameSpikeMeter::Clock::now();
        list.Replay();
        m_spikes.NoteReplay(FrameSpikeMeter::MsSince(replayStart), commandCount);
    }

    void GL1Device::EndFrame() {
        std::string report;
        if (m_spikes.End(24.0, report)) RHI_LOG_WARN("WebGL1 RHI: slow {}", report);
    }

    void GL1Device::WaitIdle() { RHI_GL_CALL(glFinish); }
}
