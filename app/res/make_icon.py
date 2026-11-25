"""Generates app.ico (BLAZE Archive Tester).

    python app/res/make_icon.py [variant] [preview.png]

Variants (default: slices):
  slices - play triangle cut into horizontal strips (recorded data layers), blaze gradient
  ring   - progress ring with a gap (timeline position) around a play triangle
  solid  - plain play triangle, blaze gradient

Drawn at 8x and downsampled. 16/24 px use fewer details so they stay sharp. Requires Pillow.
"""
import sys
from pathlib import Path

from PIL import Image, ImageChops, ImageDraw, ImageFilter

SS = 8
BG_TOP = (28, 30, 38)
BG_BOTTOM = (12, 13, 17)
G0 = (255, 184, 64)   # amber
G1 = (255, 76, 110)   # coral pink
G2 = (176, 64, 255)   # violet (ring tail)


def lerp(a, b, t):
    return tuple(int(a[i] + (b[i] - a[i]) * t) for i in range(3))


def linear_gradient(n, c0, c1, diagonal=True):
    g = Image.new("RGB", (n, n))
    px = g.load()
    for y in range(n):
        for x in range(n):
            t = (x * 0.45 + y * 0.55) / n if diagonal else y / n
            px[x, y] = lerp(c0, c1, min(1.0, max(0.0, t)))
    return g


def gradient3(n, c0, c1, c2):
    """Diagonal 3-stop gradient (top-left -> bottom-right)."""
    g = Image.new("RGB", (n, n))
    px = g.load()
    for y in range(n):
        for x in range(n):
            t = min(1.0, max(0.0, (x * 0.4 + y * 0.6) / n * 1.25 - 0.12))
            px[x, y] = lerp(c0, c1, t * 2) if t < 0.5 else lerp(c1, c2, (t - 0.5) * 2)
    return g


def tile(n, u):
    radius = int(58 * u)
    mask = Image.new("L", (n, n), 0)
    ImageDraw.Draw(mask).rounded_rectangle([0, 0, n - 1, n - 1], radius=radius, fill=255)
    bg = linear_gradient(n, BG_TOP, BG_BOTTOM, diagonal=False).convert("RGBA")
    # faint warm glow behind the symbol
    glow = Image.new("RGBA", (n, n), (0, 0, 0, 0))
    ImageDraw.Draw(glow).ellipse([60 * u, 60 * u, 196 * u, 196 * u], fill=(255, 90, 90, 60))
    bg.alpha_composite(glow.filter(ImageFilter.GaussianBlur(40 * u)))
    # 1px inner border for definition on dark taskbars
    ImageDraw.Draw(bg).rounded_rectangle([1, 1, n - 2, n - 2], radius=radius, outline=(255, 255, 255, 28), width=max(1, int(2 * u)))
    out = Image.new("RGBA", (n, n), (0, 0, 0, 0))
    out.paste(bg, (0, 0), mask)
    return out


def rounded_triangle_mask(n, pts, r):
    m = Image.new("L", (n, n), 0)
    d = ImageDraw.Draw(m)
    cx = sum(p[0] for p in pts) / 3.0
    cy = sum(p[1] for p in pts) / 3.0
    inset = []
    for (x, y) in pts:
        dx, dy = cx - x, cy - y
        k = (2.0 * r) / (dx * dx + dy * dy) ** 0.5
        inset.append((x + dx * k, y + dy * k))
    d.polygon(inset, fill=255)
    d.line(inset + [inset[0], inset[1]], fill=255, width=int(2 * r), joint="curve")
    for (x, y) in inset:
        d.ellipse([x - r, y - r, x + r, y + r], fill=255)
    return m


def paint(base, mask, gradient):
    layer = gradient.convert("RGBA")
    layer.putalpha(mask)
    base.alpha_composite(layer)


def play_points(u, scale=1.0, cx=134, cy=128):
    h = 66 * scale
    return [((cx - 0.8 * h) * u, (cy - h) * u), ((cx - 0.8 * h) * u, (cy + h) * u), ((cx + h) * u, cy * u)]


def render(size, variant):
    n = size * SS
    u = n / 256.0
    small = size <= 24
    img = tile(n, u)
    grad = linear_gradient(n, G0, G1)

    if variant == "slices":
        grad = gradient3(n, G0, G1, G2)
        tri = rounded_triangle_mask(n, play_points(u, 1.12 if small else 1.08, cx=136), (10 if small else 9) * u)
        if not small:
            strips = Image.new("L", (n, n), 0)
            d = ImageDraw.Draw(strips)
            top, bottom, count, gap = 56, 200, 4, 12
            h = (bottom - top - gap * (count - 1)) / count
            for i in range(count):
                y0 = top + i * (h + gap)
                d.rectangle([0, y0 * u, n, (y0 + h) * u], fill=255)
            tri = ImageChops.multiply(tri, strips)
        paint(img, tri, grad)
    elif variant == "ring":
        ring = Image.new("L", (n, n), 0)
        d = ImageDraw.Draw(ring)
        w = (26 if small else 18) * u
        box = [44 * u, 44 * u, 212 * u, 212 * u]
        d.arc(box, start=-60, end=230, fill=255, width=int(w))
        # rounded caps
        import math
        cr = 84 * u
        c = 128 * u
        for ang in (-60, 230):
            a = math.radians(ang)
            x, y = c + (cr - w / 2) * math.cos(a), c + (cr - w / 2) * math.sin(a)
            d.ellipse([x - w / 2, y - w / 2, x + w / 2, y + w / 2], fill=255)
        paint(img, ring, linear_gradient(n, G0, G2))
        # playhead dot at the ring end
        a = math.radians(-60)
        x, y = c + (cr - w / 2) * math.cos(a), c + (cr - w / 2) * math.sin(a)
        dot = Image.new("L", (n, n), 0)
        rr = w * 0.95
        ImageDraw.Draw(dot).ellipse([x - rr, y - rr, x + rr, y + rr], fill=255)
        paint(img, dot, Image.new("RGB", (n, n), (255, 255, 255)))
        tri = rounded_triangle_mask(n, play_points(u, 0.62 if not small else 0.7, cx=134), 6 * u)
        paint(img, tri, Image.new("RGB", (n, n), (255, 255, 255)))
    else:  # solid
        tri = rounded_triangle_mask(n, play_points(u, 1.12 if small else 1.0), (10 if small else 9) * u)
        paint(img, tri, grad)

    return img.resize((size, size), Image.LANCZOS)


SIZES = [16, 24, 32, 48, 64, 128, 256]


def preview(images, path, label_bg=(40, 40, 44, 255)):
    sheet = Image.new("RGBA", (sum(SIZES) + 20 * len(SIZES) + 20, 296), label_bg)
    x = 20
    for s, im in zip(SIZES, images):
        sheet.alpha_composite(im, (x, 20 + 256 - s))
        x += s + 20
    sheet.save(path)


def main():
    variant = sys.argv[1] if len(sys.argv) > 1 else "slices"
    here = Path(__file__).resolve().parent
    images = [render(s, variant) for s in SIZES]
    images[-1].save(here / "app.ico", format="ICO", sizes=[(s, s) for s in SIZES], append_images=images[:-1])
    if len(sys.argv) > 2:
        preview(images, sys.argv[2])
    print("wrote", here / "app.ico", "variant", variant)


if __name__ == "__main__":
    main()
