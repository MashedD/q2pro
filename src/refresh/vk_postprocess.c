/*
Copyright (C) 2026

This program is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 2 of the License, or
(at your option) any later version.
*/

// Vulkan post-processing: bloom, screen-space reflections, waterwarp and the scene composite.

#include "vk_local.h"
#include "heathaze.h"

#if USE_VULKAN

// Blur sigma in bloom texels. OpenGL applies gl_bloom_sigma, scaled to the
// view height, in its quarter-resolution target; scale it so the glow has
// the same size on screen whatever vk_bloom_downsample is.
float vk_bloom_blur_sigma(void)
{
    float sigma = vk_bloom_sigma ? Cvar_ClampValue(vk_bloom_sigma, 1.0f, 25.0f) : 4.0f;

    sigma *= max((float)vk.fd.height, 1.0f) / 1080.0f;
    return sigma * 4.0f / (float)vk_bloom_downsample_value();
}

uint32_t vk_bloom_downsample_value(void)
{
    int value = vk_bloom_downsample ? Cvar_ClampInteger(vk_bloom_downsample, 1, 16) : 4;

    return max(value, 1);
}

bool vk_bloom_requested(void)
{
    return gl_bloom && gl_bloom->integer > 0;
}

// Bloom draws into two color attachments with different blend states, which
// needs the independentBlend feature.
bool vk_bloom_supported(void)
{
    static bool warned;

    if (vk.physical_device_features.independentBlend)
        return true;
    if (!warned) {
        Com_WPrintf("Vulkan bloom needs the independentBlend feature, which "
                    "this GPU lacks; gl_bloom is ignored\n");
        warned = true;
    }
    return false;
}

static bool vk_bloom_enabled(void)
{
    return gl_bloom && gl_bloom->integer > 0 && vk.mrt_bloom &&
        vk.scene_framebuffer &&
        vk.bloom_framebuffer && vk.blur_framebuffer &&
        vk.scene_texture.descriptor_set &&
        vk.bloom_source_texture.descriptor_set &&
        vk.bloom_texture.descriptor_set && vk.blur_texture.descriptor_set;
}

bool vk_bloom_enabled_for_frame(void)
{
    return vk_bloom_enabled() && vk.fd_valid &&
        !(vk.fd.rdflags & RDF_NOWORLDMODEL);
}

bool vk_waterwarp_enabled_for_frame(void)
{
    return vk_waterwarp && vk_waterwarp->integer > 0 && vk.fd_valid &&
        (vk.fd.rdflags & RDF_UNDERWATER) && vk.scene_framebuffer &&
        vk.scene_texture.descriptor_set;
}

// Decided from the previous view, like waterwarp, before this frame's view
// is known: the scene has to go to the scene target from the start.
bool vk_heathaze_enabled_for_frame(void)
{
    return gl_heathaze && gl_heathaze->value > 0.0f && vk.fd_valid &&
        !(vk.fd.rdflags & (RDF_NOWORLDMODEL | RDF_UNDERWATER)) &&
        vk.heathaze_pipeline && vk.scene_framebuffer &&
        vk.scene_texture.descriptor_set;
}

// The copy of the scene that refraction reads, made the first time it is
// needed, so that it takes no memory while refraction is off.
static bool vk_create_refraction_target(void)
{
    static bool warned;

    if (vk.refraction_texture.image)
        return true;
    if (warned)
        return false;

    if (!vk_create_color_target(&vk.refraction_texture,
                                vk.scene_texture.width,
                                vk.scene_texture.height, vk.swapchain_format,
                                VK_IMAGE_USAGE_TRANSFER_DST_BIT)) {
        Com_WPrintf("Vulkan refraction is off: %s\n", Com_GetLastError());
        warned = true;
        return false;
    }
    vk_update_texture_descriptor_with_sampler(&vk.refraction_texture,
                                              vk.postprocess_sampler);
    vk.refraction_layout = VK_IMAGE_LAYOUT_UNDEFINED;
    return true;
}

// Refraction ends the scene pass halfway, which loses multisampled
// attachments, so it needs MSAA off.
bool vk_refraction_enabled_for_frame(void)
{
    return vk_refraction && vk_refraction->value > 0.0f && vk.fd_valid &&
        !(vk.fd.rdflags & RDF_NOWORLDMODEL) &&
        vk.sample_count == VK_SAMPLE_COUNT_1_BIT && vk.resume_render_pass &&
        vk.refraction_pipeline && vk.scene_framebuffer &&
        vk.scene_texture.image && vk_create_refraction_target();
}

// Copies the opaque scene to vk.refraction_texture for the glass and water
// drawn after it, and resumes the scene pass where it stopped.
void vk_capture_refraction(const refdef_t *fd)
{
    if (!vk.frame_refraction || !vk.render_pass_active)
        return;

    VkCommandBuffer cmd = vk.command_buffers[vk.current_image];
    vk.CmdEndRenderPass(cmd);
    vk.render_pass_active = false;

    vk_transition_scene(cmd, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                        VK_ACCESS_TRANSFER_READ_BIT,
                        VK_PIPELINE_STAGE_TRANSFER_BIT);
    vk_transition_color_target(cmd, &vk.refraction_texture,
                               &vk.refraction_layout,
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                               VK_ACCESS_TRANSFER_WRITE_BIT,
                               VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkImageCopy region = {
        .srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
        .dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
        .extent = {
            min(vk.scene_texture.width, vk.refraction_texture.width),
            min(vk.scene_texture.height, vk.refraction_texture.height),
            1,
        },
    };
    vk.CmdCopyImage(cmd, vk.scene_texture.image,
                    VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                    vk.refraction_texture.image,
                    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    vk_transition_color_target(cmd, &vk.refraction_texture,
                               &vk.refraction_layout,
                               VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                               VK_ACCESS_SHADER_READ_BIT,
                               VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    vk_transition_scene(cmd, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                        VK_ACCESS_COLOR_ATTACHMENT_READ_BIT |
                        VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);

    VkRenderPassBeginInfo render_pass_info = {
        .sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO,
        .renderPass = vk.resume_render_pass,
        .framebuffer = vk.scene_framebuffer,
        .renderArea = {
            .offset = { 0, 0 },
            .extent = vk.swapchain_extent,
        },
    };
    vk.CmdBeginRenderPass(cmd, &render_pass_info, VK_SUBPASS_CONTENTS_INLINE);
    vk.render_pass_active = true;
    vk_reset_bind_cache();
    vk_set_3d_viewport(fd);
}

// The darkness that contact shadows put over the view, made the first time
// it is needed, so that it takes no memory while they are off.
static bool vk_create_contact_target(void)
{
    static bool warned;

    if (vk.contact_framebuffer)
        return true;
    if (warned)
        return false;

    // the size of the view: at half the size the shadows were blocky at
    // the edges of models and walls, and shimmered when the camera moved
    if (!vk_create_color_target(&vk.contact_texture,
                                vk.scene_texture.width,
                                vk.scene_texture.height,
                                vk.swapchain_format, 0))
        goto fail;
    vk_update_texture_descriptor_with_sampler(&vk.contact_texture,
                                              vk.postprocess_sampler);
    vk.contact_layout = VK_IMAGE_LAYOUT_UNDEFINED;

    VkFramebufferCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
        .renderPass = vk.bloom_render_pass,
        .attachmentCount = 1,
        .pAttachments = &vk.contact_texture.view,
        .width = vk.contact_texture.width,
        .height = vk.contact_texture.height,
        .layers = 1,
    };
    VkResult result = vk.CreateFramebuffer(vk.device, &info, NULL,
                                           &vk.contact_framebuffer);
    if (result == VK_SUCCESS)
        return true;
    vk_fail_result("vkCreateFramebuffer(contact shadows)", result);
    vk_destroy_texture_resource(&vk.contact_texture);
    vk.contact_framebuffer = VK_NULL_HANDLE;

fail:
    Com_WPrintf("Vulkan contact shadows are off: %s\n", Com_GetLastError());
    warned = true;
    return false;
}

// Contact shadows found in the depth buffer (gl_contact_shadows_screen;
// otherwise they are baked into the lightmap) read it like the reflections
// do, so they need what those need (MSAA off), but not ray tracing. They are left out
// under water with gl_waterwarp, which moves the view but not the shadows.
// When the world is drawn with ray queries, it traces its contact shadows
// itself, and this pass is not needed.
bool vk_contact_enabled_for_frame(void)
{
    return vk_contact_shadows && vk_contact_shadows->value > 0.0f &&
        vk_contact_shadows_screen && vk_contact_shadows_screen->integer &&
        !vk_world_rt_contact_shadows() &&
        vk.fd_valid && !(vk.fd.rdflags & RDF_NOWORLDMODEL) &&
        !((vk.fd.rdflags & RDF_UNDERWATER) && vk_waterwarp &&
          vk_waterwarp->integer > 0) &&
        vk.ssr_ready && vk.contact_pipeline && vk.scene_framebuffer &&
        vk.scene_texture.image && vk_create_contact_target();
}

#if USE_VULKAN_RAYTRACING
// Light shafts in the air, made the first time they are needed, at a
// quarter of the size of the view: they are soft, and the rays they trace
// cost too much for every pixel (6 ms at 2560x1440 on a Radeon RX 6500M
// at half the size).
static bool vk_create_shafts_target(void)
{
    static bool warned;

    if (vk.shafts_framebuffer)
        return true;
    if (warned)
        return false;

    if (!vk_create_color_target(&vk.shafts_texture,
                                VK_SHAFTS_SIZE(vk.scene_texture.width),
                                VK_SHAFTS_SIZE(vk.scene_texture.height),
                                vk.swapchain_format, 0))
        goto fail;
    vk_update_texture_descriptor_with_sampler(&vk.shafts_texture,
                                              vk.postprocess_sampler);
    vk.shafts_layout = VK_IMAGE_LAYOUT_UNDEFINED;

    VkFramebufferCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
        .renderPass = vk.bloom_render_pass,
        .attachmentCount = 1,
        .pAttachments = &vk.shafts_texture.view,
        .width = vk.shafts_texture.width,
        .height = vk.shafts_texture.height,
        .layers = 1,
    };
    VkResult result = vk.CreateFramebuffer(vk.device, &info, NULL,
                                           &vk.shafts_framebuffer);
    if (result == VK_SUCCESS)
        return true;
    vk_fail_result("vkCreateFramebuffer(light shafts)", result);
    vk_destroy_texture_resource(&vk.shafts_texture);
    vk.shafts_framebuffer = VK_NULL_HANDLE;

fail:
    Com_WPrintf("Vulkan light shafts are off: %s\n", Com_GetLastError());
    warned = true;
    return false;
}
#endif

// Light shafts (vk_rt_light_shafts) read the depth buffer like the
// reflections do (MSAA off), and trace rays to the lamps, so they need the
// world drawn with ray queries, whose lights and flashlight they use.
bool vk_shafts_enabled_for_frame(void)
{
#if USE_VULKAN_RAYTRACING
    return vk_rt_light_shafts && vk_rt_light_shafts->value > 0.0f &&
        vk.fd_valid && !(vk.fd.rdflags & RDF_NOWORLDMODEL) &&
        vk.ssr_ready && vk.shafts_pipeline && vk.shafts_add_pipeline &&
        vk.rt_descriptor_set &&
        vk_world_rt_lighting() && vk.scene_framebuffer &&
        vk.scene_texture.image && vk_create_shafts_target();
#else
    return false;
#endif
}

// The color grade (vk_color_grade) is applied as the scene target is put
// on screen, so the scene has to be drawn to it. Under water with
// gl_waterwarp the warp takes its place.
bool vk_grade_enabled_for_frame(void)
{
    return vk_color_grade && vk_color_grade->value > 0.0f && vk.fd_valid &&
        !(vk.fd.rdflags & RDF_NOWORLDMODEL) && vk.scene_pipeline &&
        vk.scene_framebuffer && vk.scene_texture.descriptor_set;
}

bool vk_ssr_enabled_for_frame(void)
{
#if USE_VULKAN_RAYTRACING
    return vk.ssr_ready && vk.raytracing_active && vk_raytracing &&
        vk_raytracing->integer && vk_rt_reflections &&
        vk_rt_reflections->value > 0.001f && vk.fd_valid &&
        (!vk_rt_debug || vk_rt_debug->integer < 8 ||
         vk_rt_debug->integer == 18) &&
        !(vk.fd.rdflags & RDF_NOWORLDMODEL);
#else
    return false;
#endif
}

static void vk_draw_texture_rect_sized(VkPipeline pipeline,
                                       const vk_texture_t *texture,
                                       const vec4_t color,
                                       int x, int y, int w, int h,
                                       uint32_t screen_w,
                                       uint32_t screen_h,
                                       const vec4_t uv)
{
    if (!vk.render_pass_active || !pipeline || !texture->descriptor_set ||
        w <= 0 || h <= 0)
        return;

    vk_draw_push_t push = {
        .rect = { x, y, w, h },
        .color = { color[0], color[1], color[2], color[3] },
        .screen = { screen_w, screen_h },
        .uv = { uv[0], uv[1], uv[2], uv[3] },
    };
    VkCommandBuffer cmd = vk.command_buffers[vk.current_image];

    vk_bind_pipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    vk_bind_texture_descriptor(cmd, texture->descriptor_set);
    vk_push_constants(cmd, sizeof(push), &push);
    vk.CmdDraw(cmd, 6, 1, 0, 0);
    c.trisDrawn += 2;
    c.batchesDrawn2D++;
    c.picsDrawn2D++;
}

void vk_draw_refdef_texture(VkPipeline pipeline,
                                   const vk_texture_t *texture,
                                   const vec4_t color)
{
    vec4_t uv = { 0.0f, 0.0f, 1.0f, 1.0f };

    if (vk.fd_valid) {
        float scale_x = texture->width / max((float)vk.swapchain_extent.width, 1.0f);
        float scale_y = texture->height / max((float)vk.swapchain_extent.height, 1.0f);
        float tex_w = max((float)texture->width, 1.0f);
        float tex_h = max((float)texture->height, 1.0f);

        uv[0] = (vk.fd.x * scale_x) / tex_w;
        uv[1] = (vk.fd.y * scale_y) / tex_h;
        uv[2] = ((vk.fd.x + vk.fd.width) * scale_x) / tex_w;
        uv[3] = ((vk.fd.y + vk.fd.height) * scale_y) / tex_h;
        vk_draw_texture_rect_sized(pipeline, texture, color,
                                   vk.fd.x, vk.fd.y,
                                   vk.fd.width, vk.fd.height,
                                   vk.swapchain_extent.width,
                                   vk.swapchain_extent.height, uv);
    } else {
        vk_draw_texture_rect_sized(pipeline, texture, color,
                                   0, 0,
                                   vk.swapchain_extent.width,
                                   vk.swapchain_extent.height,
                                   vk.swapchain_extent.width,
                                   vk.swapchain_extent.height, uv);
    }
}

typedef struct {
    vk_draw_push_t draw;
    float source[4];
} vk_haze_push_t;

static haze_source_t vk_haze_sources[HAZE_MAX_SOURCES];
static int vk_haze_count;

// The scene with distance in alpha for the heat haze, made the first time
// it is needed.
static bool vk_create_haze_target(void)
{
    static bool warned;

    if (vk.haze_framebuffer)
        return true;
    if (warned)
        return false;

    if (!vk_create_color_target(&vk.haze_texture, vk.scene_texture.width,
                                vk.scene_texture.height,
                                vk.swapchain_format, 0))
        goto fail;
    vk_update_texture_descriptor_with_sampler(&vk.haze_texture,
                                              vk.postprocess_sampler);
    vk.haze_layout = VK_IMAGE_LAYOUT_UNDEFINED;

    VkFramebufferCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO,
        .renderPass = vk.bloom_render_pass,
        .attachmentCount = 1,
        .pAttachments = &vk.haze_texture.view,
        .width = vk.haze_texture.width,
        .height = vk.haze_texture.height,
        .layers = 1,
    };
    VkResult result = vk.CreateFramebuffer(vk.device, &info, NULL,
                                           &vk.haze_framebuffer);
    if (result == VK_SUCCESS)
        return true;
    vk_fail_result("vkCreateFramebuffer(heat haze)", result);
    vk_destroy_texture_resource(&vk.haze_texture);
    vk.haze_framebuffer = VK_NULL_HANDLE;

fail:
    Com_WPrintf("Vulkan heat haze can't tell what is in front of it: %s\n",
                Com_GetLastError());
    warned = true;
    return false;
}

// Finds this frame's heat haze sources, and when there are any and the
// depth buffer can be read (MSAA off, as for contact shadows), copies the
// scene with each pixel's distance in alpha to vk.haze_texture, after the
// scene pass has ended. Without it the haze distorts what stands in front
// of the hot air too, such as a door frame beside lava.
static void vk_render_heat_haze_depth(void)
{
    vk.frame_haze_depth = false;
    vk_haze_count = 0;
    if (!vk.frame_heathaze || !vk.fd_valid)
        return;

    vk_haze_count = R_GatherHeatHaze(&vk.fd, vk.world.cache, vk_haze_sources,
                                     HAZE_MAX_SOURCES);
    if (!vk_haze_count || !vk.ssr_ready || !vk.heathaze_depth_pipeline ||
        !vk.ssr_descriptor_set || !vk_create_haze_target())
        return;

    VkCommandBuffer cmd = vk.command_buffers[vk.current_image];
    if (vk.render_pass_active) {
        vk.CmdEndRenderPass(cmd);
        vk.render_pass_active = false;
    }
    // the SSR descriptor set has the scene in binding 0 and the depth
    // buffer in binding 1
    vk_transition_scene(cmd, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                        VK_ACCESS_SHADER_READ_BIT,
                        VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    vk_transition_color_target(cmd, &vk.bloom_source_texture,
                               &vk.bloom_source_layout,
                               VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                               VK_ACCESS_SHADER_READ_BIT,
                               VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    vk_transition_depth(cmd, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL,
                        VK_ACCESS_SHADER_READ_BIT,
                        VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    vk_transition_color_target(cmd, &vk.haze_texture, &vk.haze_layout,
                               VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                               VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                               VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);

    const VkClearColorValue clear = { .float32 = { 0, 0, 0, 0 } };
    vk_begin_render_pass_sized(vk.bloom_render_pass, vk.haze_framebuffer,
                               clear, max(vk.haze_texture.width, 1),
                               max(vk.haze_texture.height, 1));

    mat4_t proj;
    vk_projection_matrix(proj, vk.fd.fov_x, vk.fd.fov_y, vk.fd.rdflags);
    float push[4] = { 0.0f, 0.0f, proj[10], proj[14] };
    vk.CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                       vk.heathaze_depth_pipeline);
    vk.CmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                             vk.ssr_pipeline_layout, 0, 1,
                             &vk.ssr_descriptor_set, 0, NULL);
    vk.CmdPushConstants(cmd, vk.ssr_pipeline_layout,
                        VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), push);
    vk.CmdDraw(cmd, 6, 1, 0, 0);
    c.trisDrawn += 2;
    vk.CmdEndRenderPass(cmd);
    vk.render_pass_active = false;
    vk_reset_bind_cache();
    vk_transition_color_target(cmd, &vk.haze_texture, &vk.haze_layout,
                               VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                               VK_ACCESS_SHADER_READ_BIT,
                               VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    vk_transition_depth(cmd, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
                        VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                        VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                        VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                        VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT);
    vk.frame_haze_depth = true;
}

typedef char vk_haze_push_size_check[
    sizeof(vk_haze_push_t) <= sizeof(vk_world_pixel_push_t) ? 1 : -1];

// Draws the view again over each heat haze source through vk_heathaze.frag,
// on top of the view just put on screen and before bloom is added.
static void vk_draw_heat_haze(void)
{
    const haze_source_t *sources = vk_haze_sources;
    int count = vk_haze_count;
    if (!count || !vk.render_pass_active)
        return;

    // the scene with distance in alpha, or without it the scene as it is
    const vk_texture_t *texture = vk.frame_haze_depth ? &vk.haze_texture :
                                                        &vk.scene_texture;
    float scale_x = texture->width / max((float)vk.swapchain_extent.width, 1.0f);
    float scale_y = texture->height / max((float)vk.swapchain_extent.height, 1.0f);
    float tex_w = max((float)texture->width, 1.0f);
    float tex_h = max((float)texture->height, 1.0f);
    // the view's corner and size in scene texture coordinates
    float base_u = vk.fd.x * scale_x / tex_w;
    float base_v = vk.fd.y * scale_y / tex_h;
    float span_u = vk.fd.width * scale_x / tex_w;
    float span_v = vk.fd.height * scale_y / tex_h;
    VkCommandBuffer cmd = vk.command_buffers[vk.current_image];

    vk_bind_pipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, vk.heathaze_pipeline);
    vk_bind_texture_descriptor(cmd, texture->descriptor_set);

    for (int i = 0; i < count; i++) {
        const haze_source_t *src = &sources[i];
        bool plume = src->kind == HAZE_PLUME;
        // the rectangle on the view, top left origin; plumes rise
        float u0 = Q_clipf(src->center[0] - src->radius[0], 0.0f, 1.0f);
        float u1 = Q_clipf(src->center[0] + src->radius[0], 0.0f, 1.0f);
        float v0 = Q_clipf(src->center[1] - src->radius[1] *
                           (plume ? 2.2f : 1.0f), 0.0f, 1.0f);
        float v1 = Q_clipf(src->center[1] + src->radius[1], 0.0f, 1.0f);
        if (u1 <= u0 || v1 <= v0)
            continue;

        vk_haze_push_t push = {
            .draw = {
                .rect = {
                    vk.fd.x + u0 * vk.fd.width,
                    vk.fd.y + v0 * vk.fd.height,
                    (u1 - u0) * vk.fd.width,
                    (v1 - v0) * vk.fd.height,
                },
                .color = { vk.fd.time, src->strength, src->seed,
                           plume ? 0.0f : 1.0f },
                .screen = { vk.swapchain_extent.width,
                            vk.swapchain_extent.height },
                // where the hot air starts, as vk_heathaze_depth.frag
                // stores distance, or 0 to distort everything; and the
                // color grade, which this redraw of the view has to
                // apply too, or each source showed as an ungraded box
                ._pad = { vk.frame_haze_depth ?
                          sqrtf(Q_clipf(src->front / 4096.0f, 0.0f, 1.0f)) :
                          0.0f,
                          vk.frame_grade ?
                          Cvar_ClampValue(vk_color_grade, 0.0f, 1.0f) :
                          0.0f },
                .uv = {
                    base_u + u0 * span_u, base_v + v0 * span_v,
                    base_u + u1 * span_u, base_v + v1 * span_v,
                },
            },
            .source = {
                base_u + src->center[0] * span_u,
                base_v + src->center[1] * span_v,
                src->radius[0] * span_u,
                src->radius[1] * span_v,
            },
        };
        vk_push_constants(cmd, sizeof(push), &push);
        vk.CmdDraw(cmd, 6, 1, 0, 0);
        c.trisDrawn += 2;
    }
}

void vk_composite_scene_texture(void)
{
    vec4_t color = { 1.0f, 1.0f, 1.0f, 1.0f };
    VkPipeline pipeline = vk.scene_pipeline ? vk.scene_pipeline : vk.texture_pipeline;

    if (vk.frame_waterwarp) {
        color[0] = vk.fd.time;
        pipeline = vk.waterwarp_pipeline;
    } else if (vk.frame_grade) {
        // vk_scene.frag reads how much to grade from the alpha
        color[3] = Cvar_ClampValue(vk_color_grade, 0.0f, 1.0f);
    } else if (pipeline == vk.scene_pipeline) {
        color[3] = 0.0f;
    }

    vk_draw_refdef_texture(pipeline, &vk.scene_texture, color);

    if (vk.frame_heathaze && vk.fd_valid)
        vk_draw_heat_haze();

    if (vk.frame_contact) {
        const vec4_t white = { 1.0f, 1.0f, 1.0f, 1.0f };
        vk_draw_refdef_texture(vk.texture_pipeline, &vk.contact_texture, white);
    }

    // light in the air, added over the view
    if (vk.frame_shafts) {
        const vec4_t white = { 1.0f, 1.0f, 1.0f, 1.0f };
        vk_draw_refdef_texture(vk.shafts_add_pipeline, &vk.shafts_texture,
                               white);
    }
}

void vk_draw_fullscreen_texture_sized(VkPipeline pipeline,
                                             const vk_texture_t *texture,
                                             const vec4_t color,
                                             uint32_t width, uint32_t height)
{
    if (!vk.render_pass_active || !pipeline || !texture->descriptor_set)
        return;

    vk_draw_push_t push = {
        .rect = { 0, 0, width, height },
        .color = { color[0], color[1], color[2], color[3] },
        .screen = { width, height },
        .uv = { 0.0f, 0.0f, 1.0f, 1.0f },
    };
    VkCommandBuffer cmd = vk.command_buffers[vk.current_image];

    vk_bind_pipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    vk_bind_texture_descriptor(cmd, texture->descriptor_set);
    vk_push_constants(cmd, sizeof(push), &push);
    vk.CmdDraw(cmd, 6, 1, 0, 0);
    c.trisDrawn += 2;
    c.batchesDrawn2D++;
    c.picsDrawn2D++;
}

static void vk_draw_bloom_only_entities(const refdef_t *fd)
{
    bool old = vk.drawing_bloom;

    vk.drawing_bloom = true;
    vk_set_3d_viewport(fd);
    vk_draw_entities(fd, VK_ENTITY_BLOOM_ONLY);
    vk.drawing_bloom = old;
}

static void vk_draw_bloom_beams(const refdef_t *fd)
{
    bool old = vk.drawing_bloom;

    vk.drawing_bloom = true;
    vk_set_3d_viewport(fd);
    vk_draw_entities(fd, VK_ENTITY_BEAM);
    vk.drawing_bloom = old;
}

static void vk_draw_bloom_source_entities(const refdef_t *fd)
{
    bool old = vk.drawing_bloom;

    vk.drawing_bloom = true;
    vk_set_3d_viewport(fd);
    vk_draw_entities(fd, VK_ENTITY_BLOOM_SOURCE);
    vk.drawing_bloom = old;
}

static void vk_render_ssr(void)
{
    if (!vk.frame_ssr || !vk.fd_valid)
        return;

    VkCommandBuffer cmd = vk.command_buffers[vk.current_image];
    if (vk.render_pass_active) {
        vk.CmdEndRenderPass(cmd);
        vk.render_pass_active = false;
    }
    vk_transition_scene(cmd, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                        VK_ACCESS_SHADER_READ_BIT,
                        VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    vk_transition_color_target(cmd, &vk.bloom_source_texture,
                               &vk.bloom_source_layout,
                               VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                               VK_ACCESS_SHADER_READ_BIT,
                               VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    vk_transition_depth(cmd, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL,
                        VK_ACCESS_SHADER_READ_BIT,
                        VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    vk_transition_color_target(cmd, &vk.ssr_texture, &vk.ssr_layout,
                               VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                               VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                               VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);

    const VkClearColorValue black = { .float32 = { 0, 0, 0, 0 } };
    uint32_t width = max(vk.ssr_texture.width, 1);
    uint32_t height = max(vk.ssr_texture.height, 1);
    vk_begin_render_pass_sized(vk.bloom_render_pass, vk.ssr_framebuffer,
                               black, width, height);

    mat4_t proj, view;
    vk_projection_matrix(proj, vk.fd.fov_x, vk.fd.fov_y, vk.fd.rdflags);
    vk_view_matrix(view, &vk.fd);
    vk_ssr_push_t push = {
        .projection = { proj[0], proj[5], proj[10], proj[14] },
        .control = {
            vk_rt_reflections ? Cvar_ClampValue(vk_rt_reflections, 0.0f, 1.0f) : 0.0f,
            vk_rt_debug && ((vk_rt_debug->integer >= 4 &&
                vk_rt_debug->integer <= 7) ||
                vk_rt_debug->integer == 18 ||
                vk_rt_debug->integer == 20) ?
                (float)vk_rt_debug->integer : 0.0f,
            1.0f / max((float)vk.scene_texture.width, 1.0f),
            1.0f / max((float)vk.scene_texture.height, 1.0f),
        },
        .view_up = {
            view[8], view[9], view[10],
            vk_rt_reflection_glints ?
                Cvar_ClampValue(vk_rt_reflection_glints, 0.0f, 1.0f) : 0.55f,
        },
    };
    vk.CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, vk.ssr_pipeline);
    vk.CmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                             vk.ssr_pipeline_layout, 0, 1,
                             &vk.ssr_descriptor_set, 0, NULL);
    vk.CmdPushConstants(cmd, vk.ssr_pipeline_layout,
                        VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), &push);
    vk.CmdDraw(cmd, 6, 1, 0, 0);
    c.trisDrawn += 2;
    vk.CmdEndRenderPass(cmd);
    vk.render_pass_active = false;
    vk_reset_bind_cache();
    vk_transition_color_target(cmd, &vk.ssr_texture, &vk.ssr_layout,
                               VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                               VK_ACCESS_SHADER_READ_BIT,
                               VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    vk_transition_color_target(cmd, &vk.ssr_resolve_texture,
                               &vk.ssr_resolve_layout,
                               VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                               VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                               VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
    width = max(vk.ssr_resolve_texture.width, 1);
    height = max(vk.ssr_resolve_texture.height, 1);
    vk_begin_render_pass_sized(vk.bloom_render_pass,
                               vk.ssr_resolve_framebuffer,
                               black, width, height);
    vk.CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                       vk.ssr_resolve_pipeline);
    vk.CmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                             vk.ssr_pipeline_layout, 0, 1,
                             &vk.ssr_resolve_descriptor_set, 0, NULL);
    // The march shader needs inverse scene dimensions in control.zw, while
    // the resolve derives its texel size from the input texture. Reuse the
    // now-free control.z slot without expanding the push-constant layout.
    push.control[2] = vk_rt_reflection_dispersion ?
        Cvar_ClampValue(vk_rt_reflection_dispersion, 0.0f, 1.0f) : 0.6f;
    vk.CmdPushConstants(cmd, vk.ssr_pipeline_layout,
                        VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), &push);
    vk.CmdDraw(cmd, 6, 1, 0, 0);
    c.trisDrawn += 2;
    vk.CmdEndRenderPass(cmd);
    vk.render_pass_active = false;
    vk_reset_bind_cache();
    vk_transition_color_target(cmd, &vk.ssr_resolve_texture,
                               &vk.ssr_resolve_layout,
                               VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                               VK_ACCESS_SHADER_READ_BIT,
                               VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    // The main render pass, which composites the reflections, expects the
    // depth buffer back in attachment layout.
    vk_transition_depth(cmd, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
                        VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                        VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                        VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                        VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT);
}

// Finds the contact shadows of this frame's view in the depth buffer, into
// vk.contact_texture, after the scene pass has ended.
static void vk_render_contact_shadows(void)
{
    if (!vk.frame_contact)
        return;

    VkCommandBuffer cmd = vk.command_buffers[vk.current_image];
    if (vk.render_pass_active) {
        vk.CmdEndRenderPass(cmd);
        vk.render_pass_active = false;
    }
    // the SSR descriptor set has the scene in binding 0, which has to be
    // in a readable layout although the shader leaves it alone
    vk_transition_scene(cmd, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                        VK_ACCESS_SHADER_READ_BIT,
                        VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    vk_transition_color_target(cmd, &vk.bloom_source_texture,
                               &vk.bloom_source_layout,
                               VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                               VK_ACCESS_SHADER_READ_BIT,
                               VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    vk_transition_depth(cmd, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL,
                        VK_ACCESS_SHADER_READ_BIT,
                        VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    vk_transition_color_target(cmd, &vk.contact_texture, &vk.contact_layout,
                               VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                               VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                               VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);

    const VkClearColorValue clear = { .float32 = { 0, 0, 0, 0 } };
    vk_begin_render_pass_sized(vk.bloom_render_pass, vk.contact_framebuffer,
                               clear, max(vk.contact_texture.width, 1),
                               max(vk.contact_texture.height, 1));

    mat4_t proj, view;
    vk_projection_matrix(proj, vk.fd.fov_x, vk.fd.fov_y, vk.fd.rdflags);
    vk_view_matrix(view, &vk.fd);
    float sw = max((float)vk.swapchain_extent.width, 1.0f);
    float sh = max((float)vk.swapchain_extent.height, 1.0f);
    vk_contact_push_t push = {
        .projection = { proj[0], proj[5], proj[10], proj[14] },
        .up = { view[8], view[9], view[10],
                Cvar_ClampValue(vk_contact_shadows, 0.0f, 1.0f) },
        .axis_x = { view[0], view[1], view[2], 40.0f },
        .axis_y = { view[4], view[5], view[6], 0.0f },
        .viewport = { vk.fd.x / sw, vk.fd.y / sh,
                      vk.fd.width / sw, vk.fd.height / sh },
    };
    vk.CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                       vk.contact_pipeline);
    vk.CmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                             vk.ssr_pipeline_layout, 0, 1,
                             &vk.ssr_descriptor_set, 0, NULL);
    vk.CmdPushConstants(cmd, vk.ssr_pipeline_layout,
                        VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), &push);
    vk.CmdDraw(cmd, 6, 1, 0, 0);
    c.trisDrawn += 2;
    vk.CmdEndRenderPass(cmd);
    vk.render_pass_active = false;
    vk_reset_bind_cache();
    vk_transition_color_target(cmd, &vk.contact_texture, &vk.contact_layout,
                               VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                               VK_ACCESS_SHADER_READ_BIT,
                               VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    vk_transition_depth(cmd, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
                        VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                        VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                        VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                        VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT);
}

static void vk_render_light_shafts(void)
{
#if USE_VULKAN_RAYTRACING
    if (!vk.frame_shafts)
        return;

    VkCommandBuffer cmd = vk.command_buffers[vk.current_image];
    if (vk.render_pass_active) {
        vk.CmdEndRenderPass(cmd);
        vk.render_pass_active = false;
    }
    // the SSR descriptor set has the scene in binding 0, which has to be
    // in a readable layout although the shader leaves it alone
    vk_transition_scene(cmd, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                        VK_ACCESS_SHADER_READ_BIT,
                        VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    vk_transition_color_target(cmd, &vk.bloom_source_texture,
                               &vk.bloom_source_layout,
                               VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                               VK_ACCESS_SHADER_READ_BIT,
                               VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    vk_transition_depth(cmd, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL,
                        VK_ACCESS_SHADER_READ_BIT,
                        VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    vk_transition_color_target(cmd, &vk.shafts_texture, &vk.shafts_layout,
                               VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                               VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                               VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);

    const VkClearColorValue clear = { .float32 = { 0, 0, 0, 0 } };
    vk_begin_render_pass_sized(vk.bloom_render_pass, vk.shafts_framebuffer,
                               clear, max(vk.shafts_texture.width, 1),
                               max(vk.shafts_texture.height, 1));

    mat4_t proj, view;
    vk_projection_matrix(proj, vk.fd.fov_x, vk.fd.fov_y, vk.fd.rdflags);
    vk_view_matrix(view, &vk.fd);
    float sw = max((float)vk.swapchain_extent.width, 1.0f);
    float sh = max((float)vk.swapchain_extent.height, 1.0f);
    vk_shafts_push_t push = {
        .projection = { proj[0], proj[5], proj[10], proj[14] },
        .origin = { vk.fd.vieworg[0], vk.fd.vieworg[1], vk.fd.vieworg[2],
                    Cvar_ClampValue(vk_rt_light_shafts, 0.0f, 1.0f) },
        // the rows of the view matrix: the view's axes in the world
        .axis_x = { view[0], view[4], view[8], 0.0f },
        .axis_y = { view[1], view[5], view[9], 0.0f },
        .axis_z = { view[2], view[6], view[10], 0.0f },
        .viewport = { vk.fd.x / sw, vk.fd.y / sh,
                      vk.fd.width / sw, vk.fd.height / sh },
    };
    push.axis_z[3] = vk_rt_pick_shaft_lamps(&vk.fd, push.lamps);

    vk.CmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                       vk.shafts_pipeline);
    vk.CmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                             vk.shafts_pipeline_layout, 0, 1,
                             &vk.ssr_descriptor_set, 0, NULL);
    vk_bind_rt_descriptor(cmd, vk.shafts_pipeline_layout, 1);
    vk.CmdPushConstants(cmd, vk.shafts_pipeline_layout,
                        VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push), &push);
    vk.CmdDraw(cmd, 6, 1, 0, 0);
    c.trisDrawn += 2;
    vk.CmdEndRenderPass(cmd);
    vk.render_pass_active = false;
    vk_reset_bind_cache();
    vk_transition_color_target(cmd, &vk.shafts_texture, &vk.shafts_layout,
                               VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                               VK_ACCESS_SHADER_READ_BIT,
                               VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    vk_transition_depth(cmd, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
                        VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT |
                        VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                        VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT |
                        VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT);
#endif
}

static void vk_composite_ssr(void)
{
    if (!vk.frame_ssr)
        return;
    const vec4_t white = { 1, 1, 1, 1 };
    vk_draw_refdef_texture(vk.texture_pipeline,
                          &vk.ssr_resolve_texture, white);
}

// Runs bloom, reflections and waterwarp and puts the scene target on screen.
// Called at the end of VKR_RenderFrame(), and again by VKR_EndFrame() for
// frames without a 3D view, such as the first menu frame after a disconnect:
// VKR_BeginFrame() chose the scene target from the previous view, so it
// still has to be shown, but without effects that need this frame's view.
void vk_finish_postprocess_scene(void)
{
    if (!vk.frame_bloom && !vk.frame_waterwarp && !vk.frame_ssr &&
        !vk.frame_heathaze && !vk.frame_refraction && !vk.frame_contact &&
        !vk.frame_shafts && !vk.frame_grade)
        return;

    VkCommandBuffer cmd = vk.command_buffers[vk.current_image];
    bool bloom = vk.frame_bloom;

    // Reflections trace this frame's view; without one there is nothing to
    // reflect, and the resolve target holds a previous frame's.
    vk.frame_ssr = vk.frame_ssr && vk.fd_valid;
    vk.frame_contact = vk.frame_contact && vk.fd_valid;
    vk.frame_shafts = vk.frame_shafts && vk.fd_valid;
    vk.frame_grade = vk.frame_grade && vk.fd_valid;

    // Entities that only feed bloom are drawn while the scene pass is still
    // open. Screen-space reflections end that pass, and drawing them later
    // lost highlight glows, shell glows and beam bloom with ray tracing on.
    // They write only the bloom target, which the reflections don't read.
    if (bloom && vk.render_pass_active && vk.fd_valid) {
        vk_draw_bloom_source_entities(&vk.fd);
        vk_draw_bloom_beams(&vk.fd);
        vk_draw_bloom_only_entities(&vk.fd);
    }

    vk_render_ssr();
    vk_render_contact_shadows();
    vk_render_light_shafts();
    vk_render_heat_haze_depth();

    if (bloom) {
        const vec4_t white = { 1.0f, 1.0f, 1.0f, 1.0f };
        const VkClearColorValue black = { .float32 = { 0.0f, 0.0f, 0.0f, 1.0f } };
        uint32_t bloom_w = max(vk.bloom_texture.width, 1);
        uint32_t bloom_h = max(vk.bloom_texture.height, 1);
        vec4_t downscale_step = {
            1.0f / (float)max(vk.bloom_source_texture.width, 1),
            1.0f / (float)max(vk.bloom_source_texture.height, 1),
            0.0f,
            1.0f,
        };
        float sigma = vk_bloom_blur_sigma();
        int iterations = (vk_showbloom && vk_showbloom->integer >= 2) ? 0 :
            (gl_bloom ? Cvar_ClampInteger(gl_bloom, 1, 8) : 1);
        vec4_t blur_x = {
            1.0f / (float)bloom_w,
            0.0f,
            sigma,
            1.0f,
        };
        vec4_t blur_y = {
            0.0f,
            1.0f / (float)bloom_h,
            sigma,
            1.0f,
        };

        if (vk.render_pass_active) {
            vk.CmdEndRenderPass(cmd);
            vk.render_pass_active = false;
        }

        vk_transition_scene(cmd,
                            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                            VK_ACCESS_SHADER_READ_BIT,
                            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);

        vk_transition_color_target(cmd, &vk.bloom_source_texture, &vk.bloom_source_layout,
                                   VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                   VK_ACCESS_SHADER_READ_BIT,
                                   VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
        vk_transition_color_target(cmd, &vk.bloom_texture, &vk.bloom_layout,
                                   VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                   VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                                   VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
        vk_begin_render_pass_sized(vk.bloom_render_pass, vk.bloom_framebuffer,
                                   black, bloom_w, bloom_h);
        vk_draw_fullscreen_texture_sized(vk.bloom_downscale_pipeline,
                                         &vk.bloom_source_texture, downscale_step,
                                         bloom_w, bloom_h);
        vk.CmdEndRenderPass(cmd);
        vk.render_pass_active = false;

        for (int i = 0; i < iterations; i++) {
            vk_transition_color_target(cmd, &vk.bloom_texture, &vk.bloom_layout,
                                       VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                       VK_ACCESS_SHADER_READ_BIT,
                                       VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
            vk_transition_color_target(cmd, &vk.blur_texture, &vk.blur_layout,
                                       VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                       VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                                       VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
            vk_begin_render_pass_sized(vk.bloom_render_pass, vk.blur_framebuffer,
                                       black, bloom_w, bloom_h);
            vk_draw_fullscreen_texture_sized(vk.bloom_blur_pipeline,
                                             &vk.bloom_texture, blur_x,
                                             bloom_w, bloom_h);
            vk.CmdEndRenderPass(cmd);
            vk.render_pass_active = false;

            vk_transition_color_target(cmd, &vk.blur_texture, &vk.blur_layout,
                                       VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                       VK_ACCESS_SHADER_READ_BIT,
                                       VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
            vk_transition_color_target(cmd, &vk.bloom_texture, &vk.bloom_layout,
                                       VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                       VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                                       VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
            vk_begin_render_pass_sized(vk.bloom_render_pass, vk.bloom_framebuffer,
                                       black, bloom_w, bloom_h);
            vk_draw_fullscreen_texture_sized(vk.bloom_blur_pipeline,
                                             &vk.blur_texture, blur_y,
                                             bloom_w, bloom_h);
            vk.CmdEndRenderPass(cmd);
            vk.render_pass_active = false;
        }

        vk_transition_color_target(cmd, &vk.bloom_texture, &vk.bloom_layout,
                                   VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                                   VK_ACCESS_SHADER_READ_BIT,
                                   VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);

        vk_transition_color_target(cmd, &vk.bloom_source_texture,
                                   &vk.bloom_source_layout,
                                   VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                   VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                                   VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
        vk_begin_render_pass(vk.render_pass, vk.framebuffers[vk.current_image],
                             vk_frame_clear_color());
        if (vk_showbloom && vk_showbloom->integer) {
            vk_draw_refdef_texture(vk.texture_pipeline, &vk.bloom_texture, white);
        } else {
            vk_composite_scene_texture();
            vk_draw_refdef_texture(vk.bloom_add_pipeline, &vk.bloom_texture, white);
            vk_composite_ssr();
        }
    }

    if (!bloom) {
        if (vk.render_pass_active) {
            vk.CmdEndRenderPass(cmd);
            vk.render_pass_active = false;
        }

        vk_transition_scene(cmd,
                            VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                            VK_ACCESS_SHADER_READ_BIT,
                            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
        vk_transition_color_target(cmd, &vk.bloom_source_texture,
                                   &vk.bloom_source_layout,
                                   VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                                   VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                                   VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT);
        vk_begin_render_pass(vk.render_pass, vk.framebuffers[vk.current_image],
                             vk_frame_clear_color());
        vk_composite_scene_texture();
        vk_composite_ssr();
    }

    vk.frame_bloom = false;
    vk.frame_waterwarp = false;
    vk.frame_heathaze = false;
    vk.frame_refraction = false;
    vk.frame_contact = false;
    vk.frame_shafts = false;
    vk.frame_grade = false;
    vk.frame_ssr = false;
}

#endif // USE_VULKAN
