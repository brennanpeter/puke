#!/usr/bin/env python3
"""Makes puke's icons from the logo: packaging/icons/<size>.png.

    python3 packaging/make_icons.py [LOGO]     (default: packaging/puke-logo.png)

The logo is a square PNG with a transparent background (a Grease Pencil
render). Its fills are partly see-through, which turns murky on dark
panels, so everything inside the drawing's outline is made solid, as if
drawn on white; outside it stays transparent. Needs Pillow, NumPy and
SciPy. Run it by hand after changing the logo, and commit the icons.
"""
import sys
from pathlib import Path

import numpy as np
from PIL import Image
from scipy import ndimage

SIZES = [16, 24, 32, 48, 64, 128, 256, 512]

here = Path(__file__).resolve().parent
logo = Path(sys.argv[1]) if len(sys.argv) > 1 else here / "puke-logo.png"

src = np.asarray(Image.open(logo).convert("RGBA")).astype(float) / 255
if src.shape[0] != src.shape[1]:
    sys.exit(f"{logo}: not square ({src.shape[1]}x{src.shape[0]})")
rgb, a = src[..., :3], src[..., 3:]

# Inside the outline: the drawn pixels with their holes filled, pulled in
# a little so the edge keeps its own antialiasing, with a soft step.
inside = ndimage.binary_fill_holes(a[..., 0] > 0.1)
inside = ndimage.binary_erosion(inside, iterations=2)
w = ndimage.gaussian_filter(inside.astype(float), 1.0)[..., None]

over_white = rgb * a + (1 - a)
out_a = a * (1 - w) + w
out_rgb = (rgb * a * (1 - w) + over_white * w) / np.maximum(out_a, 1e-6)
solid = Image.fromarray((np.concatenate([out_rgb, out_a], -1) * 255 + 0.5).astype(np.uint8), "RGBA")

(here / "icons").mkdir(exist_ok=True)
for size in SIZES:
    solid.resize((size, size), Image.LANCZOS).save(here / "icons" / f"{size}.png", optimize=True)
print(f"wrote {', '.join(f'{s}.png' for s in SIZES)} in {here / 'icons'}")
