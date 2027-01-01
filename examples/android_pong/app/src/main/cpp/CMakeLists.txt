# libmain.so: the game. SDL3 is built from RHIFORGE_SDL3_DIR as the shared library SDLActivity loads.
set(RHIFORGE_SDL3_DIR "${PROJECT_SOURCE_DIR}/external/SDL3" CACHE PATH "SDL3 source checkout")
set(SDL_SHARED ON  CACHE BOOL "" FORCE)
set(SDL_STATIC OFF CACHE BOOL "" FORCE)
set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
add_subdirectory("${RHIFORGE_SDL3_DIR}" external-sdl3)

add_library(main SHARED main.cpp)
target_compile_features(main PRIVATE cxx_std_20)
target_link_libraries(main PRIVATE RhiForge::rhi SDL3::SDL3 log)
target_link_options(main PRIVATE -Wl,-z,max-page-size=16384)        # 16 KB page devices
target_link_options(SDL3-shared PRIVATE -Wl,-z,max-page-size=16384)
target_include_directories(main PRIVATE "${PROJECT_SOURCE_DIR}/examples/common")
include("${PROJECT_SOURCE_DIR}/cmake/RhiSlangShaders.cmake")
rhiforge_slang_shader(main PongShaderPack "${CMAKE_CURRENT_SOURCE_DIR}/pong.slang" vertexMain fragmentMain)
