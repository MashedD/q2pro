// heathaze.c -- heat haze sources shared by the OpenGL and Vulkan renderers.
//
// With gl_heathaze, air shimmers above lava, behind flying rockets and
// around fresh explosions. Both renderers already draw the 3D view into a
// texture for bloom; after it is put on screen, each source here gets a
// small rectangle in which the view is drawn again through a moving
// distortion. The renderers own the drawing; this file finds the sources.
//
// Lava has no position of its own to project, so when a map loads its
// upward-facing lava surfaces are covered with anchor points on a grid.
// Each frame the nearest anchors in front of the viewer, with nothing
// lightmapped between them and the eye, become sources, along with rockets
// (RF_HEAT_HAZE, set by the client) and explosions (RF_EXPLOSION).

#include "gl.h"
#include "heathaze.h"

#define HAZE_GRID           64.0f   // spacing of anchors over lava
#define HAZE_MAX_ANCHORS    1024
#define HAZE_LAVA_RADIUS    40.0f
#define HAZE_LAVA_RISE      30.0f   // how far above the lava the plume centers
#define HAZE_RANGE          1024.0f

cvar_t *gl_heathaze;

static struct {
    char        name[MAX_QPATH];
    unsigned    checksum;
    vec3_t      *anchors;
    int         num_anchors;
} haze;

void R_InitHeatHaze(void)
{
    gl_heathaze = Cvar_Get("gl_heathaze", "0", CVAR_ARCHIVE);
}

static bool haze_face_is_lava(const mface_t *face)
{
    return face->texinfo && (face->texinfo->c.flags & SURF_WARP) &&
        Q_strcasestr(face->texinfo->name, "lava");
}

static void haze_add_face_anchors(const bsp_t *bsp, const mface_t *face)
{
    vec3_t normal, mins, maxs;

    float dist = face->plane->dist;
    VectorCopy(face->plane->normal, normal);
    if (face->drawflags & DSURF_PLANEBACK) {
        VectorNegate(normal, normal);
        dist = -dist;
    }
    if (normal[2] < 0.7f || face->numsurfedges < 3)
        return;

    ClearBounds(mins, maxs);
    for (int i = 0; i < face->numsurfedges; i++) {
        const msurfedge_t *surfedge = &face->firstsurfedge[i];
        const medge_t *edge = &bsp->edges[surfedge->edge];
        AddPointToBounds(bsp->vertices[edge->v[surfedge->vert]].point,
                         mins, maxs);
    }

    // Grid points inside the polygon, on the plane. A face smaller than the
    // grid still gets one anchor, in its middle.
    float x0 = ceilf(mins[0] / HAZE_GRID) * HAZE_GRID;
    float y0 = ceilf(mins[1] / HAZE_GRID) * HAZE_GRID;
    int added = 0;
    for (float x = x0; x <= maxs[0]; x += HAZE_GRID) {
        for (float y = y0; y <= maxs[1]; y += HAZE_GRID) {
            if (haze.num_anchors >= HAZE_MAX_ANCHORS)
                return;

            vec3_t p = { x, y, 0 };
            bool inside = true;
            for (int i = 0; i < face->numsurfedges && inside; i++) {
                const msurfedge_t *se = &face->firstsurfedge[i];
                const medge_t *e = &bsp->edges[se->edge];
                const float *a = bsp->vertices[e->v[se->vert]].point;
                const float *b = bsp->vertices[e->v[se->vert ^ 1]].point;
                // edges wind clockwise seen from the front; only x and y
                // matter, since the face is close to horizontal
                float cross = (b[0] - a[0]) * (p[1] - a[1]) -
                              (b[1] - a[1]) * (p[0] - a[0]);
                if (cross * normal[2] > 0.0f)
                    inside = false;
            }
            if (!inside)
                continue;

            // height on the plane
            p[2] = (dist - normal[0] * x - normal[1] * y) / normal[2];

            // grid points on an edge are inside both faces that share it
            bool duplicate = false;
            for (int i = 0; i < haze.num_anchors && !duplicate; i++)
                duplicate = DistanceSquared(p, haze.anchors[i]) < 32.0f * 32.0f;
            if (duplicate) {
                added++;
                continue;
            }
            VectorCopy(p, haze.anchors[haze.num_anchors]);
            haze.num_anchors++;
            added++;
        }
    }

    if (!added && haze.num_anchors < HAZE_MAX_ANCHORS) {
        vec3_t center;
        VectorAvg(mins, maxs, center);
        for (int i = 0; i < haze.num_anchors; i++)
            if (DistanceSquared(center, haze.anchors[i]) < 32.0f * 32.0f)
                return;
        VectorCopy(center, haze.anchors[haze.num_anchors]);
        haze.num_anchors++;
    }
}

static void haze_build_anchors(const bsp_t *bsp)
{
    Z_Freep(&haze.anchors);
    haze.num_anchors = 0;
    Q_strlcpy(haze.name, bsp->name, sizeof(haze.name));
    haze.checksum = bsp->checksum;

    if (!bsp->nummodels)
        return;

    // The world model has no face list of its own here, so go through all
    // faces and leave out those of doors, platforms and other inline models.
    haze.anchors = Z_Malloc(sizeof(haze.anchors[0]) * HAZE_MAX_ANCHORS);
    for (int i = 0; i < bsp->numfaces; i++) {
        const mface_t *face = &bsp->faces[i];
        if (!haze_face_is_lava(face))
            continue;
        bool inline_face = false;
        for (int j = 1; j < bsp->nummodels && !inline_face; j++) {
            const mmodel_t *model = &bsp->models[j];
            inline_face = face >= model->firstface &&
                face < model->firstface + model->numfaces;
        }
        if (!inline_face)
            haze_add_face_anchors(bsp, face);
    }
    Com_DPrintf("Heat haze: %d lava anchors\n", haze.num_anchors);
}

typedef struct {
    vec3_t  right, up, forward;
    float   tan_x, tan_y;
} haze_view_t;

// Projects a sphere at origin onto the view. Returns false when it is
// behind the viewer or entirely off screen.
static bool haze_project(const refdef_t *fd, const haze_view_t *view,
                         const vec3_t origin, float radius,
                         haze_source_t *source)
{
    vec3_t delta;
    VectorSubtract(origin, fd->vieworg, delta);
    float depth = DotProduct(delta, view->forward);
    if (depth < 8.0f)
        return false;

    float x = DotProduct(delta, view->right) / (depth * view->tan_x);
    float y = DotProduct(delta, view->up) / (depth * view->tan_y);
    source->center[0] = 0.5f + 0.5f * x;
    source->center[1] = 0.5f - 0.5f * y;
    source->radius[0] = 0.5f * radius / (depth * view->tan_x);
    source->radius[1] = 0.5f * radius / (depth * view->tan_y);
    source->front = max(depth - radius, 0.0f);

    // Right in front of the viewer a source would fill the screen and swim
    // the whole view: keep it to a part of the screen and fade it out.
    float limit = 0.12f / max(source->radius[0], 0.001f);
    if (limit < 1.0f) {
        source->radius[0] *= limit;
        source->radius[1] *= limit;
    }
    source->strength *= Q_clipf((depth - 32.0f) / 96.0f, 0.0f, 1.0f);

    for (int i = 0; i < 2; i++) {
        // the shaders draw plumes taller than the radius; leave room
        float reach = source->radius[i] * 2.0f;
        if (source->center[i] + reach < 0.0f ||
            source->center[i] - reach > 1.0f)
            return false;
    }
    // Very small on screen: the shimmer would be under a pixel.
    return source->radius[0] * fd->width >= 2.0f;
}

static bool haze_visible(const bsp_t *bsp, const vec3_t from, const vec3_t to)
{
    lightpoint_t point;
    BSP_LightPoint(&point, from, to, bsp->nodes, SURF_NOLM_MASK_DEFAULT);
    return point.fraction > 0.98f;
}

static int haze_insert(haze_source_t *sources, float *distances, int count,
                       int max_sources, const haze_source_t *source,
                       float distance)
{
    int index = count;
    if (count == max_sources) {
        index = 0;
        for (int i = 1; i < count; i++)
            if (distances[i] > distances[index])
                index = i;
        if (distances[index] <= distance)
            return count;
    } else {
        count++;
    }
    sources[index] = *source;
    distances[index] = distance;
    return count;
}

int R_GatherHeatHaze(const refdef_t *fd, const bsp_t *bsp,
                     haze_source_t *sources, int max_sources)
{
    float distances[HAZE_MAX_SOURCES];
    haze_view_t view;
    int count = 0;

    max_sources = min(max_sources, HAZE_MAX_SOURCES);
    if (!gl_heathaze || gl_heathaze->value <= 0.0f || max_sources <= 0 ||
        !fd || (fd->rdflags & (RDF_NOWORLDMODEL | RDF_UNDERWATER)))
        return 0;

    float scale = Cvar_ClampValue(gl_heathaze, 0.0f, 1.0f);
    
    AngleVectors(fd->viewangles, view.forward, view.right, view.up);
    view.tan_x = tanf(DEG2RAD(fd->fov_x) * 0.5f);
    view.tan_y = tanf(DEG2RAD(fd->fov_y) * 0.5f);

    if (bsp && bsp->nodes) {
        if (bsp->checksum != haze.checksum || strcmp(bsp->name, haze.name))
            haze_build_anchors(bsp);

        for (int i = 0; i < haze.num_anchors; i++) {
            vec3_t center;
            VectorCopy(haze.anchors[i], center);
            center[2] += HAZE_LAVA_RISE;

            float distance = Distance(center, fd->vieworg);
            if (distance > HAZE_RANGE)
                continue;
            if (count == max_sources) {
                float farthest = 0.0f;
                for (int j = 0; j < count; j++)
                    farthest = max(farthest, distances[j]);
                if (distance >= farthest)
                    continue;
            }

            haze_source_t source = {
                .kind = HAZE_PLUME,
                .seed = (float)(i * 37 % 101) * 0.173f,
                .strength = scale *
                    (1.0f - Q_clipf((distance - 512.0f) / 512.0f, 0.0f, 1.0f)),
            };
            if (!haze_project(fd, &view, center, HAZE_LAVA_RADIUS, &source))
                continue;
            if (!haze_visible(bsp, fd->vieworg, center))
                continue;
            count = haze_insert(sources, distances, count, max_sources,
                                &source, distance);
        }
    }

    // Rockets and explosions are closer and brief, so they go ahead of lava:
    // they replace the farthest anchors rather than compete by distance.
    for (int i = 0; i < fd->num_entities && fd->entities; i++) {
        const entity_t *ent = &fd->entities[i];
        haze_source_t source = { .kind = HAZE_ROUND, .seed = (float)i * 1.37f };
        vec3_t center;
        float radius;

        if (ent->flags & RF_HEAT_HAZE) {
            // behind the rocket, where its exhaust is
            vec3_t forward;
            AngleVectors(ent->angles, forward, NULL, NULL);
            VectorMA(ent->origin, -26.0f, forward, center);
            radius = 16.0f;
            source.strength = scale;
        } else if (ent->flags & RF_EXPLOSION) {
            VectorCopy(ent->origin, center);
            float alpha = (ent->flags & RF_TRANSLUCENT) ? ent->alpha : 1.0f;
            radius = 56.0f;
            source.strength = scale * Q_clipf(alpha, 0.0f, 1.0f);
        } else {
            continue;
        }
        float distance = Distance(center, fd->vieworg);
        if (distance > HAZE_RANGE)
            continue;
        if (!haze_project(fd, &view, center, radius, &source))
            continue;
        if (source.strength <= 0.01f)
            continue;
        count = haze_insert(sources, distances, count, max_sources,
                            &source, distance * 0.25f);
    }

    return count;
}
