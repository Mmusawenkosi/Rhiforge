// SPDX-License-Identifier: Apache-2.0
#pragma once

// Vulkan Memory Allocator (GPUOpen, MIT, vendored at V3.3.0 under
// external/VulkanMemoryAllocator). Every buffer and image the Vulkan backend creates goes
// through ONE VmaAllocator per device instead of one vkAllocateMemory per resource:
// allocations are sub-allocated out of larger blocks, staging buffers come back persistently
// mapped, and vmaDestroyBuffer / vmaDestroyImage free the Vulkan object and its memory in one
// call (no more raii handle + DeviceMemory pairs that must be torn down in the right order).
//
// The implementation is compiled exactly once, in VmaUsage.cpp; everything else includes only
// this header. vulkan_raii.hpp must come first so VMA sees the C prototypes (vulkan.hpp pulls
// in vulkan_core.h); vk:: handles convert to the C types explicitly (static_cast<VkBuffer>).
#include <vulkan/vulkan_raii.hpp>

// VMA_DYNAMIC_VULKAN_FUNCTIONS=1 requires vkGetInstanceProcAddr + vkGetDeviceProcAddr in
// VmaAllocatorCreateInfo::pVulkanFunctions (set in VulkanContext::CreateVmaAllocator); every
// other non-1.0 entry point is fetched through them at create time.
#define VMA_STATIC_VULKAN_FUNCTIONS 0   // Android's API-26 stub libvulkan.so exports Vulkan 1.0 only — statically referencing the 1.1-core names (vkGetBufferMemoryRequirements2, vkBindBufferMemory2, ...) fails to LINK on the mobile build
#define VMA_DYNAMIC_VULKAN_FUNCTIONS 1  // fetched via vkGet*ProcAddress at runtime: core names on 1.1+ drivers, KHR-suffixed fallbacks (VK_KHR_dedicated_allocation / VK_KHR_bind_memory2) on 1.0 drivers

#include <vk_mem_alloc.h>
