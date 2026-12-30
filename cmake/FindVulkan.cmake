# SPDX-License-Identifier: Apache-2.0
# Rhiforge's FindVulkan: the standard search first (the Windows SDK's FindVulkan behaviour), then
# the runtime-only fallback — a system with libvulkan.so.1 but no libvulkan-dev package — and the
# package's own external/Vulkan-Headers copy for the headers. Replaces CMake's builtin module
# through CMAKE_MODULE_PATH (set by Rhiforge/CMakeLists.txt); also usable directly from
# Rhiforge/RHI when configured standalone.

find_path(VULKAN_INCLUDE_DIR vulkan/vulkan.h
    HINTS
        "${CMAKE_CURRENT_LIST_DIR}/../external/Vulkan-Headers/include"
        "${CMAKE_CURRENT_LIST_DIR}/../../external/Vulkan-Headers/include")

find_library(VULKAN_LIBRARY NAMES vulkan)

# The versioned loader symlink: libvulkan.so.1 is present on many runtime boxes without the
# -dev package (which is what creates the unversioned .so find_library needs).
if(NOT VULKAN_LIBRARY)
    find_file(VULKAN_LIBRARY
        NAMES libvulkan.so.1
        HINTS /lib/x86_64-linux-gnu /usr/lib/x86_64-linux-gnu /usr/lib64)
endif()

include(FindPackageHandleStandardArgs)
find_package_handle_standard_args(Vulkan REQUIRED_VARS VULKAN_LIBRARY VULKAN_INCLUDE_DIR)

if(Vulkan_FOUND AND NOT TARGET Vulkan::Vulkan)
    add_library(Vulkan::Vulkan UNKNOWN IMPORTED)
    set_target_properties(Vulkan::Vulkan PROPERTIES
        IMPORTED_LOCATION "${VULKAN_LIBRARY}"
        INTERFACE_INCLUDE_DIRECTORIES "${VULKAN_INCLUDE_DIR}")
endif()
mark_as_advanced(VULKAN_INCLUDE_DIR VULKAN_LIBRARY)
