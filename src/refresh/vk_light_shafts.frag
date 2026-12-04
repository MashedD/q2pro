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
//   as light panels, picked on the CPU (vk_rt.c), which fades them in and
//   out as they join and leave the 8. Only lamps whose reach the line
//   crosses are followed, with points placed densest near each lamp; each
//   point traces a ray to its lamp, so that pillars, door frames and
//   window bars cut the light into shafts.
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
// rays traced for the lamps of a pixel, shared among those whose reach
// its line crosses (at least one each)
const int LAMP_RAYS = 6;
// lamps with this bit are glowing surfaces (VK_SHAFT_SURFACE)
const uint SURFACE = 0x10000u;
// how far the lamps' shafts are followed, and what the sky counts as
const float LAMP_REACH = 1536.0;
// how much the air scatters, per unit of distance, at strength 1
const float DENSITY = 0.0016;
// how bright the lamps are in the air, and the radius of the core in
// which their light stops growing
const float LAMP_GAIN = 2.0;
const float LAMP_CORE = 32.0;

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

// Lamp k of the push: its position, reach and color scaled to a peak of
// 1, and how bright it is (light style, the weight the CPU gave it as it
// comes into or leaves the lamps picked, and its size)
struct Lamp {
    vec3 origin;
    float reach;
    vec3 color;
    float amount;
    vec3 normal;    // a surface's front, or a spotlight's direction
    float cone;     // a spotlight's cosine, -2 for none, 2 for a surface
};

Lamp get_lamp(int k)
{
    uint raw = pc.lamps[k >> 2][k & 3];
    uint index = raw & 0xffffffu;
    Lamp lamp;
    if (index >= SURFACE) {
        SurfaceLight light = lights[min(index - SURFACE, 63u)];
        lamp.origin = light.origin_range.xyz;
        lamp.reach = light.origin_range.w;
        lamp.color = light.color_strength.rgb;
        lamp.amount = 1.0;
        lamp.normal = light.normal.xyz;
        lamp.cone = 2.0;
    } else {
        MapLight light = map_lights[index];
        lamp.origin = light.origin_range.xyz;
        lamp.reach = light.origin_range.w;
        lamp.color = light.color_style.rgb;
        lamp.amount = light.color_style.w;
        lamp.normal = light.spot.xyz;
        lamp.cone = light.spot.w;
    }
    float peak = max(max(lamp.color.r, lamp.color.g), lamp.color.b);
    lamp.color /= max(peak, 0.001);
    // brighter lamps reach further in the light compiler's units
    lamp.amount *= peak * min(lamp.reach / 200.0, 2.0) *
        float(raw >> 24) / 255.0;
    return lamp;
}

// What a lamp gives a point at distance d in the direction to_light (from
// the point to the lamp), before shadows. It falls off with the square of
// the distance outside a small core, as light does, so that the light in
// the air gathers around the lamp: falling off over the whole reach, the
// halos of a room full of light panels joined into one haze, which
// brightened and dimmed over the whole view as the camera moved. It still
// goes to nothing at the reach.
float lamp_falloff(Lamp lamp, float d, vec3 to_light)
{
    float edge = clamp(1.0 - d / lamp.reach, 0.0, 1.0);
    float f = LAMP_CORE * LAMP_CORE / (d * d + LAMP_CORE * LAMP_CORE) *
        edge * edge;
    if (lamp.cone > 1.5)
        // a surface shines only to its front, most of all straight out
        f *= max(dot(lamp.normal, -to_light), 0.0);
    else if (lamp.cone > -1.5 && dot(-to_light, lamp.normal) <= lamp.cone)
        f = 0.0;
    return f;
}

// The map's lamps over the first len units of the line from eye. For
// each lamp whose reach the line crosses, points are placed by equal
// angles as seen from the lamp (equiangular sampling): close to it, where
// most of its light is, they are dense, and far off sparse, so that the
// few rays traced give a smooth halo instead of grain.
vec3 lamp_shafts(vec3 eye, vec3 dir, float len, float jitter)
{
    int count = int(pc.axis_z.w + 0.5);
    float span = min(len, LAMP_REACH);

    int near_lamps[8];
    vec4 near_spans[8];     // where the line enters and leaves the reach,
                            // how far along it passes closest, and how close
    int near_count = 0;
    for (int k = 0; k < count && k < 8; k++) {
        Lamp lamp = get_lamp(k);
        if (lamp.amount <= 0.0)
            continue;
        vec3 to_lamp = lamp.origin - eye;
        float along = dot(to_lamp, dir);
        float off2 = max(dot(to_lamp, to_lamp) - along * along, 0.0);
        float range2 = lamp.reach * lamp.reach;
        if (off2 >= range2)
            continue;
        float half_chord = sqrt(range2 - off2);
        float enter = max(along - half_chord, 0.0);
        float leave = min(along + half_chord, span);
        if (enter >= leave)
            continue;
        near_lamps[near_count] = k;
        near_spans[near_count] = vec4(enter, leave, along,
                                      max(sqrt(off2), 1.0));
        near_count++;
    }
    if (near_count == 0)
        return vec3(0.0);

    int per_lamp = max(1, LAMP_RAYS / near_count);
    vec3 sum = vec3(0.0);
    for (int n = 0; n < near_count; n++) {
        Lamp lamp = get_lamp(near_lamps[n]);
        vec4 s = near_spans[n];
        float theta_a = atan(s.x - s.z, s.w);
        float theta_b = atan(s.y - s.z, s.w);
        float width = theta_b - theta_a;
        if (width <= 0.0001)
            continue;
        for (int j = 0; j < per_lamp; j++) {
            float u = (float(j) + fract(jitter + float(n) * 0.6180340)) /
                float(per_lamp);
            float x = s.w * tan(mix(theta_a, theta_b, u));
            vec3 p = eye + dir * (s.z + x);
            vec3 delta = lamp.origin - p;
            float d = max(length(delta), 1.0);
            vec3 to_light = delta / d;
            float f = lamp_falloff(lamp, d, to_light);
            if (f <= 0.0)
                continue;
            // the lamp itself often sits in its fixture
            if (trace_hit_distance(p, to_light, d - 8.0) >= 0.0)
                continue;
            // divided by how likely the point was to be picked
            float pdf = s.w / (width * (s.w * s.w + x * x));
            sum += lamp.color * (lamp.amount * f / pdf / float(per_lamp)) *
                phase(dot(to_light, -dir));
        }
    }
    return sum * LAMP_GAIN;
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

    // interleaved gradient noise: where the points fall along the line
    vec2 pixel = gl_FragCoord.xy;
    float jitter = fract(52.9829189 * fract(dot(pixel,
                                                vec2(0.06711056, 0.00583715))));

    vec3 light = flashlight_shaft(eye, dir, len, jitter) +
                 lamp_shafts(eye, dir, len, jitter);
    light *= DENSITY * pc.origin.w;
    // the most it adds, so that a view down a row of lamps is not washed out
    float luma = dot(light, vec3(0.2126, 0.7152, 0.0722));
    light *= min(1.0, 0.15 / max(luma, 0.000001));
    out_color = vec4(light, 1.0);
}
