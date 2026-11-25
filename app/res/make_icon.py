"""Generates app.ico (BLAZE Archive Tester): archive layers + play + timeline.

    python app/res/make_icon.py          -> app/res/app.ico (+ app_icon_preview.png in the scratch dir if given)

Each size is drawn at 8x and downsampled; 16/24 px use a simplified drawing so they stay sharp.
Requires Pillow.
"""
import sys
from pathlib import Path

from PIL import Image, ImageDraw, ImageFilter

SS = 8  # supersampling
NAVY = (14, 32, 64)
TEAL = (18, 128, 150)
MINT = (61, 220, 151)
AMBER = (255, 176, 32)
WHITE = (255, 255, 255)


def lerp(a, b, t):
    return tuple(int(a[i] + (b[i] - a[i]) * t) for i in range(3))


def gradient_tile(n, radius):
    """Rounded square, diagonal navy -> teal gradient."""
    grad = Image.new("RGB", (n, n))
    px = grad.load()
    for y in range(n):
        for x in range(n):
            t = min(1.0, max(0.0, (x * 0.35 + y * 0.65) / n))
            px[x, y] = lerp(NAVY, TEAL, t)
    mask = Image.new("L", (n, n), 0)
    ImageDraw.Draw(mask).rounded_rectangle([0, 0, n - 1, n - 1], radius=radius, fill=255)
    tile = Image.new("RGBA", (n, n), (0, 0, 0, 0))
    tile.paste(grad, (0, 0), mask)
    return tile, mask


def rounded_triangle(draw, pts, r, fill):
    """Triangle with rounded corners and the same outer size: the corners are pulled in by the
    radius, then the inset triangle is filled and stroked with a round-joined 2r-wide line."""
    cx = sum(p[0] for p in pts) / 3.0
    cy = sum(p[1] for p in pts) / 3.0
    inset = []
    for (x, y) in pts:
        dx, dy = cx - x, cy - y
        dist = (dx * dx + dy * dy) ** 0.5
        k = (2.0 * r) / dist  # corner angle 60 deg-ish: r / sin(30) = 2r
        inset.append((x + dx * k, y + dy * k))
    draw.polygon(inset, fill=fill)
    draw.line(inset + [inset[0], inset[1]], fill=fill, width=int(2 * r), joint="curve")
    for (x, y) in inset:
        draw.ellipse([x - r, y - r, x + r, y + r], fill=fill)


def render(size):
    n = size * SS
    u = n / 256.0  # design units: 256 grid
    small = size <= 24
    tile, mask = gradient_tile(n, int((40 if small else 56) * u))
    d = ImageDraw.Draw(tile, "RGBA")

    if not small:
        # soft top highlight
        hl = Image.new("RGBA", (n, n), (0, 0, 0, 0))
        ImageDraw.Draw(hl).ellipse([-80 * u, -200 * u, 336 * u, 90 * u], fill=(255, 255, 255, 30))
        hl = hl.filter(ImageFilter.GaussianBlur(48 * u))
        tile.alpha_composite(Image.composite(hl, Image.new("RGBA", (n, n), (0, 0, 0, 0)), mask))
        d = ImageDraw.Draw(tile, "RGBA")
        # archive layers (stacked frames behind the play symbol)
        for i, a in ((2, 45), (1, 80)):
            off = i * 14 * u
            d.rounded_rectangle([60 * u + off, 40 * u - off, 196 * u + off, 150 * u - off], radius=16 * u,
                                outline=(255, 255, 255, a), width=int(6 * u))
        # front frame
        d.rounded_rectangle([60 * u, 40 * u, 196 * u, 150 * u], radius=16 * u, fill=(8, 24, 48, 150),
                            outline=(255, 255, 255, 230), width=int(7 * u))
        # play triangle
        cx, cy = 132 * u, 95 * u
        rounded_triangle(d, [(cx - 24 * u, cy - 33 * u), (cx - 24 * u, cy + 33 * u), (cx + 33 * u, cy)], 6 * u, WHITE)
        # timeline
        y = 196 * u
        d.rounded_rectangle([44 * u, y - 9 * u, 212 * u, y + 9 * u], radius=9 * u, fill=(255, 255, 255, 60))
        d.rounded_rectangle([44 * u, y - 9 * u, 156 * u, y + 9 * u], radius=9 * u, fill=MINT)
        px = 156 * u
        d.ellipse([px - 20 * u, y - 20 * u, px + 20 * u, y + 20 * u], fill=WHITE)
        d.ellipse([px - 13 * u, y - 13 * u, px + 13 * u, y + 13 * u], fill=AMBER)
    else:
        # simplified: play triangle + timeline bar with playhead
        cx, cy = 132 * u, 104 * u
        rounded_triangle(d, [(cx - 40 * u, cy - 56 * u), (cx - 40 * u, cy + 56 * u), (cx + 56 * u, cy)], 8 * u, WHITE)
        y = 204 * u
        d.rounded_rectangle([36 * u, y - 16 * u, 220 * u, y + 16 * u], radius=16 * u, fill=(255, 255, 255, 80))
        d.rounded_rectangle([36 * u, y - 16 * u, 150 * u, y + 16 * u], radius=16 * u, fill=MINT)
        d.ellipse([150 * u - 26 * u, y - 26 * u, 150 * u + 26 * u, y + 26 * u], fill=AMBER)

    return tile.resize((size, size), Image.LANCZOS)


def main():
    here = Path(__file__).resolve().parent
    sizes = [16, 24, 32, 48, 64, 128, 256]
    images = [render(s) for s in sizes]
    big = images[-1]
    big.save(here / "app.ico", format="ICO", sizes=[(s, s) for s in sizes], append_images=images[:-1])
    if len(sys.argv) > 1:  # preview sheet
        sheet = Image.new("RGBA", (sum(sizes) + 20 * len(sizes) + 20, 296), (40, 40, 44, 255))
        x = 20
        for s, im in zip(sizes, images):
            sheet.alpha_composite(im, (x, 20 + 256 - s))
            x += s + 20
        sheet.save(sys.argv[1])
    print("wrote", here / "app.ico")


if __name__ == "__main__":
    main()
