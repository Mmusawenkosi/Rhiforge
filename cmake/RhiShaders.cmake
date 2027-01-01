# SPDX-License-Identifier: Apache-2.0
# rhi_add_shaders(<target> <file.slang>... [OUTPUT_DIR <dir>] [DEPENDS <imported files>...]
#                 [VERTEX <entry>] [FRAGMENT <entry>] [COMPUTE <entry>] [STRICT])
#
# Compiles each file with rhi_slangc to <OUTPUT_DIR>/<name>.rshader before <target> builds.
# OUTPUT_DIR defaults to ${CMAKE_CURRENT_BINARY_DIR}/shaders, the entry points to vertMain / fragMain.
# COMPUTE replaces the graphics pair. STRICT fails the build when any target cannot be produced.
# rhi_slangc comes from RHI_SLANGC, from RHIFORGE_BUILD_SLANG_COMPILER=ON, or from the install.

# rhi.slang sits next to this file once installed, else in the source tree.
if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/rhi.slang")
    set(_RHI_SHADER_LIB "${CMAKE_CURRENT_LIST_DIR}/rhi.slang" CACHE INTERNAL "")
else()
    get_filename_component(_rhi_lib "${CMAKE_CURRENT_LIST_DIR}/../RHI/shaders/rhi.slang" ABSOLUTE)
    set(_RHI_SHADER_LIB "${_rhi_lib}" CACHE INTERNAL "")
endif()
set(_RHI_INSTALL_BIN "${CMAKE_CURRENT_LIST_DIR}/../../../bin" CACHE INTERNAL "")

function(rhi_add_shaders target)
    cmake_parse_arguments(ARG "STRICT" "OUTPUT_DIR;VERTEX;FRAGMENT;COMPUTE" "DEPENDS" ${ARGN})
    if(NOT ARG_OUTPUT_DIR)
        set(ARG_OUTPUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/shaders")
    endif()
    if(ARG_COMPUTE)
        set(entries --comp ${ARG_COMPUTE})
    else()
        if(NOT ARG_VERTEX)
            set(ARG_VERTEX vertMain)
        endif()
        if(NOT ARG_FRAGMENT)
            set(ARG_FRAGMENT fragMain)
        endif()
        set(entries --vert ${ARG_VERTEX} --frag ${ARG_FRAGMENT})
    endif()
    if(ARG_STRICT)
        list(APPEND entries --strict)
    endif()

    if(RHI_SLANGC)
        set(compiler "${RHI_SLANGC}")
        set(compiler_dep "${RHI_SLANGC}")
    elseif(TARGET rhi_slangc OR RHIFORGE_BUILD_SLANG_COMPILER)
        set(compiler "$<TARGET_FILE:rhi_slangc>")
        set(compiler_dep rhi_slangc)
    else()
        find_program(RHI_SLANGC_INSTALLED rhi_slangc HINTS "${_RHI_INSTALL_BIN}")
        if(NOT RHI_SLANGC_INSTALLED)
            message(FATAL_ERROR "rhi_add_shaders needs rhi_slangc: set RHI_SLANGC or RHIFORGE_BUILD_SLANG_COMPILER=ON")
        endif()
        set(compiler "${RHI_SLANGC_INSTALLED}")
        set(compiler_dep "${RHI_SLANGC_INSTALLED}")
    endif()
    get_filename_component(lib_dir "${_RHI_SHADER_LIB}" DIRECTORY)

    set(outputs)
    foreach(source IN LISTS ARG_UNPARSED_ARGUMENTS)
        get_filename_component(source "${source}" ABSOLUTE)
        get_filename_component(name "${source}" NAME_WE)
        set(output "${ARG_OUTPUT_DIR}/${name}.rshader")
        add_custom_command(
            OUTPUT "${output}"
            COMMAND ${CMAKE_COMMAND} -E make_directory "${ARG_OUTPUT_DIR}"
            COMMAND "${compiler}" "${source}" -o "${output}" ${entries} -I "${lib_dir}"
            DEPENDS "${source}" ${compiler_dep} "${_RHI_SHADER_LIB}" ${ARG_DEPENDS}
            COMMENT "rhi_slangc: ${name}.slang"
            VERBATIM)
        list(APPEND outputs "${output}")
    endforeach()

    string(SHA1 id "${outputs}")
    string(SUBSTRING "${id}" 0 8 id)
    add_custom_target(${target}_shaders_${id} DEPENDS ${outputs})
    add_dependencies(${target} ${target}_shaders_${id})
endfunction()
