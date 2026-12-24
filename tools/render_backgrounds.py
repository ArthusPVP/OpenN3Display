# SPDX-License-Identifier: GPL-3.0-or-later
"""Draw the goggles' home screen pictures, device/prebuilt/analog/bg_*.jpg. Needs numpy and Pillow.

Dark and quiet, because DJI's menus sit on top. Same format as DJI's own picture: 1920x1080
baseline JPEG, 4:4:4, standard Huffman tables. Run after a change, then build_analog_userspace.sh.
"""

from __future__ import annotations

from pathlib import Path

import numpy as np
from PIL import Image

OUT = Path(__file__).resolve().parents[1] / "device" / "prebuilt" / "analog"
W, H = 1920, 1080
Y, X = np.mgrid[0:H, 0:W].astype(np.float32)
X, Y = X / H, Y / H  # both in picture heights: x runs from 0 to 1.78


def noise(rng: np.random.Generator, x: np.ndarray, y: np.ndarray) -> np.ndarray:
    """Smooth value noise in -1..1, one cell per unit."""
    grid = rng.uniform(-1, 1, (64, 64)).astype(np.float32)
    xi, yi = np.floor(x).astype(int), np.floor(y).astype(int)
    fx, fy = x - xi, y - yi
    fx, fy = (f * f * f * (f * (f * 6 - 15) + 10) for f in (fx, fy))
    at = lambda dx, dy: grid[(yi + dy) % 64, (xi + dx) % 64]  # noqa: E731
    top = at(0, 0) * (1 - fx) + at(1, 0) * fx
    return top * (1 - fy) + (at(0, 1) * (1 - fx) + at(1, 1) * fx) * fy


def layers(rng: np.random.Generator, x: np.ndarray, y: np.ndarray, octaves: int) -> np.ndarray:
    return sum(noise(rng, x * 2**i, y * 2**i) / 2**i for i in range(octaves))


def rgb(hex_: str) -> np.ndarray:
    return np.array([int(hex_[i : i + 2], 16) for i in (1, 3, 5)], np.float32)


def sky(top: str, bottom: str) -> np.ndarray:
    return rgb(top) + (rgb(bottom) - rgb(top)) * (Y[..., None] ** 1.4)


def add_stars(rng: np.random.Generator, img: np.ndarray, count: int, light: float, limit: float = 1.0) -> None:
    for _ in range(count):
        cx, cy = rng.integers(2, W - 2), int(rng.integers(2, int(H * limit) - 2))
        power = light * rng.uniform(0.15, 1) ** 3
        tint = np.array(rng.choice([(1, 1, 1), (0.8, 0.9, 1), (1, 0.92, 0.8)]), np.float32)
        img[cy, cx] += 255 * power * tint
        for dy, dx in ((0, 1), (0, -1), (1, 0), (-1, 0)):
            img[cy + dy, cx + dx] += 80 * power * tint


def aurora() -> np.ndarray:
    rng = np.random.default_rng(11)
    img = sky("#05080f", "#0a1420")
    add_stars(rng, img, 500, 0.5, 0.7)
    for foot0, height, colour, tip, power, seed in (
        (0.40, 0.42, "#2c7fae", "#6a4fb8", 0.55, 4), (0.62, 0.60, "#2fd6a0", "#3a7fd0", 0.60, 8)):
        r = np.random.default_rng(seed)
        bend = X + 0.10 * noise(r, X[0] * 1.7, X[0] * 0 + 2)  # the curtain hangs in folds
        foot = foot0 + 0.13 * noise(r, X[0] * 1.6 + 3, X[0] * 0 + 5) + 0.02 * noise(r, X[0] * 7, X[0] * 0 + 9)
        rays = 0.55 + 0.30 * noise(r, bend * 13, Y * 0.3) + 0.25 * noise(r, bend * 42, Y * 0.3 + 5)
        up = (foot - Y) / height  # 0 at the lower edge, 1 at the top
        glow = np.where(up > 0, np.exp(-3.2 * up), np.exp(34 * up)) * np.clip(rays, 0, None)
        glow *= np.clip(0.55 + 0.75 * noise(r, X * 1.4 + 9, X * 0 + 3), 0.08, None)
        mix = np.clip(up * 1.3, 0, 1)[..., None]
        img += (rgb(colour) * (1 - mix) + rgb(tip) * mix) * (power * glow)[..., None]
    ridge = 0.86 - 0.05 * layers(rng, X[0] * 1.8, X[0] * 0 + 1, 5)
    img[Y > ridge] = rgb("#04070b")
    return img


def stars() -> np.ndarray:
    rng = np.random.default_rng(5)
    img = sky("#04060c", "#0b1322")
    across = (Y - 0.92 + 0.42 * X) / 0.22  # the Milky Way, from the lower left to the upper right
    band = np.exp(-(across**2)) * (0.62 + 0.38 * layers(rng, X * 3, Y * 3, 5))
    dust = np.exp(-((across * 3.2) ** 2)) * np.clip(0.55 + layers(rng, X * 4, Y * 4, 4), 0, 1)
    img += rgb("#3c4a68") * np.clip(band - 0.55 * dust, 0, None)[..., None]
    add_stars(rng, img, 2600, 0.75)
    ridge = 0.90 - 0.05 * layers(rng, X[0] * 2.2, X[0] * 0 + 1, 5)
    img[Y > ridge] = rgb("#030407")
    return img


def contours() -> np.ndarray:
    rng = np.random.default_rng(23)
    land = layers(rng, X * 1.5 + 4, Y * 1.5 + 7, 3) * 7
    gy, gx = np.gradient(land)
    slope = np.hypot(gx, gy) + 1e-6
    img = sky("#090b0f", "#0d1117")
    for step, width, colour in ((1.0, 0.8, "#1d3146"), (5.0, 1.1, "#28507a")):
        away = np.abs(land / step - np.round(land / step)) * step / slope  # pixels to the nearest line
        img += rgb(colour) * np.clip(width + 0.5 - away, 0, 1)[..., None]
    return img


for draw in (aurora, stars, contours):
    pic = draw()
    pic *= (1 - 0.35 * np.clip(np.hypot(X - 0.89, Y - 0.5) - 0.35, 0, 1))[..., None]
    pic += np.random.default_rng(1).uniform(-1.1, 1.1, pic.shape)  # hides the bands of a dark gradient
    out = OUT / f"bg_{draw.__name__}.jpg"
    Image.fromarray(np.clip(pic, 0, 255).round().astype(np.uint8)).save(out, quality=92, subsampling=0)
    print(f"{out.name}: {out.stat().st_size // 1024} KB, mean {pic.mean():.0f}/255")
