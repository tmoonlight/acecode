#!/usr/bin/env python3
"""Turn generated cloud PNGs (with alpha) into the cloudy-weather WebP sprites.

The sources are photographic clouds on a transparent background. They come out
heavier than the home composer wants (opaque cores, blue-grey undersides), so
each one is lightened toward white and its shaded parts are made more
see-through, then cropped, scaled and saved small.

    python scripts/weather/build_cloud_art.py SRC1.png SRC2.png ... --out web/src/assets/weather

Writes cloud-1.webp, cloud-2.webp, ... in the order given and prints the sizes.
Keep the total near the old set (about 180 KB): these ship in the app.
"""
import argparse
from pathlib import Path

import numpy as np
from PIL import Image

WIDTH = 420          # px; the scene draws a cloud at most ~190 CSS px wide at 2x
LIFT = 0.55          # share of the distance to white each colour keeps (lower = paler)
SHADE_CLEAR = 0.45   # how much of the shaded parts' opacity is taken away
OPACITY = 0.94       # overall opacity cap
PAPER = (246, 248, 252)  # colour given to fully clear pixels so resampling and lossy
                         # coding never pull dark fringes into the edges


def lighten(rgba):
    a = rgba[..., 3:4] / 255.0
    rgb = rgba[..., :3].astype(float)
    lum = rgb.mean(axis=-1, keepdims=True)
    shade = np.clip((235.0 - lum) / 80.0, 0.0, 1.0)      # 0 on bright tops, 1 in deep shadow
    rgb = 255.0 - (255.0 - rgb) * LIFT
    a = a * (1.0 - SHADE_CLEAR * shade) * OPACITY
    rgb = np.where(a > 0, rgb, PAPER)
    return np.concatenate([rgb, a * 255.0], axis=-1).round().clip(0, 255).astype(np.uint8)


def crop_and_scale(image):
    alpha = np.asarray(image)[..., 3]
    ys, xs = np.where(alpha > 2)
    pad = 6
    box = (max(0, xs.min() - pad), max(0, ys.min() - pad),
           min(image.width, xs.max() + pad + 1), min(image.height, ys.max() + pad + 1))
    image = image.crop(box)
    height = round(image.height * WIDTH / image.width)
    # Scale with premultiplied alpha so clear pixels do not bleed into the edges.
    return image.convert("RGBa").resize((WIDTH, height), Image.LANCZOS).convert("RGBA")


def build(source, target):
    rgba = np.asarray(Image.open(source).convert("RGBA"))
    image = crop_and_scale(Image.fromarray(lighten(rgba)))
    data = np.asarray(image).copy()
    data[data[..., 3] == 0, :3] = PAPER
    Image.fromarray(data).save(target, "WEBP", quality=80, alpha_quality=80, method=6)


def check(target):
    data = np.asarray(Image.open(target).convert("RGBA")).astype(float)
    visible = data[..., 3] > 5
    lum = data[..., :3].mean(axis=-1)[visible]
    return lum.min(), int((lum < 170).sum())


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("sources", nargs="+", type=Path)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    args.out.mkdir(parents=True, exist_ok=True)
    total = 0
    for index, source in enumerate(args.sources, 1):
        target = args.out / f"cloud-{index}.webp"
        build(source, target)
        size = target.stat().st_size
        total += size
        darkest, dark = check(target)
        with Image.open(target) as image:
            print(f"{target.name}: {image.width}x{image.height} {size / 1024:.1f} KB "
                  f"darkest={darkest:.0f} dark_pixels={dark}  <- {source.name}")
    print(f"total {total / 1024:.1f} KB")


if __name__ == "__main__":
    main()
