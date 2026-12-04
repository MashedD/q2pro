#version 450

// Contact shadows (gl_contact_shadows): short shadows from light falling
// from above, found in the depth buffer. From each pixel a few rays go up
// and to the sides; one that passes behind something drawn closer to the
// camera within a short distance is blocked. Where models stand on the
// floor, under ledges and in corners, part of the sky above is blocked and
// the pixel gets darker, the closer the blocker the more. The same as
// GLS_CONTACT_SHADOW in the OpenGL renderer's shader.c.
//
// The steps along the rays are the same for every pixel, and the distance
// to a blocker is found between them, so the shadows stay put and smooth
// when the camera moves rather than crawl with noise or show the steps. A
// ray that leaves the screen has not seen what is beyond it, so it counts
// only for the part it went through: shadows do not vanish at the edges of
// the view.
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

// 8 directions: each one blocked draws a wedge of shadow with a sharp side,
// and with 4 the wedges stood out around pillars and models
const int CONTACT_DIRS = 8;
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

// the depth of one texel: filtering would blend the depths of a model and
// what is behind it into a point between them
float fetch_depth(vec2 tc)
{
    ivec2 size = textureSize(depth_sampler, 0);
    return texelFetch(depth_sampler,
                      clamp(ivec2(tc * vec2(size)), ivec2(0), size - 1), 0).r;
}

vec3 sample_position(vec2 uv)
{
    return view_position(uv, fetch_depth(pc.viewport.xy + uv * pc.viewport.zw));
}

// of two neighbours, the one on the same surface
vec3 nearer(vec3 p, vec3 a, vec3 b)
{
    return abs(a.z - p.z) < abs(b.z - p.z) ? a - p : p - b;
}

// the normal of the surface drawn at uv, where it is at s, facing the camera
vec3 surface_normal(vec2 uv, vec3 s)
{
    vec2 texel = 1.0 / vec2(textureSize(depth_sampler, 0)) / pc.viewport.zw;
    vec3 dx = nearer(s, sample_position(uv + vec2(texel.x, 0.0)),
                        sample_position(uv - vec2(texel.x, 0.0)));
    vec3 dy = nearer(s, sample_position(uv + vec2(0.0, texel.y)),
                        sample_position(uv - vec2(0.0, texel.y)));
    vec3 n = normalize(cross(dx, dy));
    return dot(n, s) > 0.0 ? -n : n;
}

// how far from a to b, inside the view, b is where a line between them
// leaves it
float screen_exit(vec2 a, vec2 b)
{
    vec2 d = b - a;
    vec2 f = mix(-a, 1.0 - a, step(0.0, d)) / max(abs(d), vec2(1e-6)) * sign(d);
    f = mix(f, vec2(1.0), lessThan(abs(d), vec2(1e-6)));
    return clamp(min(f.x, f.y), 0.0, 1.0);
}

// how much the depth changes from one texel to the next at uv, on the
// surface at s: a lot where it is seen at a grazing angle
float depth_slope(vec2 uv, vec3 s)
{
    vec2 texel = 1.0 / vec2(textureSize(depth_sampler, 0)) / pc.viewport.zw;
    vec2 dx = vec2(sample_position(uv + vec2(texel.x, 0.0)).z,
                   sample_position(uv - vec2(texel.x, 0.0)).z) - s.z;
    vec2 dy = vec2(sample_position(uv + vec2(0.0, texel.y)).z,
                   sample_position(uv - vec2(0.0, texel.y)).z) - s.z;
    return max(min(abs(dx.x), abs(dx.y)), min(abs(dy.x), abs(dy.y)));
}

void main()
{
    vec2 uv = (v_uv - pc.viewport.xy) / pc.viewport.zw;
    out_color = vec4(0.0);
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0))))
        return;

    float depth = fetch_depth(v_uv);
    if (depth >= 0.99999)
        return;
    vec3 p = view_position(uv, depth);
    float dist = -p.z;
    // the weapon is drawn with a squeezed depth range, close to the camera
    if (dist < 16.0)
        return;

    vec3 n = surface_normal(uv, p);

    float len = pc.axis_x.w;
    vec3 origin = p + n * (0.5 + dist * 0.003);
    // what is drawn next to where a ray is followed can be this much
    // nearer without blocking it, more on surfaces seen at a grazing angle,
    // which otherwise shadowed themselves in bands
    float bias = 0.5 + dist * 0.004 + 2.0 * min(depth_slope(uv, p), len * 0.25);
    float occlusion = 0.0;
    float seen = 0.0;

    // Where the steps fall moves from pixel to pixel. Close to the view a
    // step is dozens of pixels long, and the edge of a wall standing in
    // front of the floor was caught by some rays and missed by their
    // neighbours a step apart, which drew teeth beside it; now it is a fine
    // grain. More steps there cost three times as much.
    float jitter = fract(52.9829189 * fract(dot(gl_FragCoord.xy,
                                               vec2(0.06711056, 0.00583715))));

    for (int k = 0; k < CONTACT_DIRS; k++) {
        float angle = (float(k) + 0.5) * 6.2831853 / float(CONTACT_DIRS);
        vec3 side = cos(angle) * pc.axis_x.xyz + sin(angle) * pc.axis_y.xyz;
        vec3 dir = normalize(pc.up.xyz + side);
        // the surface itself hides this part of the sky. A ray that only
        // just leaves it runs along the surface, where on one seen at a
        // grazing angle it passes behind the surface's own depth and shadows
        // it in bands, so such rays fade out instead of ending in a seam.
        float weight = smoothstep(0.25, 0.5, dot(n, dir));
        if (weight <= 0.0) {
            seen += 1.0;
            continue;
        }
        // how much of the ray could be followed on screen, and what it
        // found there
        float blocked = 0.0;
        float through = 1.0;
        float last_t = 0.0;
        float last_behind = 0.0;
        vec3 last_q = origin;
        vec2 last_uv = uv;
        for (int i = 1; i <= CONTACT_STEPS; i++) {
            // each direction steps with another offset, so that where
            // their steps miss the edge of a blocker the misses do not line
            // up into teeth
            float t = len * (float(i) - 0.25 - 0.5 * fract((float(k) + 0.5) /
                             float(CONTACT_DIRS) + jitter)) / float(CONTACT_STEPS);
            vec3 q = origin + dir * t;
            if (q.z > -1.0) {
                through = last_t / len;
                break;
            }
            vec2 quv = project_uv(q);
            if (any(lessThan(quv, vec2(0.0))) || any(greaterThan(quv, vec2(1.0)))) {
                // where between the steps the ray left the view: counted in
                // steps, the shadow next to the edges changed in teeth
                through = mix(last_t, t, screen_exit(last_uv, quv)) / len;
                break;
            }
            // how far the ray is behind what is drawn there
            vec3 s = sample_position(quv);
            float behind = s.z - q.z;
            float f = -1.0;
            if (behind > bias && behind < len) {
                // where between this step and the last one the ray went
                // behind the blocker, so that the shadow does not change
                // in steps with the distance to it
                f = clamp((bias - last_behind) /
                          max(behind - last_behind, 0.001), 0.0, 1.0);
            } else if (behind >= len) {
                // Far behind what is drawn there: either the ray passes
                // behind something standing closer to the camera, which
                // does not block it, or it went into a wall or floor seen
                // at a grazing angle, which is far in front along the line
                // of sight even right behind its surface. The plane of the
                // surface tells them apart: the ray has to have crossed it
                // within the last step.
                vec3 ns = surface_normal(quv, s);
                float d0 = dot(last_q - s, ns);
                float d1 = dot(q - s, ns);
                if (d1 < 0.0 && d0 > d1 &&
                    -d1 < len / float(CONTACT_STEPS) * 1.5 + bias) {
                    // and where it crossed, the surface has to be there:
                    // past the side of a pillar the ray crosses only the
                    // plane of its face
                    float g = clamp(d0 / (d0 - d1), 0.0, 1.0);
                    vec3 c = mix(last_q, q, g);
                    vec2 cuv = project_uv(c);
                    if (abs(sample_position(cuv).z - c.z) <
                        bias + len / float(CONTACT_STEPS))
                        f = g;
                }
            }
            if (f >= 0.0) {
                float d = mix(last_t, t, f) / len;
                // a blocker found right at the edge of the view turns into
                // one not seen there, so that the two meet without a seam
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
    // rays cut short by the edges of the view stand for the whole sky, but
    // never fewer than half of them
    float darkness = occlusion / max(seen, float(CONTACT_DIRS) * 0.5) *
        pc.up.w * 1.5 * fade;
    out_color = vec4(0.0, 0.0, 0.0, clamp(darkness, 0.0, 0.85));
}
