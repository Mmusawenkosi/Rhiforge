// SPDX-License-Identifier: Apache-2.0
#include "RHI/Error.hpp"
#include "RHI/opengl/GLDevice.hpp"

#include <algorithm>
#include <cstring>
#include <regex>
#include <set>
#include <stdexcept>
#include <utility>

#include "RHI/opengl/GLCommandList.hpp"
#include "RHI/opengl/GLConvert.hpp"
#include "RHI/opengl/GLSwapchain.hpp"
#include "RHI/Log.hpp"
#include "RHI/opengl/OpenGLGpuInfo.hpp"

namespace rhi::Gl {
    namespace {
        // glad wants a C function pointer without user data, so the window being loaded for is passed through a
        // thread_local that is only set while that one load runs (and restored afterwards). Devices on different
        // threads, or a load nested inside another, therefore never see each other's window - there is no
        // process-wide state. Desktop-only: the GLES path below doesn't use it.
#if !defined(RHI_GLES)
        thread_local NativeWindow* t_loaderWindow = nullptr;
        void* LoadProc(const char* name) { return t_loaderWindow ? t_loaderWindow->GetGLProcAddress(name) : nullptr; }
#endif

        void
#if defined(RHI_GLES)
        GL_APIENTRY
#else
        GLAD_API_PTR
#endif
        OnGlDebugMessage(GLenum, GLenum type, GLuint id, GLenum severity, GLsizei length,
                         const GLchar* message, const void*) {
            if (severity > GL_DEBUG_SEVERITY_MEDIUM
                && type != GL_DEBUG_TYPE_ERROR && type != GL_DEBUG_TYPE_UNDEFINED_BEHAVIOR)
                return;
            const std::string_view text(message ? message : "", message && length > 0
                ? static_cast<size_t>(length) : (message ? std::strlen(message) : 0));
            if (severity == GL_DEBUG_SEVERITY_HIGH || type == GL_DEBUG_TYPE_ERROR
                || type == GL_DEBUG_TYPE_UNDEFINED_BEHAVIOR) {
                RHI_LOG_ERROR("OpenGL debug message (type=0x{:x}, id={}, severity=0x{:x}): {}",
                              type, id, severity, text);
            } else {
                RHI_LOG_WARN("OpenGL debug message (type=0x{:x}, id={}, severity=0x{:x}): {}",
                             type, id, severity, text);
            }
        }

        const char* GlErrorName(GLenum error) {
            switch (error) {
                case GL_INVALID_ENUM: return "GL_INVALID_ENUM";
                case GL_INVALID_VALUE: return "GL_INVALID_VALUE";
                case GL_INVALID_OPERATION: return "GL_INVALID_OPERATION";
                case GL_INVALID_FRAMEBUFFER_OPERATION: return "GL_INVALID_FRAMEBUFFER_OPERATION";
                case GL_OUT_OF_MEMORY: return "GL_OUT_OF_MEMORY";
                default: return "unknown GL error";
            }
        }

        bool HasGlExtension(const char* extension) {
            GLint count = 0;
            RHI_GL_CALL(glGetIntegerv, GL_NUM_EXTENSIONS, &count);
            for (GLint i = 0; i < count; ++i) {
                const auto* current = RHI_GL_CALL(glGetStringi, GL_EXTENSIONS, static_cast<GLuint>(i));
                if (current && std::strcmp(reinterpret_cast<const char*>(current), extension) == 0)
                    return true;
            }
            return false;
        }

        bool LoadGLFunctions(NativeWindow& window) {
#if defined(RHI_GLES)
            (void)window; // Android / browser: the symbols come from the system library
            return true;
#else
            NativeWindow* const previousLoader = t_loaderWindow;
            t_loaderWindow = &window;
            // glad1 or glad2 (see GLLoader.hpp): the proc-address function goes straight in.
#if defined(GLAD_API_CALL)
            const bool ok = gladLoadGL(reinterpret_cast<GLADloadfunc>(LoadProc)) != 0;
#else
            const bool ok = gladLoadGLLoader(reinterpret_cast<GLADloadproc>(LoadProc)) != 0;
#endif
            t_loaderWindow = previousLoader;
            return ok;
#endif
        }

        // The entry points above the 3.3 / ES 3.0 baseline, loaded through the same proc address
        // source glad uses.
        void LoadExtendedFunctions(NativeWindow& window, GlHooks& hooks) {
#if defined(RHI_GLES)
            (void)window; (void)hooks; // ES 3.0 baseline: no indirect / compute entry points
#else
            auto load = [&window](const char* name) -> void* { return window.GetGLProcAddress(name); };
            hooks.drawArraysIndirect = reinterpret_cast<Fn_DrawArraysIndirect>(load("glDrawArraysIndirect"));
            hooks.drawElementsIndirect = reinterpret_cast<Fn_DrawElementsIndirect>(load("glDrawElementsIndirect"));
            hooks.multiDrawElementsIndirect = reinterpret_cast<Fn_MultiDrawElementsIndirect>(load("glMultiDrawElementsIndirect"));
            hooks.dispatchCompute = reinterpret_cast<Fn_DispatchCompute>(load("glDispatchCompute"));
            hooks.dispatchComputeIndirect = reinterpret_cast<Fn_DispatchComputeIndirect>(load("glDispatchComputeIndirect"));
            hooks.memoryBarrier = reinterpret_cast<Fn_MemoryBarrier>(load("glMemoryBarrier"));
            hooks.getProgramResourceIndex = reinterpret_cast<Fn_GetProgramResourceIndex>(load("glGetProgramResourceIndex"));
            hooks.shaderStorageBlockBinding = reinterpret_cast<Fn_ShaderStorageBlockBinding>(load("glShaderStorageBlockBinding"));
            // KHR_debug (GL 4.3 core or the extension) and robustness.
            // Desktop glad loads every extension it was generated with; the GLAD_GL_KHR_debug
            // global says whether the driver has it.
            hooks.pushDebugGroup = reinterpret_cast<Fn_PushDebugGroup>(load("glPushDebugGroup"));
            hooks.popDebugGroup = reinterpret_cast<Fn_PopDebugGroup>(load("glPopDebugGroup"));
            hooks.objectLabel = reinterpret_cast<Fn_ObjectLabel>(load("glObjectLabel"));
            hooks.getGraphicsResetStatus = reinterpret_cast<Fn_GetGraphicsResetStatus>(load("glGetGraphicsResetStatus"));
            // Query objects — GL 3.3 core, so every desktop driver has them; the caps still
            // follow the pointers (a loader that cannot find one keeps the feature off).
            hooks.genQueries = reinterpret_cast<Fn_GenQueries>(load("glGenQueries"));
            hooks.deleteQueries = reinterpret_cast<Fn_DeleteQueries>(load("glDeleteQueries"));
            hooks.queryCounter = reinterpret_cast<Fn_QueryCounter>(load("glQueryCounter"));
            hooks.getQueryObjectui64v = reinterpret_cast<Fn_GetQueryObjectui64v>(load("glGetQueryObjectui64v"));
#endif
        }

        // The GLSL sources must declare the RHI's bind-group model (see shaders/opengl/rhi/). GL 3.3 / ES 3.0
        // have no layout(binding=), so the slot order is OUR convention: within each shader stage the
        // uniform blocks appear in the order the pipeline layout's bindings appear, samplers likewise,
        // and (compute, GL 4.3+) storage blocks likewise. This parses exactly that: block / sampler /
        // storage names in declaration order.
        // Blanks every // and /* */ comment (newlines kept, so line structure survives). The slot
        // scan below is textual: without this, a header comment such as
        //   "binding 0  uniform block Lights { ... }   binding 1  sampler2D shadowMap"
        // is parsed as a REAL declaration and puts Lights / shadowMap ahead of the actual
        // MaterialData / baseColor - every block and texture then binds to the wrong slot
        // (swapped light + material data: the olive tint and black models on OpenGL).
        std::string StripGlslComments(const std::string& in) {
            std::string out = in;
            const size_t n = out.size();
            for (size_t i = 0; i < n;) {
                if (out[i] == '/' && i + 1 < n && out[i + 1] == '/') {
                    while (i < n && out[i] != '\n') out[i++] = ' ';
                } else if (out[i] == '/' && i + 1 < n && out[i + 1] == '*') {
                    out[i++] = ' ';
                    out[i++] = ' ';
                    while (i < n && !(out[i] == '*' && i + 1 < n && out[i + 1] == '/')) {
                        if (out[i] != '\n') out[i] = ' ';
                        ++i;
                    }
                    if (i < n) { out[i++] = ' '; if (i < n) out[i++] = ' '; }
                } else {
                    ++i;
                }
            }
            return out;
        }

        // GENERATED GLSL (Slang -> SPIR-V -> SPIRV-Cross) cannot promise that its blocks / combined
        // samplers are DECLARED in the pipeline layout's order, so the generator stamps one comment:
        //     // titan-gl-slots: blocks=FrameData,ObjectData,MaterialData samplers=baseColor,orm
        // (copied from the Slang source's `// @gl-slots` line). Each token matches the first
        // not-yet-used declared name that equals it, begins with it (also after the
        // "SPIRV_Cross_Combined" prefix SPIRV-Cross gives combined samplers) or contains it; the
        // remaining names keep their declaration order. Hand-written GLSL has no directive and is
        // untouched.
        void ApplyGlSlotDirective(const std::vector<std::string>& rawSources, std::vector<std::string>& blocks,
                                  std::vector<std::string>& samplers) {
            const char* kTag = "titan-gl-slots:";
            std::string directive;
            for (const std::string& src : rawSources) {
                const size_t at = src.find(kTag);
                if (at == std::string::npos) continue;
                const size_t eol = src.find('\n', at);
                directive = src.substr(at + strlen(kTag), eol == std::string::npos ? std::string::npos : eol - at - strlen(kTag));
                break;
            }
            if (directive.empty()) return;
            const auto tokensFor = [&](const std::string& key) {
                std::vector<std::string> out;
                const size_t k = directive.find(key + "=");
                if (k == std::string::npos) return out;
                size_t begin = k + key.size() + 1;
                size_t end = directive.find(' ', begin);
                std::string list = directive.substr(begin, end == std::string::npos ? std::string::npos : end - begin);
                size_t p = 0;
                while (p <= list.size()) {
                    const size_t comma = list.find(',', p);
                    std::string tok = list.substr(p, comma == std::string::npos ? std::string::npos : comma - p);
                    while (!tok.empty() && isspace(static_cast<unsigned char>(tok.back()))) tok.pop_back();
                    if (!tok.empty()) out.push_back(tok);
                    if (comma == std::string::npos) break;
                    p = comma + 1;
                }
                return out;
            };
            const auto reorder = [](std::vector<std::string>& names, const std::vector<std::string>& tokens, const char* what) {
                if (tokens.empty()) return;
                const std::string combined = "SPIRV_Cross_Combined";
                std::vector<std::string> ordered;
                std::vector<bool> used(names.size(), false);
                const auto take = [&](const auto& match) {
                    for (size_t i = 0; i < names.size(); ++i) {
                        if (!used[i] && match(names[i])) {
                            used[i] = true;
                            ordered.push_back(names[i]);
                            return true;
                        }
                    }
                    return false;
                };
                for (const std::string& tok : tokens) {
                    const bool ok = take([&](const std::string& n) { return n == tok; }) ||
                                    take([&](const std::string& n) { return n.rfind(tok, 0) == 0 || n.rfind(combined + tok, 0) == 0; }) ||
                                    take([&](const std::string& n) { return n.find(tok) != std::string::npos; });
                    if (!ok) RHI_LOG_WARN("GL slot directive: no declared {} matches '{}' (declared: {} names)", what, tok, names.size());
                }
                for (size_t i = 0; i < names.size(); ++i)
                    if (!used[i]) ordered.push_back(names[i]);
                names = std::move(ordered);
            };
            reorder(blocks, tokensFor("blocks"), "uniform block");
            reorder(samplers, tokensFor("samplers"), "sampler");
        }

        void ParseGlSlots(const std::string& rawSource, std::vector<std::string>& blocks, std::vector<std::string>& samplers, std::vector<std::string>& storages) {
            const std::string source = StripGlslComments(rawSource);
            // A uniform declared in BOTH stages (the lit fragment reads the object slice's
            // material half through the same ObjectData block the vertex declares - GLSL merges
            // same-named blocks) is ONE uniform with ONE slot. Dedupe by name, first occurrence
            // wins (the declaration ORDER across stages is what the slot mapping walks).
            const auto pushUnique = [](std::vector<std::string>& out, const std::string& name) {
                if (std::find(out.begin(), out.end(), name) == out.end()) out.push_back(name);
            };
            size_t pos = 0;
            while ((pos = source.find("uniform", pos)) != std::string::npos) {
                const size_t lineStart = source.rfind('\n', pos) + 1;
                const size_t lineEnd = source.find('\n', pos);
                const std::string line = source.substr(lineStart, (lineEnd == std::string::npos ? source.size() : lineEnd) - lineStart);
                if (line.find("sampler2D") != std::string::npos) {
                    // uniform sampler2D name;
                    size_t name = line.find("sampler2D") + strlen("sampler2D");
                    while (name < line.size() && line[name] == ' ') ++name;
                    size_t end = name;
                    while (end < line.size() && (isalnum(static_cast<unsigned char>(line[end])) || line[end] == '_')) ++end;
                    if (end > name) pushUnique(samplers, line.substr(name, end - name));
                } else {
                    // layout(std140) uniform Name { ... }  OR  layout(std140, binding = N) uniform Name {...} (GL 4.2+)
                    // The brace may be on a LATER line (SPIRV-Cross / glslang print "uniform Name\n{"),
                    // so scan forward from the keyword: a block is "uniform <Name> {" with only
                    // whitespace between the name and the brace; a plain "uniform vec4 x;" hits ';' first.
                    const size_t from = pos + strlen("uniform");
                    const size_t brace = source.find('{', from);
                    const size_t semi = source.find(';', from);
                    if (brace != std::string::npos && (semi == std::string::npos || brace < semi)) {
                        size_t end = brace;
                        while (end > from && isspace(static_cast<unsigned char>(source[end - 1]))) --end;
                        size_t start = end;
                        while (start > from && (isalnum(static_cast<unsigned char>(source[start - 1])) || source[start - 1] == '_')) --start;
                        if (end > start) pushUnique(blocks, source.substr(start, end - start));
                    }
                }
                pos += strlen("uniform");
            }
            // Storage blocks (GL 4.3+): layout(std430) buffer Name { ... }; with the brace on the
            // same line or a later one (SPIRV-Cross). A block read by both stages counts once.
            const auto isIdent = [](char c) { return isalnum(static_cast<unsigned char>(c)) || c == '_'; };
            const auto isSpace = [](char c) { return isspace(static_cast<unsigned char>(c)) != 0; };
            pos = 0;
            while ((pos = source.find("buffer", pos)) != std::string::npos) {
                const size_t after = pos + strlen("buffer");
                const bool word = (pos == 0 || !isIdent(source[pos - 1])) && after < source.size() && isSpace(source[after]);
                pos = after;
                if (!word) continue;
                size_t start = after;
                while (start < source.size() && isSpace(source[start])) ++start;
                size_t end = start;
                while (end < source.size() && isIdent(source[end])) ++end;
                size_t brace = end;
                while (brace < source.size() && isSpace(source[brace])) ++brace;
                if (end > start && brace < source.size() && source[brace] == '{')
                    pushUnique(storages, source.substr(start, end - start));
            }
        }
    }

    std::unique_ptr<IDevice> CreateGLDevice(const DeviceConfig& config, NativeWindow& window) {
        return std::make_unique<GLDevice>(config, window);
    }

    // context
    GLDevice::GLDevice(const DeviceConfig& config, NativeWindow& window)
        : m_window(window), m_debugValidation(config.enableValidation) {
        CreateContext(config.vsync);
        FillCaps();
        SetupDebugOutput();
        OpenProgramCache(config.pipelineCachePath);
        const GpuInfo info = GetGpuInfo();
        RHI_LOG_INFO("OpenGL RHI device: {} | {} | {}", info.vendor.empty() ? "?" : info.vendor, info.apiVersion.empty() ? "?" : info.apiVersion, info.deviceName);
    }

    void GLDevice::SetupDebugOutput() {
        if (!m_debugValidation) return;
        m_glDebugMessageCallback = reinterpret_cast<Fn_DebugMessageCallback>(
            m_window.GetGLProcAddress("glDebugMessageCallback"));
        const bool core = m_gles ? (m_glMajor > 3 || (m_glMajor == 3 && m_glMinor >= 2))
                                 : (m_glMajor > 4 || (m_glMajor == 4 && m_glMinor >= 3));
        if (m_glDebugMessageCallback && (core || HasGlExtension("GL_KHR_debug"))) {
            RHI_GL_CALL(glEnable, GL_DEBUG_OUTPUT);
            RHI_GL_CALL(glEnable, GL_DEBUG_OUTPUT_SYNCHRONOUS);
            m_glDebugMessageCallback(&OnGlDebugMessage, nullptr);
            RHI_LOG_INFO("OpenGL validation: synchronous KHR_debug messages enabled");
        } else {
            m_glDebugMessageCallback = nullptr;
            RHI_LOG_INFO("OpenGL validation: KHR_debug unavailable; checking glGetError after command replay");
        }
    }

    void GLDevice::ReportGlErrors(const char* operation) {
        if (!m_debugValidation) return;
        for (GLenum error = RHI_GL_CALL(glGetError); error != GL_NO_ERROR; error = RHI_GL_CALL(glGetError)) {
            RHI_LOG_ERROR("OpenGL error after {}: {} (0x{:x})", operation, GlErrorName(error), error);
        }
    }

    // Spelled out here so the ES headers need not define them.
    namespace {
        constexpr GLenum kProgramBinaryRetrievableHint = 0x8257;
        constexpr GLenum kProgramBinaryLength = 0x8741;
        constexpr GLenum kNumProgramBinaryFormats = 0x87FE;
    }

    void GLDevice::OpenProgramCache(const std::string& basePath) {
        if (basePath.empty()) return;
        m_glGetProgramBinary = reinterpret_cast<Fn_GetProgramBinary>(m_window.GetGLProcAddress("glGetProgramBinary"));
        m_glProgramBinary = reinterpret_cast<Fn_ProgramBinary>(m_window.GetGLProcAddress("glProgramBinary"));
        m_glProgramParameteri = reinterpret_cast<Fn_ProgramParameteri>(m_window.GetGLProcAddress("glProgramParameteri"));
        GLint formats = 0;
        if (m_glGetProgramBinary && m_glProgramBinary && m_glProgramParameteri)
            RHI_GL_CALL(glGetIntegerv, kNumProgramBinaryFormats, &formats);
        if (formats <= 0) {
            m_glGetProgramBinary = nullptr;
            return;
        }
        uint64_t identity = 1469598103934665603ull;
        for (const GLenum name : {GL_VENDOR, GL_RENDERER, GL_VERSION}) {
            const GLubyte* text = RHI_GL_CALL(glGetString, name);
            identity = HashText(text ? reinterpret_cast<const char*>(text) : "", identity);
        }
        m_programCacheIdentity = identity;
        m_programCachePath = basePath + ".gl";
        m_programCache.Load(m_programCachePath, identity);
    }

    GLuint GLDevice::LoadCachedProgram(uint64_t key) {
        if (!m_glGetProgramBinary) return 0;
        const std::vector<std::byte> entry = m_programCache.Find(key);
        if (entry.size() <= sizeof(GLenum)) return 0;
        GLenum format = 0;
        std::memcpy(&format, entry.data(), sizeof(format));
        const GLuint program = RHI_GL_CALL(glCreateProgram);
        m_glProgramBinary(program, format, entry.data() + sizeof(format), static_cast<GLsizei>(entry.size() - sizeof(format)));
        GLint linked = 0;
        RHI_GL_CALL(glGetProgramiv, program, GL_LINK_STATUS, &linked);
        if (linked) return program;
        RHI_GL_CALL(glDeleteProgram, program);
        return 0;
    }

    void GLDevice::HintRetrievable(GLuint program) {
        if (m_glGetProgramBinary) m_glProgramParameteri(program, kProgramBinaryRetrievableHint, 1);
    }

    void GLDevice::StoreProgram(uint64_t key, GLuint program) {
        if (!m_glGetProgramBinary) return;
        GLint length = 0;
        RHI_GL_CALL(glGetProgramiv, program, kProgramBinaryLength, &length);
        if (length <= 0) return;
        std::vector<std::byte> entry(sizeof(GLenum) + static_cast<size_t>(length));
        GLenum format = 0;
        GLsizei written = 0;
        m_glGetProgramBinary(program, length, &written, &format, entry.data() + sizeof(format));
        std::memcpy(entry.data(), &format, sizeof(format));
        m_programCache.Store(key, entry.data(), sizeof(format) + static_cast<size_t>(written));
    }

    void GLDevice::CreateContext(bool vsync) {
        GLContextDesc ctx;
        ctx.vsync = vsync;
#if defined(RHI_GLES)
        bool created = false;
        ctx.esProfile = true;
        ctx.coreProfile = false;
        for (auto [maj, min] : {std::pair{3, 2}, {3, 1}, {3, 0}, {2, 0}}) {
            ctx.major = maj; ctx.minor = min;
            if (m_window.CreateGLContext(ctx)) { created = true; RHI_LOG_INFO("Created OpenGL ES {}.{} context", maj, min); break; }
        }
        if (!created) {
#if defined(__EMSCRIPTEN__)
            throw rhi::Error(rhi::ErrorCode::NoCompatibleDevice, "Failed to create a WebGL 2 context. This browser or device does not support WebGL 2.");
#else
            throw rhi::Error(rhi::ErrorCode::NoCompatibleDevice, "Failed to create an OpenGL ES context. This device may only support OpenGL ES 1.x (fixed-function).");
#endif
        }
#else
        ctx.major = 3; ctx.minor = 3; ctx.coreProfile = true; ctx.esProfile = false;
        if (!m_window.CreateGLContext(ctx)) throw rhi::Error(rhi::ErrorCode::DeviceCreationFailed, "Failed to create an OpenGL 3.3 core context");
#endif
        if (!LoadGLFunctions(m_window)) throw rhi::Error(rhi::ErrorCode::DeviceCreationFailed, "Failed to load OpenGL / OpenGL ES entry points");

#if defined(RHI_GLES)
        m_gles = true;
        GLint major = 0, minor = 0;
        RHI_GL_CALL(glGetIntegerv, GL_MAJOR_VERSION, &major);
        RHI_GL_CALL(glGetIntegerv, GL_MINOR_VERSION, &minor);
        if (major < 3) throw rhi::Error(rhi::ErrorCode::NoCompatibleDevice, "OpenGL ES 3.0 or newer is required (VAOs / GLSL ES 300).");
#else
        GLint major = 0, minor = 0;
        RHI_GL_CALL(glGetIntegerv, GL_MAJOR_VERSION, &major);
        RHI_GL_CALL(glGetIntegerv, GL_MINOR_VERSION, &minor);
        if (major < 3 || (major == 3 && minor < 3)) throw rhi::Error(rhi::ErrorCode::NoCompatibleDevice, "OpenGL 3.3 or newer is required.");
#endif
    }

    void GLDevice::FillCaps() {
        GLint major = 0, minor = 0;
        RHI_GL_CALL(glGetIntegerv, GL_MAJOR_VERSION, &major);
        RHI_GL_CALL(glGetIntegerv, GL_MINOR_VERSION, &minor);
        m_glMajor = static_cast<uint32_t>(major);
        m_glMinor = static_cast<uint32_t>(minor);

        // Entry points above the baseline; a missing pointer flips the matching caps flag off.
        GlHooks hooks;
        LoadExtendedFunctions(m_window, hooks);
        m_glDrawArraysIndirect = hooks.drawArraysIndirect;
        m_glDrawElementsIndirect = hooks.drawElementsIndirect;
        m_glMultiDrawElementsIndirect = hooks.multiDrawElementsIndirect;
        m_glDispatchCompute = hooks.dispatchCompute;
        m_glDispatchComputeIndirect = hooks.dispatchComputeIndirect;
        m_glMemoryBarrier = hooks.memoryBarrier;
        m_glGetProgramResourceIndex = hooks.getProgramResourceIndex;
        m_glShaderStorageBlockBinding = hooks.shaderStorageBlockBinding;
        m_glPushDebugGroup = hooks.pushDebugGroup;
        m_glPopDebugGroup = hooks.popDebugGroup;
        m_glObjectLabel = hooks.objectLabel;
        m_glGetGraphicsResetStatus = hooks.getGraphicsResetStatus;
        m_glGenQueries = hooks.genQueries;
        m_glDeleteQueries = hooks.deleteQueries;
        m_glQueryCounter = hooks.queryCounter;
        m_glGetQueryObjectui64v = hooks.getQueryObjectui64v;

        m_caps.api = GraphicsAPI::OpenGL;
        m_caps.clipDepthZeroToOne = false; // classic GL clip space; glClipControl is not assumed
        m_caps.clipYDown = false;
        GLint align = 0;
        RHI_GL_CALL(glGetIntegerv, GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, &align);
        m_caps.minUniformOffsetAlignment = std::max(1u, static_cast<uint32_t>(align));
        GLint maxTex = 0;
        RHI_GL_CALL(glGetIntegerv, GL_MAX_TEXTURE_SIZE, &maxTex);
        m_caps.maxTexture2D = maxTex > 0 ? static_cast<uint32_t>(maxTex) : 8192;
        GLint maxAttach = 0;
        RHI_GL_CALL(glGetIntegerv, GL_MAX_COLOR_ATTACHMENTS, &maxAttach);
        m_caps.maxColorAttachments = std::min<uint32_t>(kMaxColorAttachments, std::max(1u, static_cast<uint32_t>(maxAttach)));
        m_caps.maxBindGroups = kMaxBindGroups; // GL binds UBO/SSBO slots per draw: the set model stays the portable floor

        // Multisample: GL 3.2+ multisample textures (glTexImage2DMultisample) + the resolve blit
        // at EndRenderPass. GLES / WebGL2 has no multisample TEXTURES (renderbuffer multisampling
        // only), so the ES build reports only bit 0 and validation refuses up front.
        GLint maxSamples = 1;
        RHI_GL_CALL(glGetIntegerv, GL_MAX_SAMPLES, &maxSamples);
        m_caps.msaaMask = 1;
#if !defined(RHI_GLES)
        if (maxSamples >= 2) m_caps.msaaMask |= 2u;
        if (maxSamples >= 4) m_caps.msaaMask |= 4u;
        if (maxSamples >= 8) m_caps.msaaMask |= 8u;
#endif
        m_caps.depthResolve = true; // The resolve blit covers depth (and stencil) too
        m_caps.copyRowPitchAlignment = 1;
        m_caps.instancing = true;
        m_caps.anisotropy = false; // the scene sampler does not use it; the report lists the extension
        // block-compression support comes from the extension list (S3TC/RGTC/BPTC -> the
        // BC family, ASTC LDR -> ASTC). Core profiles enumerate one by one; ES/WebGL2 and the
        // fall back to the classic combined string.
        {
            std::string exts;
            GLint numExt = 0;
            RHI_GL_CALL(glGetIntegerv, GL_NUM_EXTENSIONS, &numExt);
            if (numExt > 0) {
                for (GLint i = 0; i < numExt; ++i) {
                    if (const GLubyte* e = RHI_GL_CALL(glGetStringi, GL_EXTENSIONS, static_cast<GLuint>(i)))
                        exts.append(reinterpret_cast<const char*>(e));
                    exts.push_back(' ');
                }
            } else if (const GLubyte* e = RHI_GL_CALL(glGetString, GL_EXTENSIONS); e && e[0]) {
                exts = reinterpret_cast<const char*>(e);
            }
            auto has = [&exts](const char* n) { return exts.find(n) != std::string::npos; };
            m_caps.textureCompressionBC = has("GL_EXT_texture_compression_s3tc") || has("GL_ARB_texture_compression_rgtc")
                                          || has("GL_ARB_texture_compression_bptc");
            m_caps.textureCompressionASTC = has("texture_compression_astc_ldr");
        }
        // glQueryCounter(GL_TIMESTAMP) is 3.3 core; the caps follow the loaded pointers
        // (the ES 3.0 baseline loads none and reports no timestamps).
        m_caps.timestampQueries = m_glGenQueries && m_glQueryCounter && m_glGetQueryObjectui64v;
        m_caps.pipelineStatistics = false; // no GL equivalent (validation refuses such a pool)

        // Tier detection: GL 4.3+ / ES 3.1+ bring compute + SSBOs, 4.0+ indirect draws (loaded
        // above), 4.6 indirect firstInstance (ARB_shader_draw_parameters core). ES / WebGL2 stay
        // at the plain instancing baseline (ES 3.1 devices could do more, but the RHI does not
        // load ES extension entry points: keep one tested path).
        const bool desktop = !m_gles;
        const bool gl43 = desktop && (m_glMajor > 4 || (m_glMajor == 4 && m_glMinor >= 3));
        const bool gl40 = desktop && m_glMajor >= 4; // any GL 4.x: the minor version is irrelevant
        const bool gl46 = desktop && (m_glMajor > 4 || (m_glMajor == 4 && m_glMinor >= 6));
        const bool es31 = m_gles && (m_glMajor == 3 && m_glMinor >= 1);
        m_caps.compute = (gl43 || es31) && m_glDispatchCompute && m_glMemoryBarrier;
        m_caps.storageBuffers = (gl43 || es31) && m_glGetProgramResourceIndex && m_glShaderStorageBlockBinding;
        m_caps.indirectDraw = gl40 && m_glDrawArraysIndirect && m_glDrawElementsIndirect;
        m_caps.dispatchIndirect = m_caps.compute && m_glDispatchComputeIndirect;
        m_caps.indirectFirstInstance = gl46;
        // baseInstance in the args offsets instanced attributes from GL 4.2 (gl_InstanceID excludes it).
        m_caps.multiDrawIndirect = gl43 && m_caps.indirectDraw && m_glMultiDrawElementsIndirect;
        // Task 2: readback is real now. MemoryType::Readback buffers are PBOs
        // (GL_PIXEL_PACK_BUFFER), CopyTextureToBuffer fills them through glGetTexImage, and
        // ReadBufferSync maps them. The fence-based completion lives in Submit: the pack PBO
        // is orphaned between reads, so the driver never blocks on a busy buffer (desktop GL;
        // GLES / WebGL2 get the same path — glMapBufferRange with FULL_ES3 in the browser).
        m_caps.readback = true;
        m_caps.asyncReadback = true; // IDevice fallback: blocking, delivered at once
        m_caps.maxComputeWorkGroupCount = 65535;
        if (m_caps.compute) {
            GLint counts[3] = {65535, 65535, 65535};
            // GL_MAX_COMPUTE_WORK_GROUP_COUNT is an INDEXED limit (one query per dimension).
            for (GLuint axis = 0; axis < 3; ++axis) RHI_GL_CALL(glGetIntegeri_v, GL_MAX_COMPUTE_WORK_GROUP_COUNT, axis, &counts[axis]);
            m_caps.maxComputeWorkGroupCount = std::max<GLint>(1, std::min<GLint>(std::min<GLint>(counts[0], counts[1]), counts[2]));
        }
    }

    GpuInfo GLDevice::GetGpuInfo() const { return rhi::GL::BuildGpuInfo(); }

    NativeDeviceHandles GLDevice::GetNativeHandles() const {
        NativeDeviceHandles h;
        h.api = GraphicsAPI::OpenGL;
        return h; // GL has no device object to hand out: the context is current on the calling thread
    }

    // The GL texture object name rides out as `resource` (imgui_impl_opengl3 consumes
    // the raw name as ImTextureID; GL has no separate view object).
    NativeTextureHandles GLDevice::GetTextureNative(TextureHandle texture) const {
        NativeTextureHandles out;
        const TextureRec* rec = m_textures.Get(texture);
        if (!rec || rec->texture == 0) return out;
        out.api = GraphicsAPI::OpenGL;
        out.resource = static_cast<uint64_t>(rec->texture);
        return out;
    }

    // resources
    void GLDevice::BindBufferTemp(GLenum target, GLuint buffer) {
        RHI_GL_CALL(glBindBuffer, target, buffer);
    }

    BufferHandle GLDevice::CreateBuffer(const BufferDesc& d, std::span<const std::byte> initial) {
        BufferRec rec;
        rec.target = ToGlBufferTarget(d.usage, d.memory);
        rec.size = d.size;
        rec.usage = d.usage;
        rec.memory = d.memory;
        if (d.memory == MemoryType::Readback) {
            // Task 2: the PBO readback path. A CopyDst readback buffer lives as a
            // GL_PIXEL_PACK_BUFFER (glGetTexImage / glReadPixels write into the bound pack
            // buffer), so it must NOT take the vertex-array target the other usages map to.
            if (!HasFlag(d.usage, BufferUsage::CopyDst)) {
                RHI_LOG_ERROR("OpenGL RHI: a readback buffer needs the CopyDst usage ('{}')", d.name ? d.name : "");
                return {};
            }
            rec.target = GL_PIXEL_PACK_BUFFER;
        }
        RHI_GL_CALL(glGenBuffers, 1, &rec.buffer);
        BindBufferTemp(rec.target, rec.buffer);
        // GpuOnly buffers get an immutable, likely device-local allocation; Upload ones a mutable one.
        if (d.memory == MemoryType::GpuOnly) {
            // Immutable storage + a staging copy for initial data (glBufferSubData through a scratch VAO-free path).
            RHI_GL_CALL(glBufferData, rec.target, static_cast<GLsizeiptr>(d.size), nullptr, GL_STATIC_DRAW);
        } else {
            RHI_GL_CALL(glBufferData, rec.target, static_cast<GLsizeiptr>(d.size), nullptr, GL_DYNAMIC_DRAW);
        }
        if (!initial.empty()) {
            RHI_GL_CALL(glBufferSubData, rec.target, 0, static_cast<GLsizeiptr>(initial.size()), initial.data());
        }
        return m_buffers.Allocate(std::move(rec));
    }

    void GLDevice::UploadTextureLevel0(TextureRec& rec, std::span<const std::byte> data, uint32_t level, uint32_t width, uint32_t height) {
        m_spikes.NoteTextureUpload(data.size());
        // Dimensions: the upload follows the texture's target. Cubes upload face-by-face
        // (data = 6+ consecutive face blocks); arrays and volumes take one glTexImage3D.
        // block-compressed formats go through glCompressedTexImage* with the block-based
        // byte counts (FormatRowPitch / FormatBytesForExtent), no GL_UNSIGNED_BYTE layout pair.
        const uint32_t slices = TextureSlices(rec.desc);
        const bool compressed = IsCompressedFormat(rec.desc.format);
        const size_t sliceBytes = compressed
                                      ? FormatBytesForExtent(rec.desc.format, width, height)
                                      : size_t(width) * height * FormatBytes(rec.desc.format);
        if (data.size() < sliceBytes * slices) {
            RHI_LOG_ERROR("OpenGL RHI: upload of texture '{}' is too small ({} < {})",
                             rec.desc.name ? rec.desc.name : "", data.size(), sliceBytes * slices);
            return;
        }
        const GLenum internal = ToGlInternal(rec.desc.format);
        switch (rec.desc.dimension) {
            case TextureViewDimension::D2:
                RHI_GL_CALL(glBindTexture, GL_TEXTURE_2D, rec.texture);
                RHI_GL_CALL(glPixelStorei, GL_UNPACK_ALIGNMENT, 1);
                if (compressed) {
                    RHI_GL_CALL(glCompressedTexImage2D, GL_TEXTURE_2D, static_cast<GLint>(level), internal,
                                  static_cast<GLsizei>(width), static_cast<GLsizei>(height), 0,
                                  static_cast<GLsizei>(sliceBytes), data.data());
                } else {
                    RHI_GL_CALL(glTexImage2D, GL_TEXTURE_2D, static_cast<GLint>(level), internal,
                                  static_cast<GLsizei>(width), static_cast<GLsizei>(height), 0,
                                  ToGlUploadLayout(rec.desc.format), ToGlUploadType(rec.desc.format), data.data());
                }
                break;
            case TextureViewDimension::Cube: {
                RHI_GL_CALL(glBindTexture, GL_TEXTURE_CUBE_MAP, rec.texture);
                RHI_GL_CALL(glPixelStorei, GL_UNPACK_ALIGNMENT, 1);
                for (uint32_t face = 0; face < slices; ++face) {
                    const std::byte* faceData = data.data() + face * sliceBytes;
                    if (compressed) {
                        RHI_GL_CALL(glCompressedTexImage2D, GL_TEXTURE_CUBE_MAP_POSITIVE_X + (face % 6), static_cast<GLint>(level),
                                      internal, static_cast<GLsizei>(width), static_cast<GLsizei>(height), 0,
                                      static_cast<GLsizei>(sliceBytes), faceData);
                    } else {
                        RHI_GL_CALL(glTexImage2D, GL_TEXTURE_CUBE_MAP_POSITIVE_X + (face % 6), static_cast<GLint>(level),
                                      internal, static_cast<GLsizei>(width), static_cast<GLsizei>(height), 0,
                                      ToGlUploadLayout(rec.desc.format), ToGlUploadType(rec.desc.format), faceData);
                    }
                }
                break;
            }
            case TextureViewDimension::D2Array:
            case TextureViewDimension::D3: {
                const GLenum target = ToGlTarget(rec.desc.dimension);
                RHI_GL_CALL(glBindTexture, target, rec.texture);
                RHI_GL_CALL(glPixelStorei, GL_UNPACK_ALIGNMENT, 1);
                if (compressed) {
                    RHI_GL_CALL(glCompressedTexImage3D, target, static_cast<GLint>(level), internal,
                                  static_cast<GLsizei>(width), static_cast<GLsizei>(height), static_cast<GLsizei>(slices), 0,
                                  static_cast<GLsizei>(sliceBytes * slices), data.data());
                } else {
                    RHI_GL_CALL(glTexImage3D, target, static_cast<GLint>(level), internal,
                                  static_cast<GLsizei>(width), static_cast<GLsizei>(height), static_cast<GLsizei>(slices), 0,
                                  ToGlUploadLayout(rec.desc.format), ToGlUploadType(rec.desc.format), data.data());
                }
                break;
            }
        }
    }

    TextureHandle GLDevice::CreateTexture(const TextureDesc& d, std::span<const std::byte> initial) {
        TextureRec rec;
        rec.desc = d;
        if (d.samples > 1) {
            // Multisample: a GL_TEXTURE_2D_MULTISAMPLE image, no mip chain, no initial upload
            // (multisample images cannot be read back or uploaded on GL).
#if defined(RHI_GLES)
            RHI_LOG_ERROR("OpenGL RHI: multisampled textures are not available on GLES/WebGL2 ('{}')", d.name ? d.name : "");
            return {};
#else
            if (d.mipLevels > 1) {
                RHI_LOG_ERROR("OpenGL RHI: a multisampled texture cannot have mip levels ('{}')", d.name ? d.name : "");
                return {};
            }
            if (!initial.empty()) {
                RHI_LOG_ERROR("OpenGL RHI: a multisampled texture cannot take initial data ('{}')", d.name ? d.name : "");
                return {};
            }
            RHI_GL_CALL(glGenTextures, 1, &rec.texture);
            RHI_GL_CALL(glBindTexture, GL_TEXTURE_2D_MULTISAMPLE, rec.texture);
            RHI_GL_CALL(glTexImage2DMultisample, GL_TEXTURE_2D_MULTISAMPLE, static_cast<GLsizei>(d.samples),
                          ToGlInternal(d.format), static_cast<GLsizei>(d.width), static_cast<GLsizei>(d.height), GL_FALSE);
            return m_textures.Allocate(std::move(rec));
#endif
        }
        // The GL binding target follows the dimension; storage allocation covers every slice.
        // block-compressed formats allocate through glCompressedTexImage* (block-based sizes).
        const GLenum target = ToGlTarget(d.dimension);
        const uint32_t slices = TextureSlices(d);
        const bool compressed = IsCompressedFormat(d.format);
        RHI_GL_CALL(glGenTextures, 1, &rec.texture);
        RHI_GL_CALL(glBindTexture, target, rec.texture);
        // GL defaults MAX_LEVEL to 1000: a mip filter would then see an incomplete chain and sample black.
        RHI_GL_CALL(glTexParameteri, target, GL_TEXTURE_MAX_LEVEL, static_cast<GLint>(d.mipLevels) - 1);
        // Allocate every level now (levels are immutable storage in the RHI model).
        for (uint32_t level = 0; level < d.mipLevels; ++level) {
            const uint32_t w = std::max(1u, d.width >> level), h = std::max(1u, d.height >> level);
            const size_t levelBytes = compressed ? FormatBytesForExtent(d.format, w, h) : 0;
            if (d.dimension == TextureViewDimension::Cube) {
                for (uint32_t face = 0; face < slices; ++face) {
                    if (compressed) {
                        RHI_GL_CALL(glCompressedTexImage2D, GL_TEXTURE_CUBE_MAP_POSITIVE_X + (face % 6), static_cast<GLint>(level),
                                      ToGlInternal(d.format), static_cast<GLsizei>(w), static_cast<GLsizei>(h), 0,
                                      static_cast<GLsizei>(levelBytes), nullptr);
                    } else {
                        RHI_GL_CALL(glTexImage2D, GL_TEXTURE_CUBE_MAP_POSITIVE_X + (face % 6), static_cast<GLint>(level),
                                      ToGlInternal(d.format), static_cast<GLsizei>(w), static_cast<GLsizei>(h), 0,
                                      ToGlUploadLayout(d.format), ToGlUploadType(d.format), nullptr);
                    }
                }
            } else if (d.dimension == TextureViewDimension::D2Array || d.dimension == TextureViewDimension::D3) {
                if (compressed) {
                    RHI_GL_CALL(glCompressedTexImage3D, target, static_cast<GLint>(level), ToGlInternal(d.format),
                                  static_cast<GLsizei>(w), static_cast<GLsizei>(h), static_cast<GLsizei>(slices), 0,
                                  static_cast<GLsizei>(levelBytes * slices), nullptr);
                } else {
                    RHI_GL_CALL(glTexImage3D, target, static_cast<GLint>(level), ToGlInternal(d.format),
                                  static_cast<GLsizei>(w), static_cast<GLsizei>(h), static_cast<GLsizei>(slices), 0,
                                  ToGlUploadLayout(d.format), ToGlUploadType(d.format), nullptr);
                }
            } else if (compressed) {
                RHI_GL_CALL(glCompressedTexImage2D, target, static_cast<GLint>(level), ToGlInternal(d.format),
                              static_cast<GLsizei>(w), static_cast<GLsizei>(h), 0,
                              static_cast<GLsizei>(levelBytes), nullptr);
            } else {
                RHI_GL_CALL(glTexImage2D, target, static_cast<GLint>(level), ToGlInternal(d.format),
                              static_cast<GLsizei>(w), static_cast<GLsizei>(h), 0,
                              ToGlUploadLayout(d.format), ToGlUploadType(d.format), nullptr);
            }
        }
        if (!initial.empty()) {
            const size_t expected = compressed ? FormatBytesForExtent(d.format, d.width, d.height) * slices
                                               : static_cast<size_t>(d.width) * d.height * FormatBytes(d.format) * slices;
            if (initial.size() != expected) {
                RHI_LOG_ERROR("OpenGL RHI: initial data of texture '{}' has the wrong size", d.name ? d.name : "");
                RHI_GL_CALL(glDeleteTextures, 1, &rec.texture);
                return {};
            }
            UploadTextureLevel0(rec, initial, 0, d.width, d.height);
            if (d.mipLevels > 1 && !compressed && d.dimension != TextureViewDimension::D3) {
                RHI_GL_CALL(glGenerateMipmap, target); // the RHI model: caller uploads level 0, backend fills the chain
            }
        }
        return m_textures.Allocate(std::move(rec));
    }

    TextureHandle GLDevice::RegisterBackBuffer(const TextureDesc& desc) {
        TextureRec rec;
        rec.texture = 0; // the default framebuffer: bound as FBO 0
        rec.desc = desc;
        rec.external = true;
        return m_textures.Allocate(std::move(rec));
    }

    SamplerHandle GLDevice::CreateSampler(const SamplerDesc& d) {
        GLuint sampler = 0;
        RHI_GL_CALL(glGenSamplers, 1, &sampler);
        // The same pixel-art sampling as the legacy renderer: Nearest magnification, Linear min /
        // mip, Repeat. Anisotropy is off by default in the scene layout (and needs the extension).
        // min=Nearest -> GL_NEAREST; min=Linear + mip=Nearest -> plain GL_LINEAR (a no-mip texture,
        // e.g. a font atlas, must not use a mip filter: the chain would be incomplete); min=Linear +
        // mip=Linear -> the trilinear pixel-art minimum for scene textures.
        RHI_GL_CALL(glSamplerParameteri, sampler, GL_TEXTURE_MIN_FILTER,
                      d.minFilter == FilterMode::Nearest ? GL_NEAREST
                      : (d.mipFilter == FilterMode::Nearest ? GL_LINEAR : GL_LINEAR_MIPMAP_LINEAR));
        RHI_GL_CALL(glSamplerParameteri, sampler, GL_TEXTURE_MAG_FILTER, d.magFilter == FilterMode::Nearest ? GL_NEAREST : GL_LINEAR);
        RHI_GL_CALL(glSamplerParameteri, sampler, GL_TEXTURE_WRAP_S, ToGl(d.addressU));
        RHI_GL_CALL(glSamplerParameteri, sampler, GL_TEXTURE_WRAP_T, ToGl(d.addressV));
        if (d.maxAnisotropy > 1.0f) {
            RHI_GL_CALL(glSamplerParameterf, sampler, kMaxTextureMaxAnisotropy, std::min(d.maxAnisotropy, 16.0f));
        }
        return m_samplers.Allocate(SamplerRec{sampler});
    }

    // GL stage shaders stay as SOURCE text: the pipeline compiles + links both stages at once, so
    // the slot reflection (uniform blocks / samplers in declaration order) runs on the full program.
    // The GL shader object is created lazily in LinkProgram; the handle just owns the source.
    ShaderHandle GLDevice::CreateShader(const ShaderDesc& d) {
        if (d.language != ShaderLanguage::GLSL && d.language != ShaderLanguage::GLSL_ES) {
            RHI_LOG_ERROR("OpenGL RHI: shader '{}' is not GLSL", d.name ? d.name : "");
            return {};
        }
        if (d.stage == ShaderStage::Compute && !m_caps.compute) {
            RHI_LOG_ERROR("OpenGL RHI: compute shaders need GL 4.3+ / ES 3.1+ ('{}')", d.name ? d.name : "");
            return {};
        }
        // SSBO syntax on a context without SSBOs (GL < 4.3 / ES < 3.1): refuse it here instead of
        // letting the driver produce a confusing "'std430' : syntax error" (stale packs built
        // before the shaderc storage guard still carry a glsl330 blob with std430 in it — the
        // ForwardLitPass clustered twin relies on this refusing cleanly so it can degrade to the
        // CPU light-array path). std430 only ever appears on SSBOs; the `buffer` block keyword
        // catches std140-packed storage blocks too.
        const std::string sourceText(reinterpret_cast<const char*>(d.code.data()), d.code.size());
        if (!m_caps.storageBuffers &&
            (sourceText.find("std430") != std::string::npos ||
             std::regex_search(sourceText, std::regex(R"(\bbuffer\s+[A-Za-z_]\w*\s*\{)")))) {
            RHI_LOG_ERROR("OpenGL RHI: shader '{}' declares a storage buffer (std430); it needs GL 4.3+ / ES 3.1+ (caps.storageBuffers is false)",
                          d.name ? d.name : "");
            return {};
        }
        ShaderRec rec;
        rec.stage = d.stage;
        rec.source.assign(reinterpret_cast<const char*>(d.code.data()), d.code.size());
        if (rec.source.empty()) return {};
        return m_shaders.Allocate(std::move(rec));
    }

    BindLayoutHandle GLDevice::CreateBindLayout(const BindLayoutDesc& d) {
        for (const BindingDesc& b : d.bindings) {
            if (b.type == BindingType::StorageTexture) {
                RHI_LOG_ERROR("OpenGL RHI: bind layout '{}' declares a storage texture; not implemented on OpenGL yet (caps.storageTextures is false)", d.name ? d.name : "");
                return {};
            }
        }
        return m_bindLayouts.Allocate(BindLayoutRec{d});
    }

    PipelineLayoutHandle GLDevice::CreatePipelineLayout(const PipelineLayoutDesc& d) {
        return m_pipelineLayouts.Allocate(PipelineLayoutRec{d});
    }

    BindGroupHandle GLDevice::CreateBindGroup(const BindGroupDesc& d) {
        const BindLayoutRec* layout = m_bindLayouts.Get(d.layout);
        if (!layout) return {};
        BindGroupRec rec;
        rec.layout = d.layout;
        // Entries missing from the group (static samplers) are simply not applied: the layout's
        // static sampler is bound once at pipeline-link time instead.
        for (const BindGroupEntry& e : d.entries) {
            if (e.buffer) {
                const BufferRec* b = m_buffers.Get(e.buffer);
                if (!b) return {};
            } else if (e.texture) {
                if (!m_textures.Get(e.texture)) return {};
            } else if (e.sampler) {
                if (!m_samplers.Get(e.sampler)) return {};
            }
            rec.entries.push_back({e.binding, e.buffer, e.offset, e.size, e.texture, e.sampler});
        }
        return m_bindGroups.Allocate(std::move(rec));
    }

    // Compile one stage, throwing with the info log on failure (the legacy Shader.cpp pattern).
    // Not in the anonymous namespace on purpose: CompileStage appears in the header's call graph.
    GLuint CompileStage(GLenum type, const std::string& source, const std::string& label) {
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
            throw rhi::Error(rhi::ErrorCode::ShaderCompileFailed, "Shader compile error in " + label + ":\n" + (log.empty() ? "" : log.data()));
        }
        return shader;
    }

    // The shared slot assignment of both pipeline kinds (see the header).
    bool GLDevice::AssignProgramSlots(GLuint program, const PipelineLayoutRec* pl, const std::vector<std::string>& sources,
                                      std::vector<SlotEntry>& outSlots) {
        uint32_t nextUboSlot = 0;
        uint32_t nextSsboSlot = 0;
        uint32_t nextTextureUnit = 0;
        SamplerHandle layoutSampler; // the layout's static sampler (v1: one per pipeline layout)
        for (uint32_t set = 0; set < pl->desc.sets.size(); ++set) {
            const BindLayoutRec* layout = m_bindLayouts.Get(pl->desc.sets[set]);
            if (!layout) return false;
            for (const BindingDesc& b : layout->desc.bindings) {
                SlotEntry entry;
                entry.set = set;
                entry.binding = b.binding;
                entry.type = b.type;
                if (b.type == BindingType::UniformBuffer) {
                    entry.slot = nextUboSlot++;
                } else if (b.type == BindingType::StorageBuffer) {
                    entry.slot = nextSsboSlot++;
                } else { // SampledTexture / Sampler
                    // A NON-STATIC Sampler binding filters the texture it is declared with: it
                    // shares the paired SampledTexture's texture unit (that is where the GLSL
                    // source's sampler2D lives), so the bind group's sampler object overrides the
                    // static one for that unit at SetBindGroup time. Such a binding consumes no
                    // unit of its own; GLSL sampler uniforms keep mapping 1:1 onto SampledTexture
                    // units (see the AssignProgramSlots tail).
                    if (b.type == BindingType::Sampler && !b.staticSampler) {
                        for (auto it = outSlots.rbegin(); it != outSlots.rend(); ++it) {
                            if (it->set == set && it->type == BindingType::SampledTexture) {
                                entry.slot = it->slot;
                                entry.pairedSampler = true;
                                break;
                            }
                        }
                        if (!entry.pairedSampler) {
                            const bool textureFollows = std::ranges::any_of(layout->desc.bindings, [&](const BindingDesc& candidate) {
                                return candidate.type == BindingType::SampledTexture;
                            });
                            if (textureFollows) {
                                entry.slot = nextTextureUnit;
                                entry.pairedSampler = true;
                            } else {
                                entry.slot = nextTextureUnit++; // standalone: own unit
                            }
                        }
                        outSlots.push_back(entry);
                        continue;
                    }
                    entry.slot = nextTextureUnit++;
                    // Bind the layout's static sampler (a slot-only sampler object) to this unit once:
                    // every bind group of the layout uses the same sampler, which is exactly the
                    // "static sampler" contract.
                    if (b.type == BindingType::Sampler) {
                        const SamplerRec* sampler = m_samplers.Get(b.staticSampler);
                        if (sampler) RHI_GL_CALL(glBindSampler, entry.slot, sampler->sampler);
                        layoutSampler = b.staticSampler;
                    } else {
                        // The texture unit the shader actually samples must be filtered by that
                        // sampler — GL would otherwise fall back to the texture object's default
                        // params (GL_LINEAR magnification), which is not the declared sampling state.
                        entry.staticSampler = layoutSampler;
                    }
                }
                outSlots.push_back(entry);
            }
        }
        // The GLSL sources declare blocks / samplers / storages in the same order as the slots
        // above. Parse the names, then tell the program where each block / sampler lives.
        std::vector<std::string> blocks, samplers, storages;
        for (const std::string& source : sources) ParseGlSlots(source, blocks, samplers, storages);
        ApplyGlSlotDirective(sources, blocks, samplers);
        RHI_GL_CALL(glUseProgram, program);
        uint32_t uboIndex = 0, samplerIndex = 0, storageIndex = 0;
        for (const SlotEntry& entry : outSlots) {
            if (entry.type == BindingType::UniformBuffer) {
                // The layout may declare a binding the program doesn't statically use (the
                // Cluster storage binding predates lit_clustered on a desktop GL 4.6
                // context whose lit.frag is still GLSL 330): SKIP it, don't abandon the
                // remaining assignments.
                if (uboIndex >= blocks.size()) continue;
                const GLuint blockIndex = RHI_GL_CALL(glGetUniformBlockIndex, program, blocks[uboIndex].c_str());
                if (blockIndex != GL_INVALID_INDEX) {
                    RHI_GL_CALL(glUniformBlockBinding, program, blockIndex, entry.slot);
                }
                ++uboIndex;
            } else if (entry.type == BindingType::StorageBuffer) {
                // SSBOs exist from GL 4.3 / ES 3.1 (caps.storageBuffers gates the layout's creation).
                if (storageIndex >= storages.size()) continue; // undeclared: the optional half
                const GLuint blockIndex = m_glGetProgramResourceIndex ? m_glGetProgramResourceIndex(program, GL_SHADER_STORAGE_BLOCK, storages[storageIndex].c_str()) : GL_INVALID_INDEX;
                if (blockIndex != GL_INVALID_INDEX && m_glShaderStorageBlockBinding) {
                    m_glShaderStorageBlockBinding(program, blockIndex, entry.slot);
                }
                ++storageIndex;
            } else if (entry.type == BindingType::SampledTexture) {
                if (samplerIndex >= samplers.size()) continue; // undeclared: the optional half
                const GLint location = RHI_GL_CALL(glGetUniformLocation, program, samplers[samplerIndex].c_str());
                if (location >= 0) RHI_GL_CALL(glUniform1i, location, static_cast<GLint>(entry.slot));
                ++samplerIndex;
            }
            // Sampler bindings carry no group entry (static): the sampler object is bound above.
        }
        // Push constants: when the layout declares ranges, the program's TitanPush block (the
        // GLSL authoring convention, shaders/opengl/rhi/) binds at the reserved point. A missing
        // block is a warning — the pipeline still works, the values just go nowhere.
        if (!pl->desc.pushConstants.empty()) {
            const GLuint blockIndex = RHI_GL_CALL(glGetUniformBlockIndex, program, "TitanPush");
            if (blockIndex == GL_INVALID_INDEX) {
                RHI_LOG_WARN("OpenGL RHI: the layout declares push constants but the program has no 'TitanPush' block");
            } else {
                RHI_GL_CALL(glUniformBlockBinding, program, blockIndex, kPushBindingGL);
            }
        }
        return true;
    }

    // Creates the program, links both stages, then assigns the RHI's bind-group slots onto GL's
    // UBO binding points and texture units (GL 3.3 / ES 3.0 have no layout(binding=)):
    //   * uniform blocks, in the order the pipeline layout declares UniformBuffer bindings,
    //     get consecutive UBO binding points starting at the binding index declared in the layout;
    //   * samplers, likewise, get consecutive texture units.
    // The GLSL source must declare its blocks / samplers in the same order (shaders/opengl/rhi/*).
    PipelineHandle GLDevice::CreateRenderPipeline(const RenderPipelineDesc& d) {
        const ShaderRec* vs = m_shaders.Get(d.vertex);
        const ShaderRec* fs = d.fragment ? m_shaders.Get(d.fragment) : nullptr;
        const PipelineLayoutRec* pl = m_pipelineLayouts.Get(d.layout);
        if (!vs || !pl || (d.fragment && !fs)) return {};

        GLuint vertexStage = 0, fragmentStage = 0;
        PipelineRec rec;
        const uint64_t cacheKey = HashText(fs ? std::string_view(fs->source) : std::string_view{}, HashText(vs->source));
        rec.program = LoadCachedProgram(cacheKey);
        if (!rec.program) try {
            vertexStage = CompileStage(GL_VERTEX_SHADER, vs->source, d.name ? d.name : "pipeline.vs");
            if (fs) fragmentStage = CompileStage(GL_FRAGMENT_SHADER, fs->source, d.name ? d.name : "pipeline.fs");
            rec.program = RHI_GL_CALL(glCreateProgram);
            RHI_GL_CALL(glAttachShader, rec.program, vertexStage);
            if (fragmentStage) RHI_GL_CALL(glAttachShader, rec.program, fragmentStage);
            HintRetrievable(rec.program);
            RHI_GL_CALL(glLinkProgram, rec.program);
            GLint ok = 0;
            RHI_GL_CALL(glGetProgramiv, rec.program, GL_LINK_STATUS, &ok);
            if (!ok) {
                GLint logLen = 0;
                RHI_GL_CALL(glGetProgramiv, rec.program, GL_INFO_LOG_LENGTH, &logLen);
                std::vector<char> log(static_cast<size_t>(logLen > 1 ? logLen : 1));
                RHI_GL_CALL(glGetProgramInfoLog, rec.program, logLen, nullptr, log.data());
                throw rhi::Error(rhi::ErrorCode::ShaderCompileFailed, std::string("Shader link error:\n") + (log.empty() ? "" : log.data()));
            }
            StoreProgram(cacheKey, rec.program);
        } catch (...) {
            if (vertexStage) { RHI_GL_CALL(glDeleteShader, vertexStage); }
            if (fragmentStage) { RHI_GL_CALL(glDeleteShader, fragmentStage); }
            if (rec.program) { RHI_GL_CALL(glDeleteProgram, rec.program); }
            throw; // RendererFactory catches this and falls back to the legacy GL renderer
        }
        if (vertexStage) { RHI_GL_CALL(glDeleteShader, vertexStage); }
        if (fragmentStage) { RHI_GL_CALL(glDeleteShader, fragmentStage); }

        // slot assignment: (set, binding) -> GL UBO binding point / SSBO point / texture unit
        std::vector<std::string> sources;
        sources.push_back(vs->source);
        if (fs) sources.push_back(fs->source);
        if (!AssignProgramSlots(rec.program, pl, sources, rec.slots)) {
            RHI_GL_CALL(glDeleteProgram, rec.program);
            return {};
        }

        // the pipeline's raster / depth / blend / vertex-layout block
        rec.state.program = rec.program;
        rec.state.topology = ToGl(d.primitive.topology);
        rec.state.cullMode = ToGl(d.primitive.cull);
        rec.state.frontFace = ToGl(d.primitive.frontFace);
        const bool hasDepth = d.depthStencil.format != Format::Undefined;
        rec.state.depthTest = hasDepth;
        rec.state.depthWrite = hasDepth && d.depthStencil.depthWrite;
        rec.state.depthFunc = ToGl(d.depthStencil.depthCompare);
        // Stencil: front and back test state, one reference for both faces
        rec.state.stencilTest = hasDepth && d.depthStencil.stencilTest;
        rec.state.stencilFrontFunc = ToGl(d.depthStencil.stencilFront.compare);
        rec.state.stencilBackFunc = ToGl(d.depthStencil.stencilBack.compare);
        rec.state.stencilFrontSFail = ToGl(d.depthStencil.stencilFront.failOp);
        rec.state.stencilFrontDPFail = ToGl(d.depthStencil.stencilFront.depthFailOp);
        rec.state.stencilFrontDPPass = ToGl(d.depthStencil.stencilFront.passOp);
        rec.state.stencilBackSFail = ToGl(d.depthStencil.stencilBack.failOp);
        rec.state.stencilBackDPFail = ToGl(d.depthStencil.stencilBack.depthFailOp);
        rec.state.stencilBackDPPass = ToGl(d.depthStencil.stencilBack.passOp);
        rec.state.stencilReadMask = d.depthStencil.stencilReadMask;
        rec.state.stencilWriteMask = d.depthStencil.stencilWriteMask;
        rec.state.stencilRef = d.depthStencil.stencilReference;
        if (!d.colorTargets.empty()) {
            const GlBlendState blend = ToGl(d.colorTargets[0]);
            rec.state.blend = blend.enable;
            rec.state.srcColor = blend.srcColor; rec.state.dstColor = blend.dstColor; rec.state.colorOp = blend.colorOp;
            rec.state.srcAlpha = blend.srcAlpha; rec.state.dstAlpha = blend.dstAlpha; rec.state.alphaOp = blend.alphaOp;
            rec.state.writeMask = {blend.red, blend.green, blend.blue, blend.alpha};
        }
        rec.vertexLayouts = d.vertexBuffers;
        rec.hasPushBlock = !pl->desc.pushConstants.empty(); // Draws bind the emulated TitanPush ring
        return m_pipelines.Allocate(std::move(rec));
    }

    // Push constants: the streaming uniform buffer the emulated TitanPush block reads. 128
    // slots of 256 bytes (32 KB), GL_STREAM_DRAW: SetPushConstants writes a slot at replay, the
    // draw binds it at the reserved kPushBindingGL point through the state cache.
    GLuint GLDevice::PushRing() {
        if (m_pushRing) return m_pushRing;
        RHI_GL_CALL(glGenBuffers, 1, &m_pushRing);
        BindBufferTemp(GL_UNIFORM_BUFFER, m_pushRing);
        RHI_GL_CALL(glBufferData, GL_UNIFORM_BUFFER, static_cast<GLsizeiptr>(128 * 256), nullptr, GL_STREAM_DRAW);
        BindBufferTemp(GL_UNIFORM_BUFFER, 0);
        return m_pushRing;
    }

    // Compute pipeline: one GL_COMPUTE_SHADER stage linked alone, then the same slot assignment
    // (uniform blocks + storage blocks; no samplers in the compute layouts so far). No raster /
    // depth / vertex block: the state cache only drives graphics pipelines.
    ComputePipelineHandle GLDevice::CreateComputePipeline(const ComputePipelineDesc& d) {
        const ShaderRec* cs = m_shaders.Get(d.shader);
        const PipelineLayoutRec* pl = m_pipelineLayouts.Get(d.layout);
        if (!cs || !pl) return {};
        if (cs->stage != ShaderStage::Compute) return {};

        GLuint stage = 0;
        ComputePipelineRec rec;
        const uint64_t cacheKey = HashText("compute", HashText(cs->source));
        rec.program = LoadCachedProgram(cacheKey);
        if (!rec.program) try {
            stage = CompileStage(GL_COMPUTE_SHADER, cs->source, d.name ? d.name : "pipeline.cs");
            rec.program = RHI_GL_CALL(glCreateProgram);
            RHI_GL_CALL(glAttachShader, rec.program, stage);
            HintRetrievable(rec.program);
            RHI_GL_CALL(glLinkProgram, rec.program);
            GLint ok = 0;
            RHI_GL_CALL(glGetProgramiv, rec.program, GL_LINK_STATUS, &ok);
            if (!ok) {
                GLint logLen = 0;
                RHI_GL_CALL(glGetProgramiv, rec.program, GL_INFO_LOG_LENGTH, &logLen);
                std::vector<char> log(static_cast<size_t>(logLen > 1 ? logLen : 1));
                RHI_GL_CALL(glGetProgramInfoLog, rec.program, logLen, nullptr, log.data());
                throw rhi::Error(rhi::ErrorCode::ShaderCompileFailed, std::string("Compute link error:\n") + (log.empty() ? "" : log.data()));
            }
            StoreProgram(cacheKey, rec.program);
        } catch (...) {
            if (stage) RHI_GL_CALL(glDeleteShader, stage);
            if (rec.program) RHI_GL_CALL(glDeleteProgram, rec.program);
            throw; // RendererFactory catches this and falls back
        }
        if (stage) { RHI_GL_CALL(glDeleteShader, stage); }

        std::vector<std::string> sources;
        sources.push_back(cs->source);
        if (!AssignProgramSlots(rec.program, pl, sources, rec.slots)) {
            RHI_GL_CALL(glDeleteProgram, rec.program);
            return {};
        }
        rec.hasPushBlock = !pl->desc.pushConstants.empty(); // Dispatches bind the ring like draws
        return m_computePipelines.Allocate(std::move(rec));
    }

    // writes
    void GLDevice::WriteBuffer(BufferHandle h, uint64_t offset, std::span<const std::byte> data) {
        BufferRec* b = m_buffers.Get(h);
        if (!b) return; // the validation layer reports it
        m_spikes.NoteBufferWrite(data.size());
        BindBufferTemp(b->target, b->buffer);
        RHI_GL_CALL(glBufferSubData, b->target, static_cast<GLintptr>(offset), static_cast<GLsizeiptr>(data.size()), data.data());
    }

    void GLDevice::WriteTexture(TextureHandle h, std::span<const std::byte> data) {
        TextureRec* t = m_textures.Get(h);
        if (!t || t->external) return;
        if (data.size() != static_cast<size_t>(t->desc.width) * t->desc.height * FormatBytes(t->desc.format)) return;
        UploadTextureLevel0(*t, data, 0, t->desc.width, t->desc.height);
        if (t->desc.mipLevels > 1) RHI_GL_CALL(glGenerateMipmap, GL_TEXTURE_2D);
    }

    void GLDevice::WriteTextureMip(TextureHandle h, uint32_t mip, std::span<const std::byte> data) {
        TextureRec* t = m_textures.Get(h);
        if (!t || t->external) return;
        const TextureDesc& d = t->desc;
        if (d.dimension != TextureViewDimension::D2 || d.samples > 1) {
            RHI_LOG_ERROR("OpenGL RHI: WriteTextureMip supports single-sampled 2D textures only ('{}')", d.name ? d.name : "");
            return;
        }
        if (mip >= d.mipLevels) {
            RHI_LOG_ERROR("OpenGL RHI: WriteTextureMip level {} of a {}-level texture", mip, d.mipLevels);
            return;
        }
        const uint32_t width = std::max(1u, d.width >> mip);
        const uint32_t height = std::max(1u, d.height >> mip);
        const uint64_t expected = FormatBytesForExtent(d.format, width, height);
        if (data.size() != expected) {
            RHI_LOG_ERROR("OpenGL RHI: WriteTextureMip level {} needs {} bytes, got {}", mip, expected, data.size());
            return;
        }
        m_spikes.NoteTextureUpload(data.size());
        // Restore the active unit's binding afterwards: the state cache does not see this bind.
        GLint previous = 0;
        RHI_GL_CALL(glGetIntegerv, GL_TEXTURE_BINDING_2D, &previous);
        RHI_GL_CALL(glBindTexture, GL_TEXTURE_2D, t->texture);
        RHI_GL_CALL(glPixelStorei, GL_UNPACK_ALIGNMENT, 1);
        if (IsCompressedFormat(d.format)) {
            RHI_GL_CALL(glCompressedTexSubImage2D, GL_TEXTURE_2D, static_cast<GLint>(mip), 0, 0,
                        static_cast<GLsizei>(width), static_cast<GLsizei>(height), ToGlInternal(d.format),
                        static_cast<GLsizei>(data.size()), data.data());
        } else {
            RHI_GL_CALL(glTexSubImage2D, GL_TEXTURE_2D, static_cast<GLint>(mip), 0, 0,
                        static_cast<GLsizei>(width), static_cast<GLsizei>(height),
                        ToGlUploadLayout(d.format), ToGlUploadType(d.format), data.data());
        }
        RHI_GL_CALL(glBindTexture, GL_TEXTURE_2D, static_cast<GLuint>(previous));
    }

    std::vector<std::byte> GLDevice::ReadBufferSync(BufferHandle h, uint64_t offset, uint64_t size) {
        BufferRec* b = m_buffers.Get(h);
        if (!b) return {}; // validation reports bad handles / missing caps
        const uint64_t end = size ? std::min<uint64_t>(offset + size, b->size) : b->size;
        if (offset >= end) return {};
        std::vector<std::byte> out(static_cast<size_t>(end - offset));
        // glMapBufferRange is core GL 3.0 / ES 3.0 / WebGL2 (glGetBufferSubData is not in ES).
        BindBufferTemp(b->target, b->buffer);
        void* mapped = RHI_GL_CALL(glMapBufferRange, b->target, static_cast<GLintptr>(offset),
                                     static_cast<GLsizeiptr>(end - offset), GL_MAP_READ_BIT);
        if (mapped) std::memcpy(out.data(), mapped, out.size());
        RHI_GL_CALL(glUnmapBuffer, b->target);
        BindBufferTemp(b->target, 0);
        return out;
    }

    DeviceStats GLDevice::GetStats() const {
        DeviceStats s;
        s.buffers = m_buffers.Size();
        s.textures = m_textures.Size();
        s.samplers = m_samplers.Size();
        s.shaders = m_shaders.Size();
        s.bindLayouts = m_bindLayouts.Size();
        s.pipelineLayouts = m_pipelineLayouts.Size();
        s.bindGroups = m_bindGroups.Size();
        s.pipelines = m_pipelines.Size();
        s.computePipelines = m_computePipelines.Size();
        m_buffers.ForEach([&](BufferHandle, const BufferRec& r) { s.bufferBytes += r.size; });
        m_textures.ForEach([&](TextureHandle, const TextureRec& r) {
            uint32_t w = std::max(1u, r.desc.width), h = std::max(1u, r.desc.height);
            for (uint32_t level = 0; level < r.desc.mipLevels; ++level) {
                s.textureBytes += static_cast<uint64_t>(w) * h * FormatBytes(r.desc.format);
                w = std::max(1u, w >> 1);
                h = std::max(1u, h >> 1);
            }
        });
        s.frameIndex = m_frameIndex;
        // The state cache's skip counters, so the overlay can show them per frame.
        s.counters.stateChangesSkipped = m_state.SkipsThisFrame();
        return s;
    }

    // The shutdown leak report (GL objects the caller never Destroy()ed).
    std::vector<std::string> GLDevice::DescribeLiveResources() const {
        std::vector<std::string> out;
        m_buffers.ForEach([&](BufferHandle, const BufferRec& r) { out.push_back("buffer " + std::to_string(r.size) + " B"); });
        m_textures.ForEach([&](TextureHandle, const TextureRec& r) {
            out.push_back(std::string("texture ") + std::to_string(r.desc.width) + "x" + std::to_string(r.desc.height)
                          + " '" + (r.desc.name ? r.desc.name : "") + "'" + (r.external ? " (external)" : "")); });
        m_samplers.ForEach([&](SamplerHandle, const SamplerRec&) { out.push_back("sampler"); });
        m_shaders.ForEach([&](ShaderHandle, const ShaderRec& r) { out.push_back("shader '" + r.source.substr(0, 40) + "...'"); });
        m_bindLayouts.ForEach([&](BindLayoutHandle, const BindLayoutRec&) { out.push_back("bind layout"); });
        m_pipelineLayouts.ForEach([&](PipelineLayoutHandle, const PipelineLayoutRec&) { out.push_back("pipeline layout"); });
        m_bindGroups.ForEach([&](BindGroupHandle, const BindGroupRec&) { out.push_back("bind group"); });
        m_pipelines.ForEach([&](PipelineHandle, const PipelineRec&) { out.push_back("pipeline"); });
        m_computePipelines.ForEach([&](ComputePipelineHandle, const ComputePipelineRec&) { out.push_back("compute pipeline"); });
        return out;
    }

    // frame
    std::unique_ptr<ICommandList> GLDevice::CreateCommandList() { return std::make_unique<GLCommandList>(*this); }

    std::unique_ptr<ISwapchain> GLDevice::CreateSwapchain(NativeWindow* window, const SwapchainDesc& desc) {
        (void)window; // one window per device: the one the context was created for
        return std::make_unique<GLSwapchain>(*this, desc);
    }

    void GLDevice::BeginFrame() {
        m_spikes.Begin();
        ++m_frameIndex;
        m_state.BeginFrameCounters(); // per-frame skip counters
        // Poll for a driver reset once per frame (ARB_robustness / ES). GL_NO_ERROR means
        // healthy; anything else means the context is gone — the same sticky-loss contract as the
        // other backends (frames skipped until the app rebuilds the renderer).
        if (m_glGetGraphicsResetStatus && !m_contextLost) {
            const GLenum reset = m_glGetGraphicsResetStatus();
            if (reset != GL_NO_ERROR) {
                RHI_LOG_ERROR("OpenGL RHI: graphics reset (0x{:x}) - the GL context is lost; frames are skipped "
                                 "until the renderer is rebuilt", static_cast<unsigned>(reset));
                m_contextLost = true;
            }
        }
    }

    void GLDevice::Submit(ICommandList& commands) {
        if (m_contextLost) return; // a lost context silently swallows the frame
        auto* list = dynamic_cast<GLCommandList*>(&commands);
        if (!list) return;
        const size_t commandCount = list->CommandCount(); // Replay() consumes the list, so count BEFORE it runs
        const auto replayStart = FrameSpikeMeter::Clock::now();
        list->Replay(); // GL records nothing native: the list replays its commands on the GL context now
        ReportGlErrors("command replay");
        m_spikes.NoteReplay(FrameSpikeMeter::MsSince(replayStart), commandCount);
    }

    void GLDevice::EndFrame() {
        std::string report;
        if (m_spikes.End(24.0, report)) RHI_LOG_WARN("OpenGL RHI: slow {}", report);
    }

    // Query pools (timestamps; GL has no pipeline statistics)
    QueryPoolHandle GLDevice::CreateQueryPool(const QueryPoolDesc& d) {
        if (d.kind == QueryKind::PipelineStatistics) {
            RHI_LOG_ERROR("OpenGL RHI: GL has no pipeline-statistics queries (caps.pipelineStatistics is false)");
            return {};
        }
        if (!m_glGenQueries || !m_glQueryCounter || !m_glGetQueryObjectui64v) return {}; // caps says so too
        QueryPoolRec rec;
        rec.desc = d;
        rec.queries.assign(d.capacity, 0);
        m_glGenQueries(static_cast<GLsizei>(d.capacity), rec.queries.data());
        return m_queryPools.Allocate(std::move(rec));
    }

    std::vector<uint64_t> GLDevice::ResolveQueryPool(QueryPoolHandle h, uint32_t firstQuery, uint32_t count) {
        const QueryPoolRec* rec = m_queryPools.Get(h);
        if (!rec || !m_glGetQueryObjectui64v || firstQuery >= rec->desc.capacity) return {};
        const uint32_t n = count ? std::min(count, rec->desc.capacity - firstQuery) : rec->desc.capacity - firstQuery;
        std::vector<uint64_t> out(n, 0);
        for (uint32_t i = 0; i < n; ++i)
            m_glGetQueryObjectui64v(rec->queries[firstQuery + i], GL_QUERY_RESULT, &out[i]); // ns since the GL clock's epoch
        return out;
    }

    void GLDevice::ResetQueryPool(QueryPoolHandle h) {
        QueryPoolRec* rec = m_queryPools.Get(h);
        if (!rec || !m_glDeleteQueries || !m_glGenQueries) return;
        m_glDeleteQueries(static_cast<GLsizei>(rec->queries.size()), rec->queries.data());
        m_glGenQueries(static_cast<GLsizei>(rec->queries.size()), rec->queries.data()); // GL has no query reset
    }

    void GLDevice::WaitIdle() { RHI_GL_CALL(glFinish); }

    // caches
    GLuint GLDevice::VaoFor(PipelineHandle pipeline, const std::vector<BufferHandle>& vertex,
                            const std::vector<uint64_t>& vertexOffsets, BufferHandle index) {
        VaoKey key;
        key.pipeline = pipeline.value;
        for (BufferHandle b : vertex) key.vertices.push_back(b.value);
        key.vertexOffsets = vertexOffsets;
        key.index = index ? index.value : 0;
        auto it = m_vaos.find(key);
        if (it != m_vaos.end()) return it->second;

        const PipelineRec* pipe = m_pipelines.Get(pipeline);
        if (!pipe) return 0;

        GLuint vao = 0;
        RHI_GL_CALL(glGenVertexArrays, 1, &vao);
        RHI_GL_CALL(glBindVertexArray, vao);
        // Vertex buffers are bound in slot order; every attribute of the pipeline's layout points
        // into the buffer of its slot, at the attribute's offset.
        for (uint32_t slot = 0; slot < vertex.size() && slot < pipe->vertexLayouts.size(); ++slot) {
            const BufferRec* b = m_buffers.Get(vertex[slot]);
            if (!b) continue;
            RHI_GL_CALL(glBindBuffer, GL_ARRAY_BUFFER, b->buffer);
            for (const VertexAttribute& a : pipe->vertexLayouts[slot].attributes) {
                if (a.location >= 16) continue;
                RHI_GL_CALL(glEnableVertexAttribArray, a.location);
                const uintptr_t offset = static_cast<uintptr_t>(a.offset)
                                       + (slot < vertexOffsets.size() ? static_cast<uintptr_t>(vertexOffsets[slot]) : 0);
                if (a.format == VertexFormat::UInt32) {
                    RHI_GL_CALL(glVertexAttribIPointer, a.location, VertexComponents(a.format), ToGl(a.format),
                                static_cast<GLsizei>(pipe->vertexLayouts[slot].stride),
                                reinterpret_cast<const GLvoid*>(offset));
                } else {
                    RHI_GL_CALL(glVertexAttribPointer, a.location, VertexComponents(a.format), ToGl(a.format),
                                a.format == VertexFormat::Unorm8x4 ? GL_TRUE : GL_FALSE,
                                static_cast<GLsizei>(pipe->vertexLayouts[slot].stride),
                                reinterpret_cast<const GLvoid*>(offset));
                }
                const GLuint divisor = pipe->vertexLayouts[slot].step == VertexStep::PerInstance ? 1 : 0;
                if (divisor) RHI_GL_CALL(glVertexAttribDivisor, a.location, divisor);
            }
        }
        if (index) {
            if (const BufferRec* b = m_buffers.Get(index)) {
                RHI_GL_CALL(glBindBuffer, GL_ELEMENT_ARRAY_BUFFER, b->buffer);
            }
        }
        RHI_GL_CALL(glBindVertexArray, 0);
        m_vaos.emplace(key, vao);
        return vao;
    }

    GLuint GLDevice::FboFor(const std::vector<TextureHandle>& colors, TextureHandle depth) {
        std::vector<uint32_t> key;
        for (TextureHandle c : colors) key.push_back(c.value);
        key.push_back(depth ? depth.value : 0);
        auto it = m_fbos.find(key);
        if (it != m_fbos.end()) return it->second;

        GLuint fbo = 0;
        RHI_GL_CALL(glGenFramebuffers, 1, &fbo);
        RHI_GL_CALL(glBindFramebuffer, GL_FRAMEBUFFER, fbo);
        uint32_t attachment = 0;
        for (TextureHandle c : colors) {
            const TextureRec* t = m_textures.Get(c);
            if (!t || !t->texture) continue; // the default framebuffer never appears here (see GLCommandList)
            // Multisampled attachments bind through their own textarget
            const GLenum target = t->desc.samples > 1 ? GL_TEXTURE_2D_MULTISAMPLE : GL_TEXTURE_2D;
            RHI_GL_CALL(glFramebufferTexture2D, GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0 + attachment, target, t->texture, 0);
            ++attachment;
        }
        if (depth) {
            if (const TextureRec* t = m_textures.Get(depth)) {
                const GLenum attach = HasStencil(t->desc.format) ? GL_DEPTH_STENCIL_ATTACHMENT : GL_DEPTH_ATTACHMENT;
                const GLenum target = t->desc.samples > 1 ? GL_TEXTURE_2D_MULTISAMPLE : GL_TEXTURE_2D;
                RHI_GL_CALL(glFramebufferTexture2D, GL_FRAMEBUFFER, attach, target, t->texture, 0);
            }
        }
        if (attachment > 1) {
            std::vector<GLenum> drawBuffers;
            for (uint32_t i = 0; i < attachment; ++i) drawBuffers.push_back(GL_COLOR_ATTACHMENT0 + i);
            RHI_GL_CALL(glDrawBuffers, static_cast<GLsizei>(drawBuffers.size()), drawBuffers.data());
        }
        RHI_GL_CALL(glBindFramebuffer, GL_FRAMEBUFFER, 0);
        m_fbos.emplace(key, fbo);
        return fbo;
    }

    // deletes
    void GLDevice::DeleteNow(const BufferRec& r) { if (r.buffer) RHI_GL_CALL(glDeleteBuffers, 1, &r.buffer); }
    void GLDevice::DeleteNow(const TextureRec& r) { if (r.texture && !r.external) RHI_GL_CALL(glDeleteTextures, 1, &r.texture); }
    void GLDevice::DeleteNow(const SamplerRec& r) { if (r.sampler) RHI_GL_CALL(glDeleteSamplers, 1, &r.sampler); }
    void GLDevice::DeleteNow(const ShaderRec&) {} // stage sources own no GL object (compiled into the pipeline)
    void GLDevice::DeleteNow(const PipelineRec& r) { if (r.program) RHI_GL_CALL(glDeleteProgram, r.program); }
    void GLDevice::DeleteNow(const ComputePipelineRec& r) { if (r.program) RHI_GL_CALL(glDeleteProgram, r.program); }
    void GLDevice::DeleteNow(const QueryPoolRec& r) {
        if (m_glDeleteQueries && !r.queries.empty()) m_glDeleteQueries(static_cast<GLsizei>(r.queries.size()), r.queries.data());
    }

    GLDevice::~GLDevice() {
        m_programCache.SaveIfDirty(m_programCachePath, m_programCacheIdentity);
        // GL objects are freed above through Destroy(); what remains: the caches and the ring.
        for (const auto& [key, vao] : m_vaos) { GLuint v = vao; RHI_GL_CALL(glDeleteVertexArrays, 1, &v); }
        m_vaos.clear();
        for (const auto& [key, fbo] : m_fbos) { GLuint f = fbo; RHI_GL_CALL(glDeleteFramebuffers, 1, &f); }
        m_fbos.clear();
        if (m_pushRing) RHI_GL_CALL(glDeleteBuffers, 1, &m_pushRing);
    }
}
