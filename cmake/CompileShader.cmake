# One slang shader -> one repaired .spv. Run by the CMake "Shaders" target (cmake -P):
#   SLANGC, SRC (rhi/x.slang), RAW (intermediate), FIXER (titan_spvfix), OUT (rhi/x.spv)
# A slangc failure NEVER breaks the build: the committed blob stays in place and a warning
# explains why (a shader that needs a newer slangc must not block the whole engine).
get_filename_component(_name "${SRC}" NAME_WE)
get_filename_component(_src_dir "${SRC}" DIRECTORY)
get_filename_component(_raw_dir "${RAW}" DIRECTORY)
file(MAKE_DIRECTORY "${_raw_dir}")

execute_process(
    COMMAND "${SLANGC}" "${SRC}" -target spirv -profile spirv_1_4 -emit-spirv-directly -fvk-use-entrypoint-name
            -entry vertMain -entry fragMain -o "${RAW}"
    WORKING_DIRECTORY "${_src_dir}"
    RESULT_VARIABLE _rc
    OUTPUT_VARIABLE _out
    ERROR_VARIABLE _err)
if(NOT _rc EQUAL 0 OR NOT EXISTS "${RAW}")
    message(WARNING "slangc failed for ${_name}.slang (exit ${_rc}); keeping the committed ${_name}.spv\n${_out}${_err}")
    if(EXISTS "${OUT}")
        file(TOUCH_NOCREATE "${OUT}")
    endif()
    return()
endif()

execute_process(
    COMMAND "${FIXER}" "${RAW}" "${OUT}"
    RESULT_VARIABLE _fix_rc
    OUTPUT_VARIABLE _fix_out
    ERROR_VARIABLE _fix_err)
if(NOT _fix_rc EQUAL 0)
    message(WARNING "titan_spvfix failed for ${_name} (exit ${_fix_rc}); keeping the committed ${_name}.spv\n${_fix_err}")
    if(EXISTS "${OUT}")
        file(TOUCH_NOCREATE "${OUT}")
    endif()
    return()
endif()
message(STATUS "shader ${_name}.spv: ${_fix_out}")
