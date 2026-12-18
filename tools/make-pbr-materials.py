#!/usr/bin/env python3
"""Generate material maps for Vulkan ray tracing from wall textures.

For every texture under textures/ in the given packages or directories, this
writes textures/<path>_pbr.png into a new package: red and green hold the X
and Y of a tangent space normal (X right, Y down the texture, 128 is flat),
blue roughness and alpha how metallic the surface is.

The maps are derived from the color only: relief comes from brightness with
broad shading removed. Bright spots are smoother and more metallic than dark
ones, which are mostly dirt and gaps, and busy ones more metallic. How rough
and metallic the whole texture is comes from its name, see KINDS. The weights
were chosen by comparing the result with hand-made maps of such textures. It
is still a guess, not hand-made relief.

Later inputs override earlier ones, as packages do in the game. Generated
maps are made from the textures they are given, so share them only where
the textures' own license allows.

Usage:
    make-pbr-materials.py -o out.pkz texturepack.pkz [more.pkz or dir ...]
"""

import argparse
import io
import os
import re
import sys
import zipfile

import numpy as np
from PIL import Image

EXTENSIONS = ('.png', '.tga', '.jpg', '.jpeg', '.wal')
SKIP_PARTS = ('sky', '/env/')

# Name pattern, roughness, metal: the first match counts.
KINDS = (
    (r'rock|grass|dirt|mud|sand|broken|rubble', 0.80, 0.02),
    (r'^\W*\d*mine', 0.40, 0.80),
    (r'grat|grnx|florr|fan|pipe?\d', 0.58, 0.40),
    (r'comp|scr?een|monitor|keypad', 0.40, 0.25),
    (r'ceil', 0.42, 0.20),
    (r'wood|crate|box', 0.66, 0.15),
    (r'^\W*\d*c_?\d|conc|brick|stone|basic|wall', 0.70, 0.02),
    (r'met', 0.62, 0.15),
)


def collect(inputs):
    """Returns {texture name without extension: (source, member)}."""
    found = {}
    for src in inputs:
        if os.path.isdir(src):
            for root, _, files in os.walk(src):
                for f in files:
                    path = os.path.join(root, f)
                    rel = os.path.relpath(path, src).replace(os.sep, '/')
                    add(found, rel, (src, path))
        else:
            with zipfile.ZipFile(src) as z:
                for member in z.namelist():
                    add(found, member, (src, member))
    return found


def add(found, rel, where):
    lower = rel.lower()
    if not lower.startswith('textures/') or not lower.endswith(EXTENSIONS):
        return
    if lower.endswith('.wal'):
        return      # paletted originals: needs the palette, not handled
    stem = rel.rsplit('.', 1)[0]
    if stem.endswith(('_n', '_pbr', '_glow', '_light')) or any(p in lower for p in SKIP_PARTS):
        return
    found[stem] = where


def load(where, cache):
    src, member = where
    if os.path.isdir(src):
        return Image.open(member)
    z = cache.get(src)
    if z is None:
        z = cache[src] = zipfile.ZipFile(src)
    return Image.open(io.BytesIO(z.read(member)))


def blur(a, radius):
    """Box blur, applied three times (close to a Gaussian), wrapping around
    the edges because wall textures tile."""
    r = max(1, int(radius))
    for _ in range(3):
        for axis in (0, 1):
            n = a.shape[axis]
            k = min(r, n // 2)
            # running sum over a wrapped copy: O(size) whatever the radius
            padded = np.concatenate([a.take(range(n - k - 1, n), axis=axis), a,
                                     a.take(range(0, k), axis=axis)], axis=axis)
            c = np.cumsum(padded, axis=axis, dtype=np.float64)
            hi = c.take(range(2 * k + 1, 2 * k + 1 + n), axis=axis)
            lo = c.take(range(0, n), axis=axis)
            a = ((hi - lo) / (2 * k + 1)).astype(np.float32)
    return a


def base_values(stem):
    """Roughness and metal of a whole texture, guessed from its name."""
    name = stem.rsplit('/', 1)[-1].lower()
    for pattern, rough, metal in KINDS:
        if re.search(pattern, name):
            return rough, metal
    return 0.58, 0.10


def make_maps(img, strength, rough, metal):
    rgb = np.asarray(img.convert('RGB'), dtype=np.float32) / 255.0
    h, w, _ = rgb.shape
    luma = rgb @ np.array([0.2126, 0.7152, 0.0722], dtype=np.float32)
    size = min(w, h)

    # Height: brightness with broad shading taken out, so painted light and
    # shadow do not turn into slopes. Shapes count for more than grain.
    height = luma - blur(luma, size / 8)
    height += 2 * blur(height, size / 64)

    # Slopes in brightness per texel. Scale them so that the steepest tenth
    # of the texture tilts by about 26 degrees, but never by more than a
    # texture of strong contrast would get, so nearly flat textures don't
    # have their noise blown up into relief.
    dx = (np.roll(height, -1, axis=1) - np.roll(height, 1, axis=1)) * 0.5
    dy = (np.roll(height, -1, axis=0) - np.roll(height, 1, axis=0)) * 0.5
    p90 = float(np.percentile(np.hypot(dx, dy), 90)) or 1.0
    scale = min(0.5 / p90, 14.0 * size / 256.0) * strength
    dx *= scale
    dy *= scale
    length = np.sqrt(dx * dx + dy * dy + 1)

    # Both against the texture's own contrast.
    contrast = float(luma.std()) + 0.02
    bright = (luma - blur(luma, size / 6)) / contrast
    busy = np.abs(luma - blur(luma, size / 80))
    busy = (blur(busy, size / 80) - busy.mean()) / contrast
    roughness = np.clip(rough - 0.18 * bright - 0.10 * busy, 0.1, 1)
    metalness = np.clip(metal + (0.04 + 0.25 * metal) * (0.5 * bright + busy), 0, 1)

    out = np.stack([-dx / length * 0.5 + 0.5, -dy / length * 0.5 + 0.5,
                    roughness, metalness], axis=-1)
    out = np.rint(out * 255).astype(np.uint8)
    # Coarse steps of roughness and metal don't show, and pack much better.
    out[..., 2:] = out[..., 2:] // 8 * 8 + 4
    return Image.fromarray(out, 'RGBA')


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n\n')[0])
    ap.add_argument('-o', '--output', required=True, help='package to write')
    ap.add_argument('-s', '--strength', type=float, default=1.0,
                    help='relief strength, default 1')
    ap.add_argument('--max-size', type=int, default=512,
                    help='largest map side in pixels, default 512')
    ap.add_argument('inputs', nargs='+', help='texture packages or directories')
    args = ap.parse_args()

    textures = collect(args.inputs)
    if not textures:
        sys.exit('no textures found under textures/')

    cache = {}
    tmp = args.output + '.tmp'
    with zipfile.ZipFile(tmp, 'w', zipfile.ZIP_DEFLATED) as out:
        for i, (stem, where) in enumerate(sorted(textures.items()), 1):
            try:
                img = load(where, cache)
                img.load()
            except Exception as e:
                print(f'skipping {stem}: {e}', file=sys.stderr)
                continue
            if max(img.size) > args.max_size:
                f = args.max_size / max(img.size)
                img = img.resize((max(1, round(img.width * f)),
                                  max(1, round(img.height * f))), Image.LANCZOS)
            maps = make_maps(img, args.strength, *base_values(stem))
            buf = io.BytesIO()
            maps.save(buf, 'PNG', optimize=True)
            out.writestr(stem + '_pbr.png', buf.getvalue())
            if i % 100 == 0:
                print(f'{i}/{len(textures)}', file=sys.stderr)
    os.replace(tmp, args.output)
    print(f'wrote {len(textures)} maps to {args.output}')


if __name__ == '__main__':
    main()
