# SPDX-License-Identifier: Apache-2.0
# rhi_add_shaders(<target> <file.slang>... [OUTPUT_DIR <dir>] [DEPENDS <imported files>...])
#
# Compiles each file to <OUTPUT_DIR>/<name>.rshader before <target> builds.
# OUTPUT_DIR defaults to ${CMAKE_CURRENT_BINARY_DIR}/shaders.
# Needs Python 3, slangc and spirv-cross (the last two ship in the Vulkan SDK).

# The tool sits in ../tools in the source tree and next to this file once installed.
if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/rhi_shaderc.py")
    set(_RHI_SHADERC "${CMAKE_CURRENT_LIST_DIR}/rhi_shaderc.py" CACHE INTERNAL "")
else()
    get_filename_component(_rhi_tool "${CMAKE_CURRENT_LIST_DIR}/../tools/rhi_shaderc.py" ABSOLUTE)
    set(_RHI_SHADERC "${_rhi_tool}" CACHE INTERNAL "")
endif()

if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/rhi.slang")
    set(_RHI_SHADER_LIB "${CMAKE_CURRENT_LIST_DIR}/rhi.slang" CACHE INTERNAL "")
else()
    get_filename_component(_rhi_lib "${CMAKE_CURRENT_LIST_DIR}/../RHI/shaders/rhi.slang" ABSOLUTE)
    set(_RHI_SHADER_LIB "${_rhi_lib}" CACHE INTERNAL "")
endif()

function(rhi_add_shaders target)
    cmake_parse_arguments(ARG "" "OUTPUT_DIR" "DEPENDS" ${ARGN})
    if(NOT ARG_OUTPUT_DIR)
        set(ARG_OUTPUT_DIR "${CMAKE_CURRENT_BINARY_DIR}/shaders")
    endif()

    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    find_program(RHI_SLANGC slangc HINTS "$ENV{VULKAN_SDK}/Bin" "$ENV{VULKAN_SDK}/bin")
    find_program(RHI_SPIRV_CROSS spirv-cross HINTS "$ENV{VULKAN_SDK}/Bin" "$ENV{VULKAN_SDK}/bin")
    if(NOT RHI_SLANGC OR NOT RHI_SPIRV_CROSS)
        message(FATAL_ERROR "rhi_add_shaders needs slangc and spirv-cross (install the Vulkan SDK)")
    endif()

    set(outputs)
    foreach(source IN LISTS ARG_UNPARSED_ARGUMENTS)
        get_filename_component(source "${source}" ABSOLUTE)
        get_filename_component(name "${source}" NAME_WE)
        set(output "${ARG_OUTPUT_DIR}/${name}.rshader")
        add_custom_command(
            OUTPUT "${output}"
            COMMAND "${Python3_EXECUTABLE}" "${_RHI_SHADERC}" "${source}" -o "${output}"
                    --slangc "${RHI_SLANGC}" --spirv-cross "${RHI_SPIRV_CROSS}"
            DEPENDS "${source}" "${_RHI_SHADERC}" "${_RHI_SHADER_LIB}" ${ARG_DEPENDS}
            COMMENT "rhi-shaderc: ${name}.slang"
            VERBATIM)
        list(APPEND outputs "${output}")
    endforeach()

    string(SHA1 id "${outputs}")
    string(SUBSTRING "${id}" 0 8 id)
    add_custom_target(${target}_shaders_${id} DEPENDS ${outputs})
    add_dependencies(${target} ${target}_shaders_${id})
endfunction()
