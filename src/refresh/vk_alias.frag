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
// Material map (vk_model_materials): X and Y of the tangent space normal,
// roughness, metal. The default map's X and Y of -1 mean none.
layout(set = 2, binding = 0) uniform sampler2D material_sampler;

layout(location = 0) in vec4 v_color;
layout(location = 1) in vec2 v_uv;
layout(location = 2) flat in float v_mode;
layout(location = 3) in vec3 v_normal;
layout(location = 4) in vec3 v_position;
layout(location = 0) out vec4 out_color;
layout(location = 1) out vec4 out_bloom;

// Highlights from the lights near the model (vk_model_specular), Blinn's
// half-vector model. Without a material map, brighter texels, which are
// mostly metal and lit edges, shine more than dark cloth.
const float SHININESS = 16.0;
const vec3 LUMA = vec3(0.2126, 0.7152, 0.0722);

// The normal of the material map in the model's own space. The texture's
// axes come from how the position and the texture coordinates change on
// screen; the sign of the determinant keeps them right for models seen
// mirrored, such as a left-handed gun.
vec3 material_normal(vec2 xy, vec3 n)
{
    vec3 dp1 = dFdx(v_position);
    vec3 dp2 = dFdy(v_position);
    vec2 duv1 = dFdx(v_uv);
    vec2 duv2 = dFdy(v_uv);
    vec3 dp2perp = cross(dp2, n);
    vec3 dp1perp = cross(n, dp1);
    float side = dot(dp1, dp2perp) < 0.0 ? -1.0 : 1.0;
    vec3 tangent = (dp2perp * duv1.x + dp1perp * duv2.x) * side;
    vec3 bitangent = (dp2perp * duv1.y + dp1perp * duv2.y) * side;
    float scale = inversesqrt(max(max(dot(tangent, tangent),
                                      dot(bitangent, bitangent)), 1e-20));
    float z = sqrt(max(1.0 - dot(xy, xy), 0.0));
    return normalize((tangent * xy.x + bitangent * xy.y) * scale + n * z);
}

// The directional shading of vk_alias.vert.
float shade(vec3 n)
{
    float d = dot(n, pc.shadedir.xyz);
    return (d < 0.0 ? d * 0.3 : d) + 1.0;
}

vec3 specular(vec3 texel, vec3 n, bool mapped, float roughness, float metal)
{
    if (pc.spec_eye.w <= 0.0)
        return vec3(0.0);
    float gloss = 1.0 - roughness;
    float shininess = mapped ? mix(4.0, 96.0, gloss * gloss) : SHININESS;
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
        sum += color * 2.0 * pow(nh, shininess) *
            smoothstep(0.0, 0.25, nl);
    }
    float luma = dot(texel, LUMA);
    if (!mapped)
        return sum * (0.3 + 0.7 * sqrt(luma)) * pc.spec_eye.w;
    // Smooth surfaces and metal shine more, and metal in its own color.
    vec3 tint = clamp(texel / max(luma, 0.08), vec3(0.45), vec3(1.65));
    return sum * mix(0.35, 1.0, metal) * mix(0.25, 1.6, gloss) *
        mix(vec3(1.0), tint, metal) * pc.spec_eye.w;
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

    out_color = texture(tex_sampler, uv);
    // sampled before the discard, which would undefine the derivatives
    vec4 material = texture(material_sampler, uv);
    vec2 relief = material.xy * 2.0 - 1.0;
    bool mapped = relief.x + relief.y > -1.9;
    vec3 normal = normalize(v_normal);
    vec3 shading_normal = mapped ? material_normal(relief, normal) : normal;
#ifdef ALPHA_TEST
    if (out_color.a <= 0.666)
        discard;
#endif
    vec4 color = v_color;
    // the vertex shader lit the smooth surface: light the relief instead
    if (mapped && pc.shadedir.w != 0.0)
        color.rgb *= shade(shading_normal) / shade(normal);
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
    vec3 shine = specular(out_color.rgb, shading_normal, mapped,
                          material.b, material.a);
    if (pc.intensity < 0.0) {
        out_color.rgb *= (out_color.r + out_color.g + out_color.b) / 3.0;
        out_color.rgb *= v_color.a;
    } else {
        out_color.rgb *= pc.intensity;
    }
    out_color *= color;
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
