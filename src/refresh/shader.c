/*
Copyright (C) 2018 Andrey Nazarov

This program is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; either version 2 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License along
with this program; if not, write to the Free Software Foundation, Inc.,
51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
*/

#include "gl.h"
#include "common/sizebuf.h"

// the contact shadow pass alone is close to 4096
#define MAX_SHADER_CHARS    8192

#define GLSL(x)     SZ_Write(buf, CONST_STR_LEN(#x "\n"));
#define GLSF(x)     SZ_Write(buf, CONST_STR_LEN(x))
#define GLSP(...)   shader_printf(buf, __VA_ARGS__)

static cvar_t *gl_bloom_sigma;

q_printf(2, 3)
static void shader_printf(sizebuf_t *buf, const char *fmt, ...)
{
    va_list ap;
    size_t len;

    Q_assert(buf->cursize <= buf->maxsize);

    va_start(ap, fmt);
    len = Q_vsnprintf((char *)buf->data + buf->cursize, buf->maxsize - buf->cursize, fmt, ap);
    va_end(ap);

    Q_assert(len <= buf->maxsize - buf->cursize);
    buf->cursize += len;
}

static void write_header(sizebuf_t *buf, glStateBits_t bits)
{
#if USE_MD5
    if (bits & GLS_MESH_MD5 && gl_config.caps & QGL_CAP_SHADER_STORAGE) {
        if (gl_config.ver_es)
            GLSF("#version 310 es\n");
        else
            GLSF("#version 430\n");
    } else
#endif
    if (gl_config.ver_es) {
        GLSF("#version 300 es\n");
    } else if (gl_config.ver_sl >= QGL_VER(1, 40)) {
        GLSF("#version 140\n");
    } else {
        GLSF("#version 130\n");
        GLSF("#extension GL_ARB_uniform_buffer_object : require\n");
    }

    if (gl_config.ver_es) {
        GLSL(precision mediump float;)
        if (bits & GLS_MESH_ANY)
            GLSL(precision mediump int;)
    }
}

static void write_block(sizebuf_t *buf, glStateBits_t bits)
{
    GLSF("layout(std140) uniform Uniforms {\n");
    GLSL(mat4 m_vp;);
    GLSL(mat4 m_model;);

    if (bits & GLS_MESH_ANY) {
        GLSL(
            vec3 u_old_scale;
            vec3 u_new_scale;
            vec3 u_translate;
            vec3 u_shadedir;
            vec4 u_color;
            vec4 pad_0;
            float pad_1;
            float pad_2;
            float pad_3;
            uint u_weight_ofs;
            uint u_jointnum_ofs;
            float u_shellscale;
            float u_backlerp;
            float u_frontlerp;
        )
    } else {
        GLSL(mat4 m_sky[2];)
    }

    GLSL(
        float u_time;
        float u_modulate;
        float u_add;
        float u_intensity;
        float u_intensity2;
        float u_fog_sky_factor;
        vec2 w_amp;
        vec2 w_phase;
        vec2 u_scroll;
        vec4 u_fog_color;
        vec4 u_heightfog_start;
        vec4 u_heightfog_end;
        float u_heightfog_density;
        float u_heightfog_falloff;
        vec2 pad_4;
        vec4 u_vieworg;
        vec4 u_skin_tint;
        vec4 u_skin_tint_dark;
    )
    GLSF("};\n");
}

static void write_shadedot(sizebuf_t *buf)
{
    GLSL(
        float shadedot(vec3 normal) {
            float d = dot(normal, u_shadedir);
            if (d < 0.0)
                d *= 0.3;
            return d + 1.0;
        }
    )
}

#if USE_MD5
static void write_skel_shader(sizebuf_t *buf, glStateBits_t bits)
{
    GLSL(
        struct Joint {
            vec4 pos;
            mat3x3 axis;
        };
        layout(std140) uniform Skeleton {
            Joint u_joints[256];
        };
    )

    if (gl_config.caps & QGL_CAP_SHADER_STORAGE) {
        GLSL(
            layout(std430, binding = 0) readonly buffer Weights {
                vec4 b_weights[];
            };

            layout(std430, binding = 1) readonly buffer JointNums {
                uint b_jointnums[];
            };
        )
    } else {
        GLSL(
            uniform samplerBuffer u_weights;
            uniform usamplerBuffer u_jointnums;
        )
    }

    GLSL(
        in vec2 a_tc;
        in vec3 a_norm;
        in uvec2 a_vert;

        out vec2 v_tc;
        out vec4 v_color;
    )

    if (bits & GLS_FOG_HEIGHT)
        GLSL(out vec3 v_world_pos;)

    if (bits & GLS_MESH_SHADE)
        write_shadedot(buf);

    GLSF("void main() {\n");
    GLSL(
        vec3 out_pos = vec3(0.0);
        vec3 out_norm = vec3(0.0);

        uint start = a_vert[0];
        uint count = a_vert[1];
    )

    GLSF("for (uint i = start; i < start + count; i++) {\n");
        if (gl_config.caps & QGL_CAP_SHADER_STORAGE) {
            GLSL(
                uint jointnum = b_jointnums[i / 4U];
                jointnum >>= (i & 3U) * 8U;
                jointnum &= 255U;

                vec4 weight = b_weights[i];
            )
        } else {
            GLSL(
                uint jointnum = texelFetch(u_jointnums, int(u_jointnum_ofs + i)).r;
                vec4 weight   = texelFetch(u_weights,   int(u_weight_ofs   + i));
            )
        }
        GLSL(
            Joint joint = u_joints[jointnum];

            vec3 wv = joint.pos.xyz + (weight.xyz * joint.axis) * joint.pos.w;
            out_pos += wv * weight.w;

            out_norm += a_norm * joint.axis * weight.w;
        )
    GLSF("}\n");

    GLSL(v_tc = a_tc;)

    if (bits & GLS_MESH_SHADE)
        GLSL(v_color = vec4(u_color.rgb * shadedot(out_norm), u_color.a);)
    else
        GLSL(v_color = u_color;)

    if (bits & GLS_MESH_SHELL)
        GLSL(out_pos += out_norm * u_shellscale;)

    if (bits & GLS_FOG_HEIGHT)
        GLSL(v_world_pos = (m_model * vec4(out_pos, 1.0)).xyz;)

    GLSL(gl_Position = m_vp * vec4(out_pos, 1.0);)
    GLSF("}\n");
}
#endif

static void write_getnormal(sizebuf_t *buf)
{
    GLSL(
        vec3 get_normal(int norm) {
            const float pi = 3.14159265358979323846;
            const float scale = pi * (2.0 / 255.0);
            float lat = float( uint(norm)       & 255U) * scale;
            float lng = float((uint(norm) >> 8) & 255U) * scale;
            return vec3(
                sin(lat) * cos(lng),
                sin(lat) * sin(lng),
                cos(lat)
            );
        }
    )
}

static void write_mesh_shader(sizebuf_t *buf, glStateBits_t bits)
{
    GLSL(
        in vec2 a_tc;
        in ivec4 a_new_pos;
    )

    if (bits & GLS_MESH_LERP)
        GLSL(in ivec4 a_old_pos;)

    GLSL(
        out vec2 v_tc;
        out vec4 v_color;
    )

    if (bits & GLS_FOG_HEIGHT)
        GLSL(out vec3 v_world_pos;)

    if (bits & (GLS_MESH_SHELL | GLS_MESH_SHADE))
        write_getnormal(buf);

    if (bits & GLS_MESH_SHADE)
        write_shadedot(buf);

    GLSF("void main() {\n");
    GLSL(v_tc = a_tc;)

    if (bits & GLS_MESH_LERP) {
        if (bits & (GLS_MESH_SHELL | GLS_MESH_SHADE))
            GLSL(
                vec3 old_norm = get_normal(a_old_pos.w);
                vec3 new_norm = get_normal(a_new_pos.w);
            )

        GLSL(vec3 pos = vec3(a_old_pos.xyz) * u_old_scale + vec3(a_new_pos.xyz) * u_new_scale + u_translate;)

        if (bits & GLS_MESH_SHELL)
            GLSL(pos += normalize((old_norm * u_backlerp + new_norm * u_frontlerp)) * u_shellscale;)

        if (bits & GLS_MESH_SHADE)
            GLSL(v_color = vec4(u_color.rgb * (shadedot(old_norm) * u_backlerp + shadedot(new_norm) * u_frontlerp), u_color.a);)
        else
            GLSL(v_color = u_color;)
    } else {
        if (bits & (GLS_MESH_SHELL | GLS_MESH_SHADE))
            GLSL(vec3 norm = get_normal(a_new_pos.w);)

        GLSL(vec3 pos = vec3(a_new_pos.xyz) * u_new_scale + u_translate;)

        if (bits & GLS_MESH_SHELL)
            GLSL(pos += norm * u_shellscale;)

        if (bits & GLS_MESH_SHADE)
            GLSL(v_color = vec4(u_color.rgb * shadedot(norm), u_color.a);)
        else
            GLSL(v_color = u_color;)
    }

    if (bits & GLS_FOG_HEIGHT)
        GLSL(v_world_pos = (m_model * vec4(pos, 1.0)).xyz;)

    GLSL(gl_Position = m_vp * vec4(pos, 1.0);)
    GLSF("}\n");
}

static void write_vertex_shader(sizebuf_t *buf, glStateBits_t bits)
{
    write_header(buf, bits);
    write_block(buf, bits);

#if USE_MD5
    if (bits & GLS_MESH_MD5) {
        write_skel_shader(buf, bits);
        return;
    }
#endif

    if (bits & GLS_MESH_MD2) {
        write_mesh_shader(buf, bits);
        return;
    }

    GLSL(in vec4 a_pos;)
    if (bits & GLS_SKY_MASK) {
        GLSL(out vec3 v_dir;)
    } else {
        GLSL(in vec2 a_tc;)
        GLSL(out vec2 v_tc;)
    }

    if (bits & (GLS_LIGHTMAP_ENABLE | GLS_SNOW)) {
        GLSL(in vec2 a_lmtc;)
        GLSL(out vec2 v_lmtc;)
    }

    if (!(bits & GLS_TEXTURE_REPLACE)) {
        GLSL(in vec4 a_color;)
        GLSL(out vec4 v_color;)
    }

    if (bits & (GLS_FOG_HEIGHT | GLS_SNOW_LIGHTS | GLS_PUDDLE))
        GLSL(out vec3 v_world_pos;)

    GLSF("void main() {\n");
    if (bits & GLS_CLASSIC_SKY) {
        GLSL(v_dir = (m_sky[1] * a_pos).xyz;)
    } else if (bits & GLS_DEFAULT_SKY) {
        GLSL(v_dir = (m_sky[0] * a_pos).xyz;)
    } else if (bits & GLS_SCROLL_ENABLE) {
        GLSL(v_tc = a_tc + u_scroll;)
    } else {
        GLSL(v_tc = a_tc;)
    }

    if (bits & (GLS_LIGHTMAP_ENABLE | GLS_SNOW))
        GLSL(v_lmtc = a_lmtc;)

    if (!(bits & GLS_TEXTURE_REPLACE))
        GLSL(v_color = a_color;)

    if (bits & (GLS_FOG_HEIGHT | GLS_SNOW_LIGHTS | GLS_PUDDLE))
        GLSL(v_world_pos = (m_model * a_pos).xyz;)

    GLSL(gl_Position = m_vp * a_pos;)
    GLSF("}\n");
}

#define MAX_SIGMA   25
#define MAX_RADIUS  50

// https://lisyarus.github.io/blog/posts/blur-coefficients-generator.html
static void write_gaussian_blur(sizebuf_t *buf)
{
    float sigma = gl_static.bloom_sigma;
    int radius = min(sigma * 2 + 0.5f, MAX_RADIUS);
    int samples = radius + 1;
    int raw_samples = (radius * 2) + 1;
    float offsets[MAX_RADIUS + 1];
    float weights[(MAX_RADIUS * 2) + 1];

    // should not really happen
    if (radius < 1) {
        GLSL(vec4 blur(sampler2D src, vec2 tc, vec2 dir) { return texture(src, tc); })
        return;
    }

    float sum = 0;
    for (int i = -radius, j = 0; i <= radius; i++, j++) {
        float w = expf(-(i * i) / (sigma * sigma));
        weights[j] = w;
        sum += w;
    }

    for (int i = 0; i < raw_samples; i++)
        weights[i] /= sum;

    for (int i = -radius, j = 0; i <= radius; i += 2, j++) {
        if (i == radius) {
            offsets[j] = i;
            weights[j] = weights[i + radius];
        } else {
            float w0 = weights[i + radius + 0];
            float w1 = weights[i + radius + 1];
            float w = w0 + w1;

            if (w > 0)
                offsets[j] = i + w1 / w;
            else
                offsets[j] = i;

            weights[j] = w;
        }
    }

    GLSP("#define BLUR_SAMPLES %d\n", samples);

    GLSF("const float blur_offsets[BLUR_SAMPLES] = float[BLUR_SAMPLES](\n");
    for (int i = 0; i < samples - 1; i++)
        GLSP("%f, ", offsets[i]);
    GLSP("%f);\n", offsets[samples - 1]);

    GLSF("const float blur_weights[BLUR_SAMPLES] = float[BLUR_SAMPLES](\n");
    for (int i = 0; i < samples - 1; i++)
        GLSP("%f, ", weights[i]);
    GLSP("%f);\n", weights[samples - 1]);

    GLSL(
        vec4 blur(sampler2D src, vec2 tc, vec2 dir) {
            vec4 result = vec4(0.0);
            for (int i = 0; i < BLUR_SAMPLES; i++)
                result += texture(src, tc + dir * blur_offsets[i]) * blur_weights[i];
            return result;
        }
    )
}

static void write_box_blur(sizebuf_t *buf)
{
    GLSL(
        vec4 blur(sampler2D src, vec2 tc, vec2 dir) {
            vec4 result = vec4(0.0);
            const float o = 0.25;
            result += texture(src, tc + vec2(-o, -o) * dir) * 0.25;
            result += texture(src, tc + vec2(-o,  o) * dir) * 0.25;
            result += texture(src, tc + vec2( o, -o) * dir) * 0.25;
            result += texture(src, tc + vec2( o,  o) * dir) * 0.25;
            return result;
        }
    )
}

// Contact shadows (gl_contact_shadows, GL_DrawContactShadows), the same as
// vk_contact.frag: rays go up and to the sides from each pixel through the
// depth buffer, bound to u_texture. u_fog_color holds the projection
// entries P00, P11, P22 and P32, u_heightfog_start world up in view space
// and the strength, u_heightfog_end world x in view space and the length of
// the rays, u_vieworg world y in view space, w_amp the size of a texel.
static void write_contact_shadow(sizebuf_t *buf)
{
    GLSL(
        vec3 contact_pos(vec2 uv) {
            float d = texture(u_texture, uv).r * 2.0 - 1.0;
            float z = -u_fog_color.w / min(d + u_fog_color.z, -0.00001);
            vec2 ndc = uv * 2.0 - 1.0;
            return vec3(ndc.x * -z / u_fog_color.x, ndc.y * -z / u_fog_color.y, z);
        }

        vec2 contact_uv(vec3 p) {
            return vec2(u_fog_color.x * p.x, u_fog_color.y * p.y) / -p.z * 0.5 + 0.5;
        }

        vec3 contact_nearer(vec3 p, vec3 a, vec3 b) {
            return abs(a.z - p.z) < abs(b.z - p.z) ? a - p : p - b;
        }

        vec3 contact_normal(vec2 uv, vec3 s) {
            vec3 dx = contact_nearer(s, contact_pos(uv + vec2(w_amp.x, 0.0)),
                                        contact_pos(uv - vec2(w_amp.x, 0.0)));
            vec3 dy = contact_nearer(s, contact_pos(uv + vec2(0.0, w_amp.y)),
                                        contact_pos(uv - vec2(0.0, w_amp.y)));
            vec3 n = normalize(cross(dx, dy));
            return dot(n, s) > 0.0 ? -n : n;
        }

        float contact_slope(vec2 uv, vec3 s) {
            vec2 dx = vec2(contact_pos(uv + vec2(w_amp.x, 0.0)).z,
                           contact_pos(uv - vec2(w_amp.x, 0.0)).z) - s.z;
            vec2 dy = vec2(contact_pos(uv + vec2(0.0, w_amp.y)).z,
                           contact_pos(uv - vec2(0.0, w_amp.y)).z) - s.z;
            return max(min(abs(dx.x), abs(dx.y)), min(abs(dy.x), abs(dy.y)));
        }

        float contact_exit(vec2 a, vec2 b) {
            vec2 d = b - a;
            vec2 f = mix(-a, 1.0 - a, step(0.0, d)) / max(abs(d), vec2(1e-6)) * sign(d);
            f = mix(f, vec2(1.0), lessThan(abs(d), vec2(1e-6)));
            return clamp(min(f.x, f.y), 0.0, 1.0);
        }

        float contact_darkness(vec2 uv) {
            if (texture(u_texture, uv).r >= 0.99999)
                return 0.0;
            vec3 p = contact_pos(uv);
            float dist = -p.z;
            if (dist < 16.0)
                return 0.0;

            vec3 n = contact_normal(uv, p);
            float len = u_heightfog_end.w;
            vec3 origin = p + n * (0.5 + dist * 0.003);
            float bias = 0.5 + dist * 0.004 + 2.0 * min(contact_slope(uv, p), len * 0.25);
            float occlusion = 0.0;
            float seen = 0.0;

            float jitter = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));

            for (int k = 0; k < 8; k++) {
                float angle = (float(k) + 0.5) * 0.7853982;
                vec3 side = cos(angle) * u_heightfog_end.xyz + sin(angle) * u_vieworg.xyz;
                vec3 dir = normalize(u_heightfog_start.xyz + side);
                float weight = smoothstep(0.25, 0.5, dot(n, dir));
                if (weight <= 0.0) {
                    seen += 1.0;
                    continue;
                }
                float blocked = 0.0;
                float through = 1.0;
                float last_t = 0.0;
                float last_behind = 0.0;
                vec3 last_q = origin;
                vec2 last_uv = uv;
                for (int i = 1; i <= 8; i++) {
                    float t = len * (float(i) - 0.25 - 0.5 * fract((float(k) + 0.5) * 0.125 + jitter)) / 8.0;
                    vec3 q = origin + dir * t;
                    if (q.z > -1.0) {
                        through = last_t / len;
                        break;
                    }
                    vec2 quv = contact_uv(q);
                    if (any(lessThan(quv, vec2(0.0))) || any(greaterThan(quv, vec2(1.0)))) {
                        through = mix(last_t, t, contact_exit(last_uv, quv)) / len;
                        break;
                    }
                    vec3 s = contact_pos(quv);
                    float behind = s.z - q.z;
                    float f = -1.0;
                    if (behind > bias && behind < len) {
                        f = clamp((bias - last_behind) /
                                  max(behind - last_behind, 0.001), 0.0, 1.0);
                    } else if (behind >= len) {
                        vec3 ns = contact_normal(quv, s);
                        float d0 = dot(last_q - s, ns);
                        float d1 = dot(q - s, ns);
                        if (d1 < 0.0 && d0 > d1 && -d1 < len / 8.0 * 1.5 + bias) {
                            float g = clamp(d0 / (d0 - d1), 0.0, 1.0);
                            vec3 c = mix(last_q, q, g);
                            if (abs(contact_pos(contact_uv(c)).z - c.z) < bias + len / 8.0)
                                f = g;
                        }
                    }
                    if (f >= 0.0) {
                        float d = mix(last_t, t, f) / len;
                        vec2 edge = min(quv, 1.0 - quv);
                        float sure = smoothstep(0.0, 0.03, min(edge.x, edge.y));
                        blocked = (1.0 - d * d) * sure;
                        through = mix(d, 1.0, sure);
                        break;
                    }
                    last_t = t;
                    last_behind = behind;
                    last_q = q;
                    last_uv = quv;
                }
                occlusion += blocked * weight;
                seen += through * weight + 1.0 - weight;
            }

            float fade = 1.0 - smoothstep(1200.0, 2000.0, dist);
            return clamp(occlusion / max(seen, 4.0) * u_heightfog_start.w * 1.5 * fade, 0.0, 0.85);
        }
    )
}

// XXX: this is very broken. but that's how it is in re-release.
static void write_height_fog(sizebuf_t *buf, glStateBits_t bits)
{
    GLSL({
        float dir_z = normalize(v_world_pos - u_vieworg.xyz).z;
        float s = sign(dir_z);
        dir_z += 0.00001 * (1.0 - s * s);
        float eye = u_vieworg.z - u_heightfog_start.w;
        float pos = v_world_pos.z - u_heightfog_start.w;
        float density = (exp(-u_heightfog_falloff * eye) -
                         exp(-u_heightfog_falloff * pos)) / (u_heightfog_falloff * dir_z);
        float extinction = 1.0 - clamp(exp(-density), 0.0, 1.0);
        float fraction = clamp((pos - u_heightfog_start.w) / (u_heightfog_end.w - u_heightfog_start.w), 0.0, 1.0);
        vec3 fog_color = mix(u_heightfog_start.rgb, u_heightfog_end.rgb, fraction) * extinction;
        float fog = (1.0 - exp(-(u_heightfog_density * frag_depth))) * extinction;
        diffuse.rgb = mix(diffuse.rgb, fog_color.rgb, fog);
    )

    if (bits & GLS_BLOOM_GENERATE)
        GLSL(bloom.rgb *= 1.0 - fog;)

    GLSL(})
}

static void write_fragment_shader(sizebuf_t *buf, glStateBits_t bits)
{
    write_header(buf, bits);

    if (bits & GLS_UNIFORM_MASK)
        write_block(buf, bits);

    if (bits & GLS_CLASSIC_SKY) {
        GLSL(
            uniform sampler2D u_texture1;
            uniform sampler2D u_texture2;
        )
    } else if (bits & GLS_DEFAULT_SKY) {
        GLSL(uniform samplerCube u_texture;)
    } else {
        GLSL(uniform sampler2D u_texture;)
        if (bits & GLS_BLOOM_OUTPUT)
            GLSL(uniform sampler2D u_bloom;)
        if (bits & GLS_HEAT_HAZE)
            GLSL(uniform sampler2D u_depth;)
    }

    if (bits & GLS_SKY_MASK)
        GLSL(in vec3 v_dir;)
    else
        GLSL(in vec2 v_tc;)

    if (bits & GLS_LIGHTMAP_ENABLE) {
        GLSL(uniform sampler2D u_lightmap;)
        GLSL(in vec2 v_lmtc;)
    } else if (bits & GLS_SNOW) {
        // snow cover (snow_gl.c): v_lmtc.x is how far the snow has come,
        // v_tc the world position, for value noise along its edge
        GLSL(in vec2 v_lmtc;)
        GLSL(
            float snow_hash(vec2 p) {
                return fract(sin(dot(p, vec2(127.1, 311.7))) * 43758.5453);
            }
            float snow_noise(vec2 p) {
                vec2 i = floor(p);
                vec2 f = fract(p);
                f = f * f * (3.0 - 2.0 * f);
                return mix(mix(snow_hash(i), snow_hash(i + vec2(1.0, 0.0)), f.x),
                           mix(snow_hash(i + vec2(0.0, 1.0)), snow_hash(i + vec2(1.0, 1.0)), f.x), f.y);
            }
        )
        // rings where raindrops hit a puddle, like vk_snow.frag
        if (bits & GLS_PUDDLE)
            GLSL(
                float snow_ripples(vec2 p, float t) {
                    vec2 cell = floor(p / 10.0);
                    float total = 0.0;
                    for (int y = -1; y <= 1; y++) {
                        for (int x = -1; x <= 1; x++) {
                            vec2 c = cell + vec2(x, y);
                            vec2 center = (c + vec2(snow_hash(c + 3.1), snow_hash(c + 7.7))) * 10.0;
                            float phase = fract(t * 0.9 + snow_hash(c));
                            float ring = abs(length(p - center) - phase * 4.5);
                            total += (1.0 - smoothstep(0.0, 0.4, ring)) * (1.0 - phase);
                        }
                    }
                    return total;
                }
            )
    }

    if (bits & GLS_GLOWMAP_ENABLE)
        GLSL(uniform sampler2D u_glowmap;)

    if (!(bits & GLS_TEXTURE_REPLACE))
        GLSL(in vec4 v_color;)

    if (gl_config.ver_es)
        GLSL(layout(location = 0))
    GLSL(out vec4 o_color;)

    if (bits & GLS_BLOOM_GENERATE) {
        if (gl_config.ver_es)
            GLSL(layout(location = 1))
        GLSL(out vec4 o_bloom;)
    }

    if (bits & (GLS_FOG_HEIGHT | GLS_SNOW_LIGHTS | GLS_PUDDLE))
        GLSL(in vec3 v_world_pos;)

    if (bits & GLS_BLUR_GAUSS)
        write_gaussian_blur(buf);
    else if (bits & GLS_BLUR_BOX)
        write_box_blur(buf);

    if (bits & GLS_CONTACT_SHADOW)
        write_contact_shadow(buf);

    GLSF("void main() {\n");
    if (bits & GLS_CLASSIC_SKY) {
        GLSL(
            float len = length(v_dir);
            vec2 dir = v_dir.xy * (3.0 / len);
            vec2 tc1 = dir + vec2(u_time * 0.0625);
            vec2 tc2 = dir + vec2(u_time * 0.1250);
            vec4 solid = texture(u_texture1, tc1);
            vec4 alpha = texture(u_texture2, tc2);
            vec4 diffuse = vec4((solid.rgb - alpha.rgb * 0.25) * 0.65, 1.0);
        )
    } else if (bits & GLS_DEFAULT_SKY) {
        GLSL(vec4 diffuse = texture(u_texture, v_dir);)
    } else {
        GLSL(vec2 tc = v_tc;)

        if (bits & GLS_WARP_ENABLE)
            GLSL(tc += w_amp * sin(tc.ts * w_phase + u_time);)

        // heat haze (heathaze.c, GL_DrawHeatHaze): u_fog_color is the
        // source's center and radius in scene coordinates, w_amp its
        // strength and seed, w_phase.x 1 for a round source, 0 for a plume
        // rising from lava. The shimmer fades to nothing at the edges of
        // the rectangle, so it blends into the scene drawn under it.
        // w_phase.y is the depth buffer value where the hot air starts:
        // what is drawn nearer stands in front of it, and is neither
        // distorted nor pulled into what is distorted beside it. 0 when
        // the depth buffer can't be read.
        if (bits & GLS_HEAT_HAZE) {
            GLSL({
                vec2 hz = (tc - u_fog_color.xy) / u_fog_color.zw;
                float mask;
                if (w_phase.x > 0.5) {
                    mask = 1.0 - smoothstep(0.35, 1.0, length(hz));
                } else {
                    vec2 q = vec2(hz.x, (hz.y - 0.5) * 0.62);
                    mask = (1.0 - smoothstep(0.30, 1.0, length(q))) *
                           smoothstep(-1.0, -0.45, hz.y);
                }
                float seed = w_amp.y;
                vec2 wobble = vec2(
                    sin(hz.y * 9.0 - u_time * 7.0 + seed + sin(hz.x * 5.0 + u_time * 2.3)),
                    cos(hz.y * 7.0 - u_time * 5.5 + hz.x * 6.0 + seed * 1.7));
                vec2 tc0 = tc;
                mask *= step(w_phase.y, texture(u_depth, tc0).r);
                tc += wobble * u_fog_color.zw * 0.07 * w_amp.x * mask;
                if (texture(u_depth, tc).r < w_phase.y)
                    tc = tc0;
            })
        }

        if (bits & GLS_CONTACT_SHADOW)
            GLSL(vec4 diffuse = vec4(0.0, 0.0, 0.0, contact_darkness(tc));)
        else if (bits & GLS_BLUR_MASK)
            GLSL(vec4 diffuse = blur(u_texture, tc, u_fog_color.xy);)
        else
            GLSL(vec4 diffuse = texture(u_texture, tc);)
    }

    if (bits & GLS_ALPHATEST_ENABLE)
        GLSL(if (diffuse.a <= 0.666) discard;)

    // leave out the snow that hasn't grown yet, along a ragged line, and
    // darken the thin snow just behind it a little, like vk_snow.frag
    if (bits & GLS_SNOW) {
        GLSL(float snow_front;)
        GLSL({
            float snow_n = snow_noise(v_tc / 14.0) * 0.65 + snow_noise(v_tc / 5.0) * 0.35;
            snow_front = v_lmtc.x + (snow_n - 0.5) * 0.3;
            if (snow_front < 0.0)
                discard;
            diffuse.rgb *= 0.82 + 0.18 * clamp(snow_front * 6.0, 0.0, 1.0);
        })
    }

    // Skin tints that recolor the texture, like a recolored skin would be:
    // a gradient from the dark color along luminance^gamma, before lighting.
    if (bits & GLS_SKINTINT) {
        GLSL(
            if (u_skin_tint.a > 0.0 && u_skin_tint_dark.a > 0.0) {
                float luma = dot(diffuse.rgb, vec3(0.2126, 0.7152, 0.0722));
                diffuse.rgb = clamp(u_skin_tint_dark.rgb + u_skin_tint.rgb *
                                    pow(max(luma, 0.0), u_skin_tint_dark.a),
                                    0.0, 1.0);
            }
        )
    }

    if (bits & GLS_BLOOM_GENERATE)
        GLSL(vec4 bloom = vec4(0.0);)

    if (bits & GLS_LIGHTMAP_ENABLE) {
        GLSL(vec4 lightmap = texture(u_lightmap, v_lmtc);)

        if (bits & GLS_GLOWMAP_ENABLE) {
            GLSL(vec4 glowmap = texture(u_glowmap, tc);)
            GLSL(lightmap = mix(lightmap, vec4(1.0), glowmap.a);)

            if (bits & GLS_BLOOM_GENERATE) {
                GLSL(bloom.rgb = diffuse.rgb * glowmap.a;)
                if (bits & GLS_INTENSITY_ENABLE)
                    GLSL(bloom.rgb *= u_intensity;)
            }
        }

        // alpha is the contact shadow (put_blocklights() in surf.c)
        GLSL(diffuse.rgb *= (lightmap.rgb + u_add) * u_modulate * lightmap.a;)
    }

    if (bits & (GLS_INTENSITY_ENABLE | GLS_INTENSITY_2D))
        GLSL(diffuse.rgb *= u_intensity;)

    if (bits & GLS_DEFAULT_FLARE)
        GLSL(
             diffuse.rgb *= (diffuse.r + diffuse.g + diffuse.b) / 3.0;
             diffuse.rgb *= v_color.a;
        )

    if (!(bits & GLS_TEXTURE_REPLACE))
        GLSL(diffuse *= v_color;)

    if (bits & GLS_SNOW_LIGHTS)
        GLSL(float snow_light_scale = 0.7;)

    // rain puddles (snow_gl.c), like vk_snow.frag: dark water that shows
    // more of the sky's light at grazing angles, with rings where raindrops
    // hit; v_color is the light there, m_sky[0][3].x how hard it rains
    if (bits & GLS_PUDDLE) {
        GLSL({
            vec3 eye = normalize(u_vieworg.xyz - v_world_pos);
            float fresnel = 0.25 + 0.75 * pow(1.0 - clamp(eye.z, 0.0, 1.0), 4.0);
            vec3 sky = u_fog_color.a > 0.0 ? u_fog_color.rgb : vec3(0.5, 0.55, 0.62);
            vec3 lit = 0.55 + 0.45 * v_color.rgb;
            float rings = snow_ripples(v_tc, u_time) * m_sky[0][3].x;
            // the texture is white; its alpha keeps the sampler in use
            float tex = diffuse.a;
            diffuse.rgb = mix(vec3(0.02) * v_color.rgb, sky * lit, fresnel) * tex;
            diffuse.rgb += rings * 0.25 * lit;
            diffuse.a = clamp(0.55 + 0.4 * fresnel + rings * 0.15, 0.0, 0.95) *
                        clamp(snow_front * 4.0, 0.0, 1.0) * tex;
        )
        if (bits & GLS_SNOW_LIGHTS)
            GLSL(snow_light_scale = 0.5 * (0.3 + fresnel);)
        GLSL(})
    }

    // dynamic lights on the snow cover (snow_gl.c), like vk_snow.frag:
    // m_sky[0] holds their origins and reach, m_sky[1] their colors
    if (bits & GLS_SNOW_LIGHTS) {
        GLSL(
            for (int i = 0; i < 3; i++) {
                float reach = m_sky[0][i].w;
                if (reach <= 0.0)
                    break;
                vec3 d = m_sky[0][i].xyz - v_world_pos;
                float dist = length(d);
                float falloff = max(1.0 - dist / reach, 0.0);
                float facing = clamp(0.55 + 0.45 * d.z / max(dist, 1.0), 0.2, 1.0);
                diffuse.rgb += snow_light_scale * m_sky[1][i].rgb * (m_sky[1][i].w * falloff * facing);
            }
        )
    }

    if (bits & GLS_SKINTINT) {
        GLSL(
            if (u_skin_tint.a > 0.0 && u_skin_tint_dark.a <= 0.0) {
                float luma = dot(diffuse.rgb, vec3(0.2126, 0.7152, 0.0722));
                luma = 0.15 + 0.85 * sqrt(max(luma, 0.0));
                diffuse.rgb = mix(diffuse.rgb,
                                  vec3(luma) * u_skin_tint.rgb,
                                  u_skin_tint.a);
            }
        )
    }

    if (!(bits & GLS_LIGHTMAP_ENABLE) && (bits & GLS_GLOWMAP_ENABLE)) {
        GLSL(vec4 glowmap = texture(u_glowmap, tc);)
        if (bits & GLS_INTENSITY_ENABLE)
            GLSL(diffuse.rgb += glowmap.rgb * u_intensity2;)
        else
            GLSL(diffuse.rgb += glowmap.rgb;)

        if (bits & GLS_BLOOM_GENERATE) {
            GLSL(bloom.rgb = glowmap.rgb;)
            if (bits & GLS_INTENSITY_ENABLE)
                GLSL(bloom.rgb *= u_intensity2;)
        }
    }

    if (bits & GLS_BLOOM_GENERATE) {
        if ((bits & GLS_BLOOM_LAMP_STRONG) && (bits & GLS_LIGHTMAP_ENABLE)) {
            // Glowing world faces without a glow map, gl_bloom_lamps 2: seed
            // bloom from their bright texture texels, three times over, like
            // the archived builds. The lightmap is left out, so dynamic
            // lights don't recolor the halo. gl_bloom_lamps 1 uses the lit
            // color below, for a softer glow.
            GLSL(
                vec3 lamp = texture(u_texture, tc).rgb;
                float lamp_luma = dot(lamp, vec3(0.2126, 0.7152, 0.0722));
                bloom = vec4(lamp * smoothstep(0.02, 0.18, lamp_luma) * 3.0 * u_intensity,
                             diffuse.a);
            )
        } else if (bits & GLS_BLOOM_SHELL) {
            GLSL(bloom = diffuse;)
        } else {
            GLSL(bloom.a = diffuse.a;)
        }
    }

    if (bits & (GLS_FOG_GLOBAL | GLS_FOG_HEIGHT))
        GLSL(float frag_depth = gl_FragCoord.z / gl_FragCoord.w;)

    if (bits & GLS_FOG_GLOBAL) {
        GLSL({
            float d = u_fog_color.a * frag_depth;
            float fog = 1.0 - exp(-(d * d));
            diffuse.rgb = mix(diffuse.rgb, u_fog_color.rgb, fog);
        )

        if (bits & GLS_BLOOM_GENERATE)
            GLSL(bloom.rgb *= 1.0 - fog;)

        GLSL(})
    }

    if (bits & GLS_FOG_HEIGHT)
        write_height_fog(buf, bits);

    if (bits & GLS_FOG_SKY)
        GLSL(diffuse.rgb = mix(diffuse.rgb, u_fog_color.rgb, u_fog_sky_factor);)

    if (bits & GLS_BLOOM_OUTPUT)
        GLSL(diffuse.rgb += texture(u_bloom, tc).rgb;)

    if (bits & GLS_BLOOM_GENERATE)
        GLSL(o_bloom = bloom;)

    if (bits & GLS_BLOOM_ONLY)
        GLSL(o_color = vec4(0.0);)
    else
        GLSL(o_color = diffuse;)
    GLSF("}\n");
}

static GLuint create_shader(GLenum type, const sizebuf_t *buf)
{
    const GLchar *data = (const GLchar *)buf->data;
    GLint size = buf->cursize;

    GLuint shader = qglCreateShader(type);
    if (!shader) {
        Com_EPrintf("Couldn't create shader\n");
        return 0;
    }

    Com_DDDPrintf("Compiling %s shader (%d bytes):\n%.*s\n",
                  type == GL_VERTEX_SHADER ? "vertex" : "fragment", size, size, data);

    qglShaderSource(shader, 1, &data, &size);
    qglCompileShader(shader);
    GLint status = 0;
    qglGetShaderiv(shader, GL_COMPILE_STATUS, &status);
    if (!status) {
        char buffer[MAX_STRING_CHARS];

        buffer[0] = 0;
        qglGetShaderInfoLog(shader, sizeof(buffer), NULL, buffer);
        qglDeleteShader(shader);

        if (buffer[0])
            Com_Printf("%s", buffer);

        Com_EPrintf("Error compiling %s shader\n",
                    type == GL_VERTEX_SHADER ? "vertex" : "fragment");
        return 0;
    }

    return shader;
}

static bool bind_uniform_block(GLuint program, const char *name, size_t cpu_size, GLuint binding)
{
    GLuint index = qglGetUniformBlockIndex(program, name);
    if (index == GL_INVALID_INDEX) {
        Com_EPrintf("%s block not found\n", name);
        return false;
    }

    GLint gpu_size = 0;
    qglGetActiveUniformBlockiv(program, index, GL_UNIFORM_BLOCK_DATA_SIZE, &gpu_size);
    if (gpu_size != cpu_size) {
        Com_EPrintf("%s block size mismatch: %d != %zu\n", name, gpu_size, cpu_size);
        return false;
    }

    qglUniformBlockBinding(program, index, binding);
    return true;
}

static void bind_texture_unit(GLuint program, const char *name, GLuint tmu)
{
    GLint loc = qglGetUniformLocation(program, name);
    if (loc == -1) {
        Com_EPrintf("Texture %s not found\n", name);
        return;
    }
    qglUniform1i(loc, tmu);
}

static GLuint create_and_use_program(glStateBits_t bits)
{
    char buffer[MAX_SHADER_CHARS];
    sizebuf_t sb;

    GLuint program = qglCreateProgram();
    if (!program) {
        Com_EPrintf("Couldn't create program\n");
        return 0;
    }

    SZ_Init(&sb, buffer, sizeof(buffer), "GLSL");
    write_vertex_shader(&sb, bits);
    GLuint shader_v = create_shader(GL_VERTEX_SHADER, &sb);
    if (!shader_v)
        goto fail;

    SZ_Clear(&sb);
    write_fragment_shader(&sb, bits);
    GLuint shader_f = create_shader(GL_FRAGMENT_SHADER, &sb);
    if (!shader_f) {
        qglDeleteShader(shader_v);
        goto fail;
    }

    qglAttachShader(program, shader_v);
    qglAttachShader(program, shader_f);

#if USE_MD5
    if (bits & GLS_MESH_MD5) {
        qglBindAttribLocation(program, VERT_ATTR_MESH_TC, "a_tc");
        qglBindAttribLocation(program, VERT_ATTR_MESH_NORM, "a_norm");
        qglBindAttribLocation(program, VERT_ATTR_MESH_VERT, "a_vert");
    } else
#endif
    if (bits & GLS_MESH_MD2) {
        qglBindAttribLocation(program, VERT_ATTR_MESH_TC, "a_tc");
        if (bits & GLS_MESH_LERP)
            qglBindAttribLocation(program, VERT_ATTR_MESH_OLD_POS, "a_old_pos");
        qglBindAttribLocation(program, VERT_ATTR_MESH_NEW_POS, "a_new_pos");
    } else {
        qglBindAttribLocation(program, VERT_ATTR_POS, "a_pos");
        if (!(bits & GLS_SKY_MASK))
            qglBindAttribLocation(program, VERT_ATTR_TC, "a_tc");
        if (bits & (GLS_LIGHTMAP_ENABLE | GLS_SNOW))
            qglBindAttribLocation(program, VERT_ATTR_LMTC, "a_lmtc");
        if (!(bits & GLS_TEXTURE_REPLACE))
            qglBindAttribLocation(program, VERT_ATTR_COLOR, "a_color");
    }

    if (bits & GLS_BLOOM_GENERATE && !gl_config.ver_es) {
        qglBindFragDataLocation(program, 0, "o_color");
        qglBindFragDataLocation(program, 1, "o_bloom");
    }

    qglLinkProgram(program);

    qglDeleteShader(shader_v);
    qglDeleteShader(shader_f);

    GLint status = 0;
    qglGetProgramiv(program, GL_LINK_STATUS, &status);
    if (!status) {
        char buffer[MAX_STRING_CHARS];

        buffer[0] = 0;
        qglGetProgramInfoLog(program, sizeof(buffer), NULL, buffer);

        if (buffer[0])
            Com_Printf("%s", buffer);

        Com_EPrintf("Error linking program\n");
        goto fail;
    }

    if (!bind_uniform_block(program, "Uniforms", sizeof(gls.u_block), UBO_UNIFORMS))
        goto fail;

#if USE_MD5
    if (bits & GLS_MESH_MD5)
        if (!bind_uniform_block(program, "Skeleton", sizeof(glJoint_t) * MD5_MAX_JOINTS, UBO_SKELETON))
            goto fail;
#endif

    qglUseProgram(program);

#if USE_MD5
    if (bits & GLS_MESH_MD5 && !(gl_config.caps & QGL_CAP_SHADER_STORAGE)) {
        bind_texture_unit(program, "u_weights", TMU_SKEL_WEIGHTS);
        bind_texture_unit(program, "u_jointnums", TMU_SKEL_JOINTNUMS);
    }
#endif

    if (bits & GLS_CLASSIC_SKY) {
        bind_texture_unit(program, "u_texture1", TMU_TEXTURE);
        bind_texture_unit(program, "u_texture2", TMU_LIGHTMAP);
    } else {
        bind_texture_unit(program, "u_texture", TMU_TEXTURE);
        if (bits & GLS_BLOOM_OUTPUT)
            bind_texture_unit(program, "u_bloom", TMU_LIGHTMAP);
        if (bits & GLS_HEAT_HAZE)
            bind_texture_unit(program, "u_depth", TMU_GLOWMAP);
    }

    if (bits & GLS_LIGHTMAP_ENABLE)
        bind_texture_unit(program, "u_lightmap", TMU_LIGHTMAP);

    if (bits & GLS_GLOWMAP_ENABLE)
        bind_texture_unit(program, "u_glowmap", TMU_GLOWMAP);

    return program;

fail:
    qglDeleteProgram(program);
    return 0;
}

static void shader_use_program(glStateBits_t key)
{
    GLuint *prog = HashMap_Lookup(GLuint, gl_static.programs, &key);

    if (prog) {
        qglUseProgram(*prog);
    } else {
        GLuint val = create_and_use_program(key);
        HashMap_Insert(gl_static.programs, &key, &val);
    }
}

static void shader_state_bits(glStateBits_t bits)
{
    glStateBits_t diff = bits ^ gls.state_bits;

    if (diff & GLS_COMMON_MASK)
        GL_CommonStateBits(bits);

    if (diff & GLS_SHADER_MASK)
        shader_use_program(bits & GLS_SHADER_MASK);

    if (diff & GLS_SCROLL_MASK && bits & GLS_SCROLL_ENABLE) {
        GL_ScrollPos(gls.u_block.scroll, bits);
        gls.u_block_dirty = true;
    }

    if (diff & GLS_BLOOM_GENERATE && glr.framebuffer_bound) {
        int n = (bits & GLS_BLOOM_GENERATE) ? 2 : 1;
        qglDrawBuffers(n, (const GLenum []) {
            GL_COLOR_ATTACHMENT0,
            GL_COLOR_ATTACHMENT1
        });
    }
}

static void shader_array_bits(glArrayBits_t bits)
{
    glArrayBits_t diff = bits ^ gls.array_bits;

    for (int i = 0; i < VERT_ATTR_COUNT; i++) {
        if (!(diff & BIT(i)))
            continue;
        if (bits & BIT(i))
            qglEnableVertexAttribArray(i);
        else
            qglDisableVertexAttribArray(i);
    }
}

static void shader_array_pointers(const glVaDesc_t *desc, const GLfloat *ptr)
{
    uintptr_t base = (uintptr_t)ptr;

    for (int i = 0; i < VERT_ATTR_COUNT; i++) {
        const glVaDesc_t *d = &desc[i];
        if (d->size) {
            const GLenum type = d->type ? GL_UNSIGNED_BYTE : GL_FLOAT;
            qglVertexAttribPointer(i, d->size, type, d->type, d->stride, (void *)(base + d->offset));
        }
    }
}

static void shader_tex_coord_pointer(const GLfloat *ptr)
{
    qglVertexAttribPointer(VERT_ATTR_TC, 2, GL_FLOAT, GL_FALSE, 0, ptr);
}

static void shader_color(GLfloat r, GLfloat g, GLfloat b, GLfloat a)
{
    qglVertexAttrib4f(VERT_ATTR_COLOR, r, g, b, a);
}

static void shader_load_uniforms(void)
{
    GL_BindBuffer(GL_UNIFORM_BUFFER, gl_static.uniform_buffer);
    qglBufferData(GL_UNIFORM_BUFFER, sizeof(gls.u_block), &gls.u_block, GL_DYNAMIC_DRAW);
    c.uniformUploads++;
}

static void shader_load_matrix(GLenum mode, const GLfloat *matrix)
{
    switch (mode) {
    case GL_MODELVIEW:
        memcpy(gls.view_matrix, matrix, sizeof(gls.view_matrix));
        break;
    case GL_PROJECTION:
        memcpy(gls.proj_matrix, matrix, sizeof(gls.proj_matrix));
        break;
    default:
        Q_assert(!"bad mode");
    }

    GL_MultMatrix(gls.u_block.m_vp, gls.proj_matrix, gls.view_matrix);
    gls.u_block_dirty = true;
}

static void shader_setup_2d(void)
{
    gls.u_block.time = glr.fd.time;
    gls.u_block.modulate = 1.0f;
    gls.u_block.add = 0.0f;
    gls.u_block.intensity = Cvar_ClampValue(gl_intensity_2D, 0.0f, 5.0f);
    gls.u_block.intensity2 = 1.0f;

    gls.u_block.w_amp[0] = 0.0025f;
    gls.u_block.w_amp[1] = 0.0025f;
    gls.u_block.w_phase[0] = M_PIf * 10;
    gls.u_block.w_phase[1] = M_PIf * 10;
}

static void shader_setup_fog(void)
{
    if (!(glr.fog_bits | glr.fog_bits_sky))
        return;

    VectorCopy(glr.fd.fog.color, gls.u_block.fog_color);
    gls.u_block.fog_color[3] = glr.fd.fog.density / 64;
    gls.u_block.fog_sky_factor = glr.fd.fog.sky_factor;

    VectorCopy(glr.fd.heightfog.start.color, gls.u_block.heightfog_start);
    gls.u_block.heightfog_start[3] = glr.fd.heightfog.start.dist;

    VectorCopy(glr.fd.heightfog.end.color, gls.u_block.heightfog_end);
    gls.u_block.heightfog_end[3] = glr.fd.heightfog.end.dist;

    gls.u_block.heightfog_density = glr.fd.heightfog.density;
    gls.u_block.heightfog_falloff = glr.fd.heightfog.falloff;
}

static void shader_setup_3d(void)
{
    gls.u_block.time = glr.fd.time;
    gls.u_block.modulate = gl_modulate->value * gl_modulate_world->value;
    gls.u_block.add = gl_brightness->value;
    gls.u_block.intensity = gl_intensity->value;
    gls.u_block.intensity2 = gl_intensity->value * gl_glowmap_intensity->value;

    gls.u_block.w_amp[0] = 0.0625f;
    gls.u_block.w_amp[1] = 0.0625f;
    gls.u_block.w_phase[0] = 4;
    gls.u_block.w_phase[1] = 4;

    shader_setup_fog();

    R_RotateForSky();

    // setup default matrices for world
    memcpy(gls.u_block.m_sky, glr.skymatrix, sizeof(gls.u_block.m_sky));
    memcpy(gls.u_block.m_model, gl_identity, sizeof(gls.u_block.m_model));

    VectorCopy(glr.fd.vieworg, gls.u_block.vieworg);
}

static void shader_disable_state(void)
{
    qglActiveTexture(GL_TEXTURE2);
    qglBindTexture(GL_TEXTURE_2D, 0);

    qglActiveTexture(GL_TEXTURE1);
    qglBindTexture(GL_TEXTURE_2D, 0);

    qglActiveTexture(GL_TEXTURE0);
    qglBindTexture(GL_TEXTURE_2D, 0);

    qglBindTexture(GL_TEXTURE_CUBE_MAP, 0);

    for (int i = 0; i < VERT_ATTR_COUNT; i++)
        qglDisableVertexAttribArray(i);
}

static void shader_clear_state(void)
{
    shader_disable_state();
    shader_use_program(GLS_DEFAULT);
}

static void shader_update_blur(void)
{
    float sigma = Cvar_ClampValue(gl_bloom_sigma, 1, MAX_SIGMA) * glr.fd.height / 1080;
    if (gl_static.bloom_sigma == sigma)
        return;

    Com_DDPrintf("%s: %.1f\n", __func__, sigma);
    gl_static.bloom_sigma = sigma;

    bool changed = false;
    uint32_t map_size = HashMap_Size(gl_static.programs);
    for (int i = 0; i < map_size; i++) {
        glStateBits_t *bits = HashMap_GetKey(glStateBits_t, gl_static.programs, i);
        if (*bits & GLS_BLUR_GAUSS) {
            GLuint *prog = HashMap_GetValue(GLuint, gl_static.programs, i);
            qglDeleteProgram(*prog);
            *prog = create_and_use_program(*bits);
            changed = true;
        }
    }

    if (changed)
        shader_use_program(gls.state_bits & GLS_SHADER_MASK);
}

static void gl_bloom_sigma_changed(cvar_t *self)
{
    if (gl_bloom->integer)
        shader_update_blur();
}

static void shader_init(void)
{
    gl_bloom_sigma = Cvar_Get("gl_bloom_sigma", "4", 0);
    gl_bloom_sigma->changed = gl_bloom_sigma_changed;

    gl_static.programs = HashMap_TagCreate(glStateBits_t, GLuint, HashInt64, NULL, TAG_RENDERER);

    qglGenBuffers(1, &gl_static.uniform_buffer);
    GL_BindBufferBase(GL_UNIFORM_BUFFER, UBO_UNIFORMS, gl_static.uniform_buffer);
    qglBufferData(GL_UNIFORM_BUFFER, sizeof(gls.u_block), NULL, GL_DYNAMIC_DRAW);

#if USE_MD5
    if (gl_config.caps & QGL_CAP_SKELETON_MASK) {
        qglGenBuffers(1, &gl_static.skeleton_buffer);
        GL_BindBufferBase(GL_UNIFORM_BUFFER, UBO_SKELETON, gl_static.skeleton_buffer);

        if ((gl_config.caps & QGL_CAP_SKELETON_MASK) == QGL_CAP_BUFFER_TEXTURE)
            qglGenTextures(2, gl_static.skeleton_tex);
    }
#endif

    if (gl_config.ver_gl >= QGL_VER(3, 2))
        qglEnable(GL_TEXTURE_CUBE_MAP_SEAMLESS);
}

static void shader_shutdown(void)
{
    shader_disable_state();
    qglUseProgram(0);

    gl_static.bloom_sigma = 0;
    gl_bloom_sigma->changed = NULL;

    if (gl_static.programs) {
        uint32_t map_size = HashMap_Size(gl_static.programs);
        for (int i = 0; i < map_size; i++) {
            GLuint *prog = HashMap_GetValue(GLuint, gl_static.programs, i);
            qglDeleteProgram(*prog);
        }
        HashMap_Destroy(gl_static.programs);
        gl_static.programs = NULL;
    }

    if (gl_static.uniform_buffer) {
        qglDeleteBuffers(1, &gl_static.uniform_buffer);
        gl_static.uniform_buffer = 0;
    }

#if USE_MD5
    if (gl_static.skeleton_buffer) {
        qglDeleteBuffers(1, &gl_static.skeleton_buffer);
        gl_static.skeleton_buffer = 0;
    }
    if (gl_static.skeleton_tex[0] || gl_static.skeleton_tex[1]) {
        qglDeleteTextures(2, gl_static.skeleton_tex);
        gl_static.skeleton_tex[0] = gl_static.skeleton_tex[1] = 0;
    }
#endif

    if (gl_config.ver_gl >= QGL_VER(3, 2))
        qglDisable(GL_TEXTURE_CUBE_MAP_SEAMLESS);
}

const glbackend_t backend_shader = {
    .name = "GLSL",

    .init = shader_init,
    .shutdown = shader_shutdown,
    .clear_state = shader_clear_state,
    .setup_2d = shader_setup_2d,
    .setup_3d = shader_setup_3d,

    .load_matrix = shader_load_matrix,
    .load_uniforms = shader_load_uniforms,
    .update_blur = shader_update_blur,

    .state_bits = shader_state_bits,
    .array_bits = shader_array_bits,

    .array_pointers = shader_array_pointers,
    .tex_coord_pointer = shader_tex_coord_pointer,

    .color = shader_color,
};
