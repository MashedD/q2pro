/*
Copyright (C) 1997-2001 Id Software, Inc.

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

#pragma once

#include "common/cvar.h"
#include "common/error.h"

#define MAX_DLIGHTS     64
#define MAX_ENTITIES    2048
#define MAX_PARTICLES   8192
#define MAX_STREAKS     8192
#define MAX_LIGHTSTYLES 256

#define POWERSUIT_SCALE     4.0f
#define WEAPONSHELL_SCALE   0.5f

#define RF_TRACKER          BIT_ULL(32)
#define RF_NOBLOOM          BIT_ULL(33)
#define RF_NOSHELLSCALE     BIT_ULL(34)
#define RF_BLOOM_ONLY       BIT_ULL(35)
#define RF_SKINTINT         BIT_ULL(36)
#define SKINTINT_BRIGHTNESS 1.25f
#define RF_BEAM_ADDITIVE    BIT_ULL(37)
#define RF_EXPLOSION          BIT_ULL(38)
#define RF_EFFECT_ONLY        BIT_ULL(39)
#define RF_RT_IMPACT          BIT_ULL(40)
#define RF_RT_SPLASH_RIPPLE   BIT_ULL(41)
#define RF_RT_TELEPORT        BIT_ULL(42)
#define RF_RT_ITEM_RESPAWN    BIT_ULL(43)
#define RF_RT_ELECTRIC        BIT_ULL(44)
#define RF_RT_LANDING_DUST    BIT_ULL(45)
#define RF_RT_WATER_WAKE      BIT_ULL(46)
#define RF_RT_ENERGY_COLLAPSE BIT_ULL(47)
#define RF_RT_RAIL_IONIZATION BIT_ULL(48)
#define RF_HEAT_HAZE          BIT_ULL(49)   // rocket exhaust, for gl_heathaze
#define RF_RT_RAIL_LIGHT      BIT_ULL(50)   // origin to oldorigin

typedef enum {
    RT_TELEPORT_STANDARD,
    RT_TELEPORT_DBALL,
    RT_TELEPORT_BOSS,
} rt_teleport_type_t;

typedef enum {
    RT_LANDING_SHORT,
    RT_LANDING_NORMAL,
    RT_LANDING_FAR,
    RT_LANDING_SEVERITY_MASK = 3,
    RT_LANDING_LOCAL = 4,
} rt_landing_type_t;

typedef enum {
    RT_ENERGY_BFG_CORE,
    RT_ENERGY_BFG_SECONDARY,
    RT_ENERGY_TRACKER,
} rt_energy_collapse_type_t;

#define RF_SHELL_MASK       (RF_SHELL_RED | RF_SHELL_GREEN | RF_SHELL_BLUE | \
                             RF_SHELL_DOUBLE | RF_SHELL_HALF_DAM | RF_SHELL_LITE_GREEN)

#define DLIGHT_CUTOFF       64

typedef struct entity_s {
    qhandle_t           model;          // opaque type outside refresh
    vec3_t              angles;

    /*
    ** most recent data
    */
    vec3_t              origin;     // also used as RF_BEAM's "from"
    unsigned            frame;      // also used as RF_BEAM's diameter

    /*
    ** previous data for lerping
    */
    vec3_t              oldorigin;  // also used as RF_BEAM's "to"
    unsigned            oldframe;

    /*
    ** misc
    */
    float   backlerp;               // 0.0 = current, 1.0 = old
    int     skinnum;                // also used as RF_BEAM's palette index,
                                    // -1 => use rgba

    float   alpha;                  // ignore if RF_TRANSLUCENT isn't set
    color_t rgba;
    // RF_SKINTINT: with skin_tint_gamma > 0, each skin texel becomes
    // skin_tint_dark + skin_tint * luminance^skin_tint_gamma before lighting;
    // with 0, skin_tint multiplies the luminance of the lit color. On a shell
    // entity, skin_tint is the shell color instead.
    vec3_t  skin_tint;
    vec3_t  skin_tint_dark;
    float   skin_tint_gamma;

    uint64_t    flags;

    qhandle_t   skin;           // NULL for inline skin
    float       scale;

    struct entity_s *next;
} entity_t;

typedef struct {
    vec3_t  origin;
    vec3_t  transformed;
    vec3_t  color;
    float   intensity;
} dlight_t;

typedef struct {
    vec3_t  origin;
    int     color;              // -1 => use rgba
    float   scale;
    float   alpha;
    color_t rgba;
} particle_t;

// A thin, soft line drawn with the particle texture stretched along it,
// such as a falling raindrop.
typedef struct {
    vec3_t  start, end;
    float   width;              // half width, in units
    color_t rgba;
    bool    additive;           // glows: blended additively, whatever gl_partstyle
} r_streak_t;

typedef struct {
    float   white;              // highest of RGB
} lightstyle_t;

typedef struct {
    int         x, y, width, height;// in virtual screen coordinates
    float       fov_x, fov_y;
    vec3_t      vieworg;
    vec3_t      viewangles;
    vec4_t      screen_blend;       // rgba 0-1 full screen blend
    vec4_t      damage_blend;       // rgba 0-1 damage blend
    player_fog_t        fog;
    player_heightfog_t  heightfog;
    float       frametime;          // seconds since last video frame
    float       time;               // time is used to auto animate
    int         rdflags;            // RDF_UNDERWATER, etc
    bool        extended;

    byte        *areabits;          // if not NULL, only areas with set bits will be drawn

    lightstyle_t    *lightstyles;   // [MAX_LIGHTSTYLES]

    int         num_entities;
    entity_t    *entities;

    int         num_dlights;
    dlight_t    *dlights;

    int         num_particles;
    particle_t  *particles;

    int         num_streaks;
    r_streak_t  *streaks;

    float       snow_amount;        // growth of the snow cover, 0..1
    float       rain_amount;        // how hard it rains, for puddle ripples
} refdef_t;

enum {
    QGL_PROFILE_NONE,
    QGL_PROFILE_CORE,
    QGL_PROFILE_ES,
};

typedef struct {
    uint8_t     colorbits;
    uint8_t     depthbits;
    uint8_t     stencilbits;
    uint8_t     multisamples;
    bool        debug;
    uint8_t     profile;
    uint8_t     major_ver;
    uint8_t     minor_ver;
} r_opengl_config_t;

typedef enum {
    QVF_FULLSCREEN      = BIT(0),
    QVF_GAMMARAMP       = BIT(1),
    QVF_VIDEOSYNC       = BIT(2),
    QVF_RAYTRACING      = BIT(3),   // Vulkan ray tracing is active
} vidFlags_t;

typedef struct {
    int         width;
    int         height;
    vidFlags_t  flags;
} refcfg_t;

extern refcfg_t r_config;

typedef enum {
    REF_VIDEO_OPENGL,
    REF_VIDEO_VULKAN,
} ref_video_api_t;

typedef struct {
    int left, right, top, bottom;
} clipRect_t;

typedef enum {
    IF_NONE             = 0,
    IF_PERMANENT        = BIT(0),   // not freed by R_EndRegistration()
    IF_TRANSPARENT      = BIT(1),   // known to be transparent
    IF_PALETTED         = BIT(2),   // loaded from 8-bit paletted format
    IF_UPSCALED         = BIT(3),   // upscaled
    IF_SCRAP            = BIT(4),   // put in scrap texture
    IF_TURBULENT        = BIT(5),   // turbulent surface (don't desaturate, etc)
    IF_REPEAT           = BIT(6),   // tiling image
    IF_NEAREST          = BIT(7),   // don't bilerp
    IF_OPAQUE           = BIT(8),   // known to be opaque
    IF_DEFAULT_FLARE    = BIT(9),   // default flare hack
    IF_CUBEMAP          = BIT(10),  // cubemap (or part of it)
    IF_CLASSIC_SKY      = BIT(11),  // split in two halves
    IF_MATERIAL         = BIT(12),  // material map: data, not color

    // these flags only affect R_RegisterImage() behavior,
    // and are not stored in image
    IF_OPTIONAL         = BIT(16),  // don't warn if not found
    IF_KEEP_EXTENSION   = BIT(17),  // don't override extension
} imageflags_t;

typedef enum {
    IT_PIC,
    IT_FONT,
    IT_SKIN,
    IT_SPRITE,
    IT_WALL,
    IT_SKY,

    IT_MAX
} imagetype_t;

// called when the library is loaded
bool    R_Init(bool total);

// called before the library is unloaded
void    R_Shutdown(bool total);

// All data that will be used in a level should be
// registered before rendering any frames to prevent disk hits,
// but they can still be registered at a later time
// if necessary.
//
// EndRegistration will free any remaining data that wasn't registered.
// Any model_s or skin_s pointers from before the BeginRegistration
// are no longer valid after EndRegistration.
//
// Skins and images need to be differentiated, because skins
// are flood filled to eliminate mip map edge errors, and pics have
// an implicit "pics/" prepended to the name. (a pic name that starts with a
// slash will not use the "pics/" prefix or the ".pcx" postfix)
void    R_BeginRegistration(const char *map);
qhandle_t R_RegisterModel(const char *name);
qhandle_t R_RegisterImage(const char *name, imagetype_t type,
                          imageflags_t flags);
void    R_SetSky(const char *name, float rotate, bool autorotate, const vec3_t axis);
void    R_EndRegistration(void);

#define R_RegisterPic(name)     R_RegisterImage(name, IT_PIC, IF_PERMANENT)
#define R_RegisterTempPic(name) R_RegisterImage(name, IT_PIC, IF_NONE)
#define R_RegisterFont(name)    R_RegisterImage(name, IT_FONT, IF_PERMANENT)
#define R_RegisterSkin(name)    R_RegisterImage(name, IT_SKIN, IF_NONE)
#define R_RegisterSprite(name)  R_RegisterImage(name, IT_SPRITE, IF_NONE)

void    R_RenderFrame(const refdef_t *fd);
void    R_LightPoint(const vec3_t origin, vec3_t light);

// Snow cover drawn with the opaque world: lit, colored triangles in world
// space whose points grow on their own schedule as refdef_t.snow_amount goes
// from 0 to 1 (see r_snow_vertex_t). Replaces the previous mesh;
// num_vertices 0 removes it. The renderer drops it when a map is loaded or
// the renderer restarts. The same kind of mesh can be rain puddles instead:
// translucent, glossy and rippling, drawn after the opaque world.
typedef enum {
    R_COVER_SNOW,
    R_COVER_PUDDLES,
} r_cover_kind_t;

typedef struct {
    vec3_t  origin;     // on the floor
    float   height;     // full height above the floor, may be negative
    float   start;      // snow amount at which this point starts to grow
    float   length;     // and how much more it takes to reach full height
    color_t color;
} r_snow_vertex_t;

void    R_SetSnowCover(r_cover_kind_t kind,
                       const r_snow_vertex_t *vertices, int num_vertices,
                       const uint32_t *indices, int num_indices);

// Blows snow away from the given vertices of the current snow cover, each
// by a strength from 0 to 1, at refdef_t.time; it slowly grows back.
void    R_AddSnowCrater(const int *vertices, const float *strength, int count,
                        float time);

void    R_ClearColor(void);
void    R_SetAlpha(float clpha);
void    R_SetColor(uint32_t color);
void    R_SetClipRect(const clipRect_t *clip);
float   R_ClampScale(cvar_t *var);
void    R_SetScale(float scale);
void    R_DrawChar(int x, int y, int flags, int ch, qhandle_t font);
int     R_DrawString(int x, int y, int flags, size_t maxChars,
                     const char *string, qhandle_t font);  // returns advanced x coord
bool    R_GetPicSize(int *w, int *h, qhandle_t pic);   // returns transparency bit
bool    R_GetPicContentBounds(float bounds[4], qhandle_t pic);
void    R_DrawPic(int x, int y, qhandle_t pic);
void    R_DrawStretchPic(int x, int y, int w, int h, qhandle_t pic);
void    R_DrawKeepAspectPic(int x, int y, int w, int h, qhandle_t pic);
void    R_DrawStretchRaw(int x, int y, int w, int h);
void    R_UpdateRawPic(int pic_w, int pic_h, const uint32_t *pic);
void    R_TileClear(int x, int y, int w, int h, qhandle_t pic);
void    R_DrawFill8(int x, int y, int w, int h, int c);
void    R_DrawFill32(int x, int y, int w, int h, uint32_t color);

// video mode and refresh state management entry points
void    R_BeginFrame(void);
void    R_EndFrame(void);
void    R_ModeChanged(int width, int height, int flags);
bool    R_VideoSync(void);
ref_video_api_t R_GetVideoAPI(void);

r_opengl_config_t R_GetGLConfig(void);
