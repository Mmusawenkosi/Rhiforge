// SPDX-License-Identifier: Apache-2.0
#include "OpenGLGpuInfo.hpp"

#if defined(RHI_GL_FAKE)
    // The fake-GL tests: BuildGpuInfo runs against the test target's fake GL instead of a driver.
    #ifndef RHI_GL_FAKE_HEADER
        #error "RHI_GL_FAKE needs RHI_GL_FAKE_HEADER (the fake GL header, as a quoted path) from the test target"
    #endif
    #include RHI_GL_FAKE_HEADER
    #define RHI_GL_CALL(fn, ...) ::FakeGl::fn(__VA_ARGS__)
#else
    #include "GLLoader.hpp" // defines RHI_GLES (Android / browser) before it is tested below
    #define RHI_GL_CALL(fn, ...) fn(__VA_ARGS__)
#endif

#include <set>
#include <sstream>
#include <string>

namespace rhi::GL {
    namespace {
        // GL_EXT/ARB_texture_filter_anisotropic token; glad only defines it if the loader was
        // generated with that extension, so spell it out.
        constexpr GLenum kMaxTextureMaxAnisotropy = 0x84FF;

        std::string GetStr(GLenum name) {
            const GLubyte* s = RHI_GL_CALL(glGetString, name);
            return s ? std::string(reinterpret_cast<const char*>(s)) : std::string("unknown");
        }

        GLint GetInt(GLenum name) {
            GLint v = 0;
            RHI_GL_CALL(glGetIntegerv, name, &v);
            return v;
        }

        const char* const kNotableExtensions[] = {
            "GL_ARB_direct_state_access", "GL_ARB_buffer_storage", "GL_ARB_compute_shader", "GL_ARB_shader_storage_buffer_object",
            "GL_ARB_texture_storage", "GL_ARB_vertex_attrib_binding", "GL_ARB_multi_draw_indirect", "GL_ARB_indirect_parameters",
            "GL_ARB_gpu_shader5", "GL_ARB_gpu_shader_fp64", "GL_ARB_tessellation_shader", "GL_ARB_clip_control",
            "GL_ARB_bindless_texture", "GL_ARB_sparse_texture", "GL_ARB_sparse_buffer", "GL_ARB_spirv_extensions",
            "GL_ARB_gl_spirv", "GL_ARB_get_program_binary", "GL_ARB_sync", "GL_ARB_timer_query",
            "GL_ARB_seamless_cube_map", "GL_ARB_instanced_arrays", "GL_ARB_texture_compression_bptc", "GL_EXT_texture_compression_s3tc",
            "GL_EXT_texture_filter_anisotropic", "GL_ARB_texture_filter_anisotropic", "GL_KHR_debug", "GL_ARB_debug_output",
            "GL_ARB_robustness", "GL_KHR_robustness", "GL_ARB_shader_image_load_store", "GL_ARB_framebuffer_no_attachments",
            "GL_NV_mesh_shader", "GL_NV_gpu_shader5", "GL_NVX_gpu_memory_info", "GL_ATI_meminfo",
        };
    }

    GpuInfo BuildGpuInfo() {
        GpuInfo info;
        info.api = GraphicsAPI::OpenGL;
        info.deviceName = GetStr(GL_RENDERER);
        info.vendor = GetStr(GL_VENDOR);
        info.deviceType = "not reported by OpenGL";
        info.apiVersion = "OpenGL " + GetStr(GL_VERSION);
        info.driver = "GLSL " + GetStr(GL_SHADING_LANGUAGE_VERSION);

        const GLint major = GetInt(GL_MAJOR_VERSION);
        const GLint minor = GetInt(GL_MINOR_VERSION);
        auto atLeast = [&](int M, int m) { return major > M || (major == M && minor >= m); };

        // ---- extensions (core profile: enumerated one by one) ---------------------------------
        std::set<std::string> available;
        const GLint count = GetInt(GL_NUM_EXTENSIONS);
        for (GLint i = 0; i < count; ++i) {
            if (const GLubyte* e = RHI_GL_CALL(glGetStringi, GL_EXTENSIONS, static_cast<GLuint>(i))) available.insert(reinterpret_cast<const char*>(e));
        }

        // ---- limits ---------------------------------------------------------------------------
        {
            GpuPropertyGroup g{"Context", {}};
            g.items.emplace_back("context version", std::to_string(major) + "." + std::to_string(minor));
            info.propertyGroups.push_back(std::move(g));
        }
        {
            GpuPropertyGroup g{"Limits", {}};
            auto add = [&](const char* k, GLenum e) { g.items.emplace_back(k, std::to_string(GetInt(e))); };
            add("GL_MAX_TEXTURE_SIZE", GL_MAX_TEXTURE_SIZE);
            add("GL_MAX_3D_TEXTURE_SIZE", GL_MAX_3D_TEXTURE_SIZE);
            add("GL_MAX_CUBE_MAP_TEXTURE_SIZE", GL_MAX_CUBE_MAP_TEXTURE_SIZE);
            add("GL_MAX_ARRAY_TEXTURE_LAYERS", GL_MAX_ARRAY_TEXTURE_LAYERS);
            add("GL_MAX_RENDERBUFFER_SIZE", GL_MAX_RENDERBUFFER_SIZE);
            add("GL_MAX_TEXTURE_IMAGE_UNITS (fragment)", GL_MAX_TEXTURE_IMAGE_UNITS);
            add("GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS", GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS);
            add("GL_MAX_VERTEX_ATTRIBS", GL_MAX_VERTEX_ATTRIBS);
            add("GL_MAX_DRAW_BUFFERS", GL_MAX_DRAW_BUFFERS);
            add("GL_MAX_COLOR_ATTACHMENTS", GL_MAX_COLOR_ATTACHMENTS);
            add("GL_MAX_SAMPLES (MSAA)", GL_MAX_SAMPLES);
            add("GL_MAX_UNIFORM_BLOCK_SIZE", GL_MAX_UNIFORM_BLOCK_SIZE);
            add("GL_MAX_VERTEX_UNIFORM_COMPONENTS", GL_MAX_VERTEX_UNIFORM_COMPONENTS);
            add("GL_MAX_FRAGMENT_UNIFORM_COMPONENTS", GL_MAX_FRAGMENT_UNIFORM_COMPONENTS);

            GLint viewport[2] = {0, 0};
            RHI_GL_CALL(glGetIntegerv, GL_MAX_VIEWPORT_DIMS, viewport);
            g.items.emplace_back("GL_MAX_VIEWPORT_DIMS", std::to_string(viewport[0]) + " x " + std::to_string(viewport[1]));

            if (available.count("GL_EXT_texture_filter_anisotropic") || available.count("GL_ARB_texture_filter_anisotropic") || atLeast(4, 6)) {
                GLfloat aniso = 0.0f;
                RHI_GL_CALL(glGetFloatv, kMaxTextureMaxAnisotropy, &aniso);
                std::ostringstream os; os << aniso;
                g.items.emplace_back("max anisotropy", os.str());
            }
            while (RHI_GL_CALL(glGetError) != GL_NO_ERROR) {} // an unsupported query must not leak an error into the renderer
            info.propertyGroups.push_back(std::move(g));
        }

        // ---- core versions: the closest thing OpenGL has to a feature matrix ---------------------------
        {
            GpuFeatureGroup g{"OpenGL core versions", {}};
            g.features.push_back({"3.3  (engine baseline: GLSL 330, VAOs, UBOs, instancing)", atLeast(3, 3), true});
            g.features.push_back({"4.0  tessellation, gpu_shader5, transform feedback 2", atLeast(4, 0), false});
            g.features.push_back({"4.1  separate shader objects, program binaries", atLeast(4, 1), false});
            g.features.push_back({"4.2  image load/store, immutable texture storage", atLeast(4, 2), false});
            g.features.push_back({"4.3  compute shaders, SSBOs, KHR_debug", atLeast(4, 3), false});
            g.features.push_back({"4.4  buffer storage (persistent mapping)", atLeast(4, 4), false});
            g.features.push_back({"4.5  direct state access, clip control", atLeast(4, 5), false});
            g.features.push_back({"4.6  SPIR-V shaders, anisotropic filtering, indirect count", atLeast(4, 6), false});
            info.featureGroups.push_back(std::move(g));
        }

        // ---- extensions --------------------------------------------------------------------------------
        std::set<std::string> notableNames;
        for (const char* name : kNotableExtensions) {
            notableNames.insert(name);
            info.notableExtensions.push_back({name, available.count(name) != 0, false});
        }
        for (const auto& name : available) {
            if (!notableNames.count(name)) info.otherExtensions.push_back(name);
        }
        return info;
    }
}
