#version 450

// Contact shadows (gl_contact_shadows): short shadows from light falling
// from above, found in the depth buffer. From each pixel a few rays go up
// and to the sides; one that passes behind something drawn closer to the
// camera within a short distance is blocked. Where models stand on the
// floor, under ledges and in corners, part of the sky above is blocked and
// the pixel gets darker, the closer the blocker the more. The same as
// GLS_CONTACT_SHADOW in the OpenGL renderer's shader.c.
//
// The result is black with the darkness in alpha, blended over the view.

layout(set = 0, binding = 1) uniform sampler2D depth_sampler;

layout(push_constant) uniform Push {
    // Projection matrix entries P00, P11, P22 and P32.
    vec4 projection;
    // World up in view space, and the strength.
    vec4 up;
    // World x in view space, and the length of the rays.
    vec4 axis_x;
    // World y in view space.
    vec4 axis_y;
    // The view in scene texture coordinates: corner and size.
    vec4 viewport;
} pc;

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 out_color;

const int CONTACT_DIRS = 4;
const int CONTACT_STEPS = 8;

vec3 view_position(vec2 uv, float depth)
{
    float z = -pc.projection.w / min(depth + pc.projection.z, -0.00001);
    vec2 ndc = uv * 2.0 - 1.0;
    return vec3(-ndc.x * z / pc.projection.x,
                -ndc.y * z / pc.projection.y, z);
}

vec2 project_uv(vec3 p)
{
    vec2 ndc = vec2(pc.projection.x * p.x, pc.projection.y * p.y) / -p.z;
    return ndc * 0.5 + 0.5;
}

vec3 sample_position(vec2 uv)
{
    vec2 tc = pc.viewport.xy + uv * pc.viewport.zw;
    return view_position(uv, texture(depth_sampler, tc).r);
}

// of two neighbours, the one on the same surface
vec3 nearer(vec3 p, vec3 a, vec3 b)
{
    return abs(a.z - p.z) < abs(b.z - p.z) ? a - p : p - b;
}

void main()
{
    vec2 uv = (v_uv - pc.viewport.xy) / pc.viewport.zw;
    out_color = vec4(0.0);
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0))))
        return;

    float depth = texture(depth_sampler, v_uv).r;
    if (depth >= 0.99999)
        return;
    vec3 p = view_position(uv, depth);
    float dist = -p.z;
    // the weapon is drawn with a squeezed depth range, close to the camera
    if (dist < 16.0)
        return;

    vec2 texel = 1.0 / vec2(textureSize(depth_sampler, 0)) / pc.viewport.zw;
    vec3 dx = nearer(p, sample_position(uv + vec2(texel.x, 0.0)),
                        sample_position(uv - vec2(texel.x, 0.0)));
    vec3 dy = nearer(p, sample_position(uv + vec2(0.0, texel.y)),
                        sample_position(uv - vec2(0.0, texel.y)));
    vec3 n = normalize(cross(dx, dy));
    if (dot(n, p) > 0.0)
        n = -n;

    float len = pc.axis_x.w;
    float noise = fract(52.9829189 * fract(dot(gl_FragCoord.xy,
                                               vec2(0.06711056, 0.00583715))));
    vec3 origin = p + n * (0.5 + dist * 0.003);
    float bias = 0.5 + dist * 0.004;
    float occlusion = 0.0;

    for (int k = 0; k < CONTACT_DIRS; k++) {
        float angle = (float(k) + 0.5) * 1.5707963;
        vec3 side = cos(angle) * pc.axis_x.xyz + sin(angle) * pc.axis_y.xyz;
        vec3 dir = normalize(pc.up.xyz + side);
        // the surface itself hides this part of the sky
        if (dot(n, dir) < 0.05)
            continue;
        for (int i = 1; i <= CONTACT_STEPS; i++) {
            float t = len * (float(i) - noise) / float(CONTACT_STEPS);
            vec3 q = origin + dir * t;
            if (q.z > -1.0)
                break;
            vec2 quv = project_uv(q);
            if (any(lessThan(quv, vec2(0.0))) || any(greaterThan(quv, vec2(1.0))))
                break;
            float behind = sample_position(quv).z - q.z;
            if (behind > bias && behind < len * 1.5) {
                occlusion += 1.0 - 0.6 * t / len;
                break;
            }
        }
    }

    float fade = 1.0 - smoothstep(1200.0, 2000.0, dist);
    float darkness = occlusion / float(CONTACT_DIRS) * pc.up.w * 1.5 * fade;
    out_color = vec4(0.0, 0.0, 0.0, clamp(darkness, 0.0, 0.85));
}
