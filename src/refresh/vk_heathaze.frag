#version 450

// Heat haze (gl_heathaze, heathaze.c): the 3D view drawn again over one
// source through a moving distortion, the same as GLS_HEAT_HAZE in the
// OpenGL renderer's shader.c. The rectangle covers the source; the shimmer
// fades to nothing at its edges, so it blends into the view under it.

layout(set = 0, binding = 0) uniform sampler2D tex_sampler;

layout(push_constant) uniform Push {
    vec4 rect;
    vec4 color;     // time, strength, seed, 1 for round or 0 for a plume
    vec2 screen;
    vec4 uv;
    vec4 source;    // center and radius in scene texture coordinates
} pc;

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 out_color;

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
    // texture y runs down, so the vertical wobble flips
    vec2 tc = v_uv + wobble * vec2(1.0, -1.0) * pc.source.zw * 0.07 *
        pc.color.y * mask;
    out_color = vec4(texture(tex_sampler, tc).rgb, 1.0);
}
