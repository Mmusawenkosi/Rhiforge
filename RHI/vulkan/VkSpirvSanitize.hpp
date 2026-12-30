// SPDX-License-Identifier: Apache-2.0
#pragma once

// SPIR-V entry-point repair for merged two-stage modules (vertMain + fragMain in one blob).
// Compiler/version quirks it fixes before vkCreateShaderModule sees the module:
//
//   1. Incomplete interface lists. SPIR-V 1.4+ (what Vulkan 1.3 validates against) requires EVERY
//      module-scope variable an entry point's call graph references to be listed in that entry
//      point's OpEntryPoint interface — Input, Output, Uniform (UBOs), UniformConstant (textures
//      and samplers), all of them. Older slangc versions list only the Input/Output subset (their
//      Vulkan SDK's slangc omitted %baseColor/%baseSampler from fragMain: "Interface variable id X
//      is used by entry point Y, but is not listed as an interface"), and spirv-link drops the
//      linked gl_PerVertex. The repair rewrites each interface to exactly the referenced set.
//
//   2. Vertex outputs without a Location. The stage-linkage check matches FS Inputs against VS
//      Outputs BY LOCATION; an older slangc decorated the FS side but left the matching VS output
//      without (or with a different) Location, giving "fragment has a declared Input at location N
//      but the previous stage has no Output declared there" at vkCreateGraphicsPipelines. When an
//      FS input location has no VS output at that location and exactly one referenced VS output
//      has the same pointee type, the repair assigns the FS location to it (glslang/slang's own
//      layout rule; ambiguity is left alone rather than guessed).
//
// The Vulkan device runs this over every module before upload, so blobs from ANY compiler version
// load. scripts/check_spv_interfaces.py performs the same two repairs offline.

#include <cstdint>
#include <string>
#include <vector>

namespace rhi::Vk {
    // Repairs every OpEntryPoint interface list and the vertex-output Locations of `spirv` in
    // place. Returns true when the module was modified (the caller logs it once per shader).
    // Malformed binaries are left untouched (CreateShaderModule already rejects them by
    // size/magic before this runs).
    bool CompleteSpirvEntryInterfaces(std::vector<uint32_t>& spirv);

    // Locations of the user-defined Input variables the entry point named `entryName` lists in its
    // interface (BuiltIns such as gl_VertexIndex are skipped). Used to drop vertex attributes the
    // vertex shader never reads (VUID-less "Vertex attribute at location N not consumed" perf
    // warning). Returns false when the module can't be understood (no such entry point, an Input
    // without a plain Location such as a struct-typed one): the caller then keeps every attribute.
    bool SpirvEntryInputLocations(const std::vector<uint32_t>& spirv, const std::string& entryName,
                                  std::vector<uint32_t>& locations);
}
