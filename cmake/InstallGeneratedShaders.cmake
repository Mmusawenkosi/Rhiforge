# Installs the GENERATED shader artifacts into the runtime shader tree (cmake -P):
#   GEN_DIR (the build's shader output tree), DEST (<exe dir>/shaders), NAMES (;-list)
#
# The source tree holds ONLY the .slang sources, so the runtime tree is built entirely from
# generated files, at the canonical paths the engine's loaders have always used:
#
#   DEST/vulkan/rhi/<name>.spv            (cmake/CompileShader.cmake, slangc -> spvfix)
#   DEST/webgpu/<name>.wgsl               (slangc -target wgsl)
#   DEST/d3d12/rhi/<name>.vert.hlsl       (slangc -target hlsl; D3D11 reuses the same pair,
#    DEST/d3d12/rhi/<name>.frag.hlsl       flattened to SM5.0 slots at pipeline creation)
#   DEST/opengl/rhi/<name>.vert/.frag     (spirv-cross 330) and <name>_es.vert/.frag (ES 300)
#   DEST/rhi/<name>.tshader               (generated manifest, see the template below)
#
# Per API: if generation produced nothing for that API, the manifest simply has no line for it
# and the provider logs the miss (there are no hand-written fallback files anymore).
# The .rshader packs (TITAN_SHADER_PACKS) are installed separately by the pack step.
foreach(_n IN LISTS NAMES)
    set(_spv  "${GEN_DIR}/vulkan/rhi/${_n}.spv")
    set(_wgsl "${GEN_DIR}/webgpu/${_n}.wgsl")
    set(_hlsl_v "${GEN_DIR}/d3d12/${_n}.vert.hlsl")
    set(_hlsl_f "${GEN_DIR}/d3d12/${_n}.frag.hlsl")
    set(_gl "${GEN_DIR}/opengl/${_n}")
    set(_lines "# generated from ${_n}.slang - do not edit, Slang is the only shader source")
    list(APPEND _lines "name ${_n}")

    if(EXISTS "${_spv}")
        file(MAKE_DIRECTORY "${DEST}/vulkan/rhi")
        file(COPY "${_spv}" DESTINATION "${DEST}/vulkan/rhi")
        list(APPEND _lines "vulkan spirv shaders/vulkan/rhi/${_n}.spv vertMain fragMain")
    endif()
    if(EXISTS "${_wgsl}")
        file(MAKE_DIRECTORY "${DEST}/webgpu")
        file(COPY "${_wgsl}" DESTINATION "${DEST}/webgpu")
        list(APPEND _lines "webgpu wgsl shaders/webgpu/${_n}.wgsl vertMain fragMain")
    endif()
    if(EXISTS "${_hlsl_v}" AND EXISTS "${_hlsl_f}")
        file(MAKE_DIRECTORY "${DEST}/d3d12/rhi")
        file(COPY "${_hlsl_v}" "${_hlsl_f}" DESTINATION "${DEST}/d3d12/rhi")
        list(APPEND _lines "d3d12 hlsl shaders/d3d12/rhi/${_n}.vert.hlsl shaders/d3d12/rhi/${_n}.frag.hlsl vertMain fragMain")
    endif()
    if(EXISTS "${_gl}.vert" AND EXISTS "${_gl}.frag" AND EXISTS "${_gl}_es.vert" AND EXISTS "${_gl}_es.frag")
        file(MAKE_DIRECTORY "${DEST}/opengl/rhi")
        file(COPY "${_gl}.vert" "${_gl}.frag" "${_gl}_es.vert" "${_gl}_es.frag" DESTINATION "${DEST}/opengl/rhi")
        list(APPEND _lines "opengl desktop shaders/opengl/rhi/${_n}.vert shaders/opengl/rhi/${_n}.frag")
        list(APPEND _lines "opengl es shaders/opengl/rhi/${_n}_es.vert shaders/opengl/rhi/${_n}_es.frag")
    endif()

    # WebGL 1.0 (GLSL ES 1.00, tools/webgl1_shaderc.py), from the same .slang source.
    set(_es1 "${GEN_DIR}/webgl1")
    if(EXISTS "${_es1}/${_n}_es1.vert" AND EXISTS "${_es1}/${_n}_es1.frag")
        file(MAKE_DIRECTORY "${DEST}/opengl/rhi")
        file(COPY "${_es1}/${_n}_es1.vert" "${_es1}/${_n}_es1.frag" DESTINATION "${DEST}/opengl/rhi")
        list(APPEND _lines "webgl1 es1 shaders/opengl/rhi/${_n}_es1.vert shaders/opengl/rhi/${_n}_es1.frag")
    endif()

    file(MAKE_DIRECTORY "${DEST}/rhi")
    string(REPLACE ";" "\n" _text "${_lines}")
    file(WRITE "${DEST}/rhi/${_n}.tshader" "${_text}\n")
    message(STATUS "shader ${_n}: installed generated artifacts + manifest into the runtime tree")
endforeach()
