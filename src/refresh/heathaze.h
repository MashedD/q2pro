// heathaze.h -- heat haze sources shared by the OpenGL and Vulkan renderers

#pragma once

#define HAZE_MAX_SOURCES    16

typedef enum {
    HAZE_PLUME,     // rising from lava: taller than wide, stronger at the top
    HAZE_ROUND,     // around a rocket's exhaust or an explosion
} haze_kind_t;

// A source as the post-processing shaders see it: where it is on the 3D
// view, in coordinates from 0 to 1 with the origin at the top left, and how
// far its shimmer reaches in those coordinates.
typedef struct {
    float       center[2];
    float       radius[2];
    float       strength;   // 0 to 1, already scaled by gl_heathaze
    // Where the hot air starts, as a distance along the view direction:
    // what is drawn nearer than this stands in front of it and is not
    // distorted.
    float       front;
    float       seed;       // so neighbouring sources don't move together
    haze_kind_t kind;
} haze_source_t;

extern cvar_t *gl_heathaze;

void R_InitHeatHaze(void);
int R_GatherHeatHaze(const refdef_t *fd, const bsp_t *bsp,
                     haze_source_t *sources, int max_sources);
