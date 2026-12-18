// Material maps of wall textures (vk_rt_materials) and of model skins
// (vk_model_materials).
//
// The shaders light the relief of a surface from its material map: the X and
// Y of a tangent space normal in red and green, roughness in blue and how
// metallic it is in alpha, as in <name>_pbr.png. The older <name>_n.png, with
// a whole normal in RGB and a shift of roughness in alpha, is turned into
// that when loaded.
//
// No maps come with the game. Without one the ray tracing shader guesses the
// relief from how the brightness of the texture changes from pixel to pixel
// on screen, which depends on the distance and angle of view: it fades in
// the distance and crawls as the camera moves. A map made once from the
// texture's texels stays on the surface like the texture itself, and is
// mipmapped with it.
//
// With 2 they are made from the texture, as tools/make-pbr-materials.py
// does: height is brightness with broad shading taken out, so that painted
// light and shadow do not turn into slopes, and roughness and metal follow
// how bright and how busy a spot is. It is a guess, not hand-made relief.

#include "vk_local.h"
#include "common/files.h"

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

// Roughness of the whole texture, which maps shift.
static float base_roughness(const image_t *image)
{
#if USE_VULKAN_RAYTRACING
    if (image->type == IT_WALL) {
        float reflect, roughness;
        vk_rt_material_values(image->name, &reflect, &roughness);
        // the shader gets it in four bits
        return (int)(roughness * 15.0f + 0.5f) / 15.0f;
    }
#endif
    return 0.6f;
}

// Makes the material map of a texture of width by height RGBA pixels, in the
// layout the shaders read, around the given roughness. Returns it, out_w by
// out_h RGBA pixels, to be freed with Z_Free.
static byte *make_material(const byte *pic, int width, int height,
                           float roughness, int *out_w, int *out_h)
{
    int w, h;
    float *luma = material_luma(pic, width, height, &w, &h);
    int n = w * h;
    int size = min(w, h);
    float *tmp = Z_Malloc(sizeof(*tmp) * n);
    float *a = Z_Malloc(sizeof(*a) * n);
    float *b = Z_Malloc(sizeof(*b) * n);
    float *slope = Z_Malloc(sizeof(*slope) * n);
    byte *out = Z_Malloc(n * 4);

    // height: brightness with broad shading taken out, where shapes count
    // for more than grain
    memcpy(a, luma, sizeof(*luma) * n);
    blur(a, tmp, w, h, max(1, size / 8));
    for (int i = 0; i < n; i++)
        a[i] = luma[i] - a[i];
    memcpy(b, a, sizeof(*a) * n);
    blur(b, tmp, w, h, max(1, size / 64));
    for (int i = 0; i < n; i++)
        a[i] += 2.0f * b[i];

    // Slopes per texel, scaled so that the steepest tenth of the texture
    // tilts by about 26 degrees, but never by more than a texture of
    // strong contrast would get, so that nearly flat textures do not have
    // their noise blown up into relief.
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            int i = y * w + x;
            float dx = (a[y * w + (x + 1) % w] -
                        a[y * w + (x - 1 + w) % w]) * 0.5f;
            float dy = (a[((y + 1) % h) * w + x] -
                        a[((y - 1 + h) % h) * w + x]) * 0.5f;
            tmp[i] = dx;
            b[i] = dy;
            slope[i] = sqrtf(dx * dx + dy * dy);
        }
    }
    float p90 = percentile(slope, n, 0.9f);
    float scale = min(p90 > 0.0f ? 0.5f / p90 : 0.0f, 14.0f * size / 256.0f);
    for (int i = 0; i < n; i++) {
        vec3_t normal = { -tmp[i] * scale, -b[i] * scale, 1.0f };
        VectorNormalize(normal);
        out[i * 4 + 0] = Q_rint((normal[0] * 0.5f + 0.5f) * 255.0f);
        out[i * 4 + 1] = Q_rint((normal[1] * 0.5f + 0.5f) * 255.0f);
    }

    // Bright spots are smoother and more metallic than dark ones, which are
    // mostly dirt and gaps, and busy ones more metallic, both against the
    // texture's own contrast. The weights are those that came closest to
    // hand-made maps of such textures.
    float mean = 0.0f, square = 0.0f;
    for (int i = 0; i < n; i++) {
        mean += luma[i] / n;
        square += luma[i] * luma[i] / n;
    }
    float contrast = sqrtf(max(square - mean * mean, 0.0f)) + 0.02f;

    float *busy = slope;            // done with the slopes
    memcpy(b, luma, sizeof(*luma) * n);
    blur(b, tmp, w, h, max(1, size / 80));
    float busy_mean = 0.0f;
    for (int i = 0; i < n; i++) {
        busy[i] = fabsf(luma[i] - b[i]);
        busy_mean += busy[i] / n;
    }
    blur(busy, tmp, w, h, max(1, size / 80));
    memcpy(a, luma, sizeof(*luma) * n);
    blur(a, tmp, w, h, max(1, size / 6));

    for (int i = 0; i < n; i++) {
        float bright_spot = (luma[i] - a[i]) / contrast;
        float busy_spot = (busy[i] - busy_mean) / contrast;
        float rough = roughness - 0.18f * bright_spot - 0.10f * busy_spot;
        float metal = 0.10f + 0.065f * (0.5f * bright_spot + busy_spot);
        out[i * 4 + 2] = Q_rint(Q_clipf(rough, 0.1f, 1.0f) * 255.0f);
        out[i * 4 + 3] = Q_rint(Q_clipf(metal, 0.0f, 1.0f) * 255.0f);
    }

    Z_Free(luma);
    Z_Free(tmp);
    Z_Free(a);
    Z_Free(b);
    Z_Free(slope);

    *out_w = w;
    *out_h = h;
    return out;
}

// Turns a map with a whole normal in RGB and a shift of roughness in alpha,
// such as textures/<name>_n.png, into the layout the shaders read: the normal's X and Y, roughness and how metallic it is.
static void convert_relative_map(byte *map, int count, float roughness)
{
    for (int i = 0; i < count; i++, map += 4) {
        vec3_t normal;
        for (int j = 0; j < 3; j++)
            normal[j] = map[j] / 255.0f * 2.0f - 1.0f;
        if (VectorNormalize(normal) > 0.0f) {
            map[0] = Q_rint((normal[0] * 0.5f + 0.5f) * 255.0f);
            map[1] = Q_rint((normal[1] * 0.5f + 0.5f) * 255.0f);
        }
        map[2] = Q_rint(Q_clipf(roughness + (map[3] / 255.0f - 0.5f) * 0.8f,
                                0.04f, 1.0f) * 255.0f);
        map[3] = 0;
    }
}

// Loads the material map that comes with a texture. One next to the game
// in use wins over one of the base game, whichever kind they are, because
// it was made for the texture that the game replaces.
static byte *load_material(const image_t *image, int *w, int *h)
{
    static const unsigned paths[] = { FS_PATH_GAME, 0 };
    static const char *const suffixes[] = { "_pbr.png", "_n.png" };
    char source[MAX_QPATH], name[MAX_QPATH];

    if (IMG_SourceName(image, source, sizeof(source)) >= sizeof(source))
        return NULL;

    for (int i = 0; i < q_countof(paths); i++) {
        for (int j = 0; j < q_countof(suffixes); j++) {
            COM_StripExtension(name, source, sizeof(name));
            if (Q_strlcat(name, suffixes[j], sizeof(name)) >= sizeof(name) ||
                !FS_FileExistsEx(name, paths[i]))
                continue;
            byte *map = IMG_LoadPixels(name, w, h);
            if (!map)
                continue;
            if (j == 1)
                convert_relative_map(map, *w * *h, base_roughness(image));
            return map;
        }
    }

    return NULL;
}

// 0 for no material map, 1 for one from a file, 2 to make one if needed.
static int material_mode(const image_t *image)
{
    if (image->flags & IF_TURBULENT)
        return 0;
    if (image->type == IT_SKIN)
        return vk_model_materials ? vk_model_materials->integer : 0;
#if USE_VULKAN_RAYTRACING
    if (image->type == IT_WALL && vk.raytracing_active)
        return vk_rt_materials ? vk_rt_materials->integer : 0;
#endif
    return 0;
}

/*
vk_make_material_map

Loads the material map of texture index, <name>_pbr.png or <name>_n.png, or
makes one from its pixels, as they are loaded and before gamma, if
vk_rt_materials (walls) or vk_model_materials (skins) is 2.
*/
void vk_make_material_map(const image_t *image, unsigned index,
                          const byte *pic)
{
    if (index >= MAX_RIMAGES)
        return;
    vk_texture_t *texture = &vk.materials[index];
    vk_destroy_texture_resource(texture);

    int mode = material_mode(image);
    if (mode < 1)
        return;

    int w, h;
    byte *loaded = load_material(image, &w, &h);
    byte *map = loaded;
    if (!map) {
        if (mode != 2 || image->upload_width < 8 || image->upload_height < 8)
            return;
        map = make_material(pic, image->upload_width, image->upload_height,
                            base_roughness(image), &w, &h);
    }

    if (vk_upload_texture_data(texture, w, h, map, true))
        vk_update_texture_descriptor_with_sampler(texture, vk.sampler);
    else
        vk_destroy_texture_resource(texture);

    if (loaded)
        IMG_FreePixels(loaded);
    else
        Z_Free(map);
}

// The set to bind for texture texnum: its material map, or the default one
// that tells the shaders there is none.
VkDescriptorSet vk_material_descriptor(unsigned texnum)
{
    if (texnum < MAX_RIMAGES && vk.materials[texnum].descriptor_set)
        return vk.materials[texnum].descriptor_set;
    return vk.material_default_texture.descriptor_set;
}
