#version 450

// Refraction (vk_refraction): glass and translucent water faces, drawn from
// the world vertex buffer before the faces themselves are blended over them.

layout(push_constant) uniform Push {
    mat4 mvp;
    vec4 params;    // time, strength, dispersion, 1 for liquids
    vec4 screen;    // 1 / width, 1 / height
} pc;

layout(location = 0) in vec3 in_position;
layout(location = 1) in vec4 in_color;
layout(location = 2) in vec2 in_uv;
layout(location = 0) out vec3 v_position;
layout(location = 1) out vec2 v_uv;

void main()
{
    gl_Position = pc.mvp * vec4(in_position, 1.0);
    v_position = in_position;
    v_uv = in_uv;
}
