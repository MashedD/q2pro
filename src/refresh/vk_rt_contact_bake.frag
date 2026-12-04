#version 460
#extension GL_EXT_ray_query : require

// Contact shadows (gl_contact_shadows) of the world, baked once per map
// into an atlas laid out as the lightmap atlas but four times as fine, 4
// units to a texel. The world does not move and the rays go in fixed
// directions, so what vk_world_pixel_rt.frag traced for every pixel of
// every frame is the same each time: here it is traced once for each
// texel. The faces of doors, platforms and other moving models are not
// baked, and keep tracing their own.
//
// The result is the part of the rays blocked, 0 to 1, stored as 1 to 255
// so that 0 marks texels no face covers.

layout(push_constant) uniform Push {
    uvec4 params;   // rays, reach in units, atlas width, unused
} pc;

layout(set = 0, binding = 0) uniform accelerationStructureEXT scene;

layout(location = 0) in vec3 v_position;
layout(location = 1) in vec3 v_normal;
layout(location = 2) flat in uvec2 v_rt_data;
layout(location = 0) out vec4 out_contact;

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

// the same as dynamic_ray_bias() in vk_world_pixel_rt.frag
float ray_bias(vec3 position)
{
    float magnitude = max(abs(position.x),
        max(abs(position.y), abs(position.z)));
    return clamp(0.25 + magnitude * 0.00005, 0.25, 0.75);
}

// the same as contact_occlusion() in vk_world_pixel_rt.frag
void main()
{
    vec3 normal = normalize(v_normal);
    float reach = float(max(pc.params.y, 1u));
    int rays = pc.params.x < 6u ? 4 : 8;
    vec3 origin = v_position + normal * ray_bias(v_position);
    float occlusion = 0.0;
    for (int k = 0; k < rays; k++) {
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
        // a low lip, such as the edge of a ramp, darkens only a little:
        // the same ray from 6 units higher passes over it
        if (hit < 8.0) {
            float over = trace_closest_hit_distance(origin + normal * 6.0,
                                                    direction, reach);
            if (over < 0.0 || over > hit + 24.0)
                blocked *= 0.25;
        }
        occlusion += blocked;
    }
    occlusion /= float(rays);
    out_contact = vec4((1.0 + round(clamp(occlusion, 0.0, 1.0) * 254.0)) /
                       255.0, 0.0, 0.0, 1.0);
}
