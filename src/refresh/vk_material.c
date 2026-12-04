// Material maps made from the world's own textures (vk_rt_materials 2).
//
// The ray tracing shader lights the relief of a surface from its material
// map, textures/<name>_n.png: a tangent space normal in RGB and a shift of
// roughness in alpha. No maps come with the game. Without one the shader
// guesses the relief from how the brightness of the texture changes from
// pixel to pixel on screen, which depends on the distance and angle of
// view: it fades in the distance and crawls as the camera moves. A map
// made once from the texture's texels stays on the surface like the
// texture itself, and is mipmapped with it.
//
// The maps are made as tools/make-pbr-materials.py makes them: height is
// brightness with broad shading taken out, so that painted light and
// shadow do not turn into slopes, and roughness follows how busy and how
// bright a spot is. It is a guess, not hand-made relief.

#include "vk_local.h"
#include "common/files.h"

#if USE_VULKAN_RAYTRACING

// the largest side of a map; larger textures are averaged down first
#define MATERIAL_MAX_SIZE   512

// Box blur of radius r along both axes, three times over, which is close
// to a Gaussian. It wraps around the edges, because wall textures tile.
static void blur(float *a, float *tmp, int w, int h, int r)
{
    for (int pass = 0; pass < 3; pass++) {
        int kx = min(r, w / 2);
        int ky = min(r, h / 2);
        float norm_x = 1.0f / (2 * kx + 1);
        float norm_y = 1.0f / (2 * ky + 1);

        for (int y = 0; y < h; y++) {
            const float *row = a + y * w;
            float sum = 0.0f;
            for (int i = -kx; i <= kx; i++)
                sum += row[(i + w) % w];
            for (int x = 0; x < w; x++) {
                tmp[y * w + x] = sum * norm_x;
                sum += row[(x + kx + 1) % w] - row[(x - kx + w) % w];
            }
        }

        for (int x = 0; x < w; x++) {
            float sum = 0.0f;
            for (int i = -ky; i <= ky; i++)
                sum += tmp[((i + h) % h) * w + x];
            for (int y = 0; y < h; y++) {
                a[y * w + x] = sum * norm_y;
                sum += tmp[((y + ky + 1) % h) * w + x] -
                       tmp[((y - ky + h) % h) * w + x];
            }
        }
    }
}

// The value below which the given part of the n values lies, from a
// histogram: close enough for a scale.
static float percentile(const float *v, int n, float part)
{
    uint32_t bins[1024] = { 0 };
    float top = 0.0f;

    for (int i = 0; i < n; i++)
        top = max(top, v[i]);
    if (top <= 0.0f)
        return 0.0f;

    for (int i = 0; i < n; i++)
        bins[min((int)(v[i] / top * 1023.0f), 1023)]++;

    uint32_t want = (uint32_t)(part * n);
    uint32_t seen = 0;
    for (int i = 0; i < 1024; i++) {
        seen += bins[i];
        if (seen > want)
            return (i + 0.5f) * top / 1023.0f;
    }
    return top;
}

// Averages pic down by halves until neither side is larger than
// MATERIAL_MAX_SIZE, into luma as brightness from 0 to 1.
static float *material_luma(const byte *pic, int width, int height,
                            int *out_w, int *out_h)
{
    int shift = 0;
    while ((width >> shift) > MATERIAL_MAX_SIZE ||
           (height >> shift) > MATERIAL_MAX_SIZE)
        shift++;

    int w = max(width >> shift, 1);
    int h = max(height >> shift, 1);
    int step = 1 << shift;
    float *luma = Z_Malloc(sizeof(*luma) * w * h);

    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            float sum = 0.0f;
            int count = 0;
            for (int sy = y * step; sy < min((y + 1) * step, height); sy++) {
                for (int sx = x * step; sx < min((x + 1) * step, width); sx++) {
                    const byte *p = pic + (sy * width + sx) * 4;
                    sum += 0.2126f * p[0] + 0.7152f * p[1] + 0.0722f * p[2];
                    count++;
                }
            }
            luma[y * w + x] = count ? sum / (count * 255.0f) : 0.0f;
        }
    }

    *out_w = w;
    *out_h = h;
    return luma;
}

// Makes the material map of a texture of width by height RGBA pixels.
// Returns it, out_w by out_h RGBA pixels, to be freed with Z_Free.
static byte *make_material(const byte *pic, int width, int height,
                           int *out_w, int *out_h)
{
    int w, h;
    float *luma = material_luma(pic, width, height, &w, &h);
    int n = w * h;
    int size = min(w, h);
    float *tmp = Z_Malloc(sizeof(*tmp) * n);
    float *broad = Z_Malloc(sizeof(*broad) * n);
    float *fine = Z_Malloc(sizeof(*fine) * n);
    float *height_map = Z_Malloc(sizeof(*height_map) * n);
    float *slope = Z_Malloc(sizeof(*slope) * n);
    byte *out = Z_Malloc(n * 4);

    // height: brightness with broad shading taken out, plus a little of
    // the finest detail
    memcpy(broad, luma, sizeof(*luma) * n);
    blur(broad, tmp, w, h, max(1, size / 8));
    memcpy(fine, luma, sizeof(*luma) * n);
    blur(fine, tmp, w, h, max(1, size / 64));
    for (int i = 0; i < n; i++)
        height_map[i] = (luma[i] - broad[i]) + 0.35f * (luma[i] - fine[i]);
    blur(height_map, tmp, w, h, max(1, size / 256));

    // Slopes per texel, scaled so that the steepest tenth of the texture
    // tilts by about 35 degrees, but never by more than a texture of
    // strong contrast would get, so that nearly flat textures do not have
    // their noise blown up into relief.
    float *dx = broad, *dy = fine;  // no longer needed as they were
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            int i = y * w + x;
            dx[i] = (height_map[y * w + (x + 1) % w] -
                     height_map[y * w + (x - 1 + w) % w]) * 0.5f;
            dy[i] = (height_map[((y + 1) % h) * w + x] -
                     height_map[((y - 1 + h) % h) * w + x]) * 0.5f;
            slope[i] = sqrtf(dx[i] * dx[i] + dy[i] * dy[i]);
        }
    }
    float p90 = percentile(slope, n, 0.9f);
    float scale = min(p90 > 0.0f ? 0.7f / p90 : 0.0f, 60.0f * size / 256.0f);

    // Roughness: busy or dark spots rougher, smooth bright ones smoother.
    float *busy = height_map;       // done with the height too
    memcpy(busy, luma, sizeof(*luma) * n);
    blur(busy, tmp, w, h, max(1, size / 32));
    for (int i = 0; i < n; i++)
        busy[i] = fabsf(luma[i] - busy[i]);
    blur(busy, tmp, w, h, max(1, size / 64));
    float p95 = percentile(busy, n, 0.95f);
    if (p95 <= 0.0f)
        p95 = 1.0f;

    for (int i = 0; i < n; i++) {
        vec3_t normal = { -dx[i] * scale, -dy[i] * scale, 1.0f };
        VectorNormalize(normal);
        float b = Q_clipf(busy[i] / p95, 0.0f, 1.0f);
        float shift = 0.6f * (b - 0.5f) +
            0.4f * (0.5f - Q_clipf(luma[i] / 0.6f, 0.0f, 1.0f));
        byte *o = out + i * 4;
        for (int j = 0; j < 3; j++)
            o[j] = Q_clip(Q_rint((normal[j] * 0.5f + 0.5f) * 255.0f), 0, 255);
        o[3] = Q_clip(Q_rint(128.0f + shift * 110.0f), 1, 255);
    }

    Z_Free(luma);
    Z_Free(tmp);
    Z_Free(broad);
    Z_Free(fine);
    Z_Free(height_map);
    Z_Free(slope);

    *out_w = w;
    *out_h = h;
    return out;
}

/*
vk_make_material_map

Makes the material map of world texture index from its pixels, as they
are loaded and before gamma, if vk_rt_materials is 2. A map loaded from
textures/<name>_n.png is used before it.
*/
void vk_make_material_map(const image_t *image, unsigned index,
                          const byte *pic)
{
    if (index >= MAX_RIMAGES)
        return;
    vk_destroy_texture_resource(&vk.material_generated[index]);

    if (!vk_rt_materials || vk_rt_materials->integer != 2 ||
        !vk.raytracing_active || image->type != IT_WALL ||
        (image->flags & (IF_TURBULENT | IF_MATERIAL)) ||
        image->upload_width < 8 || image->upload_height < 8)
        return;

    // one of the texture's own is loaded instead (vk_register_material_map)
    char name[MAX_QPATH];
    COM_StripExtension(name, image->name, sizeof(name));
    if (Q_strlcat(name, "_n.png", sizeof(name)) < sizeof(name) &&
        FS_FileExists(name))
        return;

    int w, h;
    byte *map = make_material(pic, image->upload_width,
                              image->upload_height, &w, &h);
    vk_texture_t *texture = &vk.material_generated[index];
    if (vk_upload_texture_data(texture, w, h, map, true))
        vk_update_texture_descriptor_with_sampler(texture, vk.sampler);
    else
        vk_destroy_texture_resource(texture);
    Z_Free(map);
}

#endif // USE_VULKAN_RAYTRACING
