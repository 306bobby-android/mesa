# Vulkan 1.4 on FreePVR and the stock driver

Pixel 10 Pro (PowerVR DXT-48-1536), 2027-01-02. Ours is the `additional-shaders` branch, stock is DDK 25.3@6908880, both read from the phone.

| | FreePVR | Stock |
| --- | --- | --- |
| Vulkan version | 1.4.368 | 1.4.317 |
| Device extensions | 166 | 148 |
| Extensions only this one has | 18 | 0 |

**FreePVR is not officially conformant.** That takes a complete run of the Khronos test suite, and we only ran samples. In the tables, "Tests" shows our latest result of each case that ran:
- **N pass**: that many cases passed and none is open. This is as close to "conforms" as we can say today.
- **N to rerun**: the last run of those cases failed. They need RAW10 or RAW12 camera buffers, which we do not support yet, or interlock with MSAA. See [KNOWN-ISSUES.md](KNOWN-ISSUES.md).
- **no result**: no case that names it has passed or failed yet. **-**: no test name to match it with, so it isn't checked here.
- Cases are matched by name, so one case can count for several rows. The results come from many builds, not all from the current one.

## Missing extensions
None. Everything stock has is there.

`VK_IMG_relaxed_line_rasterization` has no cases in the suite.

## Extensions that became core in 1.1
The extension name being listed is separate from the core version, which both drivers report.

| Extension | FreePVR | Stock | Tests (FreePVR) |
| --- | --- | --- | --- |
| `VK_KHR_16bit_storage` | yes | yes | 2,171 pass |
| `VK_KHR_bind_memory2` | yes | yes | 58 pass |
| `VK_KHR_dedicated_allocation` | yes | yes | 30,426 pass |
| `VK_KHR_descriptor_update_template` | yes | yes | 22,395 pass |
| `VK_KHR_device_group` | yes | yes | 13 pass |
| `VK_KHR_external_fence` | yes | yes | 7 pass |
| `VK_KHR_external_memory` | yes | yes | 146 pass, 4 to rerun |
| `VK_KHR_external_semaphore` | yes | yes | 9 pass |
| `VK_KHR_get_memory_requirements2` | yes | yes | 31 pass |
| `VK_KHR_maintenance1` | yes | yes | 12 pass |
| `VK_KHR_maintenance2` | yes | yes | - |
| `VK_KHR_maintenance3` | yes | yes | 178 pass |
| `VK_KHR_multiview` | yes | yes | 811 pass |
| `VK_KHR_relaxed_block_layout` | yes | yes | - |
| `VK_KHR_sampler_ycbcr_conversion` | yes | yes | 4,529 pass |
| `VK_KHR_shader_draw_parameters` | yes | yes | 53 pass |
| `VK_KHR_storage_buffer_storage_class` | yes | yes | - |
| `VK_KHR_variable_pointers` | yes | yes | 1,455 pass |

## Extensions that became core in 1.2
The extension name being listed is separate from the core version, which both drivers report.

| Extension | FreePVR | Stock | Tests (FreePVR) |
| --- | --- | --- | --- |
| `VK_EXT_descriptor_indexing` | yes | yes | 362 pass |
| `VK_EXT_host_query_reset` | yes | yes | 5,144 pass |
| `VK_EXT_sampler_filter_minmax` | **no** | **no** | not supported |
| `VK_EXT_scalar_block_layout` | yes | yes | 10,927 pass |
| `VK_EXT_separate_stencil_usage` | yes | yes | 365 pass |
| `VK_EXT_shader_viewport_index_layer` | yes | **no** | 252 pass |
| `VK_KHR_8bit_storage` | yes | yes | 386 pass |
| `VK_KHR_buffer_device_address` | yes | yes | 1,677 pass |
| `VK_KHR_create_renderpass2` | yes | yes | 15,584 pass |
| `VK_KHR_depth_stencil_resolve` | yes | yes | 6,504 pass |
| `VK_KHR_draw_indirect_count` | yes | yes | 441 pass |
| `VK_KHR_driver_properties` | yes | yes | - |
| `VK_KHR_image_format_list` | yes | yes | - |
| `VK_KHR_imageless_framebuffer` | yes | yes | 10 pass |
| `VK_KHR_sampler_mirror_clamp_to_edge` | yes | yes | 3,404 pass |
| `VK_KHR_separate_depth_stencil_layouts` | yes | yes | - |
| `VK_KHR_shader_atomic_int64` | yes | yes | - |
| `VK_KHR_shader_float16_int8` | yes | yes | 5,176 pass |
| `VK_KHR_shader_float_controls` | yes | yes | 2,569 pass |
| `VK_KHR_shader_subgroup_extended_types` | yes | yes | 6,876 pass |
| `VK_KHR_spirv_1_4` | yes | yes | 175 pass |
| `VK_KHR_timeline_semaphore` | yes | yes | 6,227 pass |
| `VK_KHR_uniform_buffer_standard_layout` | yes | yes | 3,915 pass |
| `VK_KHR_vulkan_memory_model` | yes | yes | 2,652 pass |

## Extensions that became core in 1.3
The extension name being listed is separate from the core version, which both drivers report.

| Extension | FreePVR | Stock | Tests (FreePVR) |
| --- | --- | --- | --- |
| `VK_EXT_4444_formats` | yes | yes | 3,450 pass |
| `VK_EXT_extended_dynamic_state` | yes | yes | 3,947 pass |
| `VK_EXT_extended_dynamic_state2` | yes | yes | - |
| `VK_EXT_image_robustness` | yes | yes | 2,715 pass |
| `VK_EXT_inline_uniform_block` | yes | yes | 69 pass |
| `VK_EXT_pipeline_creation_cache_control` | yes | yes | 20 pass |
| `VK_EXT_pipeline_creation_feedback` | yes | yes | 56 pass |
| `VK_EXT_private_data` | yes | yes | 42 pass |
| `VK_EXT_shader_demote_to_helper_invocation` | yes | yes | 54 pass |
| `VK_EXT_subgroup_size_control` | yes | yes | 1,089 pass |
| `VK_EXT_texel_buffer_alignment` | yes | yes | - |
| `VK_EXT_texture_compression_astc_hdr` | yes | yes | 1,429 pass |
| `VK_EXT_tooling_info` | yes | yes | - |
| `VK_EXT_ycbcr_2plane_444_formats` | **no** | **no** | not supported |
| `VK_KHR_copy_commands2` | yes | yes | 5,775 pass |
| `VK_KHR_dynamic_rendering` | yes | yes | 21,792 pass, 70 to rerun |
| `VK_KHR_format_feature_flags2` | yes | yes | 72 pass |
| `VK_KHR_maintenance4` | yes | yes | 3 pass |
| `VK_KHR_shader_integer_dot_product` | yes | yes | 812 pass |
| `VK_KHR_shader_non_semantic_info` | yes | yes | - |
| `VK_KHR_shader_terminate_invocation` | yes | yes | 22 pass |
| `VK_KHR_synchronization2` | yes | yes | 12,085 pass |
| `VK_KHR_zero_initialize_workgroup_memory` | yes | yes | 633 pass |

## Extensions that became core in 1.4
The extension name being listed is separate from the core version, which both drivers report.

| Extension | FreePVR | Stock | Tests (FreePVR) |
| --- | --- | --- | --- |
| `VK_EXT_host_image_copy` | yes | yes | 9,821 pass |
| `VK_EXT_pipeline_protected_access` | yes | yes | 18,243 pass |
| `VK_EXT_pipeline_robustness` | yes | yes | 425 pass |
| `VK_KHR_dynamic_rendering_local_read` | yes | yes | 138 pass |
| `VK_KHR_global_priority` | yes | yes | 24 pass |
| `VK_KHR_index_type_uint8` | yes | yes | 216 pass |
| `VK_KHR_line_rasterization` | yes | yes | 117 pass |
| `VK_KHR_load_store_op_none` | yes | yes | 126 pass |
| `VK_KHR_maintenance5` | yes | yes | 89 pass |
| `VK_KHR_maintenance6` | yes | yes | 199 pass |
| `VK_KHR_map_memory2` | yes | yes | 1,324 pass |
| `VK_KHR_push_descriptor` | yes | yes | 195 pass |
| `VK_KHR_shader_expect_assume` | yes | yes | 64 pass |
| `VK_KHR_shader_float_controls2` | yes | yes | 3,968 pass |
| `VK_KHR_shader_subgroup_rotate` | yes | yes | 434 pass |
| `VK_KHR_vertex_attribute_divisor` | yes | yes | 2,723 pass |

## Core feature bits
Both read from the drivers.

We have every feature stock has.

Only we have: `textureCompressionBC`, `pipelineStatisticsQuery`, `shaderResourceResidency`, `shaderResourceMinLod`, `sparseResidencyAliased`, `inheritedQueries`, `shaderOutputViewportIndex`.

### 1.0: 51 of 55

| Feature | FreePVR | Stock |
| --- | --- | --- |
| `robustBufferAccess` | yes | yes |
| `fullDrawIndexUint32` | yes | yes |
| `imageCubeArray` | yes | yes |
| `independentBlend` | yes | yes |
| `geometryShader` | yes | yes |
| `tessellationShader` | yes | yes |
| `sampleRateShading` | yes | yes |
| `dualSrcBlend` | yes | yes |
| `logicOp` | yes | yes |
| `multiDrawIndirect` | yes | yes |
| `drawIndirectFirstInstance` | yes | yes |
| `depthClamp` | yes | yes |
| `depthBiasClamp` | yes | yes |
| `fillModeNonSolid` | yes | yes |
| `depthBounds` | **no** | **no** |
| `wideLines` | yes | yes |
| `largePoints` | yes | yes |
| `alphaToOne` | yes | yes |
| `multiViewport` | yes | yes |
| `samplerAnisotropy` | yes | yes |
| `textureCompressionETC2` | yes | yes |
| `textureCompressionASTC_LDR` | yes | yes |
| `textureCompressionBC` | yes | **no** |
| `occlusionQueryPrecise` | yes | yes |
| `pipelineStatisticsQuery` | yes | **no** |
| `vertexPipelineStoresAndAtomics` | yes | yes |
| `fragmentStoresAndAtomics` | yes | yes |
| `shaderTessellationAndGeometryPointSize` | yes | yes |
| `shaderImageGatherExtended` | yes | yes |
| `shaderStorageImageExtendedFormats` | yes | yes |
| `shaderStorageImageMultisample` | yes | yes |
| `shaderStorageImageReadWithoutFormat` | yes | yes |
| `shaderStorageImageWriteWithoutFormat` | yes | yes |
| `shaderUniformBufferArrayDynamicIndexing` | yes | yes |
| `shaderSampledImageArrayDynamicIndexing` | yes | yes |
| `shaderStorageBufferArrayDynamicIndexing` | yes | yes |
| `shaderStorageImageArrayDynamicIndexing` | yes | yes |
| `shaderClipDistance` | yes | yes |
| `shaderCullDistance` | yes | yes |
| `shaderFloat64` | **no** | **no** |
| `shaderInt64` | yes | yes |
| `shaderInt16` | yes | yes |
| `shaderResourceResidency` | yes | **no** |
| `shaderResourceMinLod` | yes | **no** |
| `sparseBinding` | yes | yes |
| `sparseResidencyBuffer` | yes | yes |
| `sparseResidencyImage2D` | yes | yes |
| `sparseResidencyImage3D` | yes | yes |
| `sparseResidency2Samples` | yes | yes |
| `sparseResidency4Samples` | yes | yes |
| `sparseResidency8Samples` | yes | yes |
| `sparseResidency16Samples` | **no** | **no** |
| `sparseResidencyAliased` | yes | **no** |
| `variableMultisampleRate` | **no** | **no** |
| `inheritedQueries` | yes | **no** |

### 1.1: 12 of 12

| Feature | FreePVR | Stock |
| --- | --- | --- |
| `storageBuffer16BitAccess` | yes | yes |
| `uniformAndStorageBuffer16BitAccess` | yes | yes |
| `storagePushConstant16` | yes | yes |
| `storageInputOutput16` | yes | yes |
| `multiview` | yes | yes |
| `multiviewGeometryShader` | yes | yes |
| `multiviewTessellationShader` | yes | yes |
| `variablePointersStorageBuffer` | yes | yes |
| `variablePointers` | yes | yes |
| `protectedMemory` | yes | yes |
| `samplerYcbcrConversion` | yes | yes |
| `shaderDrawParameters` | yes | yes |

### 1.2: 45 of 47

| Feature | FreePVR | Stock |
| --- | --- | --- |
| `samplerMirrorClampToEdge` | yes | yes |
| `drawIndirectCount` | yes | yes |
| `storageBuffer8BitAccess` | yes | yes |
| `uniformAndStorageBuffer8BitAccess` | yes | yes |
| `storagePushConstant8` | yes | yes |
| `shaderBufferInt64Atomics` | yes | yes |
| `shaderSharedInt64Atomics` | yes | yes |
| `shaderFloat16` | yes | yes |
| `shaderInt8` | yes | yes |
| `descriptorIndexing` | yes | yes |
| `shaderInputAttachmentArrayDynamicIndexing` | yes | yes |
| `shaderUniformTexelBufferArrayDynamicIndexing` | yes | yes |
| `shaderStorageTexelBufferArrayDynamicIndexing` | yes | yes |
| `shaderUniformBufferArrayNonUniformIndexing` | yes | yes |
| `shaderSampledImageArrayNonUniformIndexing` | yes | yes |
| `shaderStorageBufferArrayNonUniformIndexing` | yes | yes |
| `shaderStorageImageArrayNonUniformIndexing` | yes | yes |
| `shaderInputAttachmentArrayNonUniformIndexing` | yes | yes |
| `shaderUniformTexelBufferArrayNonUniformIndexing` | yes | yes |
| `shaderStorageTexelBufferArrayNonUniformIndexing` | yes | yes |
| `descriptorBindingUniformBufferUpdateAfterBind` | yes | yes |
| `descriptorBindingSampledImageUpdateAfterBind` | yes | yes |
| `descriptorBindingStorageImageUpdateAfterBind` | yes | yes |
| `descriptorBindingStorageBufferUpdateAfterBind` | yes | yes |
| `descriptorBindingUniformTexelBufferUpdateAfterBind` | yes | yes |
| `descriptorBindingStorageTexelBufferUpdateAfterBind` | yes | yes |
| `descriptorBindingUpdateUnusedWhilePending` | yes | yes |
| `descriptorBindingPartiallyBound` | yes | yes |
| `descriptorBindingVariableDescriptorCount` | yes | yes |
| `runtimeDescriptorArray` | yes | yes |
| `samplerFilterMinmax` | **no** | **no** |
| `scalarBlockLayout` | yes | yes |
| `imagelessFramebuffer` | yes | yes |
| `uniformBufferStandardLayout` | yes | yes |
| `shaderSubgroupExtendedTypes` | yes | yes |
| `separateDepthStencilLayouts` | yes | yes |
| `hostQueryReset` | yes | yes |
| `timelineSemaphore` | yes | yes |
| `bufferDeviceAddress` | yes | yes |
| `bufferDeviceAddressCaptureReplay` | yes | yes |
| `bufferDeviceAddressMultiDevice` | **no** | **no** |
| `vulkanMemoryModel` | yes | yes |
| `vulkanMemoryModelDeviceScope` | yes | yes |
| `vulkanMemoryModelAvailabilityVisibilityChains` | yes | yes |
| `shaderOutputViewportIndex` | yes | **no** |
| `shaderOutputLayer` | yes | yes |
| `subgroupBroadcastDynamicId` | yes | yes |

### 1.3: 15 of 15

| Feature | FreePVR | Stock |
| --- | --- | --- |
| `robustImageAccess` | yes | yes |
| `inlineUniformBlock` | yes | yes |
| `descriptorBindingInlineUniformBlockUpdateAfterBind` | yes | yes |
| `pipelineCreationCacheControl` | yes | yes |
| `privateData` | yes | yes |
| `shaderDemoteToHelperInvocation` | yes | yes |
| `shaderTerminateInvocation` | yes | yes |
| `subgroupSizeControl` | yes | yes |
| `computeFullSubgroups` | yes | yes |
| `synchronization2` | yes | yes |
| `textureCompressionASTC_HDR` | yes | yes |
| `shaderZeroInitializeWorkgroupMemory` | yes | yes |
| `dynamicRendering` | yes | yes |
| `shaderIntegerDotProduct` | yes | yes |
| `maintenance4` | yes | yes |

### 1.4: 17 of 21

| Feature | FreePVR | Stock |
| --- | --- | --- |
| `globalPriorityQuery` | yes | yes |
| `shaderSubgroupRotate` | yes | yes |
| `shaderSubgroupRotateClustered` | yes | yes |
| `shaderFloatControls2` | yes | yes |
| `shaderExpectAssume` | yes | yes |
| `rectangularLines` | yes | yes |
| `bresenhamLines` | yes | yes |
| `smoothLines` | **no** | **no** |
| `stippledRectangularLines` | **no** | **no** |
| `stippledBresenhamLines` | **no** | **no** |
| `stippledSmoothLines` | **no** | **no** |
| `vertexAttributeInstanceRateDivisor` | yes | yes |
| `vertexAttributeInstanceRateZeroDivisor` | yes | yes |
| `indexTypeUint8` | yes | yes |
| `dynamicRenderingLocalRead` | yes | yes |
| `maintenance5` | yes | yes |
| `maintenance6` | yes | yes |
| `pipelineProtectedAccess` | yes | yes |
| `pipelineRobustness` | yes | yes |
| `hostImageCopy` | yes | yes |
| `pushDescriptor` | yes | yes |

## Other extensions
Not part of 1.4.

| Extension | FreePVR | Stock | Tests (FreePVR) |
| --- | --- | --- | --- |
| `VK_ANDROID_external_format_resolve` | yes | yes | - |
| `VK_ANDROID_external_memory_android_hardware_buffer` | yes | yes | - |
| `VK_ANDROID_native_buffer` | yes | yes | - |
| `VK_EXT_attachment_feedback_loop_dynamic_state` | yes | yes | - |
| `VK_EXT_attachment_feedback_loop_layout` | yes | yes | - |
| `VK_EXT_blend_operation_advanced` | yes | yes | 4,942 pass |
| `VK_EXT_border_color_swizzle` | yes | yes | 22,800 pass |
| `VK_EXT_buffer_device_address` | yes | yes | - |
| `VK_EXT_calibrated_timestamps` | yes | yes | - |
| `VK_EXT_color_write_enable` | yes | yes | 1,159 pass |
| `VK_EXT_conditional_rendering` | yes | yes | 416 pass |
| `VK_EXT_conservative_rasterization` | yes | **no** | 108 pass |
| `VK_EXT_custom_border_color` | yes | yes | 2,420 pass |
| `VK_EXT_debug_marker` | yes | yes | - |
| `VK_EXT_depth_clamp_zero_one` | yes | yes | - |
| `VK_EXT_depth_clip_control` | yes | yes | - |
| `VK_EXT_depth_clip_enable` | yes | yes | - |
| `VK_EXT_descriptor_buffer` | yes | yes | - |
| `VK_EXT_device_address_binding_report` | yes | yes | - |
| `VK_EXT_device_memory_report` | yes | yes | - |
| `VK_EXT_dynamic_rendering_unused_attachments` | yes | **no** | - |
| `VK_EXT_extended_dynamic_state3` | yes | yes | - |
| `VK_EXT_external_memory_acquire_unmodified` | yes | yes | - |
| `VK_EXT_external_memory_dma_buf` | yes | yes | - |
| `VK_EXT_fragment_shader_interlock` | yes | **no** | 320 pass, 64 to rerun |
| `VK_EXT_frame_boundary` | yes | yes | - |
| `VK_EXT_global_priority` | yes | yes | - |
| `VK_EXT_global_priority_query` | yes | yes | - |
| `VK_EXT_graphics_pipeline_library` | yes | yes | 94,374 pass |
| `VK_EXT_image_2d_view_of_3d` | yes | yes | - |
| `VK_EXT_image_compression_control` | yes | yes | - |
| `VK_EXT_image_drm_format_modifier` | yes | yes | 209 pass |
| `VK_EXT_image_sliced_view_of_3d` | yes | **no** | - |
| `VK_EXT_index_type_uint8` | yes | yes | - |
| `VK_EXT_legacy_dithering` | yes | yes | - |
| `VK_EXT_line_rasterization` | yes | yes | - |
| `VK_EXT_load_store_op_none` | yes | yes | - |
| `VK_EXT_map_memory_placed` | yes | **no** | - |
| `VK_EXT_memory_priority` | yes | **no** | - |
| `VK_EXT_multi_draw` | yes | **no** | 6,946 pass |
| `VK_EXT_multisampled_render_to_single_sampled` | yes | yes | - |
| `VK_EXT_mutable_descriptor_type` | yes | **no** | 6,175 pass |
| `VK_EXT_non_seamless_cube_map` | yes | yes | 913 pass |
| `VK_EXT_pageable_device_local_memory` | yes | **no** | - |
| `VK_EXT_physical_device_drm` | yes | yes | - |
| `VK_EXT_primitive_topology_list_restart` | yes | yes | - |
| `VK_EXT_primitives_generated_query` | yes | yes | 51,333 pass |
| `VK_EXT_provoking_vertex` | yes | yes | 41 pass |
| `VK_EXT_queue_family_foreign` | yes | yes | - |
| `VK_EXT_robustness2` | yes | yes | 21,451 pass |
| `VK_EXT_shader_atomic_float` | yes | **no** | - |
| `VK_EXT_shader_image_atomic_int64` | yes | yes | - |
| `VK_EXT_shader_module_identifier` | yes | **no** | 1,176 pass |
| `VK_EXT_shader_replicated_composites` | yes | yes | - |
| `VK_EXT_shader_subgroup_vote` | yes | yes | - |
| `VK_EXT_shader_tile_image` | yes | yes | - |
| `VK_EXT_subpass_merge_feedback` | yes | yes | - |
| `VK_EXT_transform_feedback` | yes | yes | 3,691 pass |
| `VK_EXT_vertex_attribute_divisor` | yes | yes | - |
| `VK_EXT_vertex_input_dynamic_state` | yes | yes | 12 pass |
| `VK_EXT_zero_initialize_device_memory` | yes | **no** | 253 pass |
| `VK_IMG_filter_linear_2d` | yes | **no** | - |
| `VK_IMG_relaxed_line_rasterization` | yes | yes | - |
| `VK_KHR_calibrated_timestamps` | yes | yes | - |
| `VK_KHR_compute_shader_derivatives` | yes | yes | - |
| `VK_KHR_cooperative_matrix` | yes | yes | - |
| `VK_KHR_depth_clamp_zero_one` | yes | yes | - |
| `VK_KHR_external_fence_fd` | yes | yes | - |
| `VK_KHR_external_memory_fd` | yes | yes | - |
| `VK_KHR_external_semaphore_fd` | yes | yes | - |
| `VK_KHR_fragment_shading_rate` | yes | yes | - |
| `VK_KHR_maintenance7` | yes | yes | 5 pass |
| `VK_KHR_maintenance8` | yes | yes | - |
| `VK_KHR_maintenance9` | yes | yes | - |
| `VK_KHR_pipeline_binary` | yes | yes | - |
| `VK_KHR_pipeline_executable_properties` | yes | **no** | - |
| `VK_KHR_pipeline_library` | yes | yes | - |
| `VK_KHR_robustness2` | yes | yes | 21,451 pass |
| `VK_KHR_shader_clock` | yes | yes | 9 pass |
| `VK_KHR_shader_fma` | yes | **no** | 189 pass |
| `VK_KHR_shader_maximal_reconvergence` | yes | yes | - |
| `VK_KHR_shader_quad_control` | yes | yes | - |
| `VK_KHR_shader_relaxed_extended_instruction` | yes | yes | - |
| `VK_KHR_shader_subgroup_uniform_control_flow` | yes | yes | 2,246 pass |
| `VK_KHR_shader_untyped_pointers` | yes | **no** | 2,340 pass |
| `VK_KHR_unified_image_layouts` | yes | **no** | 2 pass |
| `VK_KHR_workgroup_memory_explicit_layout` | yes | yes | 2,893 pass |

## Tests that ran
| | Cases |
| --- | --- |
| In the suite | 3,214,543 |
| Ran on FreePVR | 1,808,982 |
| Passed (incl. 35 warnings) | 679,790 |
| Not supported | 1,129,008 |
| To rerun | 184 |

- Suite: Khronos Vulkan CTS, [vulkan-cts-1.4.7.2](https://github.com/KhronosGroup/VK-GL-CTS/releases/tag/vulkan-cts-1.4.7.2)
- Test source: [external/vulkancts/modules/vulkan](https://github.com/KhronosGroup/VK-GL-CTS/tree/vulkan-cts-1.4.7.2/external/vulkancts/modules/vulkan)
- Full case list: [vk-default.txt](https://github.com/KhronosGroup/VK-GL-CTS/blob/vulkan-cts-1.4.7.2/external/vulkancts/mustpass/main/vk-default.txt)
