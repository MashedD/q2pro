#version 460
#extension GL_EXT_ray_query : require
#ifdef RT_QUAD_SHARING
#extension GL_KHR_shader_subgroup_basic : require
#extension GL_KHR_shader_subgroup_quad : require
#endif

layout(push_constant) uniform Push {
    mat4 mvp;
    vec4 color;
    vec4 scroll;
    vec4 dlight;
    vec4 dlight_origins[3];
    vec4 dlight_colors[3];
    vec4 fog;
    float intensity;
    float desaturation;
    vec2 lm_scale;
    vec4 rt_params;
} pc;

layout(set = 0, binding = 0) uniform sampler2D tex_sampler;
layout(set = 1, binding = 0) uniform sampler2D lm_sampler;
#ifdef RT_GLOWMAP
layout(set = 2, binding = 0) uniform sampler2D glow_sampler;
#endif
layout(set = 3, binding = 0) uniform accelerationStructureEXT scene;
struct SurfaceLight {
    vec4 origin_range;
    vec4 color_strength;
    vec4 normal;
};
layout(std430, set = 3, binding = 1) readonly buffer SurfaceLights {
    uvec4 surface_info;
    SurfaceLight lights[64];
    uint light_indices[];
};
layout(set = 3, binding = 2) uniform sampler2D rt_static_sampler;
// Contact shadows baked for the world (vk_rt_contact_bake.frag): the part
// of the rays blocked, stored as 1 to 255; 0 where no face was baked.
layout(set = 3, binding = 4) uniform sampler2D rt_contact_sampler;
// Models as capsules (vk_rt_entity_shadows): a segment from a.xyz to b.xyz
// with radius a.w, inside a sphere of radius b.w around its middle. They
// are not in the acceleration structure, so their
// shadows are found analytically.
struct Capsule {
    vec4 a;
    vec4 b;
};
// Rail paths lighting the world for a moment (vk_rt_rail_light): from
// a.xyz to b.xyz, brightness a.w, reach b.w.
struct RailLight {
    vec4 a;
    vec4 b;
    vec4 color;
};
// The map's own lights (vk_rt_map_lights): position and
// reach (its brightness in the light compiler's units), color and light
// style brightness, and for spotlights the direction and the cosine of
// the cone (-2 for lights that shine all around).
struct MapLight {
    vec4 origin_range;
    vec4 color_style;
    vec4 spot;
};
layout(std430, set = 3, binding = 3) readonly buffer Capsules {
    // x capsules, y rail lights, z 1 when the contact shadows are baked
    uvec4 capsule_info;
    // x capsule shadow strength, y contact shadow strength, z its reach,
    // w its number of rays
    vec4 capsule_params;
    Capsule capsules[32];
    RailLight rail_lights[4];
    // x lights, y strength, z strength of their sharp world shadows
    vec4 map_light_params;
    // the flashlight (vk_rt_flashlight): position and reach, direction and
    // brightness (0 when off), color
    vec4 flashlight[3];
    // all of the map's lights; each face lists the ones it uses
    MapLight map_lights[];
};
// Material map (vk_rt_materials): X and Y of the tangent space normal,
// roughness, metal. The default map's X and Y of -1 mean none.
layout(set = 4, binding = 0) uniform sampler2D material_sampler;

layout(location = 0) in vec4 v_color;
layout(location = 1) in vec2 v_uv;
layout(location = 2) flat in float v_mode;
layout(location = 3) in vec2 v_lmuv;
layout(location = 4) in vec3 v_position;
layout(location = 5) flat in uvec2 v_rt_data;
layout(location = 0) out vec4 out_color;
layout(location = 1) out vec4 out_bloom;

float trace_hit_distance(vec3 origin, vec3 direction, float max_distance)
{
    rayQueryEXT query;
    rayQueryInitializeEXT(query, scene,
        gl_RayFlagsTerminateOnFirstHitEXT | gl_RayFlagsOpaqueEXT,
        0xff, origin, 0.05, direction, max(max_distance - 0.1, 0.05));
    while (rayQueryProceedEXT(query)) { }
    if (rayQueryGetIntersectionTypeEXT(query, true) ==
        gl_RayQueryCommittedIntersectionNoneEXT)
        return -1.0;
    return rayQueryGetIntersectionTEXT(query, true);
}

// The light's own brightness, before the renderer took off how far it is
// from this face, so that effects for bright lights switch on the same on
// every face rather than face by face.
float dlight_intensity(int i, vec3 normal)
{
    return abs(pc.dlight_colors[i].w) +
        abs(dot(pc.dlight_origins[i].xyz - v_position, normal));
}

float dynamic_ray_bias(vec3 position)
{
    float magnitude = max(abs(position.x),
        max(abs(position.y), abs(position.z)));
    return clamp(0.25 + magnitude * 0.00005, 0.25, 0.75);
}

float trace_dynamic_hit_distance(vec3 origin, vec3 direction,
                                 float max_distance)
{
    rayQueryEXT query;
    rayQueryInitializeEXT(query, scene,
        gl_RayFlagsTerminateOnFirstHitEXT | gl_RayFlagsOpaqueEXT,
        0xff, origin, 0.10, direction, max(max_distance - 0.20, 0.101));
    while (rayQueryProceedEXT(query)) { }
    if (rayQueryGetIntersectionTypeEXT(query, true) ==
        gl_RayQueryCommittedIntersectionNoneEXT)
        return -1.0;
    return rayQueryGetIntersectionTEXT(query, true);
}

float dynamic_shadow_visibility(float hit_distance, float ray_distance)
{
    if (hit_distance < 0.0)
        return 1.0;
    float blocker_ratio = hit_distance / max(ray_distance, 0.001);
    float shadow_opacity = mix(0.96, 0.72,
        smoothstep(0.15, 0.85, blocker_ratio));
    return 1.0 - shadow_opacity;
}

float dynamic_light_visibility(vec3 origin, vec3 delta, float range,
                               float contribution, int light_index,
                               out float penumbra)
{
    penumbra = 0.0;
    float center_distance = length(delta);
    vec3 center_direction = delta / max(center_distance, 0.001);
    if (light_index != 0 || contribution < 0.06 || center_distance > 320.0) {
        float hit = trace_dynamic_hit_distance(origin, center_direction,
                                               center_distance);
        return dynamic_shadow_visibility(hit, center_distance);
    }

    vec3 reference = abs(center_direction.z) < 0.90 ?
        vec3(0.0, 0.0, 1.0) : vec3(0.0, 1.0, 0.0);
    vec3 tangent = normalize(cross(reference, center_direction));
    float source_radius = clamp(range * 0.018, 1.5, 6.0);
    vec3 first_delta = delta + tangent * source_radius;
    vec3 second_delta = delta - tangent * source_radius;
    float first_distance = length(first_delta);
    float second_distance = length(second_delta);
    float first_hit = trace_dynamic_hit_distance(origin,
        first_delta / max(first_distance, 0.001), first_distance);
    float second_hit = trace_dynamic_hit_distance(origin,
        second_delta / max(second_distance, 0.001), second_distance);
    float first_visibility = dynamic_shadow_visibility(first_hit,
                                                        first_distance);
    float second_visibility = dynamic_shadow_visibility(second_hit,
                                                         second_distance);
    penumbra = smoothstep(0.12, 0.55,
                          abs(first_visibility - second_visibility));
    return 0.5 * (first_visibility + second_visibility);
}

// How much light from ray origin + direction * max_distance gets past one
// capsule. The penumbra widens with the distance from the receiver to the
// capsule, as behind a real body under a light of some size.
float capsule_visibility(vec3 origin, vec3 direction, float max_distance,
                         vec3 a, vec3 b, float radius, float spread)
{
    vec3 ba = b - a;
    vec3 oa = origin - a;
    float baba = max(dot(ba, ba), 0.0001);
    float bard = dot(ba, direction);
    float baoa = dot(ba, oa);
    float rdoa = dot(direction, oa);
    // Closest points of the ray and the segment, the segment's first.
    float denominator = baba - bard * bard;
    float h = denominator > 0.0001 ?
        clamp((baoa - bard * rdoa) / denominator, 0.0, 1.0) : 0.5;
    float t = clamp(dot(a + ba * h - origin, direction), 0.0, max_distance);
    h = clamp(dot(origin + direction * t - a, ba) / baba, 0.0, 1.0);
    float gap = distance(origin + direction * t, a + ba * h) - radius;
    float penumbra = max(1.5, t * spread);
    return smoothstep(-0.5 * penumbra, 0.5 * penumbra, gap);
}

// Whether capsule i can shade a ray at all. Most capsules are far from
// the ray, and the sphere around one says so for less than the exact
// test: if the sphere, widened by the widest penumbra the capsule can
// have, stays clear of the ray, so does the capsule.
bool capsule_near_ray(vec3 origin, vec3 direction, float max_distance,
                      uint i, float spread)
{
    vec3 center = 0.5 * (capsules[i].a.xyz + capsules[i].b.xyz);
    float bound = capsules[i].b.w;
    float t = clamp(dot(center - origin, direction), 0.0, max_distance);
    float reach = bound + 0.5 * max(1.5, (t + bound) * spread) + 0.5;
    vec3 offset = origin + direction * t - center;
    return dot(offset, offset) < reach * reach;
}

// Light from point light_position reaching origin past every capsule.
// A capsule around the light itself, such as a monster's own muzzle flash,
// would darken everything; those are left out.
// Of the capsules from first, stride apart, without their strength: so
// that pixels drawn together can share them out.
float capsules_light_visibility_part(vec3 origin, vec3 light_position,
                                     float spread, uint first, uint stride)
{
    uint count = min(capsule_info.x, 32u);
    if (count == 0u || capsule_params.x <= 0.0)
        return 1.0;
    vec3 delta = light_position - origin;
    float max_distance = length(delta);
    if (max_distance < 1.0)
        return 1.0;
    vec3 direction = delta / max_distance;
    float visibility = 1.0;
    for (uint i = first; i < count; i += stride) {
        if (!capsule_near_ray(origin, direction, max_distance, i, spread))
            continue;
        vec3 a = capsules[i].a.xyz;
        vec3 b = capsules[i].b.xyz;
        float radius = capsules[i].a.w;
        vec3 ba = b - a;
        float h = clamp(dot(light_position - a, ba) /
                        max(dot(ba, ba), 0.0001), 0.0, 1.0);
        if (distance(light_position, a + ba * h) < radius * 1.5)
            continue;
        visibility *= capsule_visibility(origin, direction, max_distance,
                                         a, b, radius, spread);
    }
    return visibility;
}

float capsules_light_visibility(vec3 origin, vec3 light_position,
                                float spread)
{
    uint count = min(capsule_info.x, 32u);
    float strength = capsule_params.x;
    if (count == 0u || strength <= 0.0)
        return 1.0;
    vec3 delta = light_position - origin;
    float max_distance = length(delta);
    if (max_distance < 1.0)
        return 1.0;
    vec3 direction = delta / max_distance;
    float visibility = 1.0;
    for (uint i = 0u; i < count; i++) {
        if (!capsule_near_ray(origin, direction, max_distance, i, spread))
            continue;
        vec3 a = capsules[i].a.xyz;
        vec3 b = capsules[i].b.xyz;
        float radius = capsules[i].a.w;
        vec3 ba = b - a;
        float h = clamp(dot(light_position - a, ba) /
                        max(dot(ba, ba), 0.0001), 0.0, 1.0);
        if (distance(light_position, a + ba * h) < radius * 1.5)
            continue;
        visibility *= capsule_visibility(origin, direction, max_distance,
                                         a, b, radius, spread);
    }
    return mix(1.0, visibility, strength);
}

// Light from the sky in a fixed direction past every capsule.
float capsules_direction_visibility(vec3 origin, vec3 direction)
{
    return capsules_light_visibility(origin, origin + direction * 384.0,
                                     0.12);
}

// Soft darkening of the ground and walls next to a model, which lightmaps
// cannot have: the share of the sky a sphere around the nearest point of
// each capsule hides.
float capsules_ambient_visibility(vec3 position, vec3 normal)
{
    uint count = min(capsule_info.x, 32u);
    float strength = capsule_params.x;
    if (count == 0u || strength <= 0.0)
        return 1.0;
    float visibility = 1.0;
    for (uint i = 0u; i < count; i++) {
        // nothing further than four radii from the capsule is darkened
        vec3 center = 0.5 * (capsules[i].a.xyz + capsules[i].b.xyz);
        float reach = capsules[i].b.w + 3.0 * capsules[i].a.w;
        vec3 offset = position - center;
        if (dot(offset, offset) >= reach * reach)
            continue;
        vec3 a = capsules[i].a.xyz;
        vec3 ba = capsules[i].b.xyz - a;
        float radius = capsules[i].a.w;
        float h = clamp(dot(position - a, ba) / max(dot(ba, ba), 0.0001),
                        0.0, 1.0);
        vec3 to_capsule = a + ba * h - position;
        float l = max(length(to_capsule), 0.001);
        float facing = clamp(dot(normal, to_capsule / l) * 0.75 + 0.25,
                             0.0, 1.0);
        float occlusion = facing * min(radius * radius / (l * l), 1.0) *
            (1.0 - smoothstep(2.0 * radius, 4.0 * radius, l));
        visibility *= 1.0 - 0.8 * occlusion;
    }
    return mix(1.0, visibility, strength);
}

// Light from the rails fired a moment ago. A rail lights the room along
// its whole path; from each point, the nearest point of the path stands in
// for it, which gives the light the path's shape and one shadow ray.
vec3 rail_light(vec3 normal)
{
    uint count = min(capsule_info.y, 4u);
    vec3 light = vec3(0.0);
    for (uint i = 0u; i < count; i++) {
        vec3 a = rail_lights[i].a.xyz;
        vec3 ab = rail_lights[i].b.xyz - a;
        float reach = rail_lights[i].b.w;
        float h = clamp(dot(v_position - a, ab) / max(dot(ab, ab), 0.0001),
                        0.0, 1.0);
        vec3 delta = a + ab * h - v_position;
        float distance_to_light = length(delta);
        if (distance_to_light >= reach)
            continue;
        vec3 direction = delta / max(distance_to_light, 0.001);
        vec3 oriented = dot(normal, direction) >= 0.0 ? normal : -normal;
        float facing = max(dot(oriented, direction), 0.0);
        float falloff = 1.0 - distance_to_light / reach;
        falloff *= falloff;
        float energy = rail_lights[i].a.w * falloff * (0.25 + 0.75 * facing);
        if (energy < 0.004)
            continue;

        vec3 origin = v_position + oriented * dynamic_ray_bias(v_position);
        float hit = trace_dynamic_hit_distance(origin, direction,
                                               distance_to_light);
        float visibility = hit < 0.0 ? 1.0 : 0.08;
        visibility *= capsules_light_visibility(origin, a + ab * h, 0.10);
        light += rail_lights[i].color.rgb * energy * visibility;
    }
    return light;
}

// The flashlight: a spotlight from the player's view with sharp shadows,
// one ray to the world and the capsules of models. The cone has a soft
// edge and a brighter middle; the light falls off with the square of the
// distance over its reach, slower near it than further away.
vec3 flashlight_light(vec3 shading_normal, vec3 normal)
{
    float energy = flashlight[1].w;
    if (energy <= 0.0)
        return vec3(0.0);
    vec3 delta = flashlight[0].xyz - v_position;
    float distance_to_light = length(delta);
    float reach = flashlight[0].w;
    if (distance_to_light >= reach || distance_to_light < 1.0)
        return vec3(0.0);
    vec3 direction = delta / distance_to_light;
    float c = -dot(direction, flashlight[1].xyz);
    if (c <= 0.88)
        return vec3(0.0);
    // the same cone and falloff as vk_rt_flashlight_point() in vk_rt.c,
    // which lights models, and a hot spot in the middle
    float cone = smoothstep(0.88, 0.97, c) * (0.75 + 0.25 * smoothstep(0.97, 0.995, c));
    float d = distance_to_light / reach;
    float falloff = 1.0 - d * d;
    falloff *= falloff;
    vec3 oriented = dot(normal, direction) >= 0.0 ? normal : -normal;
    vec3 shading = dot(shading_normal, oriented) >= 0.0 ? shading_normal : -shading_normal;
    float facing = max(dot(shading, direction), 0.0);
    float amount = energy * cone * falloff * facing;
    if (amount < 0.004)
        return vec3(0.0);
    vec3 origin = v_position + oriented * dynamic_ray_bias(v_position);
    if (trace_dynamic_hit_distance(origin, direction, distance_to_light) >= 0.0)
        return vec3(0.0);
    amount *= capsules_light_visibility(origin, flashlight[0].xyz, 0.02);
    return flashlight[2].rgb * amount;
}

// Contact shadows (gl_contact_shadows) traced in the world: short shadows
// from light falling from above, where walls meet the floor, under ledges
// and next to pillars. From each pixel eight rays go up and to the sides,
// at fixed angles in the world, and one that hits something within the
// reach is blocked, the more the closer the hit. Unlike the same shadows
// found in the depth buffer, these see what is off screen or hidden behind
// something nearer, so they stay put when the camera moves or turns; and
// with the exact distance to the hit their edges fade out smoothly.
float trace_closest_hit_distance(vec3 origin, vec3 direction,
                                 float max_distance)
{
    rayQueryEXT query;
    rayQueryInitializeEXT(query, scene, gl_RayFlagsOpaqueEXT, 0xff,
                          origin, 0.05, direction, max_distance);
    while (rayQueryProceedEXT(query)) { }
    if (rayQueryGetIntersectionTypeEXT(query, true) ==
        gl_RayQueryCommittedIntersectionNoneEXT)
        return -1.0;
    return rayQueryGetIntersectionTEXT(query, true);
}

// how far from the view the shadows fade out, for the pixel being drawn
float contact_fade()
{
    return 1.0 - smoothstep(1200.0, 2000.0,
                            distance(v_position, pc.dlight.xyz));
}

// how much the rays from first to the last, stride apart, are blocked
float contact_occlusion(vec3 normal, int first, int stride)
{
    float reach = capsule_params.z;
    vec3 origin = v_position + normal * dynamic_ray_bias(v_position);
    float occlusion = 0.0;
    // 8 rays, or 4 with vk_rt_contact_rays 4
    int rays = capsule_params.w < 6.0 ? 4 : 8;
    for (int k = first; k < rays; k += stride) {
        float angle = (float(k) + 0.5) * 6.2831853 / float(rays);
        vec3 direction = normalize(vec3(cos(angle), sin(angle), 1.0));
        // the surface itself hides the rays below it, and those that only
        // just leave it fade in rather than switch on at an edge
        float weight = smoothstep(0.0, 0.35, dot(normal, direction));
        if (weight <= 0.0)
            continue;
        float hit = trace_closest_hit_distance(origin, direction, reach);
        if (hit < 0.0)
            continue;
        float d = hit / reach;
        float blocked = (1.0 - d * d) * weight;
        // A ray that hits right away may only have met a low lip, such as
        // the edge of a ramp, which then drew a black line along it as if
        // it were a wall. The same ray from 6 units higher passes over a
        // lip but not a wall or a step, and the lip then darkens a little.
        if (hit < 8.0) {
            float over = trace_closest_hit_distance(origin + normal * 6.0,
                                                    direction, reach);
            if (over < 0.0 || over > hit + 24.0)
                blocked *= 0.25;
        }
        occlusion += blocked;
    }
    return occlusion;
}

// from the occlusion summed over 8 rays
float contact_from_occlusion(float occlusion, float fade)
{
    return 1.0 - clamp(occlusion / 8.0 * capsule_params.y * 2.25 * fade,
                       0.0, 0.85);
}

// The baked part of the rays blocked here, or -1 where nothing was baked:
// on doors, platforms and other moving models, and on texels at the edge
// of a face that no face covers.
float contact_baked()
{
    if (capsule_info.z == 0u)
        return -1.0;
    // a texel no face covers is 0, and blending with it lightens the edge
    // of a face: a covered texel is at least 1/255
    vec4 texels = textureGather(rt_contact_sampler, v_lmuv, 0);
    vec4 covered = step(0.5 / 255.0, texels);
    float count = dot(covered, vec4(1.0));
    if (count <= 0.0)
        return -1.0;
    float value = texture(rt_contact_sampler, v_lmuv).r;
    if (count < 4.0)
        value = dot(texels, covered) / count;
    return clamp((value * 255.0 - 1.0) / 254.0, 0.0, 1.0);
}

float contact_visibility(vec3 normal)
{
    if (capsule_params.y <= 0.0 || capsule_params.z <= 0.0)
        return 1.0;
    float fade = contact_fade();
    if (fade <= 0.0)
        return 1.0;
    float baked = contact_baked();
    if (baked >= 0.0)
        return contact_from_occlusion(baked * 8.0, fade);
    float rays = capsule_params.w < 6.0 ? 4.0 : 8.0;
    return contact_from_occlusion(contact_occlusion(normal, 0, 1) *
                                  8.0 / rays, fade);
}

#ifdef RT_QUAD_SHARING
// The same, with the rays shared out over the 2x2 pixels drawn together:
// each traces two of them, opposite each other, and all four take the sum.
// A quarter of the rays for shadows that are soft anyway.
float quad_contact_visibility(vec3 normal)
{
    if (capsule_params.y <= 0.0 || capsule_params.z <= 0.0)
        return 1.0;
    float fade = contact_fade();
    float baked = fade > 0.0 ? contact_baked() : 0.0;
    // the quad traces only if one of its pixels has nothing baked
    float trace = baked < 0.0 ? 1.0 : 0.0;
    trace = max(trace, subgroupQuadSwapHorizontal(trace));
    trace = max(trace, subgroupQuadSwapVertical(trace));
    float occlusion = 0.0;
    if (trace > 0.0) {
        occlusion = fade > 0.0 ?
            contact_occlusion(normal, int(gl_SubgroupInvocationID & 3u), 4) :
            0.0;
        occlusion += subgroupQuadSwapHorizontal(occlusion);
        occlusion += subgroupQuadSwapVertical(occlusion);
        float rays = capsule_params.w < 6.0 ? 4.0 : 8.0;
        occlusion *= 8.0 / rays;
    }
    if (baked >= 0.0)
        occlusion = baked * 8.0;
    return contact_from_occlusion(occlusion, fade);
}
#endif

vec2 material_params(float packed)
{
    float bits = mod(floor(max(packed, 0.0) + 0.5), 256.0);
    return vec2(floor(bits / 16.0), mod(bits, 16.0)) / 15.0;
}

float material_skylight(float packed)
{
    return mod(floor(max(packed, 0.0) / 256.0), 16.0) / 15.0;
}

float material_environment(float packed)
{
    return mod(floor(max(packed, 0.0) / 4096.0), 16.0) / 15.0;
}

float material_sunlight(float packed)
{
    return mod(floor(max(packed, 0.0) / 65536.0), 16.0) / 15.0;
}

float material_emissive_halo(float packed)
{
    return mod(floor(max(packed, 0.0) / 1048576.0), 16.0) / 15.0;
}

float material_output(float packed)
{
    return mod(floor(max(packed, 0.0) + 0.5), 256.0) / 255.0;
}

// Glowing faces without a glow map are marked with a fraction in the mode
// (gl_bloom_lamps). As in the OpenGL renderer, 0.125 (1) feeds their lit
// color to bloom, and 0.375 (2) their bright texture texels three times
// over, like the archived builds.
vec3 static_lamp_bloom(vec3 texel, vec3 lit)
{
    float mark = fract(v_mode);

    if (mark < 0.0625)
        return vec3(0.0);
    if (mark < 0.25)
        return lit;

    float luma = dot(texel, vec3(0.2126, 0.7152, 0.0722));
    return texel * smoothstep(0.02, 0.18, luma) * 3.0 * max(pc.intensity, 0.0);
}

float rt_emissive_control(float packed)
{
    return mod(max(packed, 0.0), 4.0);
}

float rt_light_scattering_control(float packed)
{
    return mod(floor(max(packed, 0.0) / 4.0), 16.0) / 15.0;
}

float rt_fog_turbulence_control(float packed)
{
    return mod(floor(max(packed, 0.0) / 64.0), 16.0) / 15.0;
}

float rt_emissive_flicker_code(float packed)
{
    return mod(floor(max(packed, 0.0) / 1024.0), 256.0);
}

float rt_emissive_flicker_factor(float packed)
{
    float code = rt_emissive_flicker_code(packed);
    return code > 0.5 ? code / 128.0 : 1.0;
}

float fog_turbulence_scale(float packed, vec3 position, float time)
{
    float strength = rt_fog_turbulence_control(packed);
    if (strength <= 0.001)
        return 1.0;
    float broad = sin(dot(position, vec3(0.0060, 0.0040, 0.0025)) +
                      time * 0.11);
    float detail = sin(dot(position, vec3(-0.0035, 0.0085, 0.0050)) -
                       time * 0.07);
    float wave = broad * 0.60 + detail * 0.40;
    return 1.0 + wave * strength * 0.35;
}

// The CPU packs whole numbers up to 2^24 - 1 into these floats. Above 2^23
// floats are one apart, so adding 0.5 before floor() would round an odd
// value up to the next even one and carry into the fields above, as
// specular 1 with light ripples 0.5 or more did (specular read as 0).
// round() keeps a whole number as it is.
uint rt_packed_bits(float packed)
{
    return uint(clamp(round(packed), 0.0, 16777215.0));
}

vec4 rt_controls(float packed)
{
    uint bits = rt_packed_bits(packed);
    return vec4(float(bits & 63u) / 63.0,
                float((bits >> 6) & 63u) / 63.0,
                float((bits >> 12) & 15u) / 15.0,
                float((bits >> 16) & 15u) / 15.0);
}

float rt_light_ripple_control(float packed)
{
    uint bits = rt_packed_bits(packed);
    return float((bits >> 20) & 15u) / 15.0;
}

vec3 underwater_caustics(vec3 position, vec3 normal, vec4 controls)
{
    float strength = controls.z;
    if (strength <= 0.001)
        return vec3(0.0);

    vec3 axis = abs(normal);
    vec2 coord = axis.z >= axis.x && axis.z >= axis.y ? position.xy :
        (axis.x >= axis.y ? position.yz : position.xz);
    vec2 p = coord * 0.07;
    float time = pc.dlight.w;
    float wave0 = sin(dot(p, vec2(1.72, 1.13)) + time);
    float wave1 = sin(dot(p, vec2(-1.31, 1.91)) - time * 1.27);
    float wave2 = sin(dot(p, vec2(0.73, -2.08)) + time * 0.71);
    float ridge = 1.0 - abs((wave0 + wave1 + wave2) / 3.0);
    float pattern = smoothstep(0.62, 0.92, ridge);
    float orientation = 0.40 + 0.60 * axis.z;
    float distance_fade = 1.0 - smoothstep(512.0, 1152.0,
        distance(position, pc.dlight.xyz));
    vec3 tint = vec3(0.18, 0.55, 0.85);
    return tint * pattern * orientation * distance_fade * 0.18 * strength;
}

float material_specular_lobe(float ndoth, float ndotv, float gloss,
                             float exponent)
{
    float primary = pow(ndoth, exponent);
    float clearcoat = primary * primary * mix(0.12, 0.38, gloss);
    float edge = 1.0 - clamp(ndotv, 0.0, 1.0);
    float edge2 = edge * edge;
    float fresnel = edge2 * edge2 * edge;
    return (primary + clearcoat) * mix(0.65, 1.35, fresnel);
}

float material_detail_factor(vec3 albedo, float roughness)
{
    float luma = dot(albedo, vec3(0.2126, 0.7152, 0.0722));
    float detail = mix(0.82, 1.18, smoothstep(0.10, 0.70, luma));
    return mix(1.0, detail, 0.55 * (1.0 - roughness));
}

// how metallic the surface is, from its material map
float material_metal = 0.0;

vec3 material_specular_tint(vec3 albedo, float reflectivity, float roughness)
{
    float luma = dot(albedo, vec3(0.2126, 0.7152, 0.0722));
    vec3 chroma = clamp(albedo / max(luma, 0.08), vec3(0.45), vec3(1.65));
    chroma = mix(vec3(1.0), chroma, smoothstep(0.04, 0.20, luma));
    float gloss = 1.0 - roughness;
    float metallic = 0.55 * reflectivity * gloss * (0.70 + 0.30 * gloss);
    return mix(vec3(1.0), chroma, max(metallic, material_metal));
}

vec3 material_bump_normal(vec3 position, vec3 normal, vec3 albedo,
                          float reflectivity, float roughness, float mask)
{
    vec3 dpdx = dFdx(position);
    vec3 dpdy = dFdy(position);
    float height = dot(albedo, vec3(0.2126, 0.7152, 0.0722));
    float dhdx = dFdx(height);
    float dhdy = dFdy(height);
    vec3 first = cross(dpdy, normal);
    vec3 second = cross(normal, dpdx);
    float determinant = dot(dpdx, first);
    float valid = step(0.000001, abs(determinant));
    float safe_determinant = determinant < 0.0 ?
        min(determinant, -0.000001) : max(determinant, 0.000001);
    vec3 gradient = (first * dhdx + second * dhdy) / safe_determinant;
    float gloss = 1.0 - roughness;
    float strength = 3.0 * rt_controls(pc.rt_params.w).x * mask *
        mix(0.35, 1.0, reflectivity) * mix(0.30, 1.0, gloss);
    gradient *= strength * valid;
    float slope = length(gradient);
    gradient *= min(1.0, 0.45 / max(slope, 0.000001));
    return normalize(normal - gradient);
}

// Map lights (vk_rt_map_lights): the lights that made the map's lightmap,
// its light entities and its glowing surfaces, as lights again, for a
// darker and harder look. The lightmap stays the light; they only say
// where it comes from. Each gives the point a share of its light, found
// the way the light compiler lit it (for a light entity, reach minus
// distance times the cosine, inside a spotlight's cone). Over that share,
// models standing in its way cast shadows, the material map's relief is
// lit from its direction, and highlights shine where it reflects toward
// the eye, with one ray to see that no wall is in between. Dim places get
// dimmer.
//
// Each face lists the light entities and glowing surfaces that light it
// the most, the same wherever the view is. A source is the number of a
// light entity, or MAP_LIGHT_SURFACE plus that of a glowing surface: the
// 2x2 pixels drawn together share the sources they find, and may lie on
// different faces with different lists.
const int MAP_LIGHT_SURFACE = 4096;

int map_light_listed(int k, int surfaces)
{
    uint index_offset = v_rt_data.x + uint(k);
    if (index_offset >= surface_info.y)
        return -1;
    int light_index = int(light_indices[index_offset]);
    if (k < surfaces)
        return light_index < int(min(surface_info.x, 64u)) ?
            MAP_LIGHT_SURFACE + light_index : -1;
    return light_index < int(map_light_params.x + 0.5) ? light_index : -1;
}

float map_light_source(int source, vec3 normal, out vec3 position,
                       out vec3 color, out vec3 direction,
                       out float distance_to_light)
{
    float amount;
    float range;
    position = vec3(0.0);
    color = vec3(0.0);
    direction = vec3(0.0, 0.0, 1.0);
    distance_to_light = 1.0;
    if (source < 0)
        return 0.0;
    if (source < MAP_LIGHT_SURFACE) {
        position = map_lights[source].origin_range.xyz;
        range = map_lights[source].origin_range.w;
        color = map_lights[source].color_style.rgb;
        amount = map_lights[source].color_style.w;
    } else {
        int light_index = source - MAP_LIGHT_SURFACE;
        position = lights[light_index].origin_range.xyz;
        range = lights[light_index].origin_range.w;
        color = lights[light_index].color_strength.rgb;
        amount = min(lights[light_index].color_strength.w, 600.0) / range;
    }
    vec3 delta = position - v_position;
    distance_to_light = max(length(delta), 1.0);
    direction = delta / distance_to_light;
    if (distance_to_light >= range)
        return 0.0;
    float cosine = dot(normal, direction);
    if (cosine <= 0.0)
        return 0.0;
    if (source < MAP_LIGHT_SURFACE) {
        float cone = map_lights[source].spot.w;
        if (cone > -1.5 &&
            dot(-direction, map_lights[source].spot.xyz) <= cone)
            return 0.0;
    } else {
        int light_index = source - MAP_LIGHT_SURFACE;
        amount *= max(dot(lights[light_index].normal.xyz, -direction), 0.0);
    }
    return (range - distance_to_light) * cosine * amount;
}

// The two sources from first, stride apart, that give this point the
// most, and what all of them give together.
void map_light_scan(vec3 normal, int first, int stride, out float total,
                    out float best0, out int index0, out float best1,
                    out int index1)
{
    total = 0.0;
    best0 = 0.0;
    best1 = 0.0;
    index0 = -1;
    index1 = -1;
    int surfaces = int(min(v_rt_data.y & 0xffu, 8u));
    int listed = int(v_rt_data.y & 0xffu) +
        int(min((v_rt_data.y >> 16) & 0xfu, 8u));
    for (int k = first; k < listed; k += stride) {
        if (k >= surfaces && k < int(v_rt_data.y & 0xffu))
            continue;
        int source = map_light_listed(k, surfaces);
        vec3 position, color, direction;
        float distance_to_light;
        float amount = map_light_source(source, normal, position, color,
                                        direction, distance_to_light);
        total += amount;
        if (amount > best0) {
            best1 = best0;
            index1 = index0;
            best0 = amount;
            index0 = source;
        } else if (amount > best1) {
            best1 = amount;
            index1 = source;
        }
    }
}

// From the two strongest sources: for each, its direction and share of
// the point's light, and for the first its color and the distance to it.
void map_light_describe(vec3 normal, float total, float best0, int index0,
                        float best1, int index1, out vec4 pick0,
                        out vec4 pick1, out vec3 position0,
                        out vec3 position1, out vec4 color_distance)
{
    // the rest of the lightmap: light that bounced, sky, lights further away
    const float ambient = 8.0;
    vec3 color, direction;
    float distance_to_light;
    pick0 = vec4(0.0);
    pick1 = vec4(0.0);
    position0 = vec3(0.0);
    position1 = vec3(0.0);
    color_distance = vec4(0.0);
    if (best0 <= 0.0)
        return;
    map_light_source(index0, normal, position0, color, direction,
                     distance_to_light);
    pick0 = vec4(direction, best0 / (total + ambient));
    color_distance = vec4(color, distance_to_light);
    if (best1 <= 0.0)
        return;
    map_light_source(index1, normal, position1, color, direction,
                     distance_to_light);
    pick1 = vec4(direction, best1 / (total + ambient));
}

// How much of the point's light the models, and with vk_rt_map_shadows
// the world, take away from the two sources in their way. The lightmap's
// own shadows are soft and coarse, 16 units to a texel; a ray to the
// source gives a sharp one, also of grates, beams and steps that are too
// small for the lightmap. Where the lightmap is already in the source's
// shadow this takes the source's share away once more: shadows get darker,
// as in games lit in real time.
float map_light_model_shadow(vec4 pick0, vec4 pick1, float models0,
                             float models1, float world0, float world1)
{
    float strength = map_light_params.y;
    float sharp = map_light_params.z;
    float lit0 = mix(1.0, models0, strength) * mix(1.0, world0, sharp);
    float lit1 = mix(1.0, models1, strength) * mix(1.0, world1, sharp);
    float shadow = 1.0 - min(pick0.w * 1.5, 0.9) * (1.0 - lit0);
    shadow -= min(pick1.w * 1.5, 0.9) * (1.0 - lit1);
    return max(shadow, 0.0);
}

// A source giving less of the point's light than this casts no sharp
// shadow: it would hardly show, and its ray costs as much as any other.
const float MAP_SHADOW_MIN_SHARE = 0.08;

// Whether no wall is between the point and a source. The ray stops short
// of it: a light entity hangs right under its lamp, and a glowing surface's
// light is on the surface itself.
float map_light_world_visibility(vec3 origin, vec3 direction,
                                 float distance_to_light)
{
    return trace_dynamic_hit_distance(origin, direction,
        max(distance_to_light - 6.0, 0.5)) < 0.0 ? 1.0 : 0.0;
}

// Picks the two sources that give this point the most: for each, its
// direction and share of the point's light; for the first, its color and
// whether a ray reaches it, for highlights; and how much the models in the
// way darken the point.
void map_light_pick(vec3 normal, out vec4 pick0, out vec4 pick1,
                    out vec4 color_shadow, out float visibility)
{
    pick0 = vec4(0.0);
    pick1 = vec4(0.0);
    color_shadow = vec4(0.0, 0.0, 0.0, 1.0);
    visibility = 0.0;
    if (map_light_params.y <= 0.0)
        return;
    float total, best0, best1;
    int index0, index1;
    map_light_scan(normal, 0, 1, total, best0, index0, best1, index1);
    vec3 position0, position1;
    vec4 color_distance;
    map_light_describe(normal, total, best0, index0, best1, index1,
                       pick0, pick1, position0, position1, color_distance);
    if (pick0.w <= 0.0)
        return;
    vec3 origin = v_position + normal * dynamic_ray_bias(v_position);
    float models0 = capsules_light_visibility(origin, position0, 0.10);
    float models1 = pick1.w > 0.0 ?
        capsules_light_visibility(origin, position1, 0.10) : 1.0;
    float world0 = 1.0, world1 = 1.0;
    bool sharp = map_light_params.z > 0.0;
    if (sharp && pick0.w > MAP_SHADOW_MIN_SHARE ||
        rt_controls(pc.rt_params.w).x > 0.001)
        world0 = map_light_world_visibility(origin, pick0.xyz,
                                            color_distance.w);
    if (sharp && pick1.w > MAP_SHADOW_MIN_SHARE)
        world1 = map_light_world_visibility(origin, pick1.xyz,
                                            distance(position1, origin));
    color_shadow = vec4(color_distance.rgb * models0,
                        map_light_model_shadow(pick0, pick1, models0, models1,
                                               world0, world1));
    visibility = world0;
}

float map_light_relief(vec3 shading_normal, vec3 normal, vec4 pick)
{
    vec3 direction = normalize(pick.xyz);
    float flat_facing = max(dot(normal, direction), 0.0);
    float bumped_facing = max(dot(shading_normal, direction), 0.0);
    return pick.w * (clamp((bumped_facing + 0.1) / (flat_facing + 0.1),
                           0.3, 1.7) - 1.0);
}

// What the picked sources do at this pixel: the factor for its lightmap,
// with the models' shadows, the relief lit from where the light comes and
// dim places dimmer, and the highlight of the first source.
float map_light_shading(vec3 shading_normal, vec3 normal, vec3 lm,
                        float reflectivity, float roughness,
                        float material_relief, vec4 pick0, vec4 pick1,
                        vec4 color_shadow, float visibility,
                        out vec3 specular)
{
    specular = vec3(0.0);
    float strength = map_light_params.y;
    if (strength <= 0.0)
        return material_relief;

    // dim places get dimmer, bright ones stay
    float luma = dot(lm, vec3(0.2126, 0.7152, 0.0722));
    float mood = mix(1.0, clamp(luma / 0.6, 0.2, 1.0), 0.75 * strength);
    if (pick0.w <= 0.0)
        return material_relief * mood;

    float relief = 1.0 + map_light_relief(shading_normal, normal, pick0);
    if (pick1.w > 0.0)
        relief += map_light_relief(shading_normal, normal, pick1);
    relief = mix(material_relief, relief,
                 clamp((pick0.w + pick1.w) * 2.0, 0.0, 1.0));

    if (visibility > 0.0) {
        // every surface a little shiny, as in games lit this way
        vec3 direction = normalize(pick0.xyz);
        vec3 view_dir = normalize(pc.dlight.xyz - v_position);
        float shine = max(reflectivity, 0.5 * strength);
        float gloss = 1.0 - mix(roughness, 0.7, step(reflectivity, 0.001));
        float exponent = mix(10.0, 96.0, pow(gloss, 0.9));
        vec3 half_dir = normalize(direction + view_dir);
        float lobe = material_specular_lobe(
            max(dot(shading_normal, half_dir), 0.0),
            max(dot(shading_normal, view_dir), 0.0), gloss, exponent);
        specular = lm * color_shadow.rgb * pick0.w * lobe * shine *
            rt_controls(pc.rt_params.w).x * 4.0 *
            smoothstep(0.0, 0.2, dot(shading_normal, direction));
        float spec_luma = dot(specular, vec3(0.2126, 0.7152, 0.0722));
        specular *= min(1.0, 0.25 / max(spec_luma, 0.000001));
    }
    return color_shadow.w * relief * mood;
}

#ifdef RT_QUAD_SHARING
// The same for the 2x2 pixels drawn together, which share the work out:
// each looks at every fourth source and every fourth model and they put
// their findings together. Pixels run side by side, so one pixel doing it
// all for the others would make them all wait as long.
void quad_map_light_merge(inout float best0, inout int index0,
                          inout float best1, inout int index1,
                          float amount, int source)
{
    if (amount <= 0.0 || source == index0 && best0 > 0.0)
        return;
    if (amount > best0) {
        best1 = best0;
        index1 = index0;
        best0 = amount;
        index0 = source;
    } else if (amount > best1 && source != index0) {
        best1 = amount;
        index1 = source;
    }
}

void quad_map_light_pick(vec3 normal, out vec4 pick0, out vec4 pick1,
                         out vec4 color_shadow, out float visibility)
{
    pick0 = vec4(0.0);
    pick1 = vec4(0.0);
    color_shadow = vec4(0.0, 0.0, 0.0, 1.0);
    visibility = 0.0;
    if (map_light_params.y <= 0.0)
        return;
    int lane = int(gl_SubgroupInvocationID & 3u);
    float total, lane_best0, lane_best1;
    int lane_index0, lane_index1;
    map_light_scan(normal, lane, 4, total, lane_best0, lane_index0,
                   lane_best1, lane_index1);
    total += subgroupQuadSwapHorizontal(total);
    total += subgroupQuadSwapVertical(total);
    // the sources other pixels of the quad found are near enough the same
    // for this one
    float best0 = 0.0, best1 = 0.0;
    int index0 = 0, index1 = 0;
    for (uint other = 0u; other < 4u; other++) {
        float b0 = subgroupQuadBroadcast(lane_best0, other);
        int i0 = subgroupQuadBroadcast(lane_index0, other);
        float b1 = subgroupQuadBroadcast(lane_best1, other);
        int i1 = subgroupQuadBroadcast(lane_index1, other);
        quad_map_light_merge(best0, index0, best1, index1, b0, i0);
        quad_map_light_merge(best0, index0, best1, index1, b1, i1);
    }
    vec3 position0, position1;
    vec4 color_distance;
    map_light_describe(normal, total, best0, index0, best1, index1,
                       pick0, pick1, position0, position1, color_distance);
    vec3 origin = v_position + normal * dynamic_ray_bias(v_position);
    float models0 = pick0.w > 0.0 ? capsules_light_visibility_part(
        origin, position0, 0.10, uint(lane), 4u) : 1.0;
    float models1 = pick1.w > 0.0 ? capsules_light_visibility_part(
        origin, position1, 0.10, uint(lane), 4u) : 1.0;
    models0 *= subgroupQuadSwapHorizontal(models0);
    models0 *= subgroupQuadSwapVertical(models0);
    models1 *= subgroupQuadSwapHorizontal(models1);
    models1 *= subgroupQuadSwapVertical(models1);
    models0 = mix(1.0, models0, capsule_params.x);
    models1 = mix(1.0, models1, capsule_params.x);
    float world0 = 1.0, world1 = 1.0;
    if (map_light_params.z > 0.0) {
        // Sharp shadows need rays from each pixel, but each pixel traces
        // only one: two of the quad, diagonally across, to the first source,
        // the other two to the second, and each takes the other's finding
        // from the pixel beside it. The sources are the same for the quad.
        bool first = lane == 0 || lane == 3;
        float mine = 1.0;
        if (first ? pick0.w > MAP_SHADOW_MIN_SHARE ||
                    pick0.w > 0.0 && rt_controls(pc.rt_params.w).x > 0.001
                  : pick1.w > MAP_SHADOW_MIN_SHARE)
            mine = first ?
                map_light_world_visibility(origin, pick0.xyz,
                                           color_distance.w) :
                map_light_world_visibility(origin, pick1.xyz,
                                           distance(position1, origin));
        float other = subgroupQuadSwapHorizontal(mine);
        world0 = first ? mine : other;
        world1 = first ? other : mine;
    } else {
        // one ray for the quad's highlights
        if (lane == 0 && pick0.w > 0.0 &&
            rt_controls(pc.rt_params.w).x > 0.001)
            world0 = map_light_world_visibility(origin, pick0.xyz,
                                                color_distance.w);
        world0 = subgroupQuadBroadcast(world0, 0u);
    }
    if (pick0.w <= 0.0)
        return;
    visibility = world0;
    color_shadow = vec4(color_distance.rgb * models0,
                        map_light_model_shadow(pick0, pick1, models0, models1,
                                               world0, world1));
}
#endif

vec3 dynamic_light(vec3 shading_normal, vec3 geometric_normal,
                   float reflectivity, float roughness, out vec3 specular,
                   out vec3 bounce, out vec3 fringe, out vec3 afterglow,
                   out vec3 ripple)
{
    vec3 light = vec3(0.0);
    specular = vec3(0.0);
    bounce = vec3(0.0);
    fringe = vec3(0.0);
    afterglow = vec3(0.0);
    ripple = vec3(0.0);
    vec4 controls = rt_controls(pc.rt_params.w);
    float ripple_control = rt_light_ripple_control(pc.rt_params.w);
    vec3 view_dir = normalize(pc.dlight.xyz - v_position);
    float gloss = 1.0 - roughness;
    float exponent = mix(10.0, 96.0, pow(gloss, 0.9));
    float lobe_normalization = mix(0.80, 1.85, gloss);
    float specular_scale = reflectivity * controls.x *
        mix(1.30, 0.68, roughness) * lobe_normalization;
    for (int i = 0; i < 3; i++) {
        float range = pc.dlight_origins[i].w;
        if (range <= 0.0)
            break;
        vec3 delta = pc.dlight_origins[i].xyz - v_position;
        float distance_to_light = length(delta);
        // Spread over the face as the OpenGL renderer spreads dynamic light
        // over a lightmap: how far the light is off the face has already
        // been taken off its brightness.
        float spread = length(delta -
            dot(delta, geometric_normal) * geometric_normal);
        float falloff = max(1.0 - spread / range, 0.0);
        // A light on the face or just behind it, such as an explosion
        // where a shot hit, should light the face from the side it is seen
        // from, as in the OpenGL renderer. Trace its shadow to a point just
        // in front of the face: from behind it, the ray would start inside
        // the wall and the whole face would go dark, leaving a dark
        // rectangle next to lit ones. (The normal faces the viewer.)
        float plane_d = dot(geometric_normal, delta);
        vec3 shadow_target = pc.dlight_origins[i].xyz;
        if (plane_d < 0.0 && plane_d > -24.0)
            shadow_target += geometric_normal * (1.0 - plane_d);
        vec3 oriented_normal =
            dot(geometric_normal, shadow_target - v_position) >= 0.0 ?
            geometric_normal : -geometric_normal;
        if (falloff <= 0.0)
            continue;
        bool cached_afterglow = pc.dlight_colors[i].w < 0.0;
        float energy = abs(pc.dlight_colors[i].w) * falloff / 255.0;
        if (max(pc.dlight_colors[i].r,
                max(pc.dlight_colors[i].g, pc.dlight_colors[i].b)) *
            energy < 0.01)
            continue;
        vec3 light_dir = delta / max(distance_to_light, 0.001);
        float contribution = max(pc.dlight_colors[i].r,
            max(pc.dlight_colors[i].g, pc.dlight_colors[i].b)) * energy;
        float bias = dynamic_ray_bias(v_position);
        vec3 ray_origin = v_position + oriented_normal * bias +
                          light_dir * 0.05;
        vec3 ray_delta = shadow_target - ray_origin;
        float penumbra;
        float visibility = dynamic_light_visibility(
            ray_origin, ray_delta, range, contribution, i, penumbra);
        visibility *= capsules_light_visibility(ray_origin, shadow_target,
            clamp(range * 0.0004, 0.06, 0.20));
        vec3 radiance = pc.dlight_colors[i].rgb * energy * visibility;
        light += radiance;
        if (cached_afterglow)
            afterglow += radiance;
        if (!cached_afterglow && dlight_intensity(i, geometric_normal) >= 160.0 &&
            ripple_control > 0.001) {
            float phase = fract(distance_to_light * 0.0125 -
                                pc.dlight.w * 1.25);
            float triangle = 1.0 - abs(phase * 2.0 - 1.0);
            float band = smoothstep(0.72, 0.96, triangle);
            float facing = abs(dot(geometric_normal, light_dir));
            float surface_weight = mix(0.55, 1.0, facing);
            ripple += radiance * band * falloff * surface_weight *
                      ripple_control * 0.22;
        }
        fringe += pc.dlight_colors[i].rgb * energy * penumbra;
        if (controls.y > 0.001) {
            float color_high = max(pc.dlight_colors[i].r,
                max(pc.dlight_colors[i].g, pc.dlight_colors[i].b));
            float color_low = min(pc.dlight_colors[i].r,
                min(pc.dlight_colors[i].g, pc.dlight_colors[i].b));
            float chroma = (color_high - color_low) /
                           max(color_high, 0.001);
            float color_weight = mix(0.35, 1.0,
                smoothstep(0.08, 0.45, chroma));
            float locality = falloff * falloff * (3.0 - 2.0 * falloff);
            float facing = abs(dot(geometric_normal, light_dir));
            float wrap = 0.35 + 0.65 * (1.0 - facing) * (1.0 - facing);
            bounce += radiance * locality * wrap * color_weight;
        }
        if (specular_scale > 0.001) {
            vec3 half_dir = normalize(light_dir + view_dir);
            float ndoth = max(dot(shading_normal, half_dir), 0.0);
            float ndotl = max(dot(shading_normal, light_dir), 0.0);
            float lobe = material_specular_lobe(ndoth,
                max(dot(shading_normal, view_dir), 0.0), gloss, exponent);
            specular += radiance * lobe *
                smoothstep(0.0, 0.20, ndotl) * specular_scale;
        }
    }
    fringe *= 0.22 * controls.w;
    float fringe_luma = dot(fringe, vec3(0.2126, 0.7152, 0.0722));
    fringe *= min(1.0, 0.06 / max(fringe_luma, 0.000001));
    bounce *= 0.65 * controls.y;
    float ripple_luma = dot(ripple, vec3(0.2126, 0.7152, 0.0722));
    ripple *= min(1.0, 0.07 / max(ripple_luma, 0.000001));
    return light;
}

float surface_light_sample(uint light_index, vec3 normal,
                           out vec3 color, out vec3 direction,
                           out vec3 oriented_normal, out float distance_to_light,
                           float strength_scale)
{
    SurfaceLight source = lights[light_index];
    vec3 delta = source.origin_range.xyz - v_position;
    distance_to_light = length(delta);
    direction = delta / max(distance_to_light, 0.001);
    float falloff = clamp(1.0 - distance_to_light / source.origin_range.w,
                          0.0, 1.0);
    // Smooth the finite edge, then concentrate energy near the emitter so
    // overlapping ranges on light-dense maps do not lift global exposure.
    falloff = falloff * falloff * (3.0 - 2.0 * falloff);
    falloff = falloff * falloff * sqrt(falloff);
    oriented_normal = dot(normal, delta) >= 0.0 ? normal : -normal;
    float source_cosine = max(dot(source.normal.xyz, -direction), 0.0);
    float receiver_cosine = abs(dot(normal, direction));
    float angular = source_cosine * (0.25 + 0.75 * receiver_cosine);
    color = source.color_strength.rgb;
    float strength = min(source.color_strength.w * strength_scale, 192.0);
    return strength * falloff * angular / 255.0;
}

vec3 decode_static_emissive(vec3 encoded)
{
    return encoded * 0.24;
}

vec3 surface_light(vec3 normal, vec3 baked_light)
{
    float emissive = clamp(rt_emissive_control(pc.rt_params.x), 0.0, 2.0);
    if (emissive <= 0.0)
        return vec3(0.0);
    float strength_scale = pow(emissive, 0.75) * 1.5;
    if (surface_info.z != 0u)
        return decode_static_emissive(baked_light) * strength_scale;
    uint best_indices[2] = uint[2](0u, 0u);
    float best_contributions[2] = float[2](0.0, 0.0);
    uint list_offset = v_rt_data.x;
    uint candidate_count = v_rt_data.y & 0xffu;
    for (uint i = 0; i < candidate_count; i++) {
        uint index_offset = list_offset + i;
        if (index_offset >= surface_info.y)
            break;
        uint light_index = light_indices[index_offset];
        if (light_index >= surface_info.x || light_index >= 64u)
            continue;
        vec3 color, direction, oriented_normal;
        float distance_to_light;
        float contribution = surface_light_sample(light_index, normal,
            color, direction, oriented_normal, distance_to_light,
            strength_scale);
        if (contribution > best_contributions[0]) {
            best_contributions[1] = best_contributions[0];
            best_indices[1] = best_indices[0];
            best_contributions[0] = contribution;
            best_indices[0] = light_index;
        } else if (contribution > best_contributions[1]) {
            best_contributions[1] = contribution;
            best_indices[1] = light_index;
        }
    }

    vec3 light = vec3(0.0);
    for (uint i = 0; i < 2u; i++) {
        if (best_contributions[i] <= 0.0)
            continue;
        vec3 color, direction, oriented_normal;
        float distance_to_light;
        float contribution = surface_light_sample(best_indices[i], normal,
            color, direction, oriented_normal, distance_to_light,
            strength_scale);
        float visibility = 1.0;
        float source_radius = lights[best_indices[i]].normal.w;
        float apparent_size = source_radius / max(distance_to_light, 1.0);
        // A single center ray cannot reproduce an area light's penumbra.
        // Fade its shadow away as the emitter grows on screen; this also avoids
        // paying for a visibility query whose result would be imperceptible.
        float shadow_opacity = 0.55 *
            (1.0 - smoothstep(0.025, 0.20, apparent_size));
        // Keep all direct illumination, but reserve traversal for shadows that
        // can make a visible difference. The weaker second source is queried
        // only when it contributes at least half as much as the strongest one.
        bool significant_shadow = contribution >= 0.02 &&
            shadow_opacity >= 0.01 &&
            (i == 0u || contribution >= best_contributions[0] * 0.5);
        if (significant_shadow) {
            float hit_distance = trace_hit_distance(
                v_position + oriented_normal * 0.05,
                direction, distance_to_light);
            if (hit_distance >= 0.0) {
                float blocker_ratio = hit_distance /
                    max(distance_to_light, 0.001);
                float blocker_softness = mix(1.0, 0.55,
                    smoothstep(0.15, 0.85, blocker_ratio));
                visibility -= smoothstep(0.02, 0.05, contribution) *
                    shadow_opacity * blocker_softness;
            }
        }
        light += color * contribution * visibility;
    }
    return light;
}

vec3 surface_specular(vec3 normal, float reflectivity, float roughness)
{
    if (surface_info.z == 0u || reflectivity <= 0.001 ||
        rt_controls(pc.rt_params.w).x <= 0.001)
        return vec3(0.0);

    uint candidate_count = min(v_rt_data.y & 0xffu, 4u);
    vec3 view_dir = normalize(pc.dlight.xyz - v_position);
    float gloss = 1.0 - roughness;
    float exponent = mix(10.0, 96.0, pow(gloss, 0.9));
    float lobe_normalization = mix(0.80, 1.85, gloss);
    float scale = reflectivity * rt_controls(pc.rt_params.w).x *
        mix(1.20, 0.62, roughness) * lobe_normalization;
    float emissive = clamp(rt_emissive_control(pc.rt_params.x), 0.0, 2.0);
    float strength_scale = pow(emissive, 0.75) * 1.5;
    vec3 specular = vec3(0.0);
    for (uint i = 0u; i < candidate_count; ++i) {
        uint index_offset = v_rt_data.x + i;
        if (index_offset >= surface_info.y)
            break;
        uint light_index = light_indices[index_offset];
        if (light_index >= surface_info.x || light_index >= 64u)
            continue;
        vec3 color, direction, oriented_normal;
        float distance_to_light;
        float contribution = surface_light_sample(light_index, normal,
            color, direction, oriented_normal, distance_to_light,
            strength_scale);
        float ndotl = max(dot(normal, direction), 0.0);
        vec3 half_dir = normalize(direction + view_dir);
        float ndoth = max(dot(normal, half_dir), 0.0);
        float lobe = material_specular_lobe(ndoth,
            max(dot(normal, view_dir), 0.0), gloss, exponent);
        specular += color * contribution * lobe *
            smoothstep(0.0, 0.20, ndotl) * scale;
    }
    return specular;
}

float ambient_visibility(vec3 normal, float lightmap_weight,
                         float baked_occlusion)
{
    float ao_control = clamp(pc.rt_params.y * 2.0, 0.0, 1.0);
    // Make the default setting clearly visible in contact regions while the
    // lightmap weighting prevents a broad exposure shift.
    float strength = 0.78 * pow(ao_control, 0.60) * lightmap_weight;
    if (pc.lm_scale.x < 0.0 || strength < 0.005)
        return 1.0;

    if (surface_info.z != 0u) {
        return max(1.0 - strength * baked_occlusion, 0.45);
    }

    float view_distance = distance(v_position, pc.dlight.xyz);
    if (view_distance >= 640.0)
        return 1.0;

    vec3 up = abs(normal.z) < 0.999 ? vec3(0.0, 0.0, 1.0) :
        vec3(0.0, 1.0, 0.0);
    vec3 tangent = normalize(cross(up, normal));
    vec3 bitangent = cross(normal, tangent);
    // The phase is constant across a BSP face. Neighboring fragments therefore
    // trace coherently instead of producing texture-like stochastic noise.
    float seed = (float((v_rt_data.y >> 8) & 0xffu) + 0.5) / 256.0;
    float phi = seed * 6.2831853;
    const float radius = 0.88;
    vec3 direction = normalize(tangent * (cos(phi) * radius) +
        bitangent * (sin(phi) * radius) + normal * sqrt(1.0 - radius * radius));
    float hit_distance = trace_hit_distance(v_position + normal * 0.05,
                                            direction, 160.0);
    float contact = hit_distance < 0.0 ? 0.0 :
        1.0 - smoothstep(2.0, 16.0, hit_distance);
    float broad = hit_distance < 0.0 ? 0.0 :
        1.0 - smoothstep(8.0, 160.0, hit_distance);
    float raw_occlusion = 0.70 * contact + 0.30 * broad;
    float occlusion = min(0.90,
        1.25 * smoothstep(0.015, 0.38, raw_occlusion));
    float visibility = max(1.0 - strength * occlusion, 0.45);
    return mix(visibility, 1.0, smoothstep(384.0, 640.0, view_distance));
}

#ifdef RT_QUAD_SHARING
float quad_anchor_distance()
{
    return subgroupQuadBroadcast(distance(v_position, pc.dlight.xyz), 0);
}

vec3 adaptive_dynamic_light(vec3 shading_normal, vec3 geometric_normal,
                            bool full_resolution, float reflectivity, float roughness,
                            out vec3 specular, out vec3 bounce,
                            out vec3 fringe, out vec3 afterglow,
                            out vec3 ripple)
{
    if (full_resolution)
        return dynamic_light(shading_normal, geometric_normal, reflectivity,
                             roughness, specular, bounce, fringe, afterglow,
                             ripple);

    vec3 light = vec3(0.0);
    specular = vec3(0.0);
    bounce = vec3(0.0);
    fringe = vec3(0.0);
    afterglow = vec3(0.0);
    ripple = vec3(0.0);
    if ((gl_SubgroupInvocationID & 3u) == 0u)
        light = dynamic_light(shading_normal, geometric_normal, reflectivity,
                              roughness, specular, bounce, fringe, afterglow,
                              ripple);
    specular = subgroupQuadBroadcast(specular, 0);
    bounce = subgroupQuadBroadcast(bounce, 0);
    fringe = subgroupQuadBroadcast(fringe, 0);
    afterglow = subgroupQuadBroadcast(afterglow, 0);
    ripple = subgroupQuadBroadcast(ripple, 0);
    return subgroupQuadBroadcast(light, 0);
}

vec3 adaptive_surface_light(vec3 normal, bool full_resolution,
                            vec3 baked_light)
{
    if (surface_info.z != 0u)
        return surface_light(normal, baked_light);
    if (full_resolution)
        return surface_light(normal, baked_light);

    vec3 light = vec3(0.0);
    if ((gl_SubgroupInvocationID & 3u) == 0u)
        light = surface_light(normal, baked_light);
    return subgroupQuadBroadcast(light, 0);
}

float adaptive_ambient_visibility(vec3 normal, bool full_resolution,
                                  float lightmap_weight,
                                  float baked_occlusion)
{
    if (surface_info.z != 0u)
        return ambient_visibility(normal, lightmap_weight, baked_occlusion);
    if (full_resolution)
        return ambient_visibility(normal, lightmap_weight, baked_occlusion);

    float visibility = 1.0;
    if ((gl_SubgroupInvocationID & 3u) == 0u)
        visibility = ambient_visibility(normal, lightmap_weight,
                                        baked_occlusion);
    return subgroupQuadBroadcast(visibility, 0);
}
#endif

void main()
{
    vec3 fog_scatter = vec3(0.0);
    float mode = mod(v_mode, 4.0);
    vec2 uv = v_uv;
    if (v_mode >= 4.0)
        uv += vec2(0.0625) * sin(uv.ts * vec2(4.0) + vec2(pc.dlight.a));

    vec3 normal = normalize(cross(dFdx(v_position), dFdy(v_position)));
    if (dot(normal, pc.dlight.xyz - v_position) < 0.0)
        normal = -normal;
    vec2 material = material_params(pc.rt_params.z);
    float material_reflect = material.x;
    float material_roughness = material.y;
    vec4 material_texel = texture(tex_sampler, uv);
    vec4 material_map = texture(material_sampler, uv);
    // Texture axes in world space, for the material map's normals. Faces
    // are flat, so these derivatives are the same over the whole face.
    vec3 dp1 = dFdx(v_position);
    vec3 dp2 = dFdy(v_position);
    vec2 duv1 = dFdx(v_uv);
    vec2 duv2 = dFdy(v_uv);
    vec3 lm = pc.lm_scale.x < 0.0 ? vec3(1.0) :
        texture(lm_sampler, v_lmuv).rgb;
    vec4 static_lighting = surface_info.z != 0u ?
        texture(rt_static_sampler, v_lmuv) : vec4(0.0);
    float static_coverage = step(0.5 / 255.0, static_lighting.a);
    float baked_occlusion = static_coverage *
        clamp((static_lighting.a * 255.0 - 1.0) / 254.0, 0.0, 1.0);
#ifdef RT_GLOWMAP
    vec4 glow = texture(glow_sampler, uv);
#endif
    float flicker_code = rt_emissive_flicker_code(pc.rt_params.x);
    float flicker_mask = smoothstep(0.28, 0.72,
        dot(material_texel.rgb, vec3(0.2126, 0.7152, 0.0722))) *
        step(0.5, flicker_code);
#ifdef RT_GLOWMAP
    flicker_mask = max(flicker_mask,
        smoothstep(0.08, 0.65, glow.a) * step(0.5, flicker_code));
#endif
    float flicker_factor = rt_emissive_flicker_factor(pc.rt_params.x);
    float bump_mask = 1.0 - step(1.5, mode);
#ifdef RT_ALPHA_TEST
    bump_mask = 0.0;
#endif
#ifdef RT_GLOWMAP
    bump_mask *= 1.0 - smoothstep(0.15, 0.80, glow.a);
#endif
    vec3 shading_normal = material_bump_normal(v_position, normal,
        material_texel.rgb, material_reflect, material_roughness, bump_mask);
    float material_relief = 1.0;
    vec2 material_xy = material_map.xy * 2.0 - 1.0;
    if (material_xy.x + material_xy.y > -1.9 && bump_mask > 0.5) {
        vec3 tn = vec3(material_xy,
            sqrt(max(1.0 - dot(material_xy, material_xy), 0.0)));
        vec3 dp2perp = cross(dp2, normal);
        vec3 dp1perp = cross(normal, dp1);
        // Both are scaled by the determinant, which is negative for a face
        // seen from its front: without its sign bumps look like dents.
        float side = dot(dp1, dp2perp) < 0.0 ? -1.0 : 1.0;
        vec3 tangent = (dp2perp * duv1.x + dp1perp * duv2.x) * side;
        vec3 bitangent = (dp2perp * duv1.y + dp1perp * duv2.y) * side;
        float frame_scale = inversesqrt(max(max(dot(tangent, tangent),
                                                dot(bitangent, bitangent)),
                                            1e-20));
        shading_normal = normalize((tangent * tn.x + bitangent * tn.y) *
                                   frame_scale + normal * tn.z);
        material_roughness = clamp(material_map.b, 0.04, 1.0);
        // metal reflects light in its own color and more of it
        material_metal = material_map.a;
        material_reflect = mix(material_reflect, 1.0, material_metal);

        // Lightmaps have no direction, so let the relief show under them
        // as if lit from above and slightly to one side. Only the tilt along
        // the face counts, which averages out, so the face as a whole keeps
        // its brightness.
        const vec3 relief_light = normalize(vec3(0.3, 0.2, 1.0));
        vec3 tilt = shading_normal - normal * dot(shading_normal, normal);
        float facing = max(abs(dot(normal, relief_light)), 0.35);
        material_relief = clamp(1.0 + 0.9 * dot(tilt, relief_light) / facing,
                                0.55, 1.45);
    }
    float lm_luma = dot(lm, vec3(0.2126, 0.7152, 0.0722));
    float ao_weight = mix(0.75, 1.0,
                          smoothstep(0.05, 0.35, lm_luma));
#ifdef RT_GLOWMAP
    ao_weight *= 1.0 - glow.a;
#endif
#ifdef RT_QUAD_SHARING
    // Execute subgroup operations before per-surface branches so all lanes in
    // a fragment quad participate, including lanes crossing a primitive edge.
    float quad_contact = quad_contact_visibility(normal);
    vec4 map_pick0, map_pick1;
    vec4 map_color_shadow;
    float map_visibility;
    quad_map_light_pick(normal, map_pick0, map_pick1, map_color_shadow,
                        map_visibility);
    float anchor_distance = quad_anchor_distance();
    bool full_resolution = anchor_distance <= 384.0;
    bool full_dynamic_resolution = anchor_distance <= 512.0;
    float quad_ao = adaptive_ambient_visibility(normal, full_resolution,
                                                ao_weight,
                                                baked_occlusion);
    vec3 quad_surface_light = adaptive_surface_light(shading_normal,
        full_resolution, static_lighting.rgb);
    vec3 quad_dynamic_specular;
    vec3 quad_dynamic_bounce;
    vec3 quad_dynamic_fringe;
    vec3 quad_dynamic_afterglow;
    vec3 quad_dynamic_ripple;
    vec3 quad_dynamic_light = adaptive_dynamic_light(
        shading_normal, normal, full_dynamic_resolution, material_reflect,
        material_roughness, quad_dynamic_specular, quad_dynamic_bounce,
        quad_dynamic_fringe, quad_dynamic_afterglow, quad_dynamic_ripple);
#endif

    vec3 bloom = vec3(0.0);
    int rt_debug = pc.rt_params.x < 0.0 ?
        int(clamp(floor(-pc.rt_params.x + 0.5), 1.0, 3.0)) :
        (pc.rt_params.y < -7.5 ?
            int(clamp(floor(-pc.rt_params.y + 0.5), 8.0, 19.0)) : 0);
    if (rt_debug >= 1 && rt_debug <= 3) {
        if (rt_debug == 1)
            out_color = vec4(vec3(static_coverage), 1.0);
        else if (rt_debug == 2)
            out_color = vec4(vec3(baked_occlusion), 1.0);
        else {
            out_color = vec4(clamp(static_lighting.rgb * 2.0, 0.0, 1.0),
                             1.0);
        }
        out_bloom = vec4(0.0, 0.0, 0.0, 1.0);
        return;
    }
    if (rt_debug == 19) {
        out_color = vec4(vec3(flicker_mask * flicker_factor), 1.0);
        out_bloom = vec4(0.0);
        return;
    }
    material_texel.rgb *= mix(1.0, flicker_factor, flicker_mask);
#ifdef RT_GLOWMAP
    glow.rgb *= mix(1.0, flicker_factor, step(0.5, flicker_code));
#endif
    if (mode > 1.5) {
        out_color = v_color;
    } else {
        vec4 texel = material_texel;
#ifdef RT_ALPHA_TEST
        if (texel.a <= 0.666)
            discard;
#endif
        if (pc.desaturation > 0.0) {
            float luma = dot(texel.rgb, vec3(0.2126, 0.7152, 0.0722));
            texel.rgb = mix(texel.rgb, vec3(luma), pc.desaturation);
        }
        float ao = 1.0;
        vec3 dynamic_lighting;
        vec3 dynamic_specular;
        vec3 dynamic_bounce;
        vec3 dynamic_fringe;
        vec3 dynamic_afterglow;
        vec3 dynamic_ripple;
        vec3 surface_lighting;
#ifdef RT_QUAD_SHARING
        ao = quad_ao;
        dynamic_lighting = quad_dynamic_light;
        dynamic_specular = quad_dynamic_specular;
        dynamic_bounce = quad_dynamic_bounce;
        dynamic_fringe = quad_dynamic_fringe;
        dynamic_afterglow = quad_dynamic_afterglow;
        dynamic_ripple = quad_dynamic_ripple;
        surface_lighting = quad_surface_light;
#else
        if (pc.lm_scale.x >= 0.0)
            ao = ambient_visibility(normal, ao_weight, baked_occlusion);
        dynamic_lighting = dynamic_light(shading_normal, normal,
                                         material_reflect, material_roughness,
                                         dynamic_specular, dynamic_bounce,
                                         dynamic_fringe, dynamic_afterglow,
                                         dynamic_ripple);
        surface_lighting = surface_light(shading_normal, static_lighting.rgb);
#endif
        dynamic_lighting += rail_light(normal);
        dynamic_lighting += flashlight_light(shading_normal, normal);
        vec3 static_specular = surface_specular(shading_normal,
            material_reflect, material_roughness);
        if (rt_debug == 8) {
            vec3 diagnostic = dynamic_specular * vec3(0.0, 8.0, 8.0) +
                              static_specular * vec3(8.0, 4.5, 0.0);
            out_color = vec4(clamp(diagnostic, 0.0, 1.0), 1.0);
            out_bloom = vec4(0.0);
            return;
        }
        if (rt_debug == 11) {
            out_color = vec4(clamp(dynamic_fringe * 8.0, 0.0, 1.0), 1.0);
            out_bloom = vec4(0.0);
            return;
        }
        if (rt_debug == 14) {
            out_color = vec4(clamp(dynamic_afterglow * 8.0, 0.0, 1.0), 1.0);
            out_bloom = vec4(0.0);
            return;
        }
#ifdef RT_QUAD_SHARING
        float contact = quad_contact;
#else
        float contact = contact_visibility(normal);
#endif
        surface_lighting *= mix(1.0, ao, 0.75);
#ifdef RT_GLOWMAP
        lm = mix(lm, vec3(1.0), glow.a);
        ao = mix(ao, 1.0, glow.a);
        contact = mix(contact, 1.0, glow.a);
        surface_lighting *= 1.0 - glow.a;
#endif
        float scattering_control = rt_light_scattering_control(pc.rt_params.x);
        if (scattering_control > 0.001) {
            fog_scatter = surface_lighting * scattering_control * 0.16;
            if (dlight_intensity(0, normal) >= 160.0 &&
                pc.dlight_origins[0].w > 0.0) {
                vec3 view_ray = normalize(pc.dlight.xyz - v_position);
                vec3 light_ray = normalize(pc.dlight_origins[0].xyz -
                                           v_position);
                float alignment = max(dot(view_ray, light_ray), 0.0);
                float phase = mix(0.25, 1.0, alignment * alignment);
                fog_scatter += dynamic_lighting * phase *
                    scattering_control * 0.30;
            }
        }
#ifndef RT_QUAD_SHARING
        vec4 map_pick0, map_pick1;
        vec4 map_color_shadow;
        float map_visibility;
        map_light_pick(normal, map_pick0, map_pick1, map_color_shadow,
                       map_visibility);
#endif
        vec3 map_specular;
        float map_shading = map_light_shading(shading_normal, normal, lm,
            material_reflect, material_roughness, material_relief,
            map_pick0, map_pick1, map_color_shadow, map_visibility,
            map_specular);
        lm *= ao * map_shading *
              capsules_ambient_visibility(v_position, normal);
        vec3 base_lighting = (lm + pc.scroll.www) * pc.color.rgb;

        // Keep the raster/lightmap result authoritative, then add localized,
        // capped dynamic color spill and ray-shadowed surface-emitter pools.
        // Screen-style headroom protects bright texture detail.
        const vec3 luma_weights = vec3(0.2126, 0.7152, 0.0722);
        vec3 raster_rgb = texel.rgb *
            max(base_lighting + dynamic_lighting + dynamic_fringe, vec3(0.0));
        vec4 controls = rt_controls(pc.rt_params.w);
        // Caustics are light, so the surface's color takes them in.
        // Adding them on top tinted dark texels blue and made textures
        // look grainy.
        vec3 caustics = underwater_caustics(v_position, normal, controls) *
            material_texel.rgb * 3.0;
        float caustics_luma = dot(caustics, luma_weights);
        float caustics_cap = min(max(dot(raster_rgb, luma_weights) * 0.22,
                                     0.015), 0.08);
        caustics *= min(1.0, caustics_cap /
                        max(caustics_luma, 0.000001));
        vec3 caustics_add = caustics *
            max(vec3(1.0) - clamp(raster_rgb, 0.0, 1.0), vec3(0.0));
        float caustics_add_luma = dot(caustics_add, luma_weights);
        if (rt_debug == 10) {
            out_color = vec4(clamp(caustics_add * 8.0, 0.0, 1.0), 1.0);
            out_bloom = vec4(0.0);
            return;
        }
        raster_rgb += caustics_add;
        float caustics_bloom_weight = smoothstep(0.018, 0.065,
                                                  caustics_add_luma);
        vec3 caustics_bloom = caustics_add * caustics_bloom_weight * 0.12;
        float caustics_bloom_luma = dot(caustics_bloom, luma_weights);
        caustics_bloom *= min(1.0, 0.012 /
                              max(caustics_bloom_luma, 0.000001));
        bloom += caustics_bloom;
        float bounce_luma = dot(dynamic_bounce, luma_weights);
        float bounce_cap = min(max(dot(raster_rgb, luma_weights) * 0.30,
                                   0.02), 0.10);
        dynamic_bounce *= min(1.0, bounce_cap /
                              max(bounce_luma, 0.000001));
        vec3 bounce_add = dynamic_bounce *
            max(vec3(1.0) - clamp(raster_rgb, 0.0, 1.0), vec3(0.0));
        float bounce_add_luma = dot(bounce_add, luma_weights);
        if (rt_debug == 9) {
            out_color = vec4(clamp(bounce_add * 8.0, 0.0, 1.0), 1.0);
            out_bloom = vec4(0.0);
            return;
        }
        raster_rgb += bounce_add;
        float bounce_bloom_weight = smoothstep(0.018, 0.065,
                                                bounce_add_luma);
        vec3 bounce_bloom = bounce_add * bounce_bloom_weight * 0.25;
        float bounce_bloom_luma = dot(bounce_bloom, luma_weights);
        bounce_bloom *= min(1.0, 0.025 /
                            max(bounce_bloom_luma, 0.000001));
        bloom += bounce_bloom;
        vec3 ripple_add = dynamic_ripple *
            max(vec3(1.0) - clamp(raster_rgb, 0.0, 1.0), vec3(0.0));
        float ripple_add_luma = dot(ripple_add, luma_weights);
        if (rt_debug == 17) {
            out_color = vec4(clamp(ripple_add * 8.0, 0.0, 1.0), 1.0);
            out_bloom = vec4(0.0);
            return;
        }
        raster_rgb += ripple_add;
        float ripple_bloom_weight = smoothstep(0.012, 0.050,
                                                ripple_add_luma);
        vec3 ripple_bloom = ripple_add * ripple_bloom_weight * 0.30;
        float ripple_bloom_luma = dot(ripple_bloom, luma_weights);
        ripple_bloom *= min(1.0, 0.02 /
                            max(ripple_bloom_luma, 0.000001));
        bloom += ripple_bloom;
        // Treat the lightmap as the broad aperture signal and use baked AO
        // only as restrained secondary modulation.  The old direct AO mask
        // could remove the fill completely and expose coarse bake regions as
        // isolated dark blobs on otherwise flat surfaces.
        float sky_broad_open = mix(0.30, 1.0,
                                   smoothstep(0.04, 0.32, lm_luma));
        float sky_visibility = static_coverage > 0.5 ?
            1.0 - baked_occlusion : ao;
        float sky_visibility_weight = mix(0.65, 1.0,
                                          clamp(sky_visibility, 0.0, 1.0));
        float sky_visibility_edge = fwidth(sky_visibility);
        sky_visibility_weight = mix(sky_visibility_weight, 1.0,
            smoothstep(0.025, 0.16, sky_visibility_edge));
        float sky_openness = sky_broad_open * sky_visibility_weight;
        float sky_orientation = mix(0.22, 1.0,
                                    smoothstep(0.15, 0.85, abs(normal.z)));
        float sky_mask = 1.0;
#ifdef RT_GLOWMAP
        sky_mask = 1.0 - smoothstep(0.12, 0.72, glow.a);
#endif
        vec3 skylight_add = vec3(0.16, 0.27, 0.44) *
            material_skylight(pc.rt_params.z) * sky_openness *
            sky_orientation * sky_mask;
        float skylight_luma = dot(skylight_add, luma_weights);
        skylight_add *= min(1.0, 0.075 / max(skylight_luma, 0.000001));
        skylight_add *= max(vec3(1.0) - clamp(raster_rgb, 0.0, 1.0),
                            vec3(0.0));
        if (rt_debug == 12) {
            out_color = vec4(clamp(skylight_add * 8.0, 0.0, 1.0), 1.0);
            out_bloom = vec4(0.0);
            return;
        }
        raster_rgb += skylight_add;
        vec3 environment_view = normalize(pc.dlight.xyz - v_position);
        float environment_edge = 1.0 -
            max(dot(shading_normal, environment_view), 0.0);
        float environment_edge2 = environment_edge * environment_edge;
        float environment_fresnel = 0.30 + 0.70 *
            (environment_edge2 * environment_edge2 * environment_edge);
        float environment_smoothness = 1.0 - material_roughness;
        float environment_orientation = mix(0.35, 1.0,
            smoothstep(0.10, 0.85, abs(normal.z)));
        vec3 environment_add = vec3(0.18, 0.30, 0.50) * 0.65 *
            material_environment(pc.rt_params.z) * material_reflect *
            mix(0.35, 1.0, environment_smoothness) *
            environment_fresnel * environment_orientation *
            sky_openness * sky_mask;
        environment_add *= material_specular_tint(texel.rgb,
            material_reflect, material_roughness);
        float environment_luma = dot(environment_add, luma_weights);
        environment_add *= min(1.0, 0.08 /
                               max(environment_luma, 0.000001));
        environment_add *= max(vec3(1.0) - clamp(raster_rgb, 0.0, 1.0),
                               vec3(0.0));
        if (rt_debug == 13) {
            out_color = vec4(clamp(environment_add * 8.0, 0.0, 1.0), 1.0);
            out_bloom = vec4(0.0);
            return;
        }
        raster_rgb += environment_add;
        vec3 sun_direction = normalize(vec3(0.45, 0.35, 0.82));
        float sun_facing = smoothstep(0.08, 0.72,
                                      dot(normal, sun_direction));
        float sun_visibility_weight = mix(0.82, 1.0,
                                           clamp(sky_visibility, 0.0, 1.0));
        sun_visibility_weight = mix(sun_visibility_weight, 1.0,
            smoothstep(0.025, 0.16, sky_visibility_edge));
        float sun_openness = sky_broad_open * sky_broad_open *
                             sun_visibility_weight;
        vec3 sunlight_add = texel.rgb * vec3(1.0, 0.70, 0.40) * 0.42 *
            material_sunlight(pc.rt_params.z) * sun_facing *
            sun_openness * sky_mask;
        if (sunlight_add != vec3(0.0))
            sunlight_add *= capsules_direction_visibility(
                v_position + normal * 0.5, sun_direction);
        float sunlight_luma = dot(sunlight_add, luma_weights);
        sunlight_add *= min(1.0, 0.12 /
                            max(sunlight_luma, 0.000001));
        sunlight_add *= max(vec3(1.0) - clamp(raster_rgb, 0.0, 1.0),
                            vec3(0.0));
        if (rt_debug == 15) {
            out_color = vec4(clamp(sunlight_add * 8.0, 0.0, 1.0), 1.0);
            out_bloom = vec4(0.0);
            return;
        }
        raster_rgb += sunlight_add;
        vec3 emissive_halo_add = vec3(0.0);
        vec3 emissive_halo_bloom = vec3(0.0);
#if !defined(RT_ALPHA_TEST)
        float halo_control = material_emissive_halo(pc.rt_params.z);
        float texel_luma = dot(texel.rgb, luma_weights);
        float texel_width = fwidth(texel_luma);
        float halo_mask = smoothstep(0.30, 0.72,
                                     texel_luma + texel_width * 2.0);
        halo_mask *= smoothstep(0.006, 0.10, texel_width);
        halo_mask *= 1.0 - smoothstep(0.80, 1.0, texel_luma);
        vec3 halo_color = texel.rgb;
#ifdef RT_GLOWMAP
        float glow_width = fwidth(glow.a);
        float glow_mask = smoothstep(0.008, 0.12, glow_width);
        glow_mask *= smoothstep(0.02, 0.32,
                                glow.a + glow_width * 2.0);
        glow_mask *= 1.0 - smoothstep(0.70, 0.98, glow.a);
        halo_mask = max(halo_mask, glow_mask);
        halo_color = max(halo_color, glow.rgb);
#endif
        emissive_halo_add = halo_color * halo_mask * halo_control * 0.14;
        float halo_luma = dot(emissive_halo_add, luma_weights);
        emissive_halo_add *= min(1.0, 0.045 /
                                 max(halo_luma, 0.000001));
        emissive_halo_add *= max(
            vec3(1.0) - clamp(raster_rgb, 0.0, 1.0), vec3(0.0));
        emissive_halo_bloom = halo_color * halo_mask * halo_control * 0.10;
        float halo_bloom_luma = dot(emissive_halo_bloom, luma_weights);
        emissive_halo_bloom *= min(1.0, 0.035 /
                                   max(halo_bloom_luma, 0.000001));
#endif
        if (rt_debug == 16) {
            out_color = vec4(clamp(emissive_halo_add * 8.0, 0.0, 1.0),
                             1.0);
            out_bloom = vec4(0.0);
            return;
        }
        raster_rgb += emissive_halo_add;
        bloom += emissive_halo_bloom;
        float reflection_surface_mask = 1.0;
#ifdef RT_GLOWMAP
        float glow_luma = dot(glow.rgb, vec3(0.2126, 0.7152, 0.0722));
        reflection_surface_mask = 1.0 - smoothstep(0.08, 0.35, glow_luma);
#endif
        if (material_reflect > 0.001 &&
            rt_controls(pc.rt_params.w).x > 0.001) {
            float surface_luma = dot(raster_rgb, luma_weights);
            vec3 highlight = (dynamic_specular + static_specular) *
                             reflection_surface_mask;
            highlight *= material_detail_factor(texel.rgb,
                                                material_roughness);
            highlight *= material_specular_tint(texel.rgb, material_reflect,
                                                material_roughness);
            float highlight_luma = dot(highlight, luma_weights);
            float cap = min(max(surface_luma * 0.22, 0.035), 0.14);
            highlight *= min(1.0, cap / max(highlight_luma, 0.000001));
            highlight_luma = dot(highlight, luma_weights);
            raster_rgb += highlight;
            float bloom_weight = smoothstep(0.01, 0.04, highlight_luma);
            bloom += highlight * bloom_weight * 0.35;
        }
        // highlights of the map lights (vk_rt_map_lights)
        vec3 map_highlight = map_specular *
            material_specular_tint(texel.rgb, material_reflect,
                                   material_roughness);
        raster_rgb += map_highlight;
        bloom += map_highlight * smoothstep(0.03, 0.10,
            dot(map_highlight, luma_weights)) * 0.25;
        float raster_luma = dot(raster_rgb, luma_weights);
        vec3 emissive_pool = max(texel.rgb * surface_lighting, vec3(0.0));
        float pool_luma = dot(emissive_pool, luma_weights);
        vec3 emissive_add = vec3(0.0);
        if (pool_luma > 0.004) {
            float pool_scale = 1.35 *
                smoothstep(0.004, 0.025, pool_luma);
            emissive_pool *= pool_scale;
            pool_luma *= pool_scale;
            float pool_limit = min(max(raster_luma * 0.45, 0.025), 0.12);
            if (pool_luma > pool_limit)
                emissive_pool *= pool_limit / pool_luma;
            emissive_add = emissive_pool *
                max(vec3(1.0) - raster_rgb, vec3(0.0));
        }
        out_color = texel;
        out_color.a *= v_color.a;
        // Over everything lit here but the light of shots, explosions and
        // the like, which is not the light from above that the shadows
        // stand for, so flashes still light up corners. The effects added
        // above fill the headroom that darker lighting leaves, so darkening
        // the lightmap alone took most of the shadow back.
        vec3 lit = max(raster_rgb + emissive_add, vec3(0.0));
        vec3 dynamic_rgb = min(texel.rgb *
            max(dynamic_lighting + dynamic_fringe, vec3(0.0)) +
            bounce_add + ripple_add, lit);
        out_color.rgb = (lit - dynamic_rgb) * contact + dynamic_rgb;
        if (pc.intensity < 0.0) {
            out_color.rgb *= (out_color.r + out_color.g + out_color.b) / 3.0;
            out_color.rgb *= v_color.a;
        } else {
            out_color.rgb *= pc.intensity;
        }
#ifdef RT_GLOWMAP
        bloom += texel.rgb * glow.a * pc.intensity;
#endif
        float dynamic_luma = dot(dynamic_lighting,
                                 vec3(0.2126, 0.7152, 0.0722));
        float dynamic_bloom = smoothstep(0.22, 0.55, dynamic_luma) * 0.18;
        float emissive_add_luma = dot(emissive_add, luma_weights);
        vec3 static_bloom = vec3(0.0);
        if (emissive_add_luma > 0.008) {
            float surface_bloom = smoothstep(0.008, 0.04,
                                             emissive_add_luma);
            static_bloom = emissive_add * surface_bloom * 0.75;
            float static_bloom_luma = dot(static_bloom, luma_weights);
            if (static_bloom_luma > 0.06)
                static_bloom *= 0.06 / static_bloom_luma;
        }
        bloom += (static_bloom +
                  texel.rgb * dynamic_lighting * dynamic_bloom) *
                 max(pc.intensity, 0.0);
    }

    bloom += static_lamp_bloom(material_texel.rgb, out_color.rgb);
    float fog_amount = 0.0;
    if (pc.fog.a < 0.0) {
        fog_amount = -pc.fog.a;
        out_color.rgb = mix(out_color.rgb, pc.fog.rgb, -pc.fog.a);
        bloom *= 1.0 + pc.fog.a;
    } else if (pc.fog.a > 0.0) {
        float turbulence = fog_turbulence_scale(pc.rt_params.x, v_position,
                                                pc.dlight.w);
        float d = pc.fog.a * turbulence *
            gl_FragCoord.z / gl_FragCoord.w;
        float fog = 1.0 - exp(-(d * d));
        fog_amount = fog;
        out_color.rgb = mix(out_color.rgb, pc.fog.rgb, fog);
        bloom *= 1.0 - fog;
    }
    if (fog_amount > 0.0) {
        const vec3 scatter_luma_weights = vec3(0.2126, 0.7152, 0.0722);
        vec3 scatter_add = fog_scatter * fog_amount;
        float scatter_luma = dot(scatter_add, scatter_luma_weights);
        scatter_add *= min(1.0, 0.06 / max(scatter_luma, 0.000001));
        out_color.rgb += scatter_add;
        vec3 scatter_bloom = scatter_add *
            smoothstep(0.008, 0.04, scatter_luma) * 0.35;
        float scatter_bloom_luma = dot(scatter_bloom,
                                       scatter_luma_weights);
        scatter_bloom *= min(1.0, 0.018 /
                             max(scatter_bloom_luma, 0.000001));
        bloom += scatter_bloom;
    }
    out_bloom = vec4(bloom,
        v_mode < 4.0 ? material_output(pc.rt_params.z) : 0.0);
}
