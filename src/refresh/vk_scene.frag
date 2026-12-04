#version 450

// Puts the scene target on screen. The alpha of the color is how much of
// the color grade (vk_color_grade) to apply: a darker, harder look with
// less color and no blue cast, in the style of games lit in real time.

layout(set = 0, binding = 0) uniform sampler2D tex_sampler;

layout(location = 0) in vec2 v_uv;
layout(location = 1) in vec4 v_color;
layout(location = 0) out vec4 out_color;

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
    vec3 color = texture(tex_sampler, v_uv).rgb;
    if (v_color.a > 0.0)
        color = mix(color, grade(color), v_color.a);
    out_color = vec4(color * v_color.rgb, 1.0);
}
