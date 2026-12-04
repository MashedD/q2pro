#version 450

// Heat haze (gl_heathaze): the scene with how far each pixel is in alpha,
// for vk_heathaze.frag, which can only read one texture. What is drawn in
// front of the hot air must not be distorted, and the depth buffer can't
// be read in the pass that puts the view on screen, which clears it.
//
// The distance along the view is stored as sqrt(distance / 4096): about 5
// units to a step at 100 units, and 0 for the weapon right in front.

layout(set = 0, binding = 0) uniform sampler2D scene_sampler;
layout(set = 0, binding = 1) uniform sampler2D depth_sampler;

layout(push_constant) uniform Push {
    // Projection matrix entries P22 and P32 in z and w.
    vec4 projection;
} pc;

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 out_color;

void main()
{
    ivec2 size = textureSize(depth_sampler, 0);
    float depth = texelFetch(depth_sampler,
                             clamp(ivec2(v_uv * vec2(size)), ivec2(0), size - 1),
                             0).r;
    // as view_position() in vk_contact.frag: P32 and the sum are negative
    float distance = pc.projection.w / min(depth + pc.projection.z, -0.00001);
    out_color = vec4(texture(scene_sampler, v_uv).rgb,
                     sqrt(clamp(distance / 4096.0, 0.0, 1.0)));
}
