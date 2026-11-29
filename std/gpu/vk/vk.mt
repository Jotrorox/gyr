// gpu.vk: the part of Vulkan 1.2 (vulkan_core.h, the Vulkan-Headers of the
// loader) that std.gpu's Vulkan backend calls (docs/gpu.md §5), imported
// from the system's loader through the GOT (docs/host.md §19): libvulkan.1
// on Linux, Homebrew's loader on macOS, which finds MoltenVK through its
// ICD file. Made from `mote bindgen vulkan_core.h --abi aarch64`'s output
// and cut to what std.gpu uses, with two changes so that Mote code can fill
// the structs: a pointer in a struct is a `usize` (an address that
// hal.host.addr_of or hal.host.addr gives), and every handle, dispatchable
// or not, is a `u64` (a pointer on the 64-bit hosts, the same register and
// the same 8 bytes). A pointer parameter is `&T` or `&mut T` where one
// value crosses, `usize` where an array or a void pointer does. The
// numbers are the header's; the layouts are the C ABI's (`c` layout).

pub const VK_SUCCESS: i32 = 0
pub const VK_NOT_READY: i32 = 1
pub const VK_TIMEOUT: i32 = 2
pub const VK_INCOMPLETE: i32 = 5
pub const VK_SUBOPTIMAL_KHR: i32 = 1000001003
pub const VK_ERROR_OUT_OF_DATE_KHR: i32 = -1000001004
pub const VK_STRUCTURE_TYPE_APPLICATION_INFO: u32 = 0
pub const VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO: u32 = 1
pub const VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO: u32 = 2
pub const VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO: u32 = 3
pub const VK_STRUCTURE_TYPE_SUBMIT_INFO: u32 = 4
pub const VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO: u32 = 5
pub const VK_STRUCTURE_TYPE_FENCE_CREATE_INFO: u32 = 8
pub const VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO: u32 = 9
pub const VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO: u32 = 11
pub const VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO: u32 = 12
pub const VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO: u32 = 14
pub const VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO: u32 = 15
pub const VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO: u32 = 16
pub const VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO: u32 = 18
pub const VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO: u32 = 19
pub const VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO: u32 = 20
pub const VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO: u32 = 22
pub const VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO: u32 = 23
pub const VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO: u32 = 24
pub const VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO: u32 = 25
pub const VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO: u32 = 26
pub const VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO: u32 = 27
pub const VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO: u32 = 28
pub const VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO: u32 = 29
pub const VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO: u32 = 30
pub const VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO: u32 = 31
pub const VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO: u32 = 32
pub const VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO: u32 = 33
pub const VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO: u32 = 34
pub const VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET: u32 = 35
pub const VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO: u32 = 37
pub const VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO: u32 = 38
pub const VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO: u32 = 39
pub const VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO: u32 = 40
pub const VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO: u32 = 42
pub const VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO: u32 = 43
pub const VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER: u32 = 44
pub const VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER: u32 = 45
pub const VK_STRUCTURE_TYPE_MEMORY_BARRIER: u32 = 46
pub const VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR: u32 = 1000001000
pub const VK_STRUCTURE_TYPE_PRESENT_INFO_KHR: u32 = 1000001001
pub const VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2: u32 = 1000059000
pub const VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR: u32 = 1
pub const VK_QUEUE_GRAPHICS_BIT: u32 = 1
pub const VK_QUEUE_COMPUTE_BIT: u32 = 2
pub const VK_QUEUE_TRANSFER_BIT: u32 = 4
pub const VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT: u32 = 1
pub const VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT: u32 = 2
pub const VK_MEMORY_PROPERTY_HOST_COHERENT_BIT: u32 = 4
pub const VK_BUFFER_USAGE_TRANSFER_SRC_BIT: u32 = 1
pub const VK_BUFFER_USAGE_TRANSFER_DST_BIT: u32 = 2
pub const VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT: u32 = 16
pub const VK_BUFFER_USAGE_STORAGE_BUFFER_BIT: u32 = 32
pub const VK_BUFFER_USAGE_VERTEX_BUFFER_BIT: u32 = 128
pub const VK_BUFFER_USAGE_INDEX_BUFFER_BIT: u32 = 64
pub const VK_SHARING_MODE_EXCLUSIVE: u32 = 0
pub const VK_SHARING_MODE_CONCURRENT: u32 = 1
pub const VK_DESCRIPTOR_TYPE_SAMPLER: u32 = 0
pub const VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER: u32 = 1
pub const VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE: u32 = 2
pub const VK_DESCRIPTOR_TYPE_STORAGE_IMAGE: u32 = 3
pub const VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER: u32 = 6
pub const VK_DESCRIPTOR_TYPE_STORAGE_BUFFER: u32 = 7
pub const VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC: u32 = 8
pub const VK_SHADER_STAGE_VERTEX_BIT: u32 = 1
pub const VK_SHADER_STAGE_FRAGMENT_BIT: u32 = 16
pub const VK_SHADER_STAGE_COMPUTE_BIT: u32 = 32
pub const VK_SHADER_STAGE_ALL_GRAPHICS: u32 = 31
pub const VK_SHADER_STAGE_ALL: u32 = 2147483647
pub const VK_PIPELINE_BIND_POINT_GRAPHICS: u32 = 0
pub const VK_PIPELINE_BIND_POINT_COMPUTE: u32 = 1
pub const VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT: u32 = 2
pub const VK_COMMAND_BUFFER_LEVEL_PRIMARY: u32 = 0
pub const VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT: u32 = 1
pub const VK_FENCE_CREATE_SIGNALED_BIT: u32 = 1
pub const VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT: u32 = 1
pub const VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT: u32 = 2
pub const VK_PIPELINE_STAGE_VERTEX_INPUT_BIT: u32 = 4
pub const VK_PIPELINE_STAGE_VERTEX_SHADER_BIT: u32 = 8
pub const VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT: u32 = 128
pub const VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT: u32 = 256
pub const VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT: u32 = 512
pub const VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT: u32 = 1024
pub const VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT: u32 = 2048
pub const VK_PIPELINE_STAGE_TRANSFER_BIT: u32 = 4096
pub const VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT: u32 = 8192
pub const VK_PIPELINE_STAGE_HOST_BIT: u32 = 16384
pub const VK_PIPELINE_STAGE_ALL_COMMANDS_BIT: u32 = 65536
pub const VK_ACCESS_INDIRECT_COMMAND_READ_BIT: u32 = 1
pub const VK_ACCESS_UNIFORM_READ_BIT: u32 = 8
pub const VK_ACCESS_SHADER_READ_BIT: u32 = 32
pub const VK_ACCESS_SHADER_WRITE_BIT: u32 = 64
pub const VK_ACCESS_COLOR_ATTACHMENT_READ_BIT: u32 = 128
pub const VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT: u32 = 256
pub const VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT: u32 = 512
pub const VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT: u32 = 1024
pub const VK_ACCESS_TRANSFER_READ_BIT: u32 = 2048
pub const VK_ACCESS_TRANSFER_WRITE_BIT: u32 = 4096
pub const VK_ACCESS_HOST_READ_BIT: u32 = 8192
pub const VK_ACCESS_HOST_WRITE_BIT: u32 = 16384
pub const VK_ACCESS_MEMORY_READ_BIT: u32 = 32768
pub const VK_ACCESS_MEMORY_WRITE_BIT: u32 = 65536
pub const VK_QUERY_TYPE_TIMESTAMP: u32 = 2
pub const VK_QUERY_RESULT_64_BIT: u32 = 1
pub const VK_QUERY_RESULT_WAIT_BIT: u32 = 2
pub const VK_QUERY_RESULT_WITH_AVAILABILITY_BIT: u32 = 4
pub const VK_FORMAT_UNDEFINED: u32 = 0
pub const VK_FORMAT_R8G8B8A8_UNORM: u32 = 37
pub const VK_FORMAT_B8G8R8A8_UNORM: u32 = 44
pub const VK_FORMAT_B8G8R8A8_SRGB: u32 = 50
pub const VK_FORMAT_R8G8B8A8_SRGB: u32 = 43
pub const VK_FORMAT_R32G32B32A32_SFLOAT: u32 = 109
pub const VK_FORMAT_R16G16B16A16_SFLOAT: u32 = 97
pub const VK_FORMAT_D32_SFLOAT: u32 = 126
pub const VK_FORMAT_R32_SFLOAT: u32 = 100
pub const VK_FORMAT_R32_UINT: u32 = 98
pub const VK_COLOR_SPACE_SRGB_NONLINEAR_KHR: u32 = 0
pub const VK_PRESENT_MODE_IMMEDIATE_KHR: u32 = 0
pub const VK_PRESENT_MODE_MAILBOX_KHR: u32 = 1
pub const VK_PRESENT_MODE_FIFO_KHR: u32 = 2
pub const VK_IMAGE_USAGE_TRANSFER_SRC_BIT: u32 = 1
pub const VK_IMAGE_USAGE_TRANSFER_DST_BIT: u32 = 2
pub const VK_IMAGE_USAGE_SAMPLED_BIT: u32 = 4
pub const VK_IMAGE_USAGE_STORAGE_BIT: u32 = 8
pub const VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT: u32 = 16
pub const VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT: u32 = 32
pub const VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR: u32 = 1
pub const VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR: u32 = 2
pub const VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR: u32 = 4
pub const VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR: u32 = 8
pub const VK_IMAGE_TYPE_2D: u32 = 1
pub const VK_IMAGE_TILING_OPTIMAL: u32 = 0
pub const VK_IMAGE_TILING_LINEAR: u32 = 1
pub const VK_SAMPLE_COUNT_1_BIT: u32 = 1
pub const VK_IMAGE_VIEW_TYPE_2D: u32 = 1
pub const VK_COMPONENT_SWIZZLE_IDENTITY: u32 = 0
pub const VK_IMAGE_ASPECT_COLOR_BIT: u32 = 1
pub const VK_IMAGE_ASPECT_DEPTH_BIT: u32 = 2
pub const VK_IMAGE_LAYOUT_UNDEFINED: u32 = 0
pub const VK_IMAGE_LAYOUT_GENERAL: u32 = 1
pub const VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL: u32 = 2
pub const VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL: u32 = 3
pub const VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL: u32 = 5
pub const VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL: u32 = 7
pub const VK_IMAGE_LAYOUT_PRESENT_SRC_KHR: u32 = 1000001002
pub const VK_ATTACHMENT_LOAD_OP_LOAD: u32 = 0
pub const VK_ATTACHMENT_LOAD_OP_CLEAR: u32 = 1
pub const VK_ATTACHMENT_LOAD_OP_DONT_CARE: u32 = 2
pub const VK_ATTACHMENT_STORE_OP_STORE: u32 = 0
pub const VK_ATTACHMENT_STORE_OP_DONT_CARE: u32 = 1
pub const VK_SUBPASS_CONTENTS_INLINE: u32 = 0
pub const VK_SUBPASS_EXTERNAL: u32 = 4294967295
pub const VK_PRIMITIVE_TOPOLOGY_POINT_LIST: u32 = 0
pub const VK_PRIMITIVE_TOPOLOGY_LINE_LIST: u32 = 1
pub const VK_PRIMITIVE_TOPOLOGY_LINE_STRIP: u32 = 2
pub const VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST: u32 = 3
pub const VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP: u32 = 4
pub const VK_POLYGON_MODE_FILL: u32 = 0
pub const VK_CULL_MODE_NONE: u32 = 0
pub const VK_FRONT_FACE_COUNTER_CLOCKWISE: u32 = 0
pub const VK_COLOR_COMPONENT_R_BIT: u32 = 1
pub const VK_COLOR_COMPONENT_G_BIT: u32 = 2
pub const VK_COLOR_COMPONENT_B_BIT: u32 = 4
pub const VK_COLOR_COMPONENT_A_BIT: u32 = 8
pub const VK_BLEND_FACTOR_ZERO: u32 = 0
pub const VK_BLEND_FACTOR_ONE: u32 = 1
pub const VK_BLEND_FACTOR_SRC_ALPHA: u32 = 6
pub const VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA: u32 = 7
pub const VK_BLEND_OP_ADD: u32 = 0
pub const VK_COMPARE_OP_LESS: u32 = 1
pub const VK_COMPARE_OP_ALWAYS: u32 = 7
pub const VK_DYNAMIC_STATE_VIEWPORT: u32 = 0
pub const VK_DYNAMIC_STATE_SCISSOR: u32 = 1
pub const VK_FILTER_NEAREST: u32 = 0
pub const VK_FILTER_LINEAR: u32 = 1
pub const VK_SAMPLER_MIPMAP_MODE_NEAREST: u32 = 0
pub const VK_SAMPLER_ADDRESS_MODE_REPEAT: u32 = 0
pub const VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE: u32 = 2
pub const VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK: u32 = 0
pub const VK_QUEUE_FAMILY_IGNORED: u32 = 4294967295
pub const VK_WHOLE_SIZE: u64 = 18446744073709551615
pub const VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL: u32 = 6
pub const VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PORTABILITY_SUBSET_FEATURES_KHR: u32 = 1000163000
pub const VK_API_VERSION_1_2: u32 = 0x0040_2000
pub const VK_TRUE: u32 = 1
pub const VK_FALSE: u32 = 0

pub struct VkApplicationInfo c {
    pub sType: u32,
    pub pNext: usize,
    pub pApplicationName: usize,
    pub applicationVersion: u32,
    pub pEngineName: usize,
    pub engineVersion: u32,
    pub apiVersion: u32,
}

// VK_EXT_layer_settings (vulkan_core.h): a setting for a layer or driver
// at the instance's creation, in VkInstanceCreateInfo's pNext chain
// (MoltenVK's MVK_CONFIG_FAST_MATH_ENABLED, docs/gpu.md §5.1).
pub const VK_STRUCTURE_TYPE_LAYER_SETTINGS_CREATE_INFO_EXT: u32 = 1000496000
pub const VK_LAYER_SETTING_TYPE_UINT32_EXT: u32 = 3

pub struct VkLayerSettingEXT c {
    pub pLayerName: usize,
    pub pSettingName: usize,
    pub type_: u32,
    pub valueCount: u32,
    pub pValues: usize,
}

pub struct VkLayerSettingsCreateInfoEXT c {
    pub sType: u32,
    pub pNext: usize,
    pub settingCount: u32,
    pub pSettings: usize,
}

pub struct VkInstanceCreateInfo c {
    pub sType: u32,
    pub pNext: usize,
    pub flags: u32,
    pub pApplicationInfo: usize,
    pub enabledLayerCount: u32,
    pub ppEnabledLayerNames: usize,
    pub enabledExtensionCount: u32,
    pub ppEnabledExtensionNames: usize,
}

pub struct VkExtensionProperties c {
    pub extensionName: [u8; 256],
    pub specVersion: u32,
}

pub struct VkPhysicalDeviceLimits c {
    pub maxImageDimension1D: u32,
    pub maxImageDimension2D: u32,
    pub maxImageDimension3D: u32,
    pub maxImageDimensionCube: u32,
    pub maxImageArrayLayers: u32,
    pub maxTexelBufferElements: u32,
    pub maxUniformBufferRange: u32,
    pub maxStorageBufferRange: u32,
    pub maxPushConstantsSize: u32,
    pub maxMemoryAllocationCount: u32,
    pub maxSamplerAllocationCount: u32,
    pub bufferImageGranularity: u64,
    pub sparseAddressSpaceSize: u64,
    pub maxBoundDescriptorSets: u32,
    pub maxPerStageDescriptorSamplers: u32,
    pub maxPerStageDescriptorUniformBuffers: u32,
    pub maxPerStageDescriptorStorageBuffers: u32,
    pub maxPerStageDescriptorSampledImages: u32,
    pub maxPerStageDescriptorStorageImages: u32,
    pub maxPerStageDescriptorInputAttachments: u32,
    pub maxPerStageResources: u32,
    pub maxDescriptorSetSamplers: u32,
    pub maxDescriptorSetUniformBuffers: u32,
    pub maxDescriptorSetUniformBuffersDynamic: u32,
    pub maxDescriptorSetStorageBuffers: u32,
    pub maxDescriptorSetStorageBuffersDynamic: u32,
    pub maxDescriptorSetSampledImages: u32,
    pub maxDescriptorSetStorageImages: u32,
    pub maxDescriptorSetInputAttachments: u32,
    pub maxVertexInputAttributes: u32,
    pub maxVertexInputBindings: u32,
    pub maxVertexInputAttributeOffset: u32,
    pub maxVertexInputBindingStride: u32,
    pub maxVertexOutputComponents: u32,
    pub maxTessellationGenerationLevel: u32,
    pub maxTessellationPatchSize: u32,
    pub maxTessellationControlPerVertexInputComponents: u32,
    pub maxTessellationControlPerVertexOutputComponents: u32,
    pub maxTessellationControlPerPatchOutputComponents: u32,
    pub maxTessellationControlTotalOutputComponents: u32,
    pub maxTessellationEvaluationInputComponents: u32,
    pub maxTessellationEvaluationOutputComponents: u32,
    pub maxGeometryShaderInvocations: u32,
    pub maxGeometryInputComponents: u32,
    pub maxGeometryOutputComponents: u32,
    pub maxGeometryOutputVertices: u32,
    pub maxGeometryTotalOutputComponents: u32,
    pub maxFragmentInputComponents: u32,
    pub maxFragmentOutputAttachments: u32,
    pub maxFragmentDualSrcAttachments: u32,
    pub maxFragmentCombinedOutputResources: u32,
    pub maxComputeSharedMemorySize: u32,
    pub maxComputeWorkGroupCount: [u32; 3],
    pub maxComputeWorkGroupInvocations: u32,
    pub maxComputeWorkGroupSize: [u32; 3],
    pub subPixelPrecisionBits: u32,
    pub subTexelPrecisionBits: u32,
    pub mipmapPrecisionBits: u32,
    pub maxDrawIndexedIndexValue: u32,
    pub maxDrawIndirectCount: u32,
    pub maxSamplerLodBias: f32,
    pub maxSamplerAnisotropy: f32,
    pub maxViewports: u32,
    pub maxViewportDimensions: [u32; 2],
    pub viewportBoundsRange: [f32; 2],
    pub viewportSubPixelBits: u32,
    pub minMemoryMapAlignment: usize,
    pub minTexelBufferOffsetAlignment: u64,
    pub minUniformBufferOffsetAlignment: u64,
    pub minStorageBufferOffsetAlignment: u64,
    pub minTexelOffset: i32,
    pub maxTexelOffset: u32,
    pub minTexelGatherOffset: i32,
    pub maxTexelGatherOffset: u32,
    pub minInterpolationOffset: f32,
    pub maxInterpolationOffset: f32,
    pub subPixelInterpolationOffsetBits: u32,
    pub maxFramebufferWidth: u32,
    pub maxFramebufferHeight: u32,
    pub maxFramebufferLayers: u32,
    pub framebufferColorSampleCounts: u32,
    pub framebufferDepthSampleCounts: u32,
    pub framebufferStencilSampleCounts: u32,
    pub framebufferNoAttachmentsSampleCounts: u32,
    pub maxColorAttachments: u32,
    pub sampledImageColorSampleCounts: u32,
    pub sampledImageIntegerSampleCounts: u32,
    pub sampledImageDepthSampleCounts: u32,
    pub sampledImageStencilSampleCounts: u32,
    pub storageImageSampleCounts: u32,
    pub maxSampleMaskWords: u32,
    pub timestampComputeAndGraphics: u32,
    pub timestampPeriod: f32,
    pub maxClipDistances: u32,
    pub maxCullDistances: u32,
    pub maxCombinedClipAndCullDistances: u32,
    pub discreteQueuePriorities: u32,
    pub pointSizeRange: [f32; 2],
    pub lineWidthRange: [f32; 2],
    pub pointSizeGranularity: f32,
    pub lineWidthGranularity: f32,
    pub strictLines: u32,
    pub standardSampleLocations: u32,
    pub optimalBufferCopyOffsetAlignment: u64,
    pub optimalBufferCopyRowPitchAlignment: u64,
    pub nonCoherentAtomSize: u64,
}

pub struct VkPhysicalDeviceSparseProperties c {
    pub residencyStandard2DBlockShape: u32,
    pub residencyStandard2DMultisampleBlockShape: u32,
    pub residencyStandard3DBlockShape: u32,
    pub residencyAlignedMipSize: u32,
    pub residencyNonResidentStrict: u32,
}

pub struct VkPhysicalDeviceProperties c {
    pub apiVersion: u32,
    pub driverVersion: u32,
    pub vendorID: u32,
    pub deviceID: u32,
    pub deviceType: u32,
    pub deviceName: [u8; 256],
    pub pipelineCacheUUID: [u8; 16],
    pub limits: VkPhysicalDeviceLimits,
    pub sparseProperties: VkPhysicalDeviceSparseProperties,
}

pub struct VkExtent2D c {
    pub width: u32,
    pub height: u32,
}

pub struct VkExtent3D c {
    pub width: u32,
    pub height: u32,
    pub depth: u32,
}

pub struct VkOffset2D c {
    pub x: i32,
    pub y: i32,
}

pub struct VkRect2D c {
    pub offset: VkOffset2D,
    pub extent: VkExtent2D,
}

pub struct VkViewport c {
    pub x: f32,
    pub y: f32,
    pub width: f32,
    pub height: f32,
    pub minDepth: f32,
    pub maxDepth: f32,
}

pub struct VkQueueFamilyProperties c {
    pub queueFlags: u32,
    pub queueCount: u32,
    pub timestampValidBits: u32,
    pub minImageTransferGranularity: VkExtent3D,
}

pub struct VkPhysicalDeviceFeatures c {
    pub robustBufferAccess: u32,
    pub fullDrawIndexUint32: u32,
    pub imageCubeArray: u32,
    pub independentBlend: u32,
    pub geometryShader: u32,
    pub tessellationShader: u32,
    pub sampleRateShading: u32,
    pub dualSrcBlend: u32,
    pub logicOp: u32,
    pub multiDrawIndirect: u32,
    pub drawIndirectFirstInstance: u32,
    pub depthClamp: u32,
    pub depthBiasClamp: u32,
    pub fillModeNonSolid: u32,
    pub depthBounds: u32,
    pub wideLines: u32,
    pub largePoints: u32,
    pub alphaToOne: u32,
    pub multiViewport: u32,
    pub samplerAnisotropy: u32,
    pub textureCompressionETC2: u32,
    pub textureCompressionASTC_LDR: u32,
    pub textureCompressionBC: u32,
    pub occlusionQueryPrecise: u32,
    pub pipelineStatisticsQuery: u32,
    pub vertexPipelineStoresAndAtomics: u32,
    pub fragmentStoresAndAtomics: u32,
    pub shaderTessellationAndGeometryPointSize: u32,
    pub shaderImageGatherExtended: u32,
    pub shaderStorageImageExtendedFormats: u32,
    pub shaderStorageImageMultisample: u32,
    pub shaderStorageImageReadWithoutFormat: u32,
    pub shaderStorageImageWriteWithoutFormat: u32,
    pub shaderUniformBufferArrayDynamicIndexing: u32,
    pub shaderSampledImageArrayDynamicIndexing: u32,
    pub shaderStorageBufferArrayDynamicIndexing: u32,
    pub shaderStorageImageArrayDynamicIndexing: u32,
    pub shaderClipDistance: u32,
    pub shaderCullDistance: u32,
    pub shaderFloat64: u32,
    pub shaderInt64: u32,
    pub shaderInt16: u32,
    pub shaderResourceResidency: u32,
    pub shaderResourceMinLod: u32,
    pub sparseBinding: u32,
    pub sparseResidencyBuffer: u32,
    pub sparseResidencyImage2D: u32,
    pub sparseResidencyImage3D: u32,
    pub sparseResidency2Samples: u32,
    pub sparseResidency4Samples: u32,
    pub sparseResidency8Samples: u32,
    pub sparseResidency16Samples: u32,
    pub sparseResidencyAliased: u32,
    pub variableMultisampleRate: u32,
    pub inheritedQueries: u32,
}

pub struct VkMemoryType c {
    pub propertyFlags: u32,
    pub heapIndex: u32,
}

pub struct VkMemoryHeap c {
    pub size: u64,
    pub flags: u32,
}

pub struct VkPhysicalDeviceMemoryProperties c {
    pub memoryTypeCount: u32,
    pub memoryTypes: [VkMemoryType; 32],
    pub memoryHeapCount: u32,
    pub memoryHeaps: [VkMemoryHeap; 16],
}

pub struct VkDeviceQueueCreateInfo c {
    pub sType: u32,
    pub pNext: usize,
    pub flags: u32,
    pub queueFamilyIndex: u32,
    pub queueCount: u32,
    pub pQueuePriorities: usize,
}

// The uniformBufferStandardLayout feature (core in Vulkan 1.2): a uniform
// block laid out as std430, the gpu layout's, docs/gpu.md §4.1.
pub const VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_UNIFORM_BUFFER_STANDARD_LAYOUT_FEATURES: u32 = 1000253000

pub struct VkPhysicalDeviceUniformBufferStandardLayoutFeatures c {
    pub sType: u32,
    pub pNext: usize,
    pub uniformBufferStandardLayout: u32,
}

pub struct VkDeviceCreateInfo c {
    pub sType: u32,
    pub pNext: usize,
    pub flags: u32,
    pub queueCreateInfoCount: u32,
    pub pQueueCreateInfos: usize,
    pub enabledLayerCount: u32,
    pub ppEnabledLayerNames: usize,
    pub enabledExtensionCount: u32,
    pub ppEnabledExtensionNames: usize,
    pub pEnabledFeatures: usize,
}

pub struct VkBufferCreateInfo c {
    pub sType: u32,
    pub pNext: usize,
    pub flags: u32,
    pub size: u64,
    pub usage: u32,
    pub sharingMode: u32,
    pub queueFamilyIndexCount: u32,
    pub pQueueFamilyIndices: usize,
}

pub struct VkMemoryRequirements c {
    pub size: u64,
    pub alignment: u64,
    pub memoryTypeBits: u32,
}

pub struct VkMemoryAllocateInfo c {
    pub sType: u32,
    pub pNext: usize,
    pub allocationSize: u64,
    pub memoryTypeIndex: u32,
}

pub struct VkShaderModuleCreateInfo c {
    pub sType: u32,
    pub pNext: usize,
    pub flags: u32,
    pub codeSize: usize,
    pub pCode: usize,
}

pub struct VkDescriptorSetLayoutBinding c {
    pub binding: u32,
    pub descriptorType: u32,
    pub descriptorCount: u32,
    pub stageFlags: u32,
    pub pImmutableSamplers: usize,
}

pub struct VkDescriptorSetLayoutCreateInfo c {
    pub sType: u32,
    pub pNext: usize,
    pub flags: u32,
    pub bindingCount: u32,
    pub pBindings: usize,
}

pub struct VkPushConstantRange c {
    pub stageFlags: u32,
    pub offset: u32,
    pub size: u32,
}

pub struct VkPipelineLayoutCreateInfo c {
    pub sType: u32,
    pub pNext: usize,
    pub flags: u32,
    pub setLayoutCount: u32,
    pub pSetLayouts: usize,
    pub pushConstantRangeCount: u32,
    pub pPushConstantRanges: usize,
}

pub struct VkPipelineShaderStageCreateInfo c {
    pub sType: u32,
    pub pNext: usize,
    pub flags: u32,
    pub stage: u32,
    pub module: u64,
    pub pName: usize,
    pub pSpecializationInfo: usize,
}

pub struct VkComputePipelineCreateInfo c {
    pub sType: u32,
    pub pNext: usize,
    pub flags: u32,
    pub stage: VkPipelineShaderStageCreateInfo,
    pub layout: u64,
    pub basePipelineHandle: u64,
    pub basePipelineIndex: i32,
}

pub struct VkDescriptorPoolSize c {
    pub type_: u32,
    pub descriptorCount: u32,
}

pub struct VkDescriptorPoolCreateInfo c {
    pub sType: u32,
    pub pNext: usize,
    pub flags: u32,
    pub maxSets: u32,
    pub poolSizeCount: u32,
    pub pPoolSizes: usize,
}

pub struct VkDescriptorSetAllocateInfo c {
    pub sType: u32,
    pub pNext: usize,
    pub descriptorPool: u64,
    pub descriptorSetCount: u32,
    pub pSetLayouts: usize,
}

pub struct VkDescriptorBufferInfo c {
    pub buffer: u64,
    pub offset: u64,
    pub range: u64,
}

pub struct VkDescriptorImageInfo c {
    pub sampler: u64,
    pub imageView: u64,
    pub imageLayout: u32,
}

pub struct VkWriteDescriptorSet c {
    pub sType: u32,
    pub pNext: usize,
    pub dstSet: u64,
    pub dstBinding: u32,
    pub dstArrayElement: u32,
    pub descriptorCount: u32,
    pub descriptorType: u32,
    pub pImageInfo: usize,
    pub pBufferInfo: usize,
    pub pTexelBufferView: usize,
}

pub struct VkCommandPoolCreateInfo c {
    pub sType: u32,
    pub pNext: usize,
    pub flags: u32,
    pub queueFamilyIndex: u32,
}

pub struct VkCommandBufferAllocateInfo c {
    pub sType: u32,
    pub pNext: usize,
    pub commandPool: u64,
    pub level: u32,
    pub commandBufferCount: u32,
}

pub struct VkCommandBufferBeginInfo c {
    pub sType: u32,
    pub pNext: usize,
    pub flags: u32,
    pub pInheritanceInfo: usize,
}

pub struct VkFenceCreateInfo c {
    pub sType: u32,
    pub pNext: usize,
    pub flags: u32,
}

pub struct VkSemaphoreCreateInfo c {
    pub sType: u32,
    pub pNext: usize,
    pub flags: u32,
}

pub struct VkSubmitInfo c {
    pub sType: u32,
    pub pNext: usize,
    pub waitSemaphoreCount: u32,
    pub pWaitSemaphores: usize,
    pub pWaitDstStageMask: usize,
    pub commandBufferCount: u32,
    pub pCommandBuffers: usize,
    pub signalSemaphoreCount: u32,
    pub pSignalSemaphores: usize,
}

pub struct VkMemoryBarrier c {
    pub sType: u32,
    pub pNext: usize,
    pub srcAccessMask: u32,
    pub dstAccessMask: u32,
}

pub struct VkBufferMemoryBarrier c {
    pub sType: u32,
    pub pNext: usize,
    pub srcAccessMask: u32,
    pub dstAccessMask: u32,
    pub srcQueueFamilyIndex: u32,
    pub dstQueueFamilyIndex: u32,
    pub buffer: u64,
    pub offset: u64,
    pub size: u64,
}

pub struct VkImageSubresourceRange c {
    pub aspectMask: u32,
    pub baseMipLevel: u32,
    pub levelCount: u32,
    pub baseArrayLayer: u32,
    pub layerCount: u32,
}

pub struct VkImageMemoryBarrier c {
    pub sType: u32,
    pub pNext: usize,
    pub srcAccessMask: u32,
    pub dstAccessMask: u32,
    pub oldLayout: u32,
    pub newLayout: u32,
    pub srcQueueFamilyIndex: u32,
    pub dstQueueFamilyIndex: u32,
    pub image: u64,
    pub subresourceRange: VkImageSubresourceRange,
}

pub struct VkBufferCopy c {
    pub srcOffset: u64,
    pub dstOffset: u64,
    pub size: u64,
}

pub struct VkImageSubresourceLayers c {
    pub aspectMask: u32,
    pub mipLevel: u32,
    pub baseArrayLayer: u32,
    pub layerCount: u32,
}

pub struct VkOffset3D c {
    pub x: i32,
    pub y: i32,
    pub z: i32,
}

pub struct VkBufferImageCopy c {
    pub bufferOffset: u64,
    pub bufferRowLength: u32,
    pub bufferImageHeight: u32,
    pub imageSubresource: VkImageSubresourceLayers,
    pub imageOffset: VkOffset3D,
    pub imageExtent: VkExtent3D,
}

pub struct VkQueryPoolCreateInfo c {
    pub sType: u32,
    pub pNext: usize,
    pub flags: u32,
    pub queryType: u32,
    pub queryCount: u32,
    pub pipelineStatistics: u32,
}

pub struct VkSurfaceCapabilitiesKHR c {
    pub minImageCount: u32,
    pub maxImageCount: u32,
    pub currentExtent: VkExtent2D,
    pub minImageExtent: VkExtent2D,
    pub maxImageExtent: VkExtent2D,
    pub maxImageArrayLayers: u32,
    pub supportedTransforms: u32,
    pub currentTransform: u32,
    pub supportedCompositeAlpha: u32,
    pub supportedUsageFlags: u32,
}

pub struct VkSurfaceFormatKHR c {
    pub format: u32,
    pub colorSpace: u32,
}

pub struct VkSwapchainCreateInfoKHR c {
    pub sType: u32,
    pub pNext: usize,
    pub flags: u32,
    pub surface: u64,
    pub minImageCount: u32,
    pub imageFormat: u32,
    pub imageColorSpace: u32,
    pub imageExtent: VkExtent2D,
    pub imageArrayLayers: u32,
    pub imageUsage: u32,
    pub imageSharingMode: u32,
    pub queueFamilyIndexCount: u32,
    pub pQueueFamilyIndices: usize,
    pub preTransform: u32,
    pub compositeAlpha: u32,
    pub presentMode: u32,
    pub clipped: u32,
    pub oldSwapchain: u64,
}

pub struct VkPresentInfoKHR c {
    pub sType: u32,
    pub pNext: usize,
    pub waitSemaphoreCount: u32,
    pub pWaitSemaphores: usize,
    pub swapchainCount: u32,
    pub pSwapchains: usize,
    pub pImageIndices: usize,
    pub pResults: usize,
}

pub struct VkComponentMapping c {
    pub r: u32,
    pub g: u32,
    pub b: u32,
    pub a: u32,
}

pub struct VkImageViewCreateInfo c {
    pub sType: u32,
    pub pNext: usize,
    pub flags: u32,
    pub image: u64,
    pub viewType: u32,
    pub format: u32,
    pub components: VkComponentMapping,
    pub subresourceRange: VkImageSubresourceRange,
}

pub struct VkImageCreateInfo c {
    pub sType: u32,
    pub pNext: usize,
    pub flags: u32,
    pub imageType: u32,
    pub format: u32,
    pub extent: VkExtent3D,
    pub mipLevels: u32,
    pub arrayLayers: u32,
    pub samples: u32,
    pub tiling: u32,
    pub usage: u32,
    pub sharingMode: u32,
    pub queueFamilyIndexCount: u32,
    pub pQueueFamilyIndices: usize,
    pub initialLayout: u32,
}

pub struct VkSamplerCreateInfo c {
    pub sType: u32,
    pub pNext: usize,
    pub flags: u32,
    pub magFilter: u32,
    pub minFilter: u32,
    pub mipmapMode: u32,
    pub addressModeU: u32,
    pub addressModeV: u32,
    pub addressModeW: u32,
    pub mipLodBias: f32,
    pub anisotropyEnable: u32,
    pub maxAnisotropy: f32,
    pub compareEnable: u32,
    pub compareOp: u32,
    pub minLod: f32,
    pub maxLod: f32,
    pub borderColor: u32,
    pub unnormalizedCoordinates: u32,
}

pub struct VkAttachmentDescription c {
    pub flags: u32,
    pub format: u32,
    pub samples: u32,
    pub loadOp: u32,
    pub storeOp: u32,
    pub stencilLoadOp: u32,
    pub stencilStoreOp: u32,
    pub initialLayout: u32,
    pub finalLayout: u32,
}

pub struct VkAttachmentReference c {
    pub attachment: u32,
    pub layout: u32,
}

pub struct VkSubpassDescription c {
    pub flags: u32,
    pub pipelineBindPoint: u32,
    pub inputAttachmentCount: u32,
    pub pInputAttachments: usize,
    pub colorAttachmentCount: u32,
    pub pColorAttachments: usize,
    pub pResolveAttachments: usize,
    pub pDepthStencilAttachment: usize,
    pub preserveAttachmentCount: u32,
    pub pPreserveAttachments: usize,
}

pub struct VkSubpassDependency c {
    pub srcSubpass: u32,
    pub dstSubpass: u32,
    pub srcStageMask: u32,
    pub dstStageMask: u32,
    pub srcAccessMask: u32,
    pub dstAccessMask: u32,
    pub dependencyFlags: u32,
}

pub struct VkRenderPassCreateInfo c {
    pub sType: u32,
    pub pNext: usize,
    pub flags: u32,
    pub attachmentCount: u32,
    pub pAttachments: usize,
    pub subpassCount: u32,
    pub pSubpasses: usize,
    pub dependencyCount: u32,
    pub pDependencies: usize,
}

pub struct VkFramebufferCreateInfo c {
    pub sType: u32,
    pub pNext: usize,
    pub flags: u32,
    pub renderPass: u64,
    pub attachmentCount: u32,
    pub pAttachments: usize,
    pub width: u32,
    pub height: u32,
    pub layers: u32,
}

pub struct VkVertexInputBindingDescription c {
    pub binding: u32,
    pub stride: u32,
    pub inputRate: u32,
}

pub struct VkVertexInputAttributeDescription c {
    pub location: u32,
    pub binding: u32,
    pub format: u32,
    pub offset: u32,
}

pub struct VkPipelineVertexInputStateCreateInfo c {
    pub sType: u32,
    pub pNext: usize,
    pub flags: u32,
    pub vertexBindingDescriptionCount: u32,
    pub pVertexBindingDescriptions: usize,
    pub vertexAttributeDescriptionCount: u32,
    pub pVertexAttributeDescriptions: usize,
}

pub struct VkPipelineInputAssemblyStateCreateInfo c {
    pub sType: u32,
    pub pNext: usize,
    pub flags: u32,
    pub topology: u32,
    pub primitiveRestartEnable: u32,
}

pub struct VkPipelineViewportStateCreateInfo c {
    pub sType: u32,
    pub pNext: usize,
    pub flags: u32,
    pub viewportCount: u32,
    pub pViewports: usize,
    pub scissorCount: u32,
    pub pScissors: usize,
}

pub struct VkPipelineRasterizationStateCreateInfo c {
    pub sType: u32,
    pub pNext: usize,
    pub flags: u32,
    pub depthClampEnable: u32,
    pub rasterizerDiscardEnable: u32,
    pub polygonMode: u32,
    pub cullMode: u32,
    pub frontFace: u32,
    pub depthBiasEnable: u32,
    pub depthBiasConstantFactor: f32,
    pub depthBiasClamp: f32,
    pub depthBiasSlopeFactor: f32,
    pub lineWidth: f32,
}

pub struct VkPipelineMultisampleStateCreateInfo c {
    pub sType: u32,
    pub pNext: usize,
    pub flags: u32,
    pub rasterizationSamples: u32,
    pub sampleShadingEnable: u32,
    pub minSampleShading: f32,
    pub pSampleMask: usize,
    pub alphaToCoverageEnable: u32,
    pub alphaToOneEnable: u32,
}

pub struct VkStencilOpState c {
    pub failOp: u32,
    pub passOp: u32,
    pub depthFailOp: u32,
    pub compareOp: u32,
    pub compareMask: u32,
    pub writeMask: u32,
    pub reference: u32,
}

pub struct VkPipelineDepthStencilStateCreateInfo c {
    pub sType: u32,
    pub pNext: usize,
    pub flags: u32,
    pub depthTestEnable: u32,
    pub depthWriteEnable: u32,
    pub depthCompareOp: u32,
    pub depthBoundsTestEnable: u32,
    pub stencilTestEnable: u32,
    pub front: VkStencilOpState,
    pub back: VkStencilOpState,
    pub minDepthBounds: f32,
    pub maxDepthBounds: f32,
}

pub struct VkPipelineColorBlendAttachmentState c {
    pub blendEnable: u32,
    pub srcColorBlendFactor: u32,
    pub dstColorBlendFactor: u32,
    pub colorBlendOp: u32,
    pub srcAlphaBlendFactor: u32,
    pub dstAlphaBlendFactor: u32,
    pub alphaBlendOp: u32,
    pub colorWriteMask: u32,
}

pub struct VkPipelineColorBlendStateCreateInfo c {
    pub sType: u32,
    pub pNext: usize,
    pub flags: u32,
    pub logicOpEnable: u32,
    pub logicOp: u32,
    pub attachmentCount: u32,
    pub pAttachments: usize,
    pub blendConstants: [f32; 4],
}

pub struct VkPipelineDynamicStateCreateInfo c {
    pub sType: u32,
    pub pNext: usize,
    pub flags: u32,
    pub dynamicStateCount: u32,
    pub pDynamicStates: usize,
}

pub struct VkGraphicsPipelineCreateInfo c {
    pub sType: u32,
    pub pNext: usize,
    pub flags: u32,
    pub stageCount: u32,
    pub pStages: usize,
    pub pVertexInputState: usize,
    pub pInputAssemblyState: usize,
    pub pTessellationState: usize,
    pub pViewportState: usize,
    pub pRasterizationState: usize,
    pub pMultisampleState: usize,
    pub pDepthStencilState: usize,
    pub pColorBlendState: usize,
    pub pDynamicState: usize,
    pub layout: u64,
    pub renderPass: u64,
    pub subpass: u32,
    pub basePipelineHandle: u64,
    pub basePipelineIndex: i32,
}

pub struct VkPhysicalDeviceFeatures2 c {
    pub sType: u32,
    pub pNext: usize,
    pub features: VkPhysicalDeviceFeatures,
}

// vulkan_beta.h's VK_KHR_portability_subset (MoltenVK reports it): what
// the device leaves out of Vulkan.
pub struct VkPhysicalDevicePortabilitySubsetFeaturesKHR c {
    pub sType: u32,
    pub pNext: usize,
    pub constantAlphaColorBlendFactors: u32,
    pub events: u32,
    pub imageViewFormatReinterpretation: u32,
    pub imageViewFormatSwizzle: u32,
    pub imageView2DOn3DImage: u32,
    pub multisampleArrayImage: u32,
    pub mutableComparisonSamplers: u32,
    pub pointPolygons: u32,
    pub samplerMipLodBias: u32,
    pub separateStencilMaskRef: u32,
    pub shaderSampleRateInterpolationFunctions: u32,
    pub tessellationIsolines: u32,
    pub tessellationPointMode: u32,
    pub triangleFans: u32,
    pub vertexAttributeAccessBeyondStride: u32,
}

// union VkClearValue as its color member: four floats, 16 bytes.
pub struct VkClearValue c {
    pub color: [f32; 4],
}

pub struct VkRenderPassBeginInfo c {
    pub sType: u32,
    pub pNext: usize,
    pub renderPass: u64,
    pub framebuffer: u64,
    pub renderArea: VkRect2D,
    pub clearValueCount: u32,
    pub pClearValues: usize,
}

extern "C" {
    pub fn vkCreateInstance(pCreateInfo: &VkInstanceCreateInfo, pAllocator: usize, pInstance: &mut u64) -> i32
    pub fn vkDestroyInstance(instance: u64, pAllocator: usize)
    pub fn vkEnumeratePhysicalDevices(instance: u64, pPhysicalDeviceCount: &mut u32, pPhysicalDevices: usize) -> i32
    pub fn vkGetPhysicalDeviceProperties(physicalDevice: u64, pProperties: usize)
    pub fn vkGetPhysicalDeviceQueueFamilyProperties(physicalDevice: u64, pQueueFamilyPropertyCount: &mut u32, pQueueFamilyProperties: usize)
    pub fn vkGetPhysicalDeviceMemoryProperties(physicalDevice: u64, pMemoryProperties: usize)
    pub fn vkGetPhysicalDeviceFeatures(physicalDevice: u64, pFeatures: usize)
    pub fn vkGetPhysicalDeviceFeatures2(physicalDevice: u64, pFeatures: usize)
    pub fn vkEnumerateDeviceExtensionProperties(physicalDevice: u64, pLayerName: usize, pPropertyCount: &mut u32, pProperties: usize) -> i32
    pub fn vkEnumerateInstanceExtensionProperties(pLayerName: usize, pPropertyCount: &mut u32, pProperties: usize) -> i32
    pub fn vkCreateDevice(physicalDevice: u64, pCreateInfo: &VkDeviceCreateInfo, pAllocator: usize, pDevice: &mut u64) -> i32
    pub fn vkDestroyDevice(device: u64, pAllocator: usize)
    pub fn vkGetDeviceQueue(device: u64, queueFamilyIndex: u32, queueIndex: u32, pQueue: &mut u64)
    pub fn vkCreateBuffer(device: u64, pCreateInfo: &VkBufferCreateInfo, pAllocator: usize, pBuffer: &mut u64) -> i32
    pub fn vkDestroyBuffer(device: u64, buffer: u64, pAllocator: usize)
    pub fn vkGetBufferMemoryRequirements(device: u64, buffer: u64, pMemoryRequirements: usize)
    pub fn vkAllocateMemory(device: u64, pAllocateInfo: &VkMemoryAllocateInfo, pAllocator: usize, pMemory: &mut u64) -> i32
    pub fn vkFreeMemory(device: u64, memory: u64, pAllocator: usize)
    pub fn vkBindBufferMemory(device: u64, buffer: u64, memory: u64, memoryOffset: u64) -> i32
    pub fn vkMapMemory(device: u64, memory: u64, offset: u64, size: u64, flags: u32, ppData: usize) -> i32
    pub fn vkUnmapMemory(device: u64, memory: u64)
    pub fn vkCreateImage(device: u64, pCreateInfo: &VkImageCreateInfo, pAllocator: usize, pImage: &mut u64) -> i32
    pub fn vkDestroyImage(device: u64, image: u64, pAllocator: usize)
    pub fn vkGetImageMemoryRequirements(device: u64, image: u64, pMemoryRequirements: usize)
    pub fn vkBindImageMemory(device: u64, image: u64, memory: u64, memoryOffset: u64) -> i32
    pub fn vkCreateSampler(device: u64, pCreateInfo: &VkSamplerCreateInfo, pAllocator: usize, pSampler: &mut u64) -> i32
    pub fn vkDestroySampler(device: u64, sampler: u64, pAllocator: usize)
    pub fn vkCreateShaderModule(device: u64, pCreateInfo: &VkShaderModuleCreateInfo, pAllocator: usize, pShaderModule: &mut u64) -> i32
    pub fn vkDestroyShaderModule(device: u64, shaderModule: u64, pAllocator: usize)
    pub fn vkCreateDescriptorSetLayout(device: u64, pCreateInfo: &VkDescriptorSetLayoutCreateInfo, pAllocator: usize, pSetLayout: &mut u64) -> i32
    pub fn vkDestroyDescriptorSetLayout(device: u64, descriptorSetLayout: u64, pAllocator: usize)
    pub fn vkCreatePipelineLayout(device: u64, pCreateInfo: &VkPipelineLayoutCreateInfo, pAllocator: usize, pPipelineLayout: &mut u64) -> i32
    pub fn vkDestroyPipelineLayout(device: u64, pipelineLayout: u64, pAllocator: usize)
    pub fn vkCreateComputePipelines(device: u64, pipelineCache: u64, createInfoCount: u32, pCreateInfos: usize, pAllocator: usize, pPipelines: usize) -> i32
    pub fn vkCreateGraphicsPipelines(device: u64, pipelineCache: u64, createInfoCount: u32, pCreateInfos: usize, pAllocator: usize, pPipelines: usize) -> i32
    pub fn vkDestroyPipeline(device: u64, pipeline: u64, pAllocator: usize)
    pub fn vkCreateDescriptorPool(device: u64, pCreateInfo: &VkDescriptorPoolCreateInfo, pAllocator: usize, pDescriptorPool: &mut u64) -> i32
    pub fn vkDestroyDescriptorPool(device: u64, descriptorPool: u64, pAllocator: usize)
    pub fn vkResetDescriptorPool(device: u64, descriptorPool: u64, flags: u32) -> i32
    pub fn vkAllocateDescriptorSets(device: u64, pAllocateInfo: &VkDescriptorSetAllocateInfo, pDescriptorSets: usize) -> i32
    pub fn vkUpdateDescriptorSets(device: u64, descriptorWriteCount: u32, pDescriptorWrites: usize, descriptorCopyCount: u32, pDescriptorCopies: usize)
    pub fn vkCreateCommandPool(device: u64, pCreateInfo: &VkCommandPoolCreateInfo, pAllocator: usize, pCommandPool: &mut u64) -> i32
    pub fn vkDestroyCommandPool(device: u64, commandPool: u64, pAllocator: usize)
    pub fn vkAllocateCommandBuffers(device: u64, pAllocateInfo: &VkCommandBufferAllocateInfo, pCommandBuffers: usize) -> i32
    pub fn vkFreeCommandBuffers(device: u64, commandPool: u64, commandBufferCount: u32, pCommandBuffers: usize)
    pub fn vkBeginCommandBuffer(commandBuffer: u64, pBeginInfo: &VkCommandBufferBeginInfo) -> i32
    pub fn vkEndCommandBuffer(commandBuffer: u64) -> i32
    pub fn vkResetCommandBuffer(commandBuffer: u64, flags: u32) -> i32
    pub fn vkCmdBindPipeline(commandBuffer: u64, pipelineBindPoint: u32, pipeline: u64)
    pub fn vkCmdBindDescriptorSets(commandBuffer: u64, pipelineBindPoint: u32, layout: u64, firstSet: u32, descriptorSetCount: u32, pDescriptorSets: usize, dynamicOffsetCount: u32, pDynamicOffsets: usize)
    pub fn vkCmdPushConstants(commandBuffer: u64, layout: u64, stageFlags: u32, offset: u32, size: u32, pValues: usize)
    pub fn vkCmdDispatch(commandBuffer: u64, groupCountX: u32, groupCountY: u32, groupCountZ: u32)
    pub fn vkCmdDraw(commandBuffer: u64, vertexCount: u32, instanceCount: u32, firstVertex: u32, firstInstance: u32)
    pub fn vkCmdPipelineBarrier(commandBuffer: u64, srcStageMask: u32, dstStageMask: u32, dependencyFlags: u32, memoryBarrierCount: u32, pMemoryBarriers: usize, bufferMemoryBarrierCount: u32, pBufferMemoryBarriers: usize, imageMemoryBarrierCount: u32, pImageMemoryBarriers: usize)
    pub fn vkCmdCopyBuffer(commandBuffer: u64, srcBuffer: u64, dstBuffer: u64, regionCount: u32, pRegions: usize)
    pub fn vkCmdCopyBufferToImage(commandBuffer: u64, srcBuffer: u64, dstImage: u64, dstImageLayout: u32, regionCount: u32, pRegions: usize)
    pub fn vkCmdCopyImageToBuffer(commandBuffer: u64, srcImage: u64, srcImageLayout: u32, dstBuffer: u64, regionCount: u32, pRegions: usize)
    pub fn vkCmdBeginRenderPass(commandBuffer: u64, pRenderPassBegin: &VkRenderPassBeginInfo, contents: u32)
    pub fn vkCmdEndRenderPass(commandBuffer: u64)
    pub fn vkCmdSetViewport(commandBuffer: u64, firstViewport: u32, viewportCount: u32, pViewports: usize)
    pub fn vkCmdSetScissor(commandBuffer: u64, firstScissor: u32, scissorCount: u32, pScissors: usize)
    pub fn vkCmdResetQueryPool(commandBuffer: u64, queryPool: u64, firstQuery: u32, queryCount: u32)
    pub fn vkCmdWriteTimestamp(commandBuffer: u64, pipelineStage: u32, queryPool: u64, query: u32)
    pub fn vkCreateQueryPool(device: u64, pCreateInfo: &VkQueryPoolCreateInfo, pAllocator: usize, pQueryPool: &mut u64) -> i32
    pub fn vkDestroyQueryPool(device: u64, queryPool: u64, pAllocator: usize)
    pub fn vkGetQueryPoolResults(device: u64, queryPool: u64, firstQuery: u32, queryCount: u32, dataSize: usize, pData: usize, stride: u64, flags: u32) -> i32
    pub fn vkCreateFence(device: u64, pCreateInfo: &VkFenceCreateInfo, pAllocator: usize, pFence: &mut u64) -> i32
    pub fn vkDestroyFence(device: u64, fence: u64, pAllocator: usize)
    pub fn vkWaitForFences(device: u64, fenceCount: u32, pFences: usize, waitAll: u32, timeout: u64) -> i32
    pub fn vkResetFences(device: u64, fenceCount: u32, pFences: usize) -> i32
    pub fn vkGetFenceStatus(device: u64, fence: u64) -> i32
    pub fn vkCreateSemaphore(device: u64, pCreateInfo: &VkSemaphoreCreateInfo, pAllocator: usize, pSemaphore: &mut u64) -> i32
    pub fn vkDestroySemaphore(device: u64, semaphore: u64, pAllocator: usize)
    pub fn vkQueueSubmit(queue: u64, submitCount: u32, pSubmits: usize, fence: u64) -> i32
    pub fn vkQueueWaitIdle(queue: u64) -> i32
    pub fn vkDeviceWaitIdle(device: u64) -> i32
    pub fn vkGetPhysicalDeviceSurfaceSupportKHR(physicalDevice: u64, queueFamilyIndex: u32, surface: u64, pSupported: &mut u32) -> i32
    pub fn vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physicalDevice: u64, surface: u64, pSurfaceCapabilities: usize) -> i32
    pub fn vkGetPhysicalDeviceSurfaceFormatsKHR(physicalDevice: u64, surface: u64, pSurfaceFormatCount: &mut u32, pSurfaceFormats: usize) -> i32
    pub fn vkGetPhysicalDeviceSurfacePresentModesKHR(physicalDevice: u64, surface: u64, pPresentModeCount: &mut u32, pPresentModes: usize) -> i32
    pub fn vkCreateSwapchainKHR(device: u64, pCreateInfo: &VkSwapchainCreateInfoKHR, pAllocator: usize, pSwapchain: &mut u64) -> i32
    pub fn vkDestroySwapchainKHR(device: u64, swapchain: u64, pAllocator: usize)
    pub fn vkGetSwapchainImagesKHR(device: u64, swapchain: u64, pSwapchainImageCount: &mut u32, pSwapchainImages: usize) -> i32
    pub fn vkAcquireNextImageKHR(device: u64, swapchain: u64, timeout: u64, semaphore: u64, fence: u64, pImageIndex: &mut u32) -> i32
    pub fn vkQueuePresentKHR(queue: u64, pPresentInfo: &VkPresentInfoKHR) -> i32
    pub fn vkDestroySurfaceKHR(instance: u64, surface: u64, pAllocator: usize)
    pub fn vkCreateImageView(device: u64, pCreateInfo: &VkImageViewCreateInfo, pAllocator: usize, pView: &mut u64) -> i32
    pub fn vkDestroyImageView(device: u64, imageView: u64, pAllocator: usize)
    pub fn vkCreateRenderPass(device: u64, pCreateInfo: &VkRenderPassCreateInfo, pAllocator: usize, pRenderPass: usize) -> i32
    pub fn vkDestroyRenderPass(device: u64, renderPass: u64, pAllocator: usize)
    pub fn vkCreateFramebuffer(device: u64, pCreateInfo: &VkFramebufferCreateInfo, pAllocator: usize, pFramebuffer: &mut u64) -> i32
    pub fn vkDestroyFramebuffer(device: u64, framebuffer: u64, pAllocator: usize)
}
