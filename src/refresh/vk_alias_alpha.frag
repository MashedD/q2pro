#version 450

// Same layout as vk_alias_push_t: the fields before fog belong to the vertex
// shader, the rest are shared with the world shaders' offsets.
layout(push_constant) uniform Push {
    mat4 mvp;
    vec4 color;
    vec4 shadedir;
    float backlerp;
    float shellscale;
    float depthscale;
    float _pad;
    vec4 fog;
    float intensity;
    float desaturation;
    float _pad2[2];
    vec4 skin_tint;
    vec4 skin_tint_dark;
    vec4 spec_eye;          // xyz in model space, w the strength
    vec4 spec_lights[4];    // origin, w its color in RGBA8, halved
} pc;

layout(set = 0, binding = 0) uniform sampler2D tex_sampler;

layout(location = 0) in vec4 v_color;
layout(location = 1) in vec2 v_uv;
layout(location = 2) flat in float v_mode;
layout(location = 3) in vec3 v_normal;
layout(location = 4) in vec3 v_position;
layout(location = 0) out vec4 out_color;
layout(location = 1) out vec4 out_bloom;

// Highlights from the lights near the model (vk_model_specular), Blinn's
// half-vector model. Quake II skins have no gloss map, so brighter texels,
// which are mostly metal and lit edges, shine more than dark cloth.
const float SHININESS = 16.0;

vec3 specular(vec3 texel)
{
    if (pc.spec_eye.w <= 0.0)
        return vec3(0.0);
    vec3 n = normalize(v_normal);
    vec3 v = normalize(pc.spec_eye.xyz - v_position);
    vec3 sum = vec3(0.0);
    for (int i = 0; i < 4; i++) {
        vec3 color = unpackUnorm4x8(floatBitsToUint(pc.spec_lights[i].w)).rgb;
        if (color == vec3(0.0))
            continue;
        vec3 l = normalize(pc.spec_lights[i].xyz - v_position);
        float nl = dot(n, l);
        if (nl <= 0.0)
            continue;
        float nh = max(dot(n, normalize(l + v)), 0.0);
        // faded in where the surface turns to the light, not cut off
        sum += color * 2.0 * pow(nh, SHININESS) *
            smoothstep(0.0, 0.25, nl);
    }
    float luma = dot(texel, vec3(0.2126, 0.7152, 0.0722));
    return sum * (0.3 + 0.7 * sqrt(luma)) * pc.spec_eye.w;
}

void main()
{
    float mode = mod(v_mode, 4.0);
    vec2 uv = v_uv;


    if (mode > 1.5) {
        out_color = v_color;
        if (pc.fog.a < 0.0) {
            out_color.rgb = mix(out_color.rgb, pc.fog.rgb, -pc.fog.a);
        } else if (pc.fog.a > 0.0) {
            float d = pc.fog.a * gl_FragCoord.z / gl_FragCoord.w;
            float fog = 1.0 - exp(-(d * d));
            out_color.rgb = mix(out_color.rgb, pc.fog.rgb, fog);
        }
        out_bloom = out_color;
        return;
    }

    vec4 texel = texture(tex_sampler, uv);
    if (texel.a <= 0.666) {
        discard;
    }
    out_color = texel;
    // Skin tints that recolor the texture, like a recolored skin would be:
    // a gradient from the dark color along luminance^gamma, before lighting.
    if (pc.skin_tint.a > 0.0 && pc.skin_tint_dark.a > 0.0) {
        float luma = dot(out_color.rgb, vec3(0.2126, 0.7152, 0.0722));
        out_color.rgb = clamp(pc.skin_tint_dark.rgb + pc.skin_tint.rgb *
                              pow(max(luma, 0.0), pc.skin_tint_dark.a),
                              0.0, 1.0);
    }
    if (pc.desaturation > 0.0) {
        float luma = dot(out_color.rgb, vec3(0.2126, 0.7152, 0.0722));
        out_color.rgb = mix(out_color.rgb, vec3(luma), pc.desaturation);
    }
    vec3 shine = specular(out_color.rgb);
    if (pc.intensity < 0.0) {
        out_color.rgb *= (out_color.r + out_color.g + out_color.b) / 3.0;
        out_color.rgb *= v_color.a;
    } else {
        out_color.rgb *= pc.intensity;
    }
    out_color *= v_color;
    // Skin tints (cl_itemtint and friends): recolor by luminance, like the
    // OpenGL shader backend.
    if (pc.skin_tint.a > 0.0 && pc.skin_tint_dark.a <= 0.0) {
        float luma = dot(out_color.rgb, vec3(0.2126, 0.7152, 0.0722));
        luma = 0.15 + 0.85 * sqrt(max(luma, 0.0));
        out_color.rgb = mix(out_color.rgb, vec3(luma) * pc.skin_tint.rgb,
                            pc.skin_tint.a);
    }
    out_color.rgb += shine;
    if (pc.fog.a < 0.0) {
        out_color.rgb = mix(out_color.rgb, pc.fog.rgb, -pc.fog.a);
    } else if (pc.fog.a > 0.0) {
        float d = pc.fog.a * gl_FragCoord.z / gl_FragCoord.w;
        float fog = 1.0 - exp(-(d * d));
        out_color.rgb = mix(out_color.rgb, pc.fog.rgb, fog);
    }
    out_bloom = out_color;
}
