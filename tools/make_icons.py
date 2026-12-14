"""Draw the app icon (house + power dot) as PNGs in the repo root."""
import sys
from pathlib import Path
from PIL import Image, ImageDraw

ROOT = Path(__file__).resolve().parent.parent


def icon(size: int) -> Image.Image:
    s = size / 512
    im = Image.new("RGBA", (size, size), (15, 19, 24, 255))
    d = ImageDraw.Draw(im)
    d.rounded_rectangle([0, 0, size - 1, size - 1], radius=int(110 * s), fill=(26, 32, 41, 255))
    green = (47, 191, 98, 255)
    # roof
    d.polygon([(256 * s, 92 * s), (430 * s, 246 * s), (82 * s, 246 * s)], fill=green)
    # body
    d.rounded_rectangle([126 * s, 230 * s, 386 * s, 420 * s], radius=int(22 * s), fill=green)
    # door
    d.rounded_rectangle([222 * s, 300 * s, 290 * s, 420 * s], radius=int(12 * s), fill=(26, 32, 41, 255))
    # wifi-ish dot
    d.ellipse([340 * s, 120 * s, 400 * s, 180 * s], fill=(76, 157, 255, 255))
    return im


for name, sz in [("icon-512.png", 512), ("icon-192.png", 192), ("apple-touch-icon.png", 180)]:
    icon(sz).convert("RGB").save(ROOT / name, optimize=True)
    print("wrote", name)
