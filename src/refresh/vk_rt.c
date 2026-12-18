/*
Copyright (C) 2026

This program is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 2 of the License, or
(at your option) any later version.
*/

// Vulkan ray tracing: device support, acceleration structures, reflection materials and the static lighting bake.

#include "vk_local.h"
#include "vk_spirv.h"

#if USE_VULKAN

#if USE_VULKAN_RAYTRACING
static void vk_rt_material_normalize(char *name)
{
    if (!Q_stricmpn(name, "textures/", 9))
        memmove(name, name + 9, strlen(name + 9) + 1);
    COM_StripExtension(name, name, MAX_TEXNAME);
}

const vk_rt_material_rule_t *vk_rt_material_rule(const char *name)
{
    char normalized[MAX_TEXNAME];
    if (!name)
        return NULL;
    // image names have a directory and an extension that may not fit
    if (!Q_stricmpn(name, "textures/", 9))
        name += 9;
    COM_StripExtension(normalized, name, sizeof(normalized));
    for (uint32_t i = 0; i < vk.world.rt_material_rule_count; i++) {
        if (!Q_stricmp(vk.world.rt_material_rules[i].name, normalized))
            return &vk.world.rt_material_rules[i];
    }
    return NULL;
}

// How much the world texture name reflects and how rough it is.
void vk_rt_material_values(const char *name, float *reflect, float *roughness)
{
    *reflect = 1.0f;
    *roughness = 0.5f;
    if (!vk.world.rt_material_file_loaded)
        return;
    const vk_rt_material_rule_t *rule = vk_rt_material_rule(name);
    if (rule) {
        *reflect = rule->reflect;
        *roughness = rule->roughness;
    } else {
        // Keep SSR useful on maps whose floor textures are not present in
        // the optional allowlist.  The shader's normal mask rejects walls;
        // liquids and other translucent faces are excluded separately.
        *reflect = 0.514f;
        *roughness = 0.70f;
    }
}

void vk_load_rt_materials(void)
{
    byte *data = NULL;
    int len = FS_LoadFile("materials/rt_reflections.mat", (void **)&data);
    vk.world.rt_material_rule_count = 0;
    vk.world.rt_material_file_loaded = len >= 0 && data != NULL;
    if (!vk.world.rt_material_file_loaded)
        return;

    char *cursor = (char *)data;
    char *line = cursor;
    vk_rt_material_rule_t *current = NULL;
    while (line && *line) {
        char *next = strchr(line, '\n');
        if (next)
            *next++ = 0;
        char *comment = strstr(line, "//");
        if (comment)
            *comment = 0;
        while (*line && isspace((unsigned char)*line))
            line++;
        char *end = line + strlen(line);
        while (end > line && isspace((unsigned char)end[-1]))
            *--end = 0;
        if (*line) {
            char key[32], value[64];
            if (line[strlen(line) - 1] == ':') {
                line[strlen(line) - 1] = 0;
                vk_rt_material_normalize(line);
                if (vk.world.rt_material_rule_count < VK_RT_MATERIAL_RULES) {
                    current = &vk.world.rt_material_rules[vk.world.rt_material_rule_count++];
                    memset(current, 0, sizeof(*current));
                    Q_strlcpy(current->name, line, sizeof(current->name));
                    current->reflect = 1.0f;
                    current->roughness = 0.5f;
                } else {
                    current = NULL;
                }
            } else if (current && sscanf(line, "%31s %63s", key, value) == 2) {
                float v = strtof(value, NULL);
                if (!Q_stricmp(key, "reflect"))
                    current->reflect = min(max(v, 0.0f), 1.0f);
                else if (!Q_stricmp(key, "roughness"))
                    current->roughness = min(max(v, 0.0f), 1.0f);
                else
                    Com_DPrintf("Unknown RT material key '%s'\n", key);
            }
        }
        line = next;
    }
    FS_FreeFile(data);
    Com_Printf("Vulkan RT materials: %u reflection rules loaded\n",
               vk.world.rt_material_rule_count);
}
#endif

#if USE_VULKAN_RAYTRACING
static VkDeviceAddress vk_buffer_device_address(VkBuffer buffer)
{
    VkBufferDeviceAddressInfo info = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO,
        .buffer = buffer,
    };
    return vk.GetBufferDeviceAddress(vk.device, &info);
}

void vk_rt_prefix_error(const char *stage)
{
    char detail[MAX_STRING_CHARS];
    Q_strlcpy(detail, Com_GetLastError(), sizeof(detail));
    Com_SetLastError(va("%s: %s", stage,
                        detail[0] ? detail : "unspecified Vulkan failure"));
}

void vk_destroy_acceleration_structure(vk_acceleration_structure_t *as)
{
    if (as->handle && vk.DestroyAccelerationStructureKHR)
        vk.DestroyAccelerationStructureKHR(vk.device, as->handle, NULL);
    as->handle = VK_NULL_HANDLE;
    vk_destroy_buffer(&as->storage);
}

bool vk_build_mesh_blas(vk_acceleration_structure_t *as,
                               const vk_buffer_t *vertices,
                               uint32_t vertex_count,
                               const vk_buffer_t *indices,
                               uint32_t index_count)
{
    if (!vk.raytracing_active || !vertices || !vertices->buffer ||
        !indices || !indices->buffer || vertex_count < 3 || index_count < 3)
        return true;

    VkAccelerationStructureGeometryKHR geometry = {
        .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR,
        .geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR,
        .flags = VK_GEOMETRY_OPAQUE_BIT_KHR,
        .geometry.triangles = {
            .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR,
            .vertexFormat = VK_FORMAT_R32G32B32_SFLOAT,
            .vertexData.deviceAddress = vk_buffer_device_address(vertices->buffer),
            .vertexStride = sizeof(vk_vertex_t),
            .maxVertex = vertex_count - 1,
            .indexType = VK_INDEX_TYPE_UINT32,
            .indexData.deviceAddress = vk_buffer_device_address(indices->buffer),
        },
    };
    if (!geometry.geometry.triangles.vertexData.deviceAddress ||
        !geometry.geometry.triangles.indexData.deviceAddress) {
        Com_SetLastError("BLAS vertex or index buffer has no device address");
        return false;
    }
    uint32_t primitive_count = index_count / 3;
    VkAccelerationStructureBuildGeometryInfoKHR build = {
        .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR,
        .type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR,
        .flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR,
        .mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR,
        .geometryCount = 1,
        .pGeometries = &geometry,
    };
    VkAccelerationStructureBuildSizesInfoKHR sizes = {
        .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR,
    };
    vk.GetAccelerationStructureBuildSizesKHR(
        vk.device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR,
        &build, &primitive_count, &sizes);

    vk_acceleration_structure_t created = { 0 };
    if (!sizes.accelerationStructureSize || !sizes.buildScratchSize) {
        Com_SetLastError("Vulkan returned empty BLAS build sizes");
        goto fail;
    }
    if (!vk_create_buffer(sizes.accelerationStructureSize,
                          VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR |
                          VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                          VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                          &created.storage.buffer, &created.storage.memory))
        goto fail;
    created.storage.size = sizes.accelerationStructureSize;

    VkAccelerationStructureCreateInfoKHR create_info = {
        .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR,
        .buffer = created.storage.buffer,
        .size = sizes.accelerationStructureSize,
        .type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR,
    };
    VkResult result = vk.CreateAccelerationStructureKHR(
        vk.device, &create_info, NULL, &created.handle);
    if (result != VK_SUCCESS) {
        vk_fail_result("vkCreateAccelerationStructureKHR", result);
        goto fail;
    }

    vk_buffer_t scratch = { 0 };
    if (!vk_create_buffer(sizes.buildScratchSize,
                          VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                          VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                          VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                          &scratch.buffer, &scratch.memory))
        goto fail;
    scratch.size = sizes.buildScratchSize;
    build.dstAccelerationStructure = created.handle;
    build.scratchData.deviceAddress = vk_buffer_device_address(scratch.buffer);
    if (!build.scratchData.deviceAddress) {
        Com_SetLastError("BLAS scratch buffer has no device address");
        vk_destroy_buffer(&scratch);
        goto fail;
    }
    VkAccelerationStructureBuildRangeInfoKHR range = {
        .primitiveCount = primitive_count,
    };
    const VkAccelerationStructureBuildRangeInfoKHR *ranges[] = { &range };
    VkCommandBuffer cmd;
    if (!vk_begin_immediate(&cmd)) {
        vk_destroy_buffer(&scratch);
        goto fail;
    }
    vk.CmdBuildAccelerationStructuresKHR(cmd, 1, &build, ranges);
    if (!vk_end_immediate(cmd)) {
        vk_destroy_buffer(&scratch);
        goto fail;
    }
    vk_destroy_buffer(&scratch);

    vk_destroy_acceleration_structure(as);
    *as = created;
    return true;

fail:
    vk_destroy_acceleration_structure(&created);
    return false;
}

bool vk_build_world_tlas(void)
{
    if (!vk.raytracing_active || !vk.world.rt_blas.handle)
        return true;

    VkAccelerationStructureDeviceAddressInfoKHR address_info = {
        .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR,
        .accelerationStructure = vk.world.rt_blas.handle,
    };
    VkDeviceAddress blas_address =
        vk.GetAccelerationStructureDeviceAddressKHR(vk.device, &address_info);
    if (!blas_address) {
        Com_SetLastError("World BLAS has no device address");
        return false;
    }

    VkAccelerationStructureInstanceKHR instance = {
        .transform = { .matrix = {
            { 1.0f, 0.0f, 0.0f, 0.0f },
            { 0.0f, 1.0f, 0.0f, 0.0f },
            { 0.0f, 0.0f, 1.0f, 0.0f },
        } },
        .instanceCustomIndex = 0,
        .mask = 0xff,
        .instanceShaderBindingTableRecordOffset = 0,
        .flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR,
        .accelerationStructureReference = blas_address,
    };
    VkBufferUsageFlags instance_usage =
        VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT |
        VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR;
    if (!vk_upload_buffer(&vk.rt_instance_buffer, &instance, sizeof(instance),
                          instance_usage))
        return false;

    VkAccelerationStructureGeometryKHR geometry = {
        .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR,
        .geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR,
        .geometry.instances = {
            .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR,
            .arrayOfPointers = VK_FALSE,
            .data.deviceAddress =
                vk_buffer_device_address(vk.rt_instance_buffer.buffer),
        },
    };
    uint32_t primitive_count = 1;
    VkAccelerationStructureBuildGeometryInfoKHR build = {
        .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR,
        .type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR,
        .flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR,
        .mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR,
        .geometryCount = 1,
        .pGeometries = &geometry,
    };
    VkAccelerationStructureBuildSizesInfoKHR sizes = {
        .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR,
    };
    vk.GetAccelerationStructureBuildSizesKHR(
        vk.device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR,
        &build, &primitive_count, &sizes);

    vk_acceleration_structure_t created = { 0 };
    vk_buffer_t scratch = { 0 };
    if (!sizes.accelerationStructureSize || !sizes.buildScratchSize) {
        Com_SetLastError("Vulkan returned empty TLAS build sizes");
        goto fail;
    }
    if (!vk_create_buffer(sizes.accelerationStructureSize,
                          VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR |
                          VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                          VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                          &created.storage.buffer, &created.storage.memory))
        goto fail;
    created.storage.size = sizes.accelerationStructureSize;
    VkAccelerationStructureCreateInfoKHR create_info = {
        .sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR,
        .buffer = created.storage.buffer,
        .size = sizes.accelerationStructureSize,
        .type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR,
    };
    VkResult result = vk.CreateAccelerationStructureKHR(
        vk.device, &create_info, NULL, &created.handle);
    if (result != VK_SUCCESS) {
        vk_fail_result("vkCreateAccelerationStructureKHR(TLAS)", result);
        goto fail;
    }
    if (!vk_create_buffer(sizes.buildScratchSize,
                          VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                          VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                          VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                          &scratch.buffer, &scratch.memory))
        goto fail;
    scratch.size = sizes.buildScratchSize;
    build.dstAccelerationStructure = created.handle;
    build.scratchData.deviceAddress = vk_buffer_device_address(scratch.buffer);
    if (!build.scratchData.deviceAddress) {
        Com_SetLastError("TLAS scratch buffer has no device address");
        goto fail;
    }
    VkAccelerationStructureBuildRangeInfoKHR range = {
        .primitiveCount = primitive_count,
    };
    const VkAccelerationStructureBuildRangeInfoKHR *ranges[] = { &range };
    VkCommandBuffer cmd;
    if (!vk_begin_immediate(&cmd))
        goto fail;
    vk.CmdBuildAccelerationStructuresKHR(cmd, 1, &build, ranges);
    if (!vk_end_immediate(cmd))
        goto fail;
    vk_destroy_buffer(&scratch);

    vk_destroy_acceleration_structure(&vk.rt_tlas);
    vk.rt_tlas = created;
    VkWriteDescriptorSetAccelerationStructureKHR as_write = {
        .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR,
        .accelerationStructureCount = 1,
        .pAccelerationStructures = &vk.rt_tlas.handle,
    };
    VkWriteDescriptorSet write = {
        .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
        .pNext = &as_write,
        .dstSet = vk.rt_descriptor_set,
        .dstBinding = 0,
        .descriptorCount = 1,
        .descriptorType = VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR,
    };
    vk.UpdateDescriptorSets(vk.device, 1, &write, 0, NULL);
    return true;

fail:
    vk_destroy_buffer(&scratch);
    vk_destroy_acceleration_structure(&created);
    return false;
}
#endif

#if USE_VULKAN_RAYTRACING
typedef struct {
    uint32_t ao_samples;
    uint32_t emissive_samples;
    uint32_t atlas_width;
    uint32_t seed;
} vk_rt_ao_push_t;

// A pipeline that draws the world's faces into an atlas, at their place in
// the lightmap atlas, for what is baked once per map: the static lighting
// (RGBA8) and the contact shadows (R8).
static bool vk_create_rt_bake_pipeline(VkFormat format,
                                       const uint32_t *frag_spv,
                                       size_t frag_size,
                                       VkRenderPass *render_pass,
                                       VkPipelineLayout *pipeline_layout,
                                       VkPipeline *pipeline)
{
    if (*pipeline && *render_pass && *pipeline_layout)
        return true;
    if (*pipeline) {
        vk.DestroyPipeline(vk.device, *pipeline, NULL);
        *pipeline = VK_NULL_HANDLE;
    }
    if (*pipeline_layout) {
        vk.DestroyPipelineLayout(vk.device, *pipeline_layout, NULL);
        *pipeline_layout = VK_NULL_HANDLE;
    }
    if (*render_pass) {
        vk.DestroyRenderPass(vk.device, *render_pass, NULL);
        *render_pass = VK_NULL_HANDLE;
    }

    VkAttachmentDescription attachment = {
        .format = format,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
        .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
        .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
        .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        .finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
    };
    VkAttachmentReference color_ref = {
        .attachment = 0,
        .layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
    };
    VkSubpassDescription subpass = {
        .pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS,
        .colorAttachmentCount = 1,
        .pColorAttachments = &color_ref,
    };
    VkSubpassDependency dependencies[] = {
        {
            .srcSubpass = VK_SUBPASS_EXTERNAL,
            .dstSubpass = 0,
            .srcStageMask = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
            .dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
        },
        {
            .srcSubpass = 0,
            .dstSubpass = VK_SUBPASS_EXTERNAL,
            .srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            .dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
            .srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            .dstAccessMask = VK_ACCESS_SHADER_READ_BIT,
        },
    };
    VkRenderPassCreateInfo render_pass_info = {
        .sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO,
        .attachmentCount = 1,
        .pAttachments = &attachment,
        .subpassCount = 1,
        .pSubpasses = &subpass,
        .dependencyCount = q_countof(dependencies),
        .pDependencies = dependencies,
    };
    VkResult result = vk.CreateRenderPass(vk.device, &render_pass_info, NULL,
                                          render_pass);
    if (result != VK_SUCCESS)
        return vk_fail_result("vkCreateRenderPass(rt_bake)", result);

    VkPushConstantRange push_range = {
        .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT,
        .size = sizeof(vk_rt_ao_push_t),
    };
    VkPipelineLayoutCreateInfo layout_info = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1,
        .pSetLayouts = &vk.rt_set_layout,
        .pushConstantRangeCount = 1,
        .pPushConstantRanges = &push_range,
    };
    result = vk.CreatePipelineLayout(vk.device, &layout_info, NULL,
                                     pipeline_layout);
    if (result != VK_SUCCESS)
        return vk_fail_result("vkCreatePipelineLayout(rt_bake)", result);

    VkShaderModule vert = vk_create_shader_module(vk_rt_ao_bake_vert_spv,
                                                  sizeof(vk_rt_ao_bake_vert_spv));
    VkShaderModule frag = vk_create_shader_module(frag_spv, frag_size);
    if (!vert || !frag) {
        if (vert)
            vk.DestroyShaderModule(vk.device, vert, NULL);
        if (frag)
            vk.DestroyShaderModule(vk.device, frag, NULL);
        return false;
    }
    VkPipelineShaderStageCreateInfo stages[] = {
        {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_VERTEX_BIT,
            .module = vert,
            .pName = "main",
        },
        {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
            .module = frag,
            .pName = "main",
        },
    };
    VkVertexInputBindingDescription binding = {
        .binding = 0,
        .stride = sizeof(vk_rt_bake_vertex_t),
        .inputRate = VK_VERTEX_INPUT_RATE_VERTEX,
    };
    VkVertexInputAttributeDescription attributes[] = {
        {
            .location = 0,
            .binding = 0,
            .format = VK_FORMAT_R32G32B32_SFLOAT,
            .offset = offsetof(vk_rt_bake_vertex_t, position),
        },
        {
            .location = 1,
            .binding = 0,
            .format = VK_FORMAT_R32G32B32_SFLOAT,
            .offset = offsetof(vk_rt_bake_vertex_t, normal),
        },
        {
            .location = 2,
            .binding = 0,
            .format = VK_FORMAT_R32G32_SFLOAT,
            .offset = offsetof(vk_rt_bake_vertex_t, uv),
        },
        {
            .location = 3,
            .binding = 0,
            .format = VK_FORMAT_R32G32_UINT,
            .offset = offsetof(vk_rt_bake_vertex_t, rt_data),
        },
    };
    VkPipelineVertexInputStateCreateInfo vertex_input = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
        .vertexBindingDescriptionCount = 1,
        .pVertexBindingDescriptions = &binding,
        .vertexAttributeDescriptionCount = q_countof(attributes),
        .pVertexAttributeDescriptions = attributes,
    };
    VkPipelineInputAssemblyStateCreateInfo input_assembly = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
    };
    VkPipelineViewportStateCreateInfo viewport_state = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
        .viewportCount = 1,
        .scissorCount = 1,
    };
    VkPipelineRasterizationStateCreateInfo raster = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .polygonMode = VK_POLYGON_MODE_FILL,
        .cullMode = VK_CULL_MODE_NONE,
        .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE,
        .lineWidth = 1.0f,
    };
    VkPipelineMultisampleStateCreateInfo multisample = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
    };
    VkPipelineColorBlendAttachmentState blend_attachment = {
        .colorWriteMask = VK_COLOR_COMPONENT_R_BIT |
                          VK_COLOR_COMPONENT_G_BIT |
                          VK_COLOR_COMPONENT_B_BIT |
                          VK_COLOR_COMPONENT_A_BIT,
    };
    VkPipelineColorBlendStateCreateInfo blend = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .attachmentCount = 1,
        .pAttachments = &blend_attachment,
    };
    VkDynamicState dynamic_states[] = {
        VK_DYNAMIC_STATE_VIEWPORT,
        VK_DYNAMIC_STATE_SCISSOR,
    };
    VkPipelineDynamicStateCreateInfo dynamic = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
        .dynamicStateCount = q_countof(dynamic_states),
        .pDynamicStates = dynamic_states,
    };
    VkGraphicsPipelineCreateInfo pipeline_info = {
        .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
        .stageCount = q_countof(stages),
        .pStages = stages,
        .pVertexInputState = &vertex_input,
        .pInputAssemblyState = &input_assembly,
        .pViewportState = &viewport_state,
        .pRasterizationState = &raster,
        .pMultisampleState = &multisample,
        .pColorBlendState = &blend,
        .pDynamicState = &dynamic,
        .layout = *pipeline_layout,
        .renderPass = *render_pass,
    };
    result = vk.CreateGraphicsPipelines(vk.device, VK_NULL_HANDLE, 1,
                                        &pipeline_info, NULL,
                                        pipeline);
    vk.DestroyShaderModule(vk.device, frag, NULL);
    vk.DestroyShaderModule(vk.device, vert, NULL);
    if (result != VK_SUCCESS)
        return vk_fail_result("vkCreateGraphicsPipelines(rt_bake)", result);
    return true;
}

static bool vk_create_rt_ao_pipeline(void)
{
    return vk_create_rt_bake_pipeline(VK_FORMAT_R8G8B8A8_UNORM,
        vk_rt_ao_bake_frag_spv, sizeof(vk_rt_ao_bake_frag_spv),
        &vk.rt_ao_render_pass, &vk.rt_ao_pipeline_layout, &vk.rt_ao_pipeline);
}

static bool vk_create_rt_contact_pipeline(void)
{
    return vk_create_rt_bake_pipeline(VK_FORMAT_R8_UNORM,
        vk_rt_contact_bake_frag_spv, sizeof(vk_rt_contact_bake_frag_spv),
        &vk.rt_contact_render_pass, &vk.rt_contact_pipeline_layout,
        &vk.rt_contact_pipeline);
}

bool vk_world_face_is_inline(const bsp_t *bsp, const mface_t *face)
{
    for (int i = 1; i < bsp->nummodels; i++) {
        const mmodel_t *model = &bsp->models[i];
        if (face >= model->firstface && face < model->firstface + model->numfaces)
            return true;
    }
    return false;
}

// The baked static lighting (binding 2) and contact shadows (binding 4),
// or the lightmap atlas as a stand-in that the shaders do not read when
// nothing was baked.
void vk_update_rt_ao_descriptor(void)
{
    VkImageView view = vk.world.rt_ao_ready ? vk.world.rt_ao_texture.view :
        vk.world.pixel_lightmap_texture.view;
    VkImageView contact_view = vk.world.rt_contact_ready ?
        vk.world.rt_contact_texture.view : view;
    if (!vk.rt_descriptor_set || !view || !vk.postprocess_sampler)
        return;

    VkDescriptorImageInfo image_info[2] = {
        {
            .sampler = vk.postprocess_sampler,
            .imageView = view,
            .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        },
        {
            .sampler = vk.postprocess_sampler,
            .imageView = contact_view,
            .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        },
    };
    VkWriteDescriptorSet writes[2] = {
        {
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            .dstSet = vk.rt_descriptor_set,
            .dstBinding = 2,
            .descriptorCount = 1,
            .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
            .pImageInfo = &image_info[0],
        },
        {
            .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
            .dstSet = vk.rt_descriptor_set,
            .dstBinding = 4,
            .descriptorCount = 1,
            .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
            .pImageInfo = &image_info[1],
        },
    };
    vk.UpdateDescriptorSets(vk.device, 2, writes, 0, NULL);
}

static void vk_rt_static_image_barrier(VkCommandBuffer cmd, VkImage image,
                                       VkImageLayout old_layout,
                                       VkImageLayout new_layout,
                                       VkAccessFlags src_access,
                                       VkAccessFlags dst_access,
                                       VkPipelineStageFlags src_stage,
                                       VkPipelineStageFlags dst_stage)
{
    VkImageMemoryBarrier barrier = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
        .srcAccessMask = src_access,
        .dstAccessMask = dst_access,
        .oldLayout = old_layout,
        .newLayout = new_layout,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = image,
        .subresourceRange = {
            .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
            .baseMipLevel = 0,
            .levelCount = 1,
            .baseArrayLayer = 0,
            .layerCount = 1,
        },
    };
    vk.CmdPipelineBarrier(cmd, src_stage, dst_stage, 0, 0, NULL, 0, NULL,
                          1, &barrier);
}

static bool vk_read_rt_static_stats(uint32_t width, uint32_t height)
{
    VkDeviceSize size = (VkDeviceSize)width * height * 4;
    vk_buffer_t readback = { 0 };
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    void *mapped = NULL;
    bool ok = false;

    if (!size || !vk.world.rt_ao_texture.image ||
        !vk_create_buffer(size, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                          VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                          &readback.buffer, &readback.memory))
        return false;
    readback.size = size;

    if (!vk_begin_immediate(&cmd))
        goto out;
    vk_rt_static_image_barrier(cmd, vk.world.rt_ao_texture.image,
        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_READ_BIT,
        VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkBufferImageCopy copy = {
        .imageSubresource = {
            .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
            .layerCount = 1,
        },
        .imageExtent = { width, height, 1 },
    };
    vk.CmdCopyImageToBuffer(cmd, vk.world.rt_ao_texture.image,
                            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                            readback.buffer, 1, &copy);
    vk_rt_static_image_barrier(cmd, vk.world.rt_ao_texture.image,
        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_SHADER_READ_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    if (!vk_end_immediate(cmd)) {
        cmd = VK_NULL_HANDLE;
        goto out;
    }
    cmd = VK_NULL_HANDLE;

    VkResult result = vk.MapMemory(vk.device, readback.memory, 0, size, 0,
                                   &mapped);
    if (result != VK_SUCCESS) {
        vk_fail_result("vkMapMemory(RT static readback)", result);
        goto out;
    }

    const byte *pixels = mapped;
    uint64_t pixel_count = (uint64_t)width * height;
    uint32_t coverage = 0, occluded = 0, emissive = 0;
    byte ao_peak = 0, emissive_peak = 0;
    for (uint64_t i = 0; i < pixel_count; i++, pixels += 4) {
        if (!pixels[3])
            continue;
        coverage++;
        // Alpha zero is reserved for uncovered atlas space. Valid AO uses
        // 1..255 and is decoded back to 0..1 in the world shader.
        byte ao = pixels[3] - 1;
        if (ao) {
            occluded++;
            ao_peak = max(ao_peak, ao);
        }
        byte peak = max(pixels[0], max(pixels[1], pixels[2]));
        if (peak) {
            emissive++;
            emissive_peak = max(emissive_peak, peak);
        }
    }
    vk.world.rt_coverage_texels = coverage;
    vk.world.rt_occluded_texels = occluded;
    vk.world.rt_emissive_texels = emissive;
    vk.world.rt_ao_peak = ao_peak;
    vk.world.rt_emissive_peak = emissive_peak;
    ok = true;

out:
    if (mapped)
        vk.UnmapMemory(vk.device, readback.memory);
    if (cmd)
        vk.FreeCommandBuffers(vk.device, vk.command_pool, 1, &cmd);
    vk_destroy_buffer(&readback);
    return ok;
}

// Contact shadows of the world (gl_contact_shadows), baked into an atlas
// four times as fine as the lightmap atlas: what vk_world_pixel_rt.frag
// traced for every pixel of every frame, 8 rays and sometimes one more,
// is the same each time for the world, which does not move. At 1440p it
// cost about 5 ms a frame; here it is traced once for each texel, 4 units
// apart. Without the bake the pixels trace their own as before.
#define VK_RT_CONTACT_SCALE 4

static void vk_destroy_rt_contact_bake(void)
{
    if (vk.world.rt_contact_framebuffer) {
        vk.DestroyFramebuffer(vk.device, vk.world.rt_contact_framebuffer, NULL);
        vk.world.rt_contact_framebuffer = VK_NULL_HANDLE;
    }
    vk_destroy_texture_resource(&vk.world.rt_contact_texture);
    vk.world.rt_contact_ready = false;
    vk.world.rt_contact_msec = 0;
}

static bool vk_bake_world_rt_contact(const vk_mesh_t *mesh,
                                     uint32_t index_count)
{
    vk_destroy_rt_contact_bake();
    uint64_t start = vk_time_usec();
    uint32_t limit = min(vk.physical_device_properties.limits.maxImageDimension2D,
                         8192u);
    uint32_t width = min(vk.world.pixel_lightmap_texture.width *
                         VK_RT_CONTACT_SCALE, limit);
    uint32_t height = min(vk.world.pixel_lightmap_texture.height *
                          VK_RT_CONTACT_SCALE, limit);
    if (!width || !height || !index_count)
        return false;

    if (!vk_create_rt_contact_pipeline() ||
        !vk_create_color_target(&vk.world.rt_contact_texture, width, height,
                                VK_FORMAT_R8_UNORM, 0))
        goto fail;

    VkFramebufferCreateInfo framebuffer_info = {
        .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
        .renderPass = vk.rt_contact_render_pass,
        .attachmentCount = 1,
        .pAttachments = &vk.world.rt_contact_texture.view,
        .width = width,
        .height = height,
        .layers = 1,
    };
    VkResult result = vk.CreateFramebuffer(vk.device, &framebuffer_info, NULL,
                                           &vk.world.rt_contact_framebuffer);
    if (result != VK_SUCCESS) {
        vk_fail_result("vkCreateFramebuffer(rt_contact)", result);
        goto fail;
    }

    VkCommandBuffer cmd;
    if (!vk_begin_immediate(&cmd))
        goto fail;
    VkClearValue clear = {
        .color = { .float32 = { 0.0f, 0.0f, 0.0f, 0.0f } }
    };
    VkRenderPassBeginInfo begin = {
        .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
        .renderPass = vk.rt_contact_render_pass,
        .framebuffer = vk.world.rt_contact_framebuffer,
        .renderArea.extent = { width, height },
        .clearValueCount = 1,
        .pClearValues = &clear,
    };
    VkViewport viewport = {
        .width = width,
        .height = height,
        .minDepth = 0.0f,
        .maxDepth = 1.0f,
    };
    VkRect2D scissor = { .extent = { width, height } };
    VkDeviceSize offset = 0;
    vk.CmdBeginRenderPass(cmd, &begin, VK_SUBPASS_CONTENTS_INLINE);
    vk.CmdSetViewport(cmd, 0, 1, &viewport);
    vk.CmdSetScissor(cmd, 0, 1, &scissor);
    vk.CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                       vk.rt_contact_pipeline);
    vk_bind_rt_descriptor(cmd, vk.rt_contact_pipeline_layout, 0);
    vk.CmdBindVertexBuffers(cmd, 0, 1, &mesh->vertices.buffer, &offset);
    vk.CmdBindIndexBuffer(cmd, mesh->indices.buffer, 0, VK_INDEX_TYPE_UINT32);
    // 8 rays, reaching as far as vk_update_rt_capsules() says
    vk_rt_ao_push_t push = {
        .ao_samples = 8,
        .emissive_samples = 56,
        .atlas_width = width,
    };
    vk.CmdPushConstants(cmd, vk.rt_contact_pipeline_layout,
                        VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), &push);
    vk.CmdDrawIndexed(cmd, index_count, 1, 0, 0, 0);
    vk.CmdEndRenderPass(cmd);
    if (!vk_end_immediate(cmd))
        goto fail;

    vk.world.rt_contact_msec = (uint32_t)((vk_time_usec() - start + 500) / 1000);
    vk.world.rt_contact_ready = true;
    Com_Printf("Vulkan RT contact shadows: baked %ux%u atlas, %.1f MiB, "
               "%u ms\n", width, height,
               (double)width * height / (1024.0 * 1024.0),
               vk.world.rt_contact_msec);
    return true;

fail:
    Com_WPrintf("Couldn't bake Vulkan RT contact shadows: %s; tracing them "
                "per pixel\n", Com_GetLastError());
    vk_destroy_rt_contact_bake();
    return false;
}

bool vk_bake_world_rt_ao(const bsp_t *bsp,
                                const vk_world_face_t *faces,
                                uint32_t face_count,
                                const vk_vertex_t *vertices,
                                const uint32_t *indices,
                                const float *lmuv_data)
{
    vk.world.rt_ao_ready = false;
    vk.world.rt_ao_samples = 0;
    vk.world.rt_emissive_samples = 0;
    vk.world.rt_bake_msec = 0;
    vk.world.rt_coverage_texels = 0;
    vk.world.rt_occluded_texels = 0;
    vk.world.rt_emissive_texels = 0;
    vk.world.rt_ao_peak = 0;
    vk.world.rt_emissive_peak = 0;
    if (!vk.raytracing_active || !vk.rt_tlas.handle || !bsp || !faces ||
        !face_count || !vertices || !indices || !lmuv_data ||
        !vk.world.pixel_lightmap_texture.width ||
        !vk.world.pixel_lightmap_texture.height) {
        Com_SetLastError("Pixel-lightmap data is unavailable for RT static lighting");
        return false;
    }
    uint64_t bake_start = vk_time_usec();

    VkFormatProperties properties;
    vk.GetPhysicalDeviceFormatProperties(vk.physical_device,
                                         VK_FORMAT_R8G8B8A8_UNORM, &properties);
    VkFormatFeatureFlags required = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT |
        VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
    if ((properties.optimalTilingFeatures & required) != required) {
        Com_SetLastError("RGBA8 RT lighting atlas is not supported as a sampled color target");
        return false;
    }

    uint32_t atlas_width = min(vk.world.pixel_lightmap_texture.width, 2048u);
    uint32_t atlas_height = min(vk.world.pixel_lightmap_texture.height, 2048u);
    uint32_t bake_vertex_count = 0;
    uint32_t bake_index_count = 0;
    uint64_t valid_texels = 0;
    uint64_t lit_texels = 0;
    double area_scale = ((double)atlas_width /
                         vk.world.pixel_lightmap_texture.width) *
                        ((double)atlas_height /
                         vk.world.pixel_lightmap_texture.height);
    for (uint32_t i = 0; i < face_count; i++) {
        const vk_world_face_t *face = &faces[i];
        if (!face->face || !face->pixel_lm_w || !face->pixel_lm_h ||
            (face->face->drawflags & SURF_TRANS_MASK) ||
            vk_world_face_is_inline(bsp, face->face))
            continue;
        bake_vertex_count += face->edge_count;
        bake_index_count += face->index_count;
        valid_texels += max((uint64_t)((double)face->pixel_lm_w *
                                      face->pixel_lm_h * area_scale), 1u);
        if (face->rt_light_count)
            lit_texels += max((uint64_t)((double)face->pixel_lm_w *
                                        face->pixel_lm_h * area_scale), 1u);
    }
    if (!bake_vertex_count || !bake_index_count || !valid_texels) {
        Com_SetLastError("No lightmapped opaque world triangles for RT static lighting");
        return false;
    }

    uint32_t ao_samples = (uint32_t)(4194304ull / valid_texels);
    ao_samples = Q_clip(ao_samples, 1u, 4u);
    uint32_t emissive_samples = lit_texels ?
        Q_clip((uint32_t)(4194304ull / lit_texels), 1u, 2u) : 0u;
    vk_rt_bake_vertex_t *bake_vertices =
        Z_Mallocz((size_t)bake_vertex_count * sizeof(*bake_vertices));
    uint32_t *bake_indices =
        Z_Malloc((size_t)bake_index_count * sizeof(*bake_indices));
    uint32_t dst_vertex = 0;
    uint32_t dst_index = 0;

    for (uint32_t i = 0; i < face_count; i++) {
        const vk_world_face_t *face = &faces[i];
        if (!face->face || !face->pixel_lm_w || !face->pixel_lm_h ||
            (face->face->drawflags & SURF_TRANS_MASK) ||
            vk_world_face_is_inline(bsp, face->face))
            continue;

        vec3_t normal;
        VectorCopy(face->face->plane->normal, normal);
        if (face->face->drawflags & DSURF_PLANEBACK)
            VectorNegate(normal, normal);
        VectorNormalize(normal);
        float center_uv[2] = { 0.0f, 0.0f };
        for (uint32_t j = 0; j < face->edge_count; j++) {
            uint32_t source = face->first_vertex + j;
            center_uv[0] += lmuv_data[source * 2 + 0];
            center_uv[1] += lmuv_data[source * 2 + 1];
        }
        center_uv[0] /= face->edge_count;
        center_uv[1] /= face->edge_count;
        float min_radius = 1.0e30f;
        for (uint32_t j = 0; j < face->edge_count; j++) {
            uint32_t source = face->first_vertex + j;
            float dx = (lmuv_data[source * 2 + 0] - center_uv[0]) * atlas_width;
            float dy = (lmuv_data[source * 2 + 1] - center_uv[1]) * atlas_height;
            min_radius = min(min_radius, sqrtf(dx * dx + dy * dy));
        }
        float expansion = 1.0f + 1.0f / max(min_radius, 4.0f);
        expansion = min(expansion, 1.25f);
        uint32_t base_vertex = dst_vertex;
        for (uint32_t j = 0; j < face->edge_count; j++) {
            uint32_t source = face->first_vertex + j;
            vk_rt_bake_vertex_t *dst = &bake_vertices[dst_vertex++];
            for (int axis = 0; axis < 3; axis++) {
                dst->position[axis] = face->center[axis] +
                    (vertices[source].position[axis] - face->center[axis]) *
                    expansion;
                dst->normal[axis] = normal[axis];
            }
            dst->uv[0] = center_uv[0] +
                (lmuv_data[source * 2 + 0] - center_uv[0]) * expansion;
            dst->uv[1] = center_uv[1] +
                (lmuv_data[source * 2 + 1] - center_uv[1]) * expansion;
            dst->rt_data[0] = face->rt_light_offset;
            dst->rt_data[1] = face->rt_light_count;
        }
        for (uint32_t j = 0; j < face->index_count; j++) {
            uint32_t source = indices[face->first_index + j];
            if (source < face->first_vertex ||
                source >= face->first_vertex + face->edge_count)
                continue;
            bake_indices[dst_index++] = base_vertex +
                source - face->first_vertex;
        }
    }

    vk_mesh_t bake_mesh = { 0 };
    bool ok = dst_vertex && dst_index &&
        vk_upload_buffer(&bake_mesh.vertices, bake_vertices,
                         (VkDeviceSize)dst_vertex * sizeof(*bake_vertices),
                         VK_BUFFER_USAGE_VERTEX_BUFFER_BIT) &&
        vk_upload_buffer(&bake_mesh.indices, bake_indices,
                         (VkDeviceSize)dst_index * sizeof(*bake_indices),
                         VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
    bake_mesh.vertex_count = ok ? dst_vertex : 0;
    bake_mesh.index_count = ok ? dst_index : 0;
    Z_Free(bake_indices);
    Z_Free(bake_vertices);
    if (!ok)
        goto fail;

    if (!vk_create_rt_ao_pipeline() ||
        !vk_create_color_target(&vk.world.rt_ao_texture, atlas_width,
                                atlas_height, VK_FORMAT_R8G8B8A8_UNORM,
                                VK_IMAGE_USAGE_TRANSFER_SRC_BIT))
        goto fail;

    VkFramebufferCreateInfo framebuffer_info = {
        .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
        .renderPass = vk.rt_ao_render_pass,
        .attachmentCount = 1,
        .pAttachments = &vk.world.rt_ao_texture.view,
        .width = atlas_width,
        .height = atlas_height,
        .layers = 1,
    };
    VkResult result = vk.CreateFramebuffer(vk.device, &framebuffer_info, NULL,
                                           &vk.world.rt_ao_framebuffer);
    if (result != VK_SUCCESS) {
        vk_fail_result("vkCreateFramebuffer(rt_ao)", result);
        goto fail;
    }

    VkCommandBuffer cmd;
    if (!vk_begin_immediate(&cmd))
        goto fail;
    VkClearValue clear = {
        .color = { .float32 = { 0.0f, 0.0f, 0.0f, 0.0f } }
    };
    VkRenderPassBeginInfo begin = {
        .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
        .renderPass = vk.rt_ao_render_pass,
        .framebuffer = vk.world.rt_ao_framebuffer,
        .renderArea.extent = { atlas_width, atlas_height },
        .clearValueCount = 1,
        .pClearValues = &clear,
    };
    VkViewport viewport = {
        .width = atlas_width,
        .height = atlas_height,
        .minDepth = 0.0f,
        .maxDepth = 1.0f,
    };
    VkRect2D scissor = { .extent = { atlas_width, atlas_height } };
    VkDeviceSize offset = 0;
    vk.CmdBeginRenderPass(cmd, &begin, VK_SUBPASS_CONTENTS_INLINE);
    vk.CmdSetViewport(cmd, 0, 1, &viewport);
    vk.CmdSetScissor(cmd, 0, 1, &scissor);
    vk.CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, vk.rt_ao_pipeline);
    vk_bind_rt_descriptor(cmd, vk.rt_ao_pipeline_layout, 0);
    vk.CmdBindVertexBuffers(cmd, 0, 1, &bake_mesh.vertices.buffer, &offset);
    vk.CmdBindIndexBuffer(cmd, bake_mesh.indices.buffer, 0,
                          VK_INDEX_TYPE_UINT32);
    vk_rt_ao_push_t push = {
        .ao_samples = ao_samples,
        .emissive_samples = emissive_samples,
        .atlas_width = atlas_width,
        .seed = 0x51f15e5du,
    };
    vk.CmdPushConstants(cmd, vk.rt_ao_pipeline_layout,
                        VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), &push);
    vk.CmdDrawIndexed(cmd, dst_index, 1, 0, 0, 0);
    vk.CmdEndRenderPass(cmd);
    if (!vk_end_immediate(cmd))
        goto fail;

    if (!vk_read_rt_static_stats(atlas_width, atlas_height))
        goto fail;
    if (!vk.world.rt_coverage_texels) {
        Com_SetLastError("RT static atlas contains no rasterized texels");
        goto fail;
    }

    vk_bake_world_rt_contact(&bake_mesh, dst_index);
    vk_destroy_mesh(&bake_mesh);
    vk.world.rt_ao_samples = ao_samples;
    vk.world.rt_emissive_samples = emissive_samples;
    vk.world.rt_bake_msec = (uint32_t)((vk_time_usec() - bake_start + 500) /
                                       1000);
    vk.world.rt_ao_ready = true;
    vk_update_rt_ao_descriptor();
    double ray_count = ((double)valid_texels * ao_samples +
                        (double)lit_texels * emissive_samples) / 1000000.0;
    Com_Printf("Vulkan RT static lighting: baked %ux%u RGBA atlas, "
               "AO %u + emissive %u samples/texel, %u sources, "
               "%u triangles, %.2fM rays, %.1f MiB, %u ms; "
               "coverage %u, AO %u peak %u, emissive %u peak %u\n",
               atlas_width, atlas_height, ao_samples, emissive_samples,
               vk.world.surface_light_count, dst_index / 3, ray_count,
               (double)atlas_width * atlas_height * 4.0 / (1024.0 * 1024.0),
               vk.world.rt_bake_msec, vk.world.rt_coverage_texels,
               vk.world.rt_occluded_texels, vk.world.rt_ao_peak,
               vk.world.rt_emissive_texels, vk.world.rt_emissive_peak);
    return true;

fail:
    vk_destroy_mesh(&bake_mesh);
    if (vk.world.rt_ao_framebuffer) {
        vk.DestroyFramebuffer(vk.device, vk.world.rt_ao_framebuffer, NULL);
        vk.world.rt_ao_framebuffer = VK_NULL_HANDLE;
    }
    vk_destroy_texture_resource(&vk.world.rt_ao_texture);
    vk.world.rt_ao_samples = 0;
    vk.world.rt_emissive_samples = 0;
    vk.world.rt_bake_msec = 0;
    vk.world.rt_coverage_texels = 0;
    vk.world.rt_occluded_texels = 0;
    vk.world.rt_emissive_texels = 0;
    vk.world.rt_ao_peak = 0;
    vk.world.rt_emissive_peak = 0;
    vk.world.rt_ao_ready = false;
    vk_update_rt_ao_descriptor();
    return false;
}
#endif

#if USE_VULKAN_RAYTRACING
static bool vk_device_has_extensions(const char *const *required,
                                     uint32_t required_count)
{
    uint32_t count = 0;
    VkResult result = vk.EnumerateDeviceExtensionProperties(
        vk.physical_device, NULL, &count, NULL);
    if (result != VK_SUCCESS || !count)
        return false;

    VkExtensionProperties *available = Z_Malloc(sizeof(*available) * count);
    result = vk.EnumerateDeviceExtensionProperties(
        vk.physical_device, NULL, &count, available);
    if (result != VK_SUCCESS) {
        Z_Free(available);
        return false;
    }

    bool found_all = true;
    for (uint32_t i = 0; i < required_count; i++) {
        bool found = false;
        for (uint32_t j = 0; j < count; j++) {
            if (!strcmp(required[i], available[j].extensionName)) {
                found = true;
                break;
            }
        }
        if (!found) {
            found_all = false;
            break;
        }
    }

    Z_Free(available);
    return found_all;
}

void vk_probe_raytracing(void)
{
    vk.raytracing_supported = false;
    vk.raytracing_active = false;
    vk.raytracing_quad_sharing = false;
    vk.raytracing_reason[0] = '\0';

    if (vk.instance_api_version < VK_API_VERSION_1_2 ||
        !vk.GetPhysicalDeviceFeatures2 || !vk.GetPhysicalDeviceProperties2) {
        Q_strlcpy(vk.raytracing_reason, "Vulkan 1.2 is unavailable",
                  sizeof(vk.raytracing_reason));
        return;
    }

    const char *required[] = {
        VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME,
        VK_KHR_RAY_QUERY_EXTENSION_NAME,
        VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME,
    };
    if (!vk_device_has_extensions(required, q_countof(required))) {
        Q_strlcpy(vk.raytracing_reason, "required device extensions are missing",
                  sizeof(vk.raytracing_reason));
        return;
    }

    VkPhysicalDeviceRayQueryFeaturesKHR ray_query = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR,
    };
    VkPhysicalDeviceAccelerationStructureFeaturesKHR acceleration = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR,
        .pNext = &ray_query,
    };
    VkPhysicalDeviceBufferDeviceAddressFeatures buffer_address = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES,
        .pNext = &acceleration,
    };
    VkPhysicalDeviceDescriptorIndexingFeatures descriptors = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES,
        .pNext = &buffer_address,
    };
    VkPhysicalDeviceFeatures2 features = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
        .pNext = &descriptors,
    };
    vk.GetPhysicalDeviceFeatures2(vk.physical_device, &features);

    VkPhysicalDeviceDescriptorIndexingProperties descriptor_props = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_PROPERTIES,
    };
    VkPhysicalDeviceSubgroupProperties subgroup_props = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES,
    };
    descriptor_props.pNext = &subgroup_props;
    VkPhysicalDeviceProperties2 properties = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,
        .pNext = &descriptor_props,
    };
    vk.GetPhysicalDeviceProperties2(vk.physical_device, &properties);

    vk.raytracing_quad_sharing =
        (subgroup_props.supportedStages & VK_SHADER_STAGE_FRAGMENT_BIT) &&
        (subgroup_props.supportedOperations & VK_SUBGROUP_FEATURE_BASIC_BIT) &&
        (subgroup_props.supportedOperations & VK_SUBGROUP_FEATURE_QUAD_BIT);

    if (!ray_query.rayQuery || !acceleration.accelerationStructure ||
        !buffer_address.bufferDeviceAddress ||
        !descriptors.runtimeDescriptorArray ||
        !descriptors.shaderSampledImageArrayNonUniformIndexing ||
        !descriptors.descriptorBindingPartiallyBound ||
        !descriptors.descriptorBindingSampledImageUpdateAfterBind ||
        descriptor_props.maxDescriptorSetUpdateAfterBindSampledImages < MAX_RIMAGES) {
        Q_strlcpy(vk.raytracing_reason, "required ray-query features or limits are missing",
                  sizeof(vk.raytracing_reason));
        return;
    }

    vk.raytracing_supported = true;
    if (vk_raytracing && vk_raytracing->integer)
        vk.raytracing_active = true;
    else
        Q_strlcpy(vk.raytracing_reason, "disabled by vk_raytracing",
                  sizeof(vk.raytracing_reason));
}
#endif

#if USE_VULKAN_RAYTRACING
// Models are not in the acceleration structure: their frames change every
// frame, and rebuilding acceleration structures for them would cost more
// than a small GPU can spare. Instead each model that should cast a shadow
// becomes a capsule, a line segment with a radius, from its frame's bounding
// box. The world shaders intersect the capsules analytically, which is
// cheap and gives soft edges for free.
//
// The buffer holds one slot per swapchain image. A slot has a header, then
// the capsules: two vec4 each, the ends of the segment, with the radius in
// the first one's w and that of a sphere around the capsule in the
// second one's. Rail lights follow: the ends of the path with the
// brightness and the reach in w, then the color.
typedef struct {
    uint32_t count;
    uint32_t rail_light_count;
    uint32_t contact_baked;     // the world's contact shadows are baked
    uint32_t reserved;
    float strength;
    float contact_strength;     // gl_contact_shadows traced in the world
    float contact_length;
    float contact_rays;
    float capsules[VK_RT_MAX_CAPSULES][2][4];
    float rail_lights[VK_RT_MAX_RAIL_LIGHTS][3][4];
    float map_light_count;
    float map_light_strength;
    float map_light_shadows;    // vk_rt_map_shadows
    float map_light_reserved;
    // the flashlight (vk_rt_flashlight): position and reach, direction and
    // brightness, color; a brightness of 0 when it is off
    float flashlight[3][4];
    // all of the map's lights; each face lists those it uses
    float map_lights[VK_RT_MAX_MAP_LIGHTS][3][4];
} vk_gpu_capsules_t;

bool vk_create_rt_capsule_buffer(void)
{
    VkDeviceSize alignment =
        vk.physical_device_properties.limits.minStorageBufferOffsetAlignment;
    VkDeviceSize stride = sizeof(vk_gpu_capsules_t);
    if (alignment > 1)
        stride = (stride + alignment - 1) / alignment * alignment;

    VkDeviceSize size = stride * VK_RT_CAPSULE_SLOTS;
    if (!vk_create_buffer(size, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                          VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                          VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                          &vk.rt_capsule_buffer.buffer,
                          &vk.rt_capsule_buffer.memory))
        return false;
    vk.rt_capsule_buffer.size = size;

    VkResult result = vk.MapMemory(vk.device, vk.rt_capsule_buffer.memory,
                                   0, size, 0, &vk.rt_capsule_mapped);
    if (result != VK_SUCCESS) {
        vk.rt_capsule_mapped = NULL;
        vk_destroy_buffer(&vk.rt_capsule_buffer);
        return vk_fail_result("vkMapMemory", result);
    }
    memset(vk.rt_capsule_mapped, 0, size);
    vk.rt_capsule_stride = stride;

    VkDescriptorBufferInfo buffer_info = {
        .buffer = vk.rt_capsule_buffer.buffer,
        .range = sizeof(vk_gpu_capsules_t),
    };
    VkWriteDescriptorSet write = {
        .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
        .dstSet = vk.rt_descriptor_set,
        .dstBinding = 3,
        .descriptorCount = 1,
        .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC,
        .pBufferInfo = &buffer_info,
    };
    vk.UpdateDescriptorSets(vk.device, 1, &write, 0, NULL);
    return true;
}

void vk_destroy_rt_capsule_buffer(void)
{
    if (vk.device && vk.rt_capsule_mapped)
        vk.UnmapMemory(vk.device, vk.rt_capsule_buffer.memory);
    vk.rt_capsule_mapped = NULL;
    vk_destroy_buffer(&vk.rt_capsule_buffer);
    vk.rt_capsule_stride = 0;
}

static uint32_t vk_rt_capsule_slot(void)
{
    return vk.current_image % VK_RT_CAPSULE_SLOTS;
}

// Binds the ray tracing set with this frame's capsules. Every bind of the
// set must give the offset, since the capsules are a dynamic buffer.
void vk_bind_rt_descriptor(VkCommandBuffer cmd, VkPipelineLayout layout,
                           uint32_t set_index)
{
    uint32_t offset = (uint32_t)(vk_rt_capsule_slot() * vk.rt_capsule_stride);
    vk.CmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout,
                             set_index, 1, &vk.rt_descriptor_set, 1, &offset);
}

// Turns a model into a capsule along the longest axis of its frame's
// bounding box. Bodies standing up get a vertical capsule and corpses a
// lying one. The box includes arms and weapons, so the capsule is made a
// bit thinner than the box to look like the body rather than its reach.
static bool vk_rt_entity_capsule(const entity_t *ent, float out[2][4])
{
    if (ent->model & BIT(31))
        return false;
    if (ent->flags & (RF_WEAPONMODEL | RF_VIEWERMODEL | RF_TRANSLUCENT |
                      RF_BEAM | RF_FLARE | RF_SHELL_MASK | RF_NOSHADOW |
                      RF_BLOOM_ONLY))
        return false;

    const vk_model_t *model = vk_model_for_handle(ent->model);
    if (!model || model->type != VK_MODEL_ALIAS || !model->alias_frames ||
        model->frame_count <= 0)
        return false;

    const vk_alias_frame_t *frame =
        &model->alias_frames[ent->frame % model->frame_count];
    float scale = ent->scale ? ent->scale : 1.0f;
    vec3_t mins, maxs, size, center;
    VectorScale(frame->bounds[0], scale, mins);
    VectorScale(frame->bounds[1], scale, maxs);
    VectorSubtract(maxs, mins, size);
    VectorAvg(mins, maxs, center);

    int axis_index = 0;
    if (size[1] > size[axis_index])
        axis_index = 1;
    if (size[2] > size[axis_index])
        axis_index = 2;
    float across = 0.0f;
    for (int i = 0; i < 3; i++)
        if (i != axis_index)
            across += size[i];
    float radius = across * 0.25f * 0.8f;
    // Too small to see the shadow of: gibs, ammo, debris.
    if (radius < 4.0f)
        return false;

    float half_length = max(size[axis_index] * 0.5f - radius, 0.0f);
    vec3_t local[2], axis[3];
    VectorCopy(center, local[0]);
    VectorCopy(center, local[1]);
    local[0][axis_index] -= half_length;
    local[1][axis_index] += half_length;

    AnglesToAxis(ent->angles, axis);
    for (int i = 0; i < 2; i++) {
        for (int j = 0; j < 3; j++)
            out[i][j] = ent->origin[j] + local[i][0] * axis[0][j] +
                        local[i][1] * axis[1][j] + local[i][2] * axis[2][j];
        out[i][3] = 0.0f;
    }
    out[0][3] = radius;
    // the radius of a sphere around it all, for the shaders to skip
    // capsules far from what they shade
    out[1][3] = half_length + radius;
    return true;
}

// The rails fired in the last moments, as lights along their paths. The
// client sends each as an effect entity from the muzzle (origin) to where
// it hit (oldorigin) that lives eight frames. The entity is first drawn
// one frame into its life, so the light starts from there: a bright flash
// that falls off fast, then a dimmer glow fading out over 0.6 seconds.
static void vk_update_rt_rail_lights(const refdef_t *fd,
                                     vk_gpu_capsules_t *slot)
{
    float strength = vk_rt_rail_light ?
        Cvar_ClampValue(vk_rt_rail_light, 0.0f, 1.0f) : 0.0f;
    uint32_t count = 0;

    slot->rail_light_count = 0;
    if (strength <= 0.0f || !fd || !fd->entities ||
        (fd->rdflags & RDF_NOWORLDMODEL))
        return;

    for (int i = fd->num_entities - 1; i >= 0 &&
         count < VK_RT_MAX_RAIL_LIGHTS; i--) {
        const entity_t *ent = &fd->entities[i];
        if ((ent->flags & (RF_EFFECT_ONLY | RF_RT_RAIL_LIGHT)) !=
            (RF_EFFECT_ONLY | RF_RT_RAIL_LIGHT))
            continue;

        float phase = (ent->oldframe -
            Q_clipf(ent->backlerp, 0.0f, 1.0f)) / 6.0f;
        if (phase >= 1.0f)
            continue;
        float fade = 1.0f - max(phase, 0.0f);

        float (*light)[4] = slot->rail_lights[count++];
        VectorCopy(ent->origin, light[0]);
        light[0][3] = strength * (2.4f * fade * fade * fade + 0.6f * fade);
        VectorCopy(ent->oldorigin, light[1]);
        light[1][3] = 320.0f;
        // part white, like the core of the trail: a light of the trail's
        // saturated blue hardly showed on the brown and gray textures
        for (int c = 0; c < 3; c++)
            light[2][c] = ent->rgba.u8[c] / 255.0f * 0.65f + 0.35f;
        light[2][3] = 0.0f;
    }
    slot->rail_light_count = count;
}

// One entity of the map's entity string, with what light entities and
// their targets need.
typedef struct {
    char classname[64];
    char targetname[64];
    char target[64];
    vec3_t origin;
    bool has_origin;
    float light;
    float alt_light;
    vec3_t color;
    bool has_color;
    float cone;
    int style;
    int alt_style;
    float angle;
} vk_rt_entity_t;

static bool vk_rt_parse_entity(const char **data, vk_rt_entity_t *ent)
{
    char key[64];
    const char *token = COM_Parse(data);

    if (!*data || token[0] != '{')
        return false;
    memset(ent, 0, sizeof(*ent));
    while (1) {
        token = COM_Parse(data);
        if (!*data)
            return false;
        if (token[0] == '}')
            return true;
        Q_strlcpy(key, token, sizeof(key));
        token = COM_Parse(data);
        if (!*data)
            return false;
        if (!strcmp(key, "classname"))
            Q_strlcpy(ent->classname, token, sizeof(ent->classname));
        else if (!strcmp(key, "targetname"))
            Q_strlcpy(ent->targetname, token, sizeof(ent->targetname));
        else if (!strcmp(key, "target"))
            Q_strlcpy(ent->target, token, sizeof(ent->target));
        else if (!strcmp(key, "origin"))
            ent->has_origin = sscanf(token, "%f %f %f", &ent->origin[0],
                                     &ent->origin[1], &ent->origin[2]) == 3;
        else if (!strcmp(key, "light"))
            ent->light = Q_atof(token);
        else if (!strcmp(key, "_light"))
            ent->alt_light = Q_atof(token);
        else if (!strcmp(key, "_color"))
            ent->has_color = sscanf(token, "%f %f %f", &ent->color[0],
                                    &ent->color[1], &ent->color[2]) == 3;
        else if (!strcmp(key, "_cone"))
            ent->cone = Q_atof(token);
        else if (!strcmp(key, "style"))
            ent->style = Q_atoi(token);
        else if (!strcmp(key, "_style"))
            ent->alt_style = Q_atoi(token);
        else if (!strcmp(key, "angle"))
            ent->angle = Q_atof(token);
    }
}

void vk_free_rt_map_lights(void)
{
    Z_Freep(&vk.world.map_lights);
    vk.world.map_light_count = 0;
}

// Reads the map's light entities (vk_rt_map_lights) the way the Quake II
// light compiler (qrad3) does: brightness from "light" or "_light", 300 if
// neither, color from "_color", style from "_style" or "style", and a
// spotlight for a light with a target or of class light_spot, with a cone
// of "_cone" degrees (10 if none) toward the target or along "angle".
// Most maps keep their light entities in the entity string after
// compiling, though the game removes them.
void vk_load_rt_map_lights(const bsp_t *bsp)
{
    vk_rt_entity_t ent;
    const char *data;
    uint32_t total = 0;

    vk_free_rt_map_lights();
    if (!bsp || !bsp->entitystring)
        return;

    data = bsp->entitystring;
    while (data && vk_rt_parse_entity(&data, &ent))
        if (!strncmp(ent.classname, "light", 5) && ent.has_origin)
            total++;
    if (!total)
        return;
    total = min(total, VK_RT_MAX_MAP_LIGHTS);
    vk.world.map_lights = Z_Mallocz(total * sizeof(*vk.world.map_lights));

    data = bsp->entitystring;
    while (data && vk.world.map_light_count < total &&
           vk_rt_parse_entity(&data, &ent)) {
        if (strncmp(ent.classname, "light", 5) || !ent.has_origin)
            continue;
        vk_rt_map_light_t *light =
            &vk.world.map_lights[vk.world.map_light_count];
        float intensity = ent.light ? ent.light : ent.alt_light;
        if (!intensity)
            intensity = 300.0f;
        if (intensity <= 0.0f)
            continue;
        VectorCopy(ent.origin, light->origin);
        light->intensity = intensity;
        VectorSet(light->color, 1.0f, 1.0f, 1.0f);
        if (ent.has_color) {
            float peak = max(ent.color[0], max(ent.color[1], ent.color[2]));
            if (peak > 0.0f)
                VectorScale(ent.color, 1.0f / peak, light->color);
        }
        int style = ent.alt_style ? ent.alt_style : ent.style;
        light->style = Q_clip(style, 0, MAX_LIGHTSTYLES - 1);
        light->spot_cos = -2.0f;
        if (ent.target[0] || !strcmp(ent.classname, "light_spot")) {
            vec3_t dir = { 0.0f, 0.0f, 0.0f };
            bool found = false;
            if (ent.target[0]) {
                // the target can come before or after the light
                vk_rt_entity_t target;
                const char *scan = bsp->entitystring;
                while (scan && vk_rt_parse_entity(&scan, &target)) {
                    if (target.has_origin &&
                        !strcmp(target.targetname, ent.target)) {
                        VectorSubtract(target.origin, ent.origin, dir);
                        found = true;
                        break;
                    }
                }
            } else if (ent.angle == -1.0f) {
                VectorSet(dir, 0.0f, 0.0f, 1.0f);
                found = true;
            } else if (ent.angle == -2.0f) {
                VectorSet(dir, 0.0f, 0.0f, -1.0f);
                found = true;
            } else {
                float yaw = DEG2RAD(ent.angle);
                VectorSet(dir, cosf(yaw), sinf(yaw), 0.0f);
                found = true;
            }
            if (found && VectorNormalize(dir) > 0.0f) {
                float cone = ent.cone ? ent.cone : 10.0f;
                VectorCopy(dir, light->spot_dir);
                light->spot_cos = cosf(DEG2RAD(Q_clipf(cone, 0.0f, 90.0f)));
            }
        }
        vk.world.map_light_count++;
    }
    Com_DPrintf("Vulkan RT map lights: %u\n", vk.world.map_light_count);
}

// All of the map's lights, their brightness scaled by their light style,
// so that flickering, pulsing and switched lights do what they do in the
// lightmap. Each face lists the ones that light it (see
// vk_build_face_map_lights).
static void vk_update_rt_map_lights(const refdef_t *fd,
                                    vk_gpu_capsules_t *slot)
{
    float strength = vk_rt_map_lights ?
        Cvar_ClampValue(vk_rt_map_lights, 0.0f, 1.0f) : 0.0f;

    slot->map_light_count = 0.0f;
    slot->map_light_strength = strength;
    slot->map_light_shadows = vk_rt_map_shadows ?
        Cvar_ClampValue(vk_rt_map_shadows, 0.0f, 1.0f) : 0.0f;
    // light shafts (vk_rt_light_shafts) read the lights without them
    // lighting the world
    bool shafts = vk_rt_light_shafts && vk_rt_light_shafts->value > 0.0f;
    if ((strength <= 0.0f && !shafts) || !fd ||
        (fd->rdflags & RDF_NOWORLDMODEL))
        return;

    uint32_t count = min(vk.world.map_light_count, VK_RT_MAX_MAP_LIGHTS);
    for (uint32_t i = 0; i < count; i++) {
        const vk_rt_map_light_t *light = &vk.world.map_lights[i];
        float (*out)[4] = slot->map_lights[i];
        VectorCopy(light->origin, out[0]);
        out[0][3] = light->intensity;
        VectorCopy(light->color, out[1]);
        out[1][3] = fd->lightstyles ?
            fd->lightstyles[light->style].white : 1.0f;
        VectorCopy(light->spot_dir, out[2]);
        out[2][3] = light->spot_cos;
    }
    if (strength > 0.0f)
        slot->map_light_count = (float)count;
}

typedef struct {
    uint32_t lamp;
    float score;
    float fade;
} vk_shaft_lamp_t;

// Keeps the lamps with the highest score, up to max.
static void vk_rt_keep_shaft_lamp(vk_shaft_lamp_t *kept, uint32_t max,
                                  uint32_t *count, uint32_t lamp,
                                  float score, float fade)
{
    uint32_t index = *count;
    if (*count == max) {
        index = 0;
        for (uint32_t j = 1; j < *count; j++)
            if (kept[j].score < kept[index].score)
                index = j;
        if (kept[index].score >= score)
            return;
    } else {
        (*count)++;
    }
    kept[index] = (vk_shaft_lamp_t){ lamp, score, fade };
}

// How much a lamp at origin reaching range is worth a shaft for the view:
// brighter, nearer and more in front of the camera is better. fade goes
// from 1 to 0 as it gets too far from the camera, or falls behind it, for
// its light to reach the line of sight; it is 0 past that.
static float vk_rt_shaft_lamp_score(const refdef_t *fd, const vec3_t forward,
                                    const vec3_t origin, float range,
                                    float *fade)
{
    vec3_t delta;
    VectorSubtract(origin, fd->vieworg, delta);
    float distance = VectorLength(delta);
    float ahead = DotProduct(delta, forward);
    *fade = Q_clipf((range + 1536.0f - distance) / 512.0f, 0.0f, 1.0f) *
        Q_clipf((ahead + range) / 256.0f, 0.0f, 1.0f);
    if (range <= 0.0f || *fade <= 0.0f)
        return 0.0f;
    float facing = distance > 1.0f ? ahead / distance : 1.0f;
    return range * (0.6f + 0.4f * max(facing, 0.0f)) /
        max(distance, range * 0.5f);
}

// The lamps that light shafts (vk_rt_light_shafts) are drawn for, of the
// map's light entities and of its glowing surfaces (VK_SHAFT_SURFACE set),
// those that give the most where the camera is looking. Returns how many.
//
// The 8 picked change as the camera moves and turns, and a lamp that
// joined or left them all at once made its halo pop in or out. Each one
// gets a weight in the top 8 bits instead: 0 for a lamp scoring no more
// than the best one left out, rising to 1 for one scoring a quarter as much
// again, and falling to 0 as it gets out of reach or behind the camera.
uint32_t vk_rt_pick_shaft_lamps(const refdef_t *fd,
                                uint32_t lamps[VK_SHAFT_LAMPS])
{
    vk_shaft_lamp_t kept[VK_SHAFT_LAMPS + 1];
    uint32_t count = 0;
    vec3_t forward;
    float fade;

    if (!fd || (fd->rdflags & RDF_NOWORLDMODEL))
        return 0;
    AngleVectors(fd->viewangles, forward, NULL, NULL);

    uint32_t total = vk.world.map_lights ?
        min(vk.world.map_light_count, VK_RT_MAX_MAP_LIGHTS) : 0;
    for (uint32_t i = 0; i < total; i++) {
        const vk_rt_map_light_t *light = &vk.world.map_lights[i];
        float style = fd->lightstyles ?
            fd->lightstyles[light->style].white : 1.0f;
        float score = style * vk_rt_shaft_lamp_score(fd, forward,
            light->origin, light->intensity, &fade);
        if (score > 0.0f)
            vk_rt_keep_shaft_lamp(kept, q_countof(kept), &count, i,
                                  score, fade);
    }

    for (uint32_t i = 0; i < vk.world.surface_light_count; i++) {
        const vk_surface_light_t *light = &vk.world.surface_lights[i];
        float score = vk_rt_shaft_lamp_score(fd, forward, light->origin,
                                             light->range, &fade);
        if (score > 0.0f)
            vk_rt_keep_shaft_lamp(kept, q_countof(kept), &count,
                                  i | VK_SHAFT_SURFACE, score, fade);
    }

    // the best one left out
    float left_out = 0.0f;
    if (count > VK_SHAFT_LAMPS) {
        uint32_t worst = 0;
        for (uint32_t j = 1; j < count; j++)
            if (kept[j].score < kept[worst].score)
                worst = j;
        left_out = kept[worst].score;
        kept[worst] = kept[--count];
    }

    for (uint32_t j = 0; j < count; j++) {
        float weight = kept[j].fade;
        if (left_out > 0.0f)
            weight *= Q_clipf((kept[j].score / left_out - 1.0f) * 4.0f,
                              0.0f, 1.0f);
        lamps[j] = kept[j].lamp | ((uint32_t)Q_rint(weight * 255.0f) << 24);
    }
    return count;
}

// The flashlight (vk_rt_flashlight): a spotlight held a little to the right
// of and below the eyes, so that what it lights casts shadows the player
// can see, as from a lamp fixed to a gun. The world gets the light per
// pixel with ray traced shadows; models get it at their origin, without
// shadows, like dynamic lights.
#define FLASHLIGHT_REACH        1200.0f
#define FLASHLIGHT_COS_OUTER    0.88f   // about 28 degrees
#define FLASHLIGHT_COS_INNER    0.97f   // about 14 degrees

static const vec3_t flashlight_color = { 1.0f, 0.94f, 0.82f };

bool vk_rt_flashlight_light(const refdef_t *fd, vec3_t origin,
                            vec3_t direction, float *energy)
{
    float strength = vk_rt_flashlight ?
        Cvar_ClampValue(vk_rt_flashlight, 0.0f, 1.0f) : 0.0f;
    if (strength <= 0.0f || !fd || (fd->rdflags & RDF_NOWORLDMODEL) ||
        !vk_world_rt_lighting())
        return false;

    // forward, left and up
    vec3_t axis[3];
    AnglesToAxis(fd->viewangles, axis);
    VectorMA(fd->vieworg, -8.0f, axis[1], origin);
    VectorMA(origin, -6.0f, axis[2], origin);
    VectorCopy(axis[0], direction);
    *energy = strength * 2.0f;
    return true;
}

// the same falloff and cone as in vk_world_pixel_rt.frag
static float vk_rt_flashlight_falloff(const vec3_t origin,
                                      const vec3_t direction,
                                      const vec3_t point)
{
    vec3_t delta;
    VectorSubtract(point, origin, delta);
    float distance = VectorLength(delta);
    if (distance >= FLASHLIGHT_REACH || distance < 1.0f)
        return 0.0f;
    float c = DotProduct(delta, direction) / distance;
    if (c <= FLASHLIGHT_COS_OUTER)
        return 0.0f;
    float x = Q_clipf((c - FLASHLIGHT_COS_OUTER) /
                      (FLASHLIGHT_COS_INNER - FLASHLIGHT_COS_OUTER), 0.0f, 1.0f);
    float cone = x * x * (3.0f - 2.0f * x);
    float d = distance / FLASHLIGHT_REACH;
    float falloff = 1.0f - d * d;
    return cone * falloff * falloff;
}

void vk_rt_flashlight_point(const refdef_t *fd, const vec3_t point,
                            vec3_t color)
{
    vec3_t origin, direction;
    float energy;
    if (!vk_rt_flashlight_light(fd, origin, direction, &energy))
        return;
    float f = energy * vk_rt_flashlight_falloff(origin, direction, point);
    if (f > 0.0f)
        VectorMA(color, f, flashlight_color, color);
}

static void vk_update_rt_flashlight(const refdef_t *fd,
                                    vk_gpu_capsules_t *slot)
{
    vec3_t origin, direction;
    float energy;
    memset(slot->flashlight, 0, sizeof(slot->flashlight));
    if (!vk_rt_flashlight_light(fd, origin, direction, &energy))
        return;
    VectorCopy(origin, slot->flashlight[0]);
    slot->flashlight[0][3] = FLASHLIGHT_REACH;
    VectorCopy(direction, slot->flashlight[1]);
    slot->flashlight[1][3] = energy;
    VectorCopy(flashlight_color, slot->flashlight[2]);
}

// Fills this frame's slot with the capsules of the models nearest to the
// view and the rail lights. With vk_rt_entity_shadows 0 there are no
// capsules and the shaders skip them altogether.
void vk_update_rt_capsules(const refdef_t *fd)
{
    if (!vk.rt_capsule_mapped)
        return;

    vk_gpu_capsules_t *slot = (vk_gpu_capsules_t *)
        ((byte *)vk.rt_capsule_mapped +
         vk_rt_capsule_slot() * vk.rt_capsule_stride);
    vk_update_rt_rail_lights(fd, slot);
    vk_update_rt_map_lights(fd, slot);
    vk_update_rt_flashlight(fd, slot);
    slot->contact_strength = vk_world_rt_contact_shadows() ?
        Cvar_ClampValue(vk_contact_shadows, 0.0f, 1.0f) : 0.0f;
    slot->contact_length = 56.0f;
    slot->contact_baked = vk.world.rt_contact_ready;
    slot->contact_rays = vk_rt_contact_rays &&
        vk_rt_contact_rays->integer == 4 ? 4.0f : 8.0f;
    float strength = vk_rt_entity_shadows ?
        Cvar_ClampValue(vk_rt_entity_shadows, 0.0f, 1.0f) : 0.0f;
    slot->count = 0;
    slot->strength = strength;
    if (strength <= 0.0f || !fd || !fd->entities ||
        (fd->rdflags & RDF_NOWORLDMODEL) ||
        (vk_drawentities && !vk_drawentities->integer))
        return;

    float distances[VK_RT_MAX_CAPSULES];
    uint32_t count = 0;
    for (int i = 0; i < fd->num_entities; i++) {
        float capsule[2][4];
        if (!vk_rt_entity_capsule(&fd->entities[i], capsule))
            continue;

        vec3_t delta;
        VectorSubtract(fd->entities[i].origin, fd->vieworg, delta);
        float distance = VectorLength(delta);
        if (distance > 1024.0f)
            continue;

        // Keep the nearest ones: replace the farthest kept capsule.
        uint32_t index = count;
        if (count == VK_RT_MAX_CAPSULES) {
            index = 0;
            for (uint32_t j = 1; j < count; j++)
                if (distances[j] > distances[index])
                    index = j;
            if (distances[index] <= distance)
                continue;
        } else {
            count++;
        }
        distances[index] = distance;
        memcpy(slot->capsules[index], capsule, sizeof(capsule));
    }
    slot->count = count;
}
#endif

#endif // USE_VULKAN
