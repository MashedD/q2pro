#version 460
#extension GL_EXT_ray_query : require

// Light shafts (vk_rt_light_shafts): light scattered by dust in the air
// between the camera and what is drawn, so that the flashlight's beam and
// the light around the map's lamps can be seen in the air. Along the line
// of sight from the camera to the depth buffer a few points are lit:
//
// - by the flashlight, with the same cone and falloff as on the walls. It
//   is held next to the eyes, so what hides a point from it hides the
//   point from the camera too, and no rays are traced for it.
// - by up to 8 lamps of the map, light entities or glowing surfaces such
//   as light panels, picked on the CPU (vk_rt.c). Only the part of the
//   line within their reach is followed. Each point takes one of them,
//   chosen by how much it would give, and traces a ray to it, so that
//   pillars, door frames and window bars cut the light into shafts.
//
// The points move from pixel to pixel along the line, which turns the
// steps into a grain. Drawn at a quarter of the size of the view, the
// shafts are added to it blurred (vk_shafts_add.frag), and the grain goes.

layout(set = 0, binding = 1) uniform sampler2D depth_sampler;
layout(set = 1, binding = 0) uniform accelerationStructureEXT scene;

// glowing surfaces, as in vk_world_pixel_rt.frag
struct SurfaceLight {
    vec4 origin_range;
    vec4 color_strength;
    vec4 normal;
};
layout(std430, set = 1, binding = 1) readonly buffer SurfaceLights {
    uvec4 surface_info;
    SurfaceLight lights[64];
};

struct Capsule {
    vec4 a;
    vec4 b;
};
struct RailLight {
    vec4 a;
    vec4 b;
    vec4 color;
};
struct MapLight {
    vec4 origin_range;
    vec4 color_style;
    vec4 spot;
};
// the same as in vk_world_pixel_rt.frag
layout(std430, set = 1, binding = 3) readonly buffer Capsules {
    uvec4 capsule_info;
    vec4 capsule_params;
    Capsule capsules[32];
    RailLight rail_lights[4];
    vec4 map_light_params;
    vec4 flashlight[3];
    MapLight map_lights[];
};

layout(push_constant) uniform Push {
    // Projection matrix entries P00, P11, P22 and P32.
    vec4 projection;
    // The view origin, and the strength.
    vec4 origin;
    // The view's axes in the world; w of the last is the number of lamps.
    vec4 axis_x;
    vec4 axis_y;
    vec4 axis_z;
    // The view in scene texture coordinates: corner and size.
    vec4 viewport;
    uvec4 lamps[2];
} pc;

layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 out_color;

const int STEPS = 12;
// points along the line lit by the lamps, each tracing one ray
const int LAMP_STEPS = 6;
// lamps with this bit are glowing surfaces (VK_SHAFT_SURFACE)
const uint SURFACE = 0x10000u;
// how far the lamps' shafts are followed, and what the sky counts as
const float LAMP_REACH = 1536.0;
// how much the air scatters, per unit of distance, at strength 1
const float DENSITY = 0.0016;
// lamps are dimmer than the flashlight, and seen from the side
const float LAMP_GAIN = 4.0;
// how much of a lamp's reach its halo in the air takes
const float HALO_REACH = 0.6;

float trace_hit_distance(vec3 origin, vec3 direction, float max_distance)
{
    rayQueryEXT query;
    rayQueryInitializeEXT(query, scene,
        gl_RayFlagsTerminateOnFirstHitEXT | gl_RayFlagsOpaqueEXT,
        0xff, origin, 0.05, direction, max(max_distance, 0.1));
    while (rayQueryProceedEXT(query)) { }
    if (rayQueryGetIntersectionTypeEXT(query, true) ==
        gl_RayQueryCommittedIntersectionNoneEXT)
        return -1.0;
    return rayQueryGetIntersectionTEXT(query, true);
}

// Henyey-Greenstein, a little forward: dust scatters most of the light on
// in the way it was going
float phase(float cosine)
{
    const float g = 0.25;
    float d = 1.0 + g * g - 2.0 * g * cosine;
    // 1 for light scattered the same way all around
    return (1.0 - g * g) / (d * sqrt(d));
}

// the flashlight's beam over the first len units of the line from eye
vec3 flashlight_shaft(vec3 eye, vec3 dir, float len, float jitter)
{
    float energy = flashlight[1].w;
    if (energy <= 0.0)
        return vec3(0.0);
    vec3 source = flashlight[0].xyz;
    float reach = flashlight[0].w;
    vec3 aim = flashlight[1].xyz;
    float span = min(len, reach);
    float step_len = span / float(STEPS);
    float sum = 0.0;
    for (int i = 0; i < STEPS; i++) {
        vec3 p = eye + dir * ((float(i) + jitter) * step_len);
        vec3 delta = p - source;
        float distance_to_light = max(length(delta), 0.001);
        vec3 ray = delta / distance_to_light;
        float c = dot(ray, aim);
        if (c <= 0.88)
            continue;
        // the same cone and falloff as flashlight_light() in
        // vk_world_pixel_rt.frag
        float cone = smoothstep(0.88, 0.97, c) *
            (0.75 + 0.25 * smoothstep(0.97, 0.995, c));
        float d = min(distance_to_light / reach, 1.0);
        float falloff = 1.0 - d * d;
        falloff *= falloff;
        // the air right in front of the lamp would glare over the view
        falloff *= smoothstep(16.0, 96.0, distance_to_light);
        sum += cone * falloff * phase(dot(ray, -dir));
    }
    return flashlight[2].rgb * energy * sum * step_len;
}

// what lamp k gives the point p, before shadows, with its color
float lamp_amount(int k, vec3 p, out vec3 color, out vec3 to_light,
                  out float distance_to_light)
{
    uint index = pc.lamps[k >> 2][k & 3];
    vec4 origin_range;
    float amount;
    if (index >= SURFACE) {
        SurfaceLight light = lights[min(index - SURFACE, 63u)];
        origin_range = light.origin_range;
        color = light.color_strength.rgb;
        amount = 1.0;
    } else {
        MapLight light = map_lights[index];
        origin_range = light.origin_range;
        color = light.color_style.rgb;
        amount = light.color_style.w;
    }
    vec3 delta = origin_range.xyz - p;
    distance_to_light = max(length(delta), 1.0);
    to_light = delta / distance_to_light;
    float range = origin_range.w * HALO_REACH;
    if (distance_to_light >= range)
        return 0.0;
    if (index >= SURFACE) {
        // a surface shines only to its front, most of all straight out
        amount *= max(dot(lights[min(index - SURFACE, 63u)].normal.xyz,
                          -to_light), 0.0);
    } else {
        vec4 spot = map_lights[index].spot;
        if (spot.w > -1.5 && dot(-to_light, spot.xyz) <= spot.w)
            return 0.0;
    }
    // Falling off steeply, so that the light gathers around the lamp. A
    // linear falloff over the whole reach, as the light compiler's lights
    // have, filled a room lit by many panels with an even haze. Lamps
    // reach as far as they are bright, so brighter ones give more as well
    // as further.
    float f = 1.0 - distance_to_light / range;
    return LAMP_GAIN * f * f * f * amount * min(range / 200.0, 2.0) *
        max(max(color.r, color.g), color.b);
}

// the map's lamps over the first len units of the line from eye
vec3 lamp_shafts(vec3 eye, vec3 dir, float len, float jitter, float pick)
{
    int count = int(pc.axis_z.w + 0.5);
    float span = min(len, LAMP_REACH);

    // Only the lamps whose light reaches the line, and only the part of
    // the line in their reach: most pixels have none or one or two, and
    // their points all fall where there is light to see.
    int near_lamps[8];
    int near_count = 0;
    float first = span;
    float last = 0.0;
    for (int k = 0; k < count && k < 8; k++) {
        uint index = pc.lamps[k >> 2][k & 3];
        vec4 origin_range = index >= SURFACE ?
            lights[min(index - SURFACE, 63u)].origin_range :
            map_lights[index].origin_range;
        vec3 to_lamp = origin_range.xyz - eye;
        float along = dot(to_lamp, dir);
        float off2 = dot(to_lamp, to_lamp) - along * along;
        float reach = origin_range.w * HALO_REACH;
        float range2 = reach * reach;
        if (off2 >= range2)
            continue;
        float half_chord = sqrt(range2 - off2);
        float enter = max(along - half_chord, 0.0);
        float leave = min(along + half_chord, span);
        if (enter >= leave)
            continue;
        near_lamps[near_count++] = k;
        first = min(first, enter);
        last = max(last, leave);
    }
    if (near_count == 0)
        return vec3(0.0);

    float step_len = (last - first) / float(LAMP_STEPS);
    vec3 sum = vec3(0.0);
    for (int i = 0; i < LAMP_STEPS; i++) {
        vec3 p = eye + dir * (first + (float(i) + jitter) * step_len);
        float amounts[8];
        vec3 colors[8];
        vec3 directions[8];
        float distances[8];
        float total = 0.0;
        for (int a = 0; a < near_count; a++) {
            amounts[a] = lamp_amount(near_lamps[a], p, colors[a], directions[a],
                                     distances[a]);
            total += amounts[a];
        }
        if (total < 0.0005)
            continue;

        // one of them, as likely as what it gives
        float r = fract(pick + float(i) * 0.6180340) * total;
        int chosen = 0;
        for (int a = 0; a < near_count; a++) {
            chosen = a;
            r -= amounts[a];
            if (r < 0.0 && amounts[a] > 0.0)
                break;
        }
        // the lamp itself often sits in its fixture
        if (trace_hit_distance(p, directions[chosen],
                               distances[chosen] - 8.0) >= 0.0)
            continue;
        vec3 color = colors[chosen];
        sum += color / max(max(color.r, color.g), max(color.b, 0.001)) *
            total * phase(dot(directions[chosen], -dir));
    }
    return sum * step_len;
}

void main()
{
    vec2 uv = (v_uv - pc.viewport.xy) / pc.viewport.zw;
    out_color = vec4(0.0);
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0))))
        return;

    ivec2 size = textureSize(depth_sampler, 0);
    float depth = texelFetch(depth_sampler,
        clamp(ivec2(v_uv * vec2(size)), ivec2(0), size - 1), 0).r;

    // the line of sight, one unit long along the view axis
    vec2 ndc = uv * 2.0 - 1.0;
    vec3 ray = pc.axis_x.xyz * (ndc.x / pc.projection.x) +
               pc.axis_y.xyz * (ndc.y / pc.projection.y) - pc.axis_z.xyz;
    float ray_scale = length(ray);
    vec3 dir = ray / ray_scale;
    vec3 eye = pc.origin.xyz;

    float len;
    if (depth >= 0.99999) {
        len = LAMP_REACH * 2.0;
    } else {
        float dist = pc.projection.w / min(depth + pc.projection.z, -0.00001);
        len = dist * ray_scale;
        // the weapon is drawn with a squeezed depth range, right in front
        // of the camera, with no air between them
        if (dist < 16.0)
            return;
    }

    // interleaved gradient noise: where the points fall along the line,
    // and which lamp they pick
    vec2 pixel = gl_FragCoord.xy;
    float jitter = fract(52.9829189 * fract(dot(pixel,
                                                vec2(0.06711056, 0.00583715))));
    float pick = fract(52.9829189 * fract(dot(pixel + vec2(17.0, 5.0),
                                              vec2(0.06711056, 0.00583715))));

    vec3 light = flashlight_shaft(eye, dir, len, jitter) +
                 lamp_shafts(eye, dir, len, jitter, pick);
    light *= DENSITY * pc.origin.w;
    // the most it adds, so that a view down a row of lamps is not washed out
    float luma = dot(light, vec3(0.2126, 0.7152, 0.0722));
    light *= min(1.0, 0.15 / max(luma, 0.000001));
    out_color = vec4(light, 1.0);
}
