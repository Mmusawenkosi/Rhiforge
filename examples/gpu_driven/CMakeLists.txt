# tinyGLTF v3 C API: external/tinygltf, TINYGLTF_ROOT or an installed copy first.
find_path(GPU_DRIVEN_TINYGLTF_DIR tiny_gltf_v3.h
    HINTS "${PROJECT_SOURCE_DIR}/external/tinygltf" "${TINYGLTF_ROOT}" "$ENV{TINYGLTF_ROOT}"
    PATH_SUFFIXES include)
if(GPU_DRIVEN_TINYGLTF_DIR
   AND EXISTS "${GPU_DRIVEN_TINYGLTF_DIR}/tiny_gltf_v3.c"
   AND EXISTS "${GPU_DRIVEN_TINYGLTF_DIR}/tinygltf_json_c.h")
    set(tinygltf_dir "${GPU_DRIVEN_TINYGLTF_DIR}")
else()
    message(STATUS "gpu_driven: tinyGLTF v3 not found, downloading it")
    include(FetchContent)
    FetchContent_Declare(tinygltf
        GIT_REPOSITORY https://github.com/syoyo/tinygltf.git
        GIT_TAG        release
        GIT_SHALLOW    TRUE
        SOURCE_SUBDIR  headers-only) # Fetch sources without adding tinygltf's targets.
    FetchContent_MakeAvailable(tinygltf)
    set(tinygltf_dir "${tinygltf_SOURCE_DIR}")
endif()

# stb_image: external/stb_image or STB_ROOT first.
find_path(GPU_DRIVEN_STB_DIR stb_image.h
    HINTS "${PROJECT_SOURCE_DIR}/external/stb_image" "${STB_ROOT}" "$ENV{STB_ROOT}"
    PATH_SUFFIXES include stb)
if(GPU_DRIVEN_STB_DIR)
    set(stb_dir "${GPU_DRIVEN_STB_DIR}")
else()
    message(STATUS "gpu_driven: stb_image not found, downloading it")
    FetchContent_Declare(stb_image
        GIT_REPOSITORY https://github.com/nothings/stb.git
        GIT_TAG        master
        GIT_SHALLOW    TRUE
        SOURCE_SUBDIR  headers-only)
    FetchContent_MakeAvailable(stb_image)
    set(stb_dir "${stb_image_SOURCE_DIR}")
endif()
message(STATUS "gpu_driven: tinyGLTF from ${tinygltf_dir}, stb_image from ${stb_dir}")

add_library(gpu_driven_tinygltf STATIC "${tinygltf_dir}/tiny_gltf_v3.c")
target_compile_features(gpu_driven_tinygltf PRIVATE c_std_11)
target_compile_definitions(gpu_driven_tinygltf PRIVATE TINYGLTF3_ENABLE_FS)
target_include_directories(gpu_driven_tinygltf SYSTEM PUBLIC "${tinygltf_dir}")

add_executable(gpu_driven main.cpp Scene.cpp)
target_compile_features(gpu_driven PRIVATE cxx_std_20)
target_link_libraries(gpu_driven PRIVATE RhiForge::rhi gpu_driven_tinygltf)
target_link_libraries(gpu_driven PRIVATE opengl32)
target_include_directories(gpu_driven SYSTEM PRIVATE "${stb_dir}")
rhiforge_copy_runtime(gpu_driven)

include("${PROJECT_SOURCE_DIR}/cmake/RhiShaders.cmake")
set(out "${PROJECT_BINARY_DIR}/bin/shaders")
rhi_add_shaders(gpu_driven mesh.slang OUTPUT_DIR "${out}")
rhi_add_shaders(gpu_driven mesh_d3d12.slang OUTPUT_DIR "${out}")
rhi_add_shaders(gpu_driven mesh_single_texture.slang OUTPUT_DIR "${out}")
rhi_add_shaders(gpu_driven cull.slang OUTPUT_DIR "${out}" COMPUTE computeMain)
