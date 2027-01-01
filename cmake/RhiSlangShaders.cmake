# rhiforge_slang_shader(<target> <symbol> <file.slang> <vertexEntry> <fragmentEntry>)
# Compiles at build time and generates "<symbol>.hpp" holding the pack as a byte array.
# Cross builds (web, Android) pass -DRHI_SLANGC=<rhi_slangc built for the host>.
if(CMAKE_SCRIPT_MODE_FILE) # second role: pack file -> header
    file(READ "${INPUT}" hex HEX)
    string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," bytes "${hex}")
    if(TEXT) # HLSL source: terminate the string
        string(APPEND bytes "0x00,")
    endif()
    file(WRITE "${OUTPUT}" "#pragma once\ninline constexpr unsigned char ${SYMBOL}[] = {${bytes}};\n")
    return()
endif()

set(_rhiforge_embed "${CMAKE_CURRENT_LIST_FILE}")
function(rhiforge_slang_shader target symbol source vertex fragment)
    if(RHI_SLANGC)
        set(compiler "${RHI_SLANGC}")
        set(depends "${RHI_SLANGC}")
    else()
        set(compiler "$<TARGET_FILE:rhi_slangc>")
        set(depends rhi_slangc)
    endif()
    set(dir "${CMAKE_CURRENT_BINARY_DIR}/slang/${target}")
    add_custom_command(OUTPUT "${dir}/${symbol}.hpp"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${dir}"
        COMMAND "${compiler}" "${source}" -o "${dir}/${symbol}.rshader" --vert ${vertex} --frag ${fragment} --strict
        COMMAND ${CMAKE_COMMAND} "-DINPUT=${dir}/${symbol}.rshader" "-DOUTPUT=${dir}/${symbol}.hpp" "-DSYMBOL=${symbol}"
                -P "${_rhiforge_embed}"
        DEPENDS "${source}" ${depends} "${_rhiforge_embed}"
        VERBATIM)
    target_sources(${target} PRIVATE "${dir}/${symbol}.hpp")
    target_include_directories(${target} PRIVATE "${dir}")
endfunction()

# rhiforge_slang_hlsl / _wgsl(<target> <symbol> <file.slang> <entry> <stage>): one entry point as a string,
# in "<symbol>_<entry>.hpp". slangc writes one output per entry point.
function(rhiforge_slang_text target symbol source entry stage format)
    set(dir "${CMAKE_CURRENT_BINARY_DIR}/slang/${target}")
    set(name "${symbol}_${entry}")
    add_custom_command(OUTPUT "${dir}/${name}.hpp"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${dir}"
        COMMAND "${RHI_SLANGC_EXE}" "${source}" -target ${format} ${ARGN} -entry ${entry} -stage ${stage} -o "${dir}/${name}.${format}"
        COMMAND ${CMAKE_COMMAND} "-DINPUT=${dir}/${name}.${format}" "-DOUTPUT=${dir}/${name}.hpp" "-DSYMBOL=${name}"
                -DTEXT=1 -P "${_rhiforge_embed}"
        DEPENDS "${source}" "${_rhiforge_embed}"
        VERBATIM)
    target_sources(${target} PRIVATE "${dir}/${name}.hpp")
    target_include_directories(${target} PRIVATE "${dir}")
endfunction()
function(rhiforge_slang_hlsl target symbol source entry stage)
    rhiforge_slang_text(${target} ${symbol} "${source}" ${entry} ${stage} hlsl -profile sm_5_0)
endfunction()
function(rhiforge_slang_wgsl target symbol source entry stage)
    rhiforge_slang_text(${target} ${symbol} "${source}" ${entry} ${stage} wgsl)
endfunction()

# rhiforge_slang_essl1(<target> <symbol> <file.slang> <entry> <stage> [spirv-cross flags...]):
# one entry point as a GLSL ES 1.00 string, through SPIR-V.
function(rhiforge_slang_essl1 target symbol source entry stage)
    set(dir "${CMAKE_CURRENT_BINARY_DIR}/slang/${target}")
    set(name "${symbol}_${entry}")
    add_custom_command(OUTPUT "${dir}/${name}.hpp"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${dir}"
        COMMAND "${RHI_SLANGC_EXE}" "${source}" -target spirv -entry ${entry} -stage ${stage} -o "${dir}/${name}.spv"
        COMMAND "${RHI_SPIRV_CROSS_EXE}" "${dir}/${name}.spv" --es --version 100 ${ARGN} --output "${dir}/${name}.glsl"
        COMMAND ${CMAKE_COMMAND} "-DINPUT=${dir}/${name}.glsl" "-DOUTPUT=${dir}/${name}.hpp" "-DSYMBOL=${name}"
                -DTEXT=1 -P "${_rhiforge_embed}"
        DEPENDS "${source}" "${_rhiforge_embed}"
        VERBATIM)
    target_sources(${target} PRIVATE "${dir}/${name}.hpp")
    target_include_directories(${target} PRIVATE "${dir}")
endfunction()
