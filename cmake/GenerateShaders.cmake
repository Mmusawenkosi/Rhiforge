# One Slang shader -> EVERY backend artifact the runtime tree needs. Run by the CMake
# "SlangGenerated" target (cmake -P):  SLANGC, SPIRV_CROSS, SRC (rhi/x.slang), NAME, GEN_DIR
#
#   WGSL        slangc -target wgsl                        -> GEN_DIR/webgpu/NAME.wgsl (vertMain / fragMain)
#   HLSL 5.1    slangc -target hlsl                        -> GEN_DIR/d3d12/NAME.vert.hlsl / NAME.frag.hlsl
#   GLSL 330    slangc -DTARGET_GL=1 -> SPIR-V -> spirv-cross --version 330     -> GEN_DIR/opengl/NAME.vert / .frag
#   GLSL ES 300 the same with --es --version 300                               -> NAME_es.vert / NAME_es.frag
#
# Vulkan keeps its own blob (cmake/CompileShader.cmake -> GEN_DIR/vulkan/rhi/NAME.spv), and the
# .rshader packs come from tools/rhi_shaderc.py (they embed the same targets in one file).
#
# The OpenGL backend binds uniform blocks and samplers by DECLARATION order, which generated GLSL
# cannot promise, so the Slang file's `// @gl-slots blocks=... samplers=...` line is copied into
# each GLSL file as `// titan-gl-slots: ...` (RHI/opengl/GLDevice.cpp ApplyGlSlotDirective reorders
# from it).
#
# The source tree holds ONLY the .slang files: every artifact lands in GEN_DIR and
# cmake/InstallGeneratedShaders.cmake installs it into the runtime tree. A failure NEVER breaks the
# build: whatever could not be generated is simply absent, and the install step then leaves that
# API's files out (the manifest for the shader keeps only the APIs that made it).
get_filename_component(_src_dir "${SRC}" DIRECTORY)
set(_wgsl_dir "${GEN_DIR}/webgpu")
set(_hlsl_dir "${GEN_DIR}/d3d12")
set(_gl_dir "${GEN_DIR}/opengl")
set(_raw_dir "${GEN_DIR}/raw")
file(MAKE_DIRECTORY "${_wgsl_dir}" "${_hlsl_dir}" "${_gl_dir}" "${_raw_dir}")
file(REMOVE "${_wgsl_dir}/${NAME}.wgsl"
            "${_hlsl_dir}/${NAME}.vert.hlsl" "${_hlsl_dir}/${NAME}.frag.hlsl"
            "${_gl_dir}/${NAME}.vert" "${_gl_dir}/${NAME}.frag"
            "${_gl_dir}/${NAME}_es.vert" "${_gl_dir}/${NAME}_es.frag")

# ---- WGSL ----------------------------------------------------------------------------------
execute_process(
    COMMAND "${SLANGC}" "${SRC}" -target wgsl -entry vertMain -entry fragMain -o "${_wgsl_dir}/${NAME}.wgsl"
    WORKING_DIRECTORY "${_src_dir}"
    RESULT_VARIABLE _rc OUTPUT_VARIABLE _out ERROR_VARIABLE _err)
if(NOT _rc EQUAL 0 OR NOT EXISTS "${_wgsl_dir}/${NAME}.wgsl")
    message(WARNING "slangc -target wgsl failed for ${NAME}.slang (exit ${_rc}); WebGPU gets no shader for ${NAME}\n${_out}${_err}")
    file(REMOVE "${_wgsl_dir}/${NAME}.wgsl")
else()
    message(STATUS "shader ${NAME}.wgsl generated")
endif()

# ---- HLSL (D3D11 / D3D12: D3DCompile compiles the text at pipeline creation) ----------------
# One slangc invocation per stage: -o names the output file, so the pair the backends and the
# generated manifests expect is deterministic.
set(_hlsl_ok TRUE)
foreach(_stage IN ITEMS vert frag)
    if(_stage STREQUAL "vert")
        set(_entry vertMain)
    else()
        set(_entry fragMain)
    endif()
    set(_hlsl "${_hlsl_dir}/${NAME}.${_stage}.hlsl")
    execute_process(
        COMMAND "${SLANGC}" "${SRC}" -target hlsl -profile sm_5_1 -entry ${_entry} -o "${_hlsl}"
        WORKING_DIRECTORY "${_src_dir}"
        RESULT_VARIABLE _rc OUTPUT_VARIABLE _out ERROR_VARIABLE _err)
    if(NOT _rc EQUAL 0 OR NOT EXISTS "${_hlsl}")
        message(WARNING "slangc -target hlsl failed for ${NAME}.slang (${_stage}, exit ${_rc}); D3D11/12 get no shader for ${NAME}\n${_out}${_err}")
        set(_hlsl_ok FALSE)
    endif()
endforeach()
if(_hlsl_ok)
    message(STATUS "shader ${NAME} HLSL generated")
else()
    # Both stages or neither: a program must never mix a generated and a missing half.
    file(REMOVE "${_hlsl_dir}/${NAME}.vert.hlsl" "${_hlsl_dir}/${NAME}.frag.hlsl")
endif()

# ---- GLSL (via SPIR-V + SPIRV-Cross) -------------------------------------------------------
if(NOT SPIRV_CROSS)
    message(WARNING "spirv-cross not found: no GLSL generated for ${NAME}; OpenGL gets no shader for ${NAME}")
else()
    set(_raw "${_raw_dir}/${NAME}_gl.spv")
    execute_process(
        COMMAND "${SLANGC}" "${SRC}" -target spirv -profile spirv_1_4 -emit-spirv-directly -fvk-use-entrypoint-name
                -DTARGET_GL=1 -entry vertMain -entry fragMain -o "${_raw}"
        WORKING_DIRECTORY "${_src_dir}"
        RESULT_VARIABLE _rc OUTPUT_VARIABLE _out ERROR_VARIABLE _err)
    if(NOT _rc EQUAL 0 OR NOT EXISTS "${_raw}")
        message(WARNING "slangc (TARGET_GL SPIR-V) failed for ${NAME}.slang (exit ${_rc})\n${_out}${_err}")
    else()
        # The slot-order directive, copied from the Slang source.
        set(_slots "")
        file(STRINGS "${SRC}" _slot_lines REGEX "^// @gl-slots")
        foreach(_l IN LISTS _slot_lines)
            string(REGEX REPLACE "^// @gl-slots[ \t]*" "" _slots "${_l}")
        endforeach()

        foreach(_variant IN ITEMS desktop es)
            if(_variant STREQUAL "es")
                set(_vflags --es --version 300)
                set(_suffix "_es")
            else()
                set(_vflags --no-es --version 330 --no-420pack-extension)
                set(_suffix "")
            endif()
            set(_variant_ok TRUE)
            foreach(_stage IN ITEMS vert frag)
                if(_stage STREQUAL "vert")
                    set(_entry vertMain)
                else()
                    set(_entry fragMain)
                endif()
                set(_glsl "${_gl_dir}/${NAME}${_suffix}.${_stage}")
                execute_process(
                    COMMAND "${SPIRV_CROSS}" "${_raw}" --entry ${_entry} --stage ${_stage} ${_vflags}
                            --remove-unused-variables --output "${_glsl}"
                    RESULT_VARIABLE _rc OUTPUT_VARIABLE _out ERROR_VARIABLE _err)
                if(NOT _rc EQUAL 0 OR NOT EXISTS "${_glsl}")
                    message(WARNING "spirv-cross failed for ${NAME} (${_variant} ${_stage}, exit ${_rc})\n${_out}${_err}")
                    set(_variant_ok FALSE)
                elseif(_slots)
                    file(APPEND "${_glsl}" "\n// titan-gl-slots: ${_slots}\n")
                endif()
            endforeach()
            if(NOT _variant_ok)
                # Both stages or neither: a program must never mix generated and missing halves.
                file(REMOVE "${_gl_dir}/${NAME}${_suffix}.vert" "${_gl_dir}/${NAME}${_suffix}.frag")
            else()
                message(STATUS "shader ${NAME}${_suffix} GLSL generated (${_variant})")
            endif()
        endforeach()
    endif()
endif()

file(WRITE "${GEN_DIR}/${NAME}.stamp" "generated\n")
