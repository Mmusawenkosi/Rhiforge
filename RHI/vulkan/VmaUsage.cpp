// SPDX-License-Identifier: Apache-2.0
// Single definition of the Vulkan Memory Allocator implementation (see VmaUsage.hpp).
// Kept free of the RHI warnings policy (-Werror): the vendored third-party header compiles
// with plain warnings, like the rest of external/.
#include "RHI/vulkan/VmaUsage.hpp"

#define VMA_IMPLEMENTATION
#include <vk_mem_alloc.h>
