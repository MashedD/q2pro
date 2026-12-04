#version 450

// Heat haze (gl_heathaze, heathaze.c): the 3D view drawn again over one
// source through a moving distortion, the same as GLS_HEAT_HAZE in the
// OpenGL renderer's shader.c. The rectangle covers the source; the shimmer
// fades to nothing at its edges, so it blends into the view under it.
//
// With vk_heathaze_depth.frag the texture has each pixel's distance in
// alpha, and front says where the hot air starts, in the same units. What
// is nearer stands in front of the air: it is not distorted, and pixels
// beside it do not pull it in. front is 0 when the depth buffer can't be
// read, and then everything is distorted.

layout(set = 0, binding = 0) uniform sampler2D tex_sampler;

layout(push_constant) uniform Push {
    vec4 rect;
    vec4 color;     // time, strength, seed, 1 for round or 0 for a plume
    vec2 screen;
    vec2 front;     // x: where the hot air starts, y: vk_color_grade
    vec4 uv;
    vec4 source;    // center and radius in scene texture coordinates
} pc;

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 out_color;

// the same as in vk_scene.frag, which grades the rest of the view
vec3 grade(vec3 color)
{
    // less color: a third of it goes
    float luma = dot(color, vec3(0.2126, 0.7152, 0.0722));
    vec3 c = mix(vec3(luma), color, 0.65);
    // warmer: blue is taken out, mostly from the shadows, where the
    // ambient light of many maps turns it grey-blue
    c *= mix(vec3(1.0, 0.96, 0.84), vec3(1.03, 1.0, 0.94), smoothstep(0.0, 0.5, luma));
    // harder: an S-curve that keeps black and white where they are, and
    // the darkest part a little darker still
    c = clamp(c, 0.0, 1.0);
    c = mix(c, c * c * (3.0 - 2.0 * c), 0.55);
    return c * mix(0.85, 1.0, smoothstep(0.0, 0.35, luma));
}


void main()
{
    // y up, in source radii
    vec2 hz = (v_uv - pc.source.xy) / pc.source.zw * vec2(1.0, -1.0);
    float mask;
    if (pc.color.w > 0.5) {
        mask = 1.0 - smoothstep(0.35, 1.0, length(hz));
    } else {
        vec2 q = vec2(hz.x, (hz.y - 0.5) * 0.62);
        mask = (1.0 - smoothstep(0.30, 1.0, length(q))) *
               smoothstep(-1.0, -0.45, hz.y);
    }
    float t = pc.color.x;
    float seed = pc.color.z;
    vec2 wobble = vec2(
        sin(hz.y * 9.0 - t * 7.0 + seed + sin(hz.x * 5.0 + t * 2.3)),
        cos(hz.y * 7.0 - t * 5.5 + hz.x * 6.0 + seed * 1.7));
    vec4 here = texture(tex_sampler, v_uv);
    float front = pc.front.x;
    mask *= step(front, here.a);
    // texture y runs down, so the vertical wobble flips
    vec2 tc = v_uv + wobble * vec2(1.0, -1.0) * pc.source.zw * 0.07 *
        pc.color.y * mask;
    vec4 there = texture(tex_sampler, tc);
    if (there.a < front)
        there = here;
    vec3 color = there.rgb;
    if (pc.front.y > 0.0)
        color = mix(color, grade(color), pc.front.y);
    out_color = vec4(color, 1.0);
}
