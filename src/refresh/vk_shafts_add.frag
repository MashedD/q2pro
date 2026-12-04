#version 450

// Adds the light shafts (vk_light_shafts.frag), drawn at a quarter of the
// size of the view, over it, blurred over 3 by 3 of their texels with a
// tent: each of their texels is one point along the line of sight, and the
// grain of those points goes. The shafts are soft anyway.

layout(set = 0, binding = 0) uniform sampler2D tex_sampler;

layout(location = 0) in vec2 v_uv;
layout(location = 1) in vec4 v_color;
layout(location = 0) out vec4 out_color;

void main()
{
    vec2 texel = 1.0 / vec2(textureSize(tex_sampler, 0));
    vec4 sum = vec4(0.0);
    for (int y = -1; y <= 1; y++) {
        for (int x = -1; x <= 1; x++) {
            float weight = float((2 - abs(x)) * (2 - abs(y)));
            sum += texture(tex_sampler, v_uv + texel * vec2(x, y)) * weight;
        }
    }
    out_color = sum / 16.0 * v_color;
}
