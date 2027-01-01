# tinyGLTF: external/tinygltf, TINYGLTF_ROOT or an installed copy first; download only if none is found.
# tiny_gltf.h needs json.hpp beside it, so a copy without it does not count.
find_path(GPU_DRIVEN_TINYGLTF_DIR tiny_gltf.h
    HINTS "${PROJECT_SOURCE_DIR}/external/tinygltf" "${TINYGLTF_ROOT}" "$ENV{TINYGLTF_ROOT}"
    PATH_SUFFIXES include)
if(GPU_DRIVEN_TINYGLTF_DIR AND EXISTS "${GPU_DRIVEN_TINYGLTF_DIR}/json.hpp")
    set(tinygltf_dir "${GPU_DRIVEN_TINYGLTF_DIR}")
else()
    message(STATUS "gpu_driven: tinyGLTF not found, downloading it")
    include(FetchContent)
    FetchContent_Declare(tinygltf
        GIT_REPOSITORY https://github.com/syoyo/tinygltf.git
        GIT_TAG        v2.9.3
        GIT_SHALLOW    TRUE
        SOURCE_SUBDIR  headers-only) # no such folder: download without adding its targets
    FetchContent_MakeAvailable(tinygltf)
    set(tinygltf_dir "${tinygltf_SOURCE_DIR}")
endif()

# stb_image: external/stb_image first, else the copy that ships with tinyGLTF.
find_path(GPU_DRIVEN_STB_DIR stb_image.h
    HINTS "${PROJECT_SOURCE_DIR}/external/stb_image" "${STB_ROOT}" "$ENV{STB_ROOT}"
    PATH_SUFFIXES include stb)
if(GPU_DRIVEN_STB_DIR)
    set(stb_dir "${GPU_DRIVEN_STB_DIR}")
else()
    set(stb_dir "${tinygltf_dir}")
endif()
message(STATUS "gpu_driven: tinyGLTF from ${tinygltf_dir}, stb_image from ${stb_dir}")

add_executable(gpu_driven main.cpp Scene.cpp)
target_compile_features(gpu_driven PRIVATE cxx_std_20)
target_link_libraries(gpu_driven PRIVATE RhiForge::rhi)
target_include_directories(gpu_driven SYSTEM PRIVATE "${stb_dir}" "${tinygltf_dir}")
rhiforge_copy_runtime(gpu_driven)

include("${PROJECT_SOURCE_DIR}/cmake/RhiShaders.cmake")
set(out "${PROJECT_BINARY_DIR}/bin/shaders")
rhi_add_shaders(gpu_driven mesh.slang OUTPUT_DIR "${out}")
rhi_add_shaders(gpu_driven cull.slang OUTPUT_DIR "${out}" COMPUTE computeMain)
