#version 450

// Refraction (vk_refraction): what is behind a glass or translucent water
// face, taken from a copy of the scene made before the face is drawn, and
// bent by a pattern on the surface. Each color channel is bent by a
// slightly different amount, which splits edges seen through the surface
// into colored fringes, as a prism does. The face is then blended over the
// result as usual.

layout(set = 0, binding = 0) uniform sampler2D scene_sampler;

layout(push_constant) uniform Push {
    mat4 mvp;
    vec4 params;    // time, strength, dispersion, 1 for liquids
    vec4 screen;    // 1 / width, 1 / height
} pc;

layout(location = 0) in vec3 v_position;
layout(location = 1) in vec2 v_uv;
layout(location = 0) out vec4 out_color;

void main()
{
    float t = pc.params.x;
    vec2 bend;

    if (pc.params.w > 0.5) {
        // moving ripples, from the world position so that they do not
        // follow the scrolling of the water texture
        vec2 p = (v_position.xy + v_position.zz * 0.7) * 0.045;
        bend = vec2(
            sin(p.x * 1.7 + t * 1.9) + 0.6 * sin(p.y * 2.3 - t * 1.3) +
                0.35 * sin((p.x + p.y) * 3.1 + t * 2.7),
            cos(p.y * 1.9 + t * 1.6) + 0.6 * cos(p.x * 2.1 - t * 1.1) +
                0.35 * cos((p.x - p.y) * 2.9 - t * 2.3)) * 0.5;
    } else {
        // still, uneven glass, from the texture coordinates so that the
        // pattern stays the same size as the texture on the surface
        vec2 q = v_uv * 6.2831853;
        bend = vec2(sin(q.x * 2.0 + 0.8 * sin(q.y * 3.0)),
                    cos(q.y * 2.0 + 0.8 * sin(q.x * 3.0))) * 0.6;
    }

    // gl_FragCoord.w is one over the distance, so the bend shrinks on the
    // screen with distance as the pattern itself does
    float near = clamp(gl_FragCoord.w * 64.0, 0.0, 1.0);
    vec2 offset = bend * pc.params.y * 0.025 * near *
        vec2(pc.screen.x / pc.screen.y, 1.0);

    vec2 uv = gl_FragCoord.xy * pc.screen.xy;
    vec2 lo = pc.screen.xy * 0.5;
    vec2 hi = 1.0 - lo;
    float spread = pc.params.z * 0.5;
    vec3 color;
    color.r = texture(scene_sampler, clamp(uv + offset * (1.0 + spread), lo, hi)).r;
    color.g = texture(scene_sampler, clamp(uv + offset, lo, hi)).g;
    color.b = texture(scene_sampler, clamp(uv + offset * (1.0 - spread), lo, hi)).b;
    out_color = vec4(color, 1.0);
}
