/*
Copyright (C) 1997-2001 Id Software, Inc.
Copyright (C) 2003-2006 Andrey Nazarov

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

//
// images.h -- common image manager
//

#include "shared/list.h"
#include "common/files.h"
#include "common/zone.h"
#include "common/error.h"
#include "refresh/refresh.h"

#define IMG_AllocPixels(x)  FS_AllocTempMem(x)
#define IMG_FreePixels(x)   FS_FreeTempMem(x)

#define LUMINANCE(r, g, b) ((r) * 0.2126f + (g) * 0.7152f + (b) * 0.0722f)

#define U32_ALPHA   MakeColor(  0,   0,   0, 255)
#define U32_RGB     MakeColor(255, 255, 255,   0)

// absolute limit for OpenGL renderer
#define MAX_TEXTURE_SIZE    8192

typedef enum {
    IM_PCX,
    IM_WAL,
#if USE_TGA
    IM_TGA,
#endif
#if USE_JPG
    IM_JPG,
#endif
#if USE_PNG
    IM_PNG,
#endif
    IM_MAX
} imageformat_t;

typedef struct image_s {
    list_t          entry;
    char            name[MAX_QPATH]; // game path
    uint8_t         baselen; // without extension
    uint8_t         type;
    uint8_t         texture_set; // place in the list of sets it came from, or 0
    uint16_t        flags;
    uint16_t        width, height; // source image
    uint16_t        upload_width, upload_height; // after power of two and picmip
    unsigned        registration_sequence;
    unsigned        texnum, texnum2; // gl texture binding
    float           sl, sh, tl, th;
    float           aspect;
    float           content_bounds[4]; // normalized left, top, right, bottom
} image_t;

#define MAX_RIMAGES     8192

extern image_t  r_images[MAX_RIMAGES];
extern int      r_numImages;

extern unsigned r_registration_sequence;

#define R_NUM_AUTO_IMG  3
#define R_NOTEXTURE     (&r_images[0])
#define R_SHELLTEXTURE  (&r_images[1])
#define R_SKYTEXTURE    (&r_images[2])

extern uint32_t d_8to24table[256];

image_t *IMG_Find(const char *name, imagetype_t type, imageflags_t flags);
void IMG_FreeUnused(void);
void IMG_FreeAll(void);
void IMG_Init(void);
void IMG_Shutdown(void);
void IMG_GetPalette(void);

image_t *IMG_ForHandle(qhandle_t h);

typedef struct {
    void (*load)(image_t *image, byte *pic);
    void (*unload)(image_t *image);
    bool glowmaps;
} image_upload_t;

void IMG_SetUploadBackend(const image_upload_t *backend);
void IMG_Unload(image_t *image);
void IMG_Load(image_t *image, byte *pic);
byte *IMG_LoadPixels(const char *name, int *width, int *height);
size_t IMG_SourceName(const image_t *image, char *buffer, size_t size);
qhandle_t IMG_RegisterImage(const char *name, imagetype_t type,
                            imageflags_t flags);
bool IMG_GetPicSize(int *w, int *h, qhandle_t pic);

typedef struct screenshot_s screenshot_t;

typedef int (*save_cb_t)(const screenshot_t *);

struct screenshot_s {
    save_cb_t save_cb;
    byte *pixels;
    FILE *fp;
    char *filename;
    int width, height, rowbytes, bpp, status, param;
    bool async;
    bool deferred;  // captured with a later frame; freed when done
};

// Fills s->pixels from the last frame. A renderer that can't read it back
// any more returns Q_ERR(EAGAIN): the screenshot then waits, the renderer
// fills IMG_PendingScreenshot() from its next frame and calls
// IMG_FinishPendingScreenshot().
int IMG_ReadPixels(screenshot_t *s);
screenshot_t *IMG_PendingScreenshot(void);
void IMG_FinishPendingScreenshot(int status);
