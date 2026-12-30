# Capabilities: GPU compared with lavapipe

Written by `tools/compare_caps.py`. Only differences are listed.

| | GPU | lavapipe |
|---|---|---|
| Device | Intel(R) HD Graphics 620 | llvmpipe (LLVM 23.1.7, 256 bits) |
| API | Vulkan 1.3.215 | Vulkan 1.4.363 |
| Driver | 101.2145 (Intel Corporation Intel driver) | 26.3.2 (llvmpipe Mesa 26.3.2 (git-fe31263565) (LLVM 23.1.7)) |
| Type | IntegratedGpu | Cpu |
| Features | 127/163 supported, 2 enabled by the engine | 136/163 supported, 4 enabled by the engine |
| Extensions | 109 supported | 178 supported |

## Device (2 differences)

| Name | GPU | lavapipe |
|---|---|---|
| vendorID / deviceID | 32902 / 22806 | 65541 / 0 |
| subgroupSize | 32 | 8 |

## Limits (9 differences)

| Name | GPU | lavapipe |
|---|---|---|
| maxImageDimension3D | 2048 | 4096 |
| maxImageDimensionCube | 16384 | 32768 |
| maxBoundDescriptorSets | 32 | 8 |
| maxUniformBufferRange | 134217724 | 65536 |
| maxStorageBufferRange | 1073741820 | 134217728 |
| minUniformBufferOffsetAlignment | 64 | 16 |
| maxComputeWorkGroupCount | 65536 x 65536 x 65536 | 65535 x 65535 x 65535 |
| maxComputeWorkGroupSize | 1024 x 1024 x 64 | 1024 x 1024 x 1024 |
| timestampPeriod (ns) | 83.333 | 1 |

## Memory (2 differences)

| Name | GPU | lavapipe |
|---|---|---|
| heap 0 | 4033 MiB  (device local) | 8067 MiB  (device local) |
| memory types | 3 | 1 |

## Queue families (1 differences)

| Name | GPU | lavapipe |
|---|---|---|
| family 0 | { Graphics \| Compute \| Transfer \| SparseBinding } x1  (can present)  <- used | { Graphics \| Compute \| Transfer } x2  (can present)  <- used |

## Surface (2 differences)

| Name | GPU | lavapipe |
|---|---|---|
| formats | 4 | 3 |
| image count (min / max) | 2 / 64 | 1 / unlimited |

## Vulkan 1.0 core features (16 differences)

| Name | GPU | lavapipe |
|---|---|---|
| depthBounds | no | yes |
| textureCompressionETC2 | yes | no |
| textureCompressionASTC_LDR | yes | no |
| shaderStorageImageReadWithoutFormat | no | yes |
| shaderResourceResidency | yes | no |
| shaderResourceMinLod | no | yes |
| sparseBinding | yes | no |
| sparseResidencyBuffer | yes | no |
| sparseResidencyImage2D | yes | no |
| sparseResidencyImage3D | yes | no |
| sparseResidency2Samples | yes | no |
| sparseResidency4Samples | yes | no |
| sparseResidency8Samples | yes | no |
| sparseResidency16Samples | yes | no |
| sparseResidencyAliased | yes | no |
| inheritedQueries | yes | no |

## Vulkan 1.1 features (2 differences)

| Name | GPU | lavapipe |
|---|---|---|
| storageInputOutput16 | yes | no |
| samplerYcbcrConversion | no | yes |

## Vulkan 1.2 features (5 differences)

| Name | GPU | lavapipe |
|---|---|---|
| shaderBufferInt64Atomics | no | yes |
| shaderSharedInt64Atomics | no | yes |
| shaderInputAttachmentArrayNonUniformIndexing | no | yes |
| bufferDeviceAddressCaptureReplay | yes | no |
| bufferDeviceAddressMultiDevice | yes | no |

## Vulkan 1.4 features (21 differences)

| Name | GPU | lavapipe |
|---|---|---|
| globalPriorityQuery | no | yes |
| shaderSubgroupRotate | no | yes |
| shaderSubgroupRotateClustered | no | yes |
| shaderFloatControls2 | no | yes |
| shaderExpectAssume | no | yes |
| rectangularLines | no | yes |
| bresenhamLines | no | yes |
| smoothLines | no | yes |
| stippledRectangularLines | no | yes |
| stippledBresenhamLines | no | yes |
| stippledSmoothLines | no | yes |
| vertexAttributeInstanceRateDivisor | no | yes |
| vertexAttributeInstanceRateZeroDivisor | no | yes |
| indexTypeUint8 | no | yes |
| dynamicRenderingLocalRead | no | yes |
| maintenance5 | no | yes |
| maintenance6 | no | yes |
| pipelineProtectedAccess | no | yes |
| pipelineRobustness | no | yes |
| hostImageCopy | no | yes |
| pushDescriptor | no | yes |

## Framebuffer sample counts (2 differences)

| Name | GPU | lavapipe |
|---|---|---|
| 2x | yes | no |
| 16x | yes | no |

## Present modes (1 differences)

| Name | GPU | lavapipe |
|---|---|---|
| IMMEDIATE (no vsync, may tear) | yes | no |

## Notable extensions (13 differences)

| Name | GPU | lavapipe |
|---|---|---|
| VK_KHR_dynamic_rendering_local_read | no | yes |
| VK_KHR_maintenance5 | no | yes |
| VK_KHR_acceleration_structure | no | yes |
| VK_KHR_ray_tracing_pipeline | no | yes |
| VK_KHR_ray_query | no | yes |
| VK_KHR_deferred_host_operations | no | yes |
| VK_EXT_mesh_shader | no | yes |
| VK_EXT_descriptor_buffer | no | yes |
| VK_EXT_shader_object | no | yes |
| VK_EXT_extended_dynamic_state3 | no | yes |
| VK_EXT_memory_priority | yes | no |
| VK_EXT_swapchain_maintenance1 | no | yes |
| VK_EXT_mutable_descriptor_type | no | yes |

## Other supported extensions (82 differences)

| Name | GPU | lavapipe |
|---|---|---|
| VK_EXT_buffer_device_address | yes | - |
| VK_EXT_conservative_rasterization | yes | - |
| VK_EXT_full_screen_exclusive | yes | - |
| VK_INTEL_performance_query | yes | - |
| VK_KHR_external_fence_win32 | yes | - |
| VK_KHR_external_memory_win32 | yes | - |
| VK_KHR_external_semaphore_win32 | yes | - |
| VK_KHR_performance_query | yes | - |
| VK_KHR_pipeline_executable_properties | yes | - |
| VK_KHR_shader_subgroup_uniform_control_flow | yes | - |
| VK_KHR_win32_keyed_mutex | yes | - |
| VK_NV_device_diagnostic_checkpoints | yes | - |
| VK_AMDX_shader_enqueue | - | yes |
| VK_ARM_rasterization_order_attachment_access | - | yes |
| VK_EXT_attachment_feedback_loop_dynamic_state | - | yes |
| VK_EXT_attachment_feedback_loop_layout | - | yes |
| VK_EXT_blend_operation_advanced | - | yes |
| VK_EXT_border_color_swizzle | - | yes |
| VK_EXT_cooperative_matrix_maintenance1 | - | yes |
| VK_EXT_debug_marker | - | yes |
| VK_EXT_depth_bias_control | - | yes |
| VK_EXT_depth_range_unrestricted | - | yes |
| VK_EXT_descriptor_heap | - | yes |
| VK_EXT_device_generated_commands | - | yes |
| VK_EXT_dynamic_rendering_unused_attachments | - | yes |
| VK_EXT_graphics_pipeline_library | - | yes |
| VK_EXT_host_image_copy | - | yes |
| VK_EXT_image_sliced_view_of_3d | - | yes |
| VK_EXT_image_view_min_lod | - | yes |
| VK_EXT_legacy_vertex_attributes | - | yes |
| VK_EXT_load_store_op_none | - | yes |
| VK_EXT_multisampled_render_to_single_sampled | - | yes |
| VK_EXT_multisampled_render_to_swapchain | - | yes |
| VK_EXT_nested_command_buffer | - | yes |
| VK_EXT_non_seamless_cube_map | - | yes |
| VK_EXT_pipeline_library_group_handles | - | yes |
| VK_EXT_pipeline_protected_access | - | yes |
| VK_EXT_pipeline_robustness | - | yes |
| VK_EXT_primitive_restart_index | - | yes |
| VK_EXT_primitives_generated_query | - | yes |
| VK_EXT_queue_family_foreign | - | yes |
| VK_EXT_rasterization_order_attachment_access | - | yes |
| VK_EXT_shader_image_atomic_int64 | - | yes |
| VK_EXT_shader_replicated_composites | - | yes |
| VK_EXT_tooling_info | - | yes |
| VK_EXT_ycbcr_image_arrays | - | yes |
| VK_EXT_zero_initialize_device_memory | - | yes |
| VK_GOOGLE_decorate_string | - | yes |
| VK_GOOGLE_hlsl_functionality1 | - | yes |
| VK_GOOGLE_user_type | - | yes |
| VK_KHR_compute_shader_derivatives | - | yes |
| VK_KHR_cooperative_matrix | - | yes |
| VK_KHR_copy_memory_indirect | - | yes |
| VK_KHR_device_address_commands | - | yes |
| VK_KHR_incremental_present | - | yes |
| VK_KHR_index_type_uint8 | - | yes |
| VK_KHR_line_rasterization | - | yes |
| VK_KHR_load_store_op_none | - | yes |
| VK_KHR_maintenance10 | - | yes |
| VK_KHR_maintenance11 | - | yes |
| VK_KHR_maintenance6 | - | yes |
| VK_KHR_maintenance7 | - | yes |
| VK_KHR_maintenance8 | - | yes |
| VK_KHR_maintenance9 | - | yes |
| VK_KHR_map_memory2 | - | yes |
| VK_KHR_pipeline_library | - | yes |
| VK_KHR_ray_tracing_maintenance1 | - | yes |
| VK_KHR_ray_tracing_position_fetch | - | yes |
| VK_KHR_robustness2 | - | yes |
| VK_KHR_sampler_ycbcr_conversion | - | yes |
| VK_KHR_shader_atomic_int64 | - | yes |
| VK_KHR_shader_expect_assume | - | yes |
| VK_KHR_shader_float_controls2 | - | yes |
| VK_KHR_shader_maximal_reconvergence | - | yes |
| VK_KHR_shader_quad_control | - | yes |
| VK_KHR_shader_relaxed_extended_instruction | - | yes |
| VK_KHR_shader_subgroup_rotate | - | yes |
| VK_KHR_shader_untyped_pointers | - | yes |
| VK_KHR_swapchain_maintenance1 | - | yes |
| VK_KHR_unified_image_layouts | - | yes |
| VK_KHR_vertex_attribute_divisor | - | yes |
| VK_NV_cooperative_matrix2 | - | yes |

## DeviceCaps (10 differences)

| Name | GPU | lavapipe |
|---|---|---|
| minUniformOffsetAlignment | 64 | 16 |
| msaaMask | 15 | 13 |
| textureCompressionASTC | 1 | 0 |
| pipelineLibraries | 0 | 1 |
| storageInputOutput16 | 1 | 0 |
| maxBindlessResources | 1048576 | 1015808 |
| rayTracing | 0 | 1 |
| meshShaders | 0 | 1 |
| sparseResidency | 1 | 0 |
| apiVersion | 1.3 | 1.4 |
