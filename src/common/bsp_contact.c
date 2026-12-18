// Contact shadows (gl_contact_shadows) baked into the lightmap of the world.
//
// Light falling from above is partly blocked under ledges, in corners and
// where walls meet the floor. From the point of every luxel the same rays
// go up and to the sides as in vk_rt_contact_bake.frag, traced through the
// map with CM_BoxTrace, and the part of them blocked darkens the luxel. The
// world and the rays do not move, so this is done once for each map, and
// the shadows stay where they are whichever way the camera turns: found in
// the depth buffer of the view, they came and went with it.
//
// The lightmap itself is left alone. Renderers add brightness to it
// (gl_brightness) after it is read, which in dark rooms is most of the
// light, so the shadows darken the light that comes out of that instead:
// BSP_ContactShade() gives how much for each luxel.
//
// Doors, platforms and other moving models are not baked: what is in their
// way changes when they move, and they leave the world's luxels alone.

#include "shared/shared.h"
#include "common/bsp.h"
#include "common/cmodel.h"
#include "common/common.h"
#include "common/zone.h"
#include "system/system.h"

#if USE_REF

#define CONTACT_RAYS    8
#define CONTACT_REACH   56.0f

// how far above the face rays start, past the epsilon of the traces
#define CONTACT_BIAS    1.0f

// The point of luxel (s, t): it has those lightmap coordinates and lies in
// the plane of the face. Each of the three is a plane, and where they meet
// is found from the cross products of their normals. False for a face
// whose lightmap axes do not span it.
typedef struct {
    vec3_t  cross[3];
    float   det;
} luxel_solver_t;

static bool init_luxel_solver(luxel_solver_t *solver, const mface_t *face)
{
    const float *r0 = face->lm_axis[0];
    const float *r1 = face->lm_axis[1];
    const float *r2 = face->plane->normal;

    CrossProduct(r1, r2, solver->cross[0]);
    CrossProduct(r2, r0, solver->cross[1]);
    CrossProduct(r0, r1, solver->cross[2]);
    solver->det = DotProduct(r0, solver->cross[0]);
    return fabsf(solver->det) > 1e-6f;
}

static void luxel_point(const luxel_solver_t *solver, const mface_t *face,
                        float s, float t, vec3_t point)
{
    float b0 = (s - face->lm_offset[0]) / solver->det;
    float b1 = (t - face->lm_offset[1]) / solver->det;
    float b2 = face->plane->dist / solver->det;

    VectorScale(solver->cross[0], b0, point);
    VectorMA(point, b1, solver->cross[1], point);
    VectorMA(point, b2, solver->cross[2], point);
}

static bool point_in_solid(const bsp_t *bsp, const vec3_t point)
{
    return CM_PointContents(point, bsp->nodes, bsp->extended) & MASK_SOLID;
}

// How far a ray goes before it hits the world, or -1 if it reaches its end.
// Light comes from the sky, so its brushes, which nobody sees as solid, do
// not block it.
static float trace_hit_distance(const bsp_t *bsp, const vec3_t start,
                                const vec3_t dir)
{
    trace_t trace;
    vec3_t end;

    VectorMA(start, CONTACT_REACH, dir, end);
    CM_BoxTrace(&trace, start, end, vec3_origin, vec3_origin,
                bsp->nodes, MASK_SOLID, bsp->extended);
    if (trace.fraction >= 1.0f ||
        (trace.surface && trace.surface->flags & SURF_SKY))
        return -1.0f;
    return trace.fraction * CONTACT_REACH;
}

// the part of the rays from origin blocked, 0 to 1, as contact_occlusion()
// in vk_world_pixel_rt.frag finds it
static float contact_occlusion(const bsp_t *bsp, const vec3_t origin,
                               const vec3_t normal)
{
    float occlusion = 0.0f;

    for (int k = 0; k < CONTACT_RAYS; k++) {
        float angle = (k + 0.5f) * 2 * M_PIf / CONTACT_RAYS;
        vec3_t dir = { cosf(angle), sinf(angle), 1.0f };
        VectorNormalize(dir);

        // the surface itself hides the rays below it, and those that only
        // just leave it fade in rather than switch on at an edge
        float x = Q_clipf(DotProduct(normal, dir) / 0.35f, 0.0f, 1.0f);
        float weight = x * x * (3.0f - 2.0f * x);
        if (weight <= 0.0f)
            continue;

        float hit = trace_hit_distance(bsp, origin, dir);
        if (hit < 0.0f)
            continue;

        float d = hit / CONTACT_REACH;
        float blocked = (1.0f - d * d) * weight;

        // a low lip, such as the edge of a ramp, darkens only a little:
        // the same ray from 6 units higher passes over it
        if (hit < 8.0f) {
            vec3_t over_origin;
            VectorMA(origin, 6.0f, normal, over_origin);
            float over = point_in_solid(bsp, over_origin) ? 0.0f :
                trace_hit_distance(bsp, over_origin, dir);
            if (over < 0.0f || over > hit + 24.0f)
                blocked *= 0.25f;
        }

        occlusion += blocked;
    }

    return Q_clipf(occlusion / CONTACT_RAYS, 0.0f, 1.0f);
}

// Luxels at the edge of a face can lie up to a luxel past it: the
// lightmap covers the face in whole luxels. Past the edge where a wall
// stands on the floor they are inside the wall. They are moved back onto
// the face, just inside its edge, where the shadow is darkest. Moving them
// towards the middle of the face instead took them tens of units from the
// wall on large faces, and the shadow along the wall was lost.
static void clamp_to_face(const bsp_t *bsp, const mface_t *face,
                          const vec3_t normal, const vec3_t center,
                          vec3_t point)
{
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < face->numsurfedges; i++) {
            const msurfedge_t *e0 = face->firstsurfedge + i;
            const msurfedge_t *e1 = face->firstsurfedge +
                (i + 1) % face->numsurfedges;
            const float *v0 = bsp->vertices[bsp->edges[e0->edge].v[e0->vert]].point;
            const float *v1 = bsp->vertices[bsp->edges[e1->edge].v[e1->vert]].point;
            vec3_t edge, inward, rel;

            VectorSubtract(v1, v0, edge);
            CrossProduct(normal, edge, inward);
            if (VectorNormalize(inward) < 0.001f)
                continue;
            VectorSubtract(center, v0, rel);
            if (DotProduct(rel, inward) < 0)
                VectorNegate(inward, inward);

            VectorSubtract(point, v0, rel);
            float dist = DotProduct(rel, inward);
            if (dist < 0.5f)
                VectorMA(point, 0.5f - dist, inward, point);
        }
    }
}

// Where the rays of a luxel start, just above the face. Should that still
// be inside something, such as a thin trim on the edge, it moves towards
// the middle of the face in small steps until it is out.
static bool luxel_origin(const bsp_t *bsp, const vec3_t point,
                         const vec3_t center, const vec3_t normal,
                         vec3_t origin)
{
    vec3_t dir;
    float len;

    VectorSubtract(center, point, dir);
    len = VectorNormalize(dir);
    for (float f = 0; ; f += 2.0f) {
        vec3_t p;
        VectorMA(point, min(f, len), dir, p);
        VectorMA(p, CONTACT_BIAS, normal, origin);
        if (!point_in_solid(bsp, origin))
            return true;
        if (f >= len || f >= 32.0f)
            return false;
    }
}

static void bake_face(const bsp_t *bsp, const mface_t *face, byte *dst)
{
    luxel_solver_t solver;
    vec3_t normal, center;
    int w = face->lm_width;
    int h = face->lm_height;

    if (!init_luxel_solver(&solver, face))
        return;

    VectorCopy(face->plane->normal, normal);
    if (face->drawflags & DSURF_PLANEBACK)
        VectorNegate(normal, normal);

    VectorClear(center);
    for (int i = 0; i < face->numsurfedges; i++) {
        const msurfedge_t *surfedge = face->firstsurfedge + i;
        const medge_t *edge = bsp->edges + surfedge->edge;
        VectorAdd(center, bsp->vertices[edge->v[surfedge->vert]].point, center);
    }
    VectorScale(center, 1.0f / face->numsurfedges, center);

    for (int t = 0; t < h; t++) {
        for (int s = 0; s < w; s++) {
            vec3_t point, origin;
            byte value = 1;

            luxel_point(&solver, face, s, t, point);
            clamp_to_face(bsp, face, normal, center, point);
            if (luxel_origin(bsp, point, center, normal, origin))
                value = 1 + Q_rint(contact_occlusion(bsp, origin, normal) * 254);

            *dst++ = value;
        }
    }
}

// Number of luxels of a face to bake, or 0 for none. The sky has no light
// of its own to darken.
static size_t num_contact_luxels(const bsp_t *bsp, const mface_t *face)
{
    int w = face->lm_width;
    int h = face->lm_height;

    if (!face->lightmap || !face->numstyles || !face->plane ||
        w < 1 || h < 1 || face->numsurfedges < 3)
        return 0;
    if (face->texinfo->c.flags & SURF_SKY || face->lightmap < bsp->lightmap)
        return 0;

    size_t offset = face->lightmap - bsp->lightmap;
    size_t size = (size_t)w * h;
    if (offset + size * 3 * face->numstyles > bsp->numlightmapbytes)
        return 0;
    return size;
}

static void bake_contact(bsp_t *bsp)
{
#if USE_DEBUG
    unsigned start = Sys_Milliseconds();
#endif

    // the faces of doors, platforms and other models that can move; model
    // 0, the world, need not list its own
    byte *moving = Z_Mallocz(bsp->numfaces);
    for (int i = 1; i < bsp->nummodels; i++) {
        const mmodel_t *model = &bsp->models[i];
        memset(moving + (model->firstface - bsp->faces), 1, model->numfaces);
    }

    // Every face has its own place. Where its light is in the lightmap
    // would not do: faces may share that, and all of the sky is at the
    // start of it, over the light of other faces. The luxel at 0 belongs to
    // the faces that are not baked.
    size_t total = 1;
    bsp->contact_offsets = Z_Mallocz(bsp->numfaces *
                                     sizeof(bsp->contact_offsets[0]));
    for (int i = 0; i < bsp->numfaces; i++) {
        size_t size = moving[i] ? 0 : num_contact_luxels(bsp, &bsp->faces[i]);
        if (size) {
            bsp->contact_offsets[i] = total;
            total += size;
        }
    }
    Z_Free(moving);

    // 0 for luxels that keep their light
    bsp->contact = Z_Mallocz(total);
    for (int i = 0; i < bsp->numfaces; i++) {
        if (bsp->contact_offsets[i])
            bake_face(bsp, &bsp->faces[i],
                      bsp->contact + bsp->contact_offsets[i]);
    }

#if USE_DEBUG
    Com_DPrintf("%s: contact shadows baked in %u ms\n", bsp->name,
                Sys_Milliseconds() - start);
#endif
}

/*
BSP_SetContactShadows

Sets how dark the contact shadows of the world are, from 0 for none to 1.
They are baked the first time they are needed. Returns true if the shade
of any luxel changed, and the renderer then has to build its lightmaps
again. The lightmap has to have its axes and extents set up, which
renderers do when they load the world.
*/
bool BSP_SetContactShadows(bsp_t *bsp, float strength)
{
    if (!bsp || !bsp->lightmap || !bsp->numlightmapbytes ||
        !bsp->faces || !bsp->nodes)
        return false;

    strength = Q_clipf(strength, 0.0f, 1.0f);
    if (strength == bsp->contact_strength)
        return false;

    if (strength > 0 && !bsp->contact)
        bake_contact(bsp);

    // the same darkening as contact_from_occlusion() in
    // vk_world_pixel_rt.frag, in 1/255 of the light
    bsp->contact_shade[0] = 255;
    for (int i = 1; i < 256; i++) {
        float occlusion = (i - 1) / 254.0f;
        float shade = 1.0f - Q_clipf(occlusion * strength * 2.25f, 0.0f, 0.85f);
        bsp->contact_shade[i] = Q_rint(shade * 255);
    }

    bsp->contact_strength = strength;
    return true;
}

/*
BSP_ContactShade

How much of the light to keep at luxel (s, t) of a face, from 0 to 255.
*/
byte BSP_ContactShade(const bsp_t *bsp, const mface_t *face, int s, int t)
{
    if (!bsp->contact || bsp->contact_strength <= 0)
        return 255;

    size_t offset = bsp->contact_offsets[face - bsp->faces];
    if (!offset)
        return 255;
    return bsp->contact_shade[bsp->contact[offset +
                                           (size_t)t * face->lm_width + s]];
}

void BSP_FreeContactShadows(bsp_t *bsp)
{
    Z_Freep(&bsp->contact);
    Z_Freep(&bsp->contact_offsets);
}

#endif // USE_REF
