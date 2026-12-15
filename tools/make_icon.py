"""Generate the application icon (run with Pillow available)."""
from __future__ import annotations

import io
import struct
from pathlib import Path

from PIL import Image, ImageDraw, ImageFilter, ImageFont


ROOT = Path(__file__).resolve().parent.parent
OUT = ROOT / "resources" / "app.ico"
PREVIEW = ROOT / "resources" / "icon_preview.png"


def font(size: int) -> ImageFont.FreeTypeFont:
    for name in ("seguibl.ttf", "segoeuib.ttf", "arialbd.ttf"):
        candidate = Path("C:/Windows/Fonts") / name
        if candidate.exists():
            return ImageFont.truetype(str(candidate), size)
    return ImageFont.load_default()


def make_icon(size: int) -> Image.Image:
    scale = 4
    s = size * scale
    canvas = Image.new("RGBA", (s, s), (0, 0, 0, 0))

    # Soft shadow
    shadow = Image.new("RGBA", (s, s), (0, 0, 0, 0))
    sd = ImageDraw.Draw(shadow)
    margin = int(s * 0.085)
    radius = int(s * 0.23)
    sd.rounded_rectangle(
        (margin, margin + int(s * 0.035), s - margin, s - margin + int(s * 0.035)),
        radius=radius,
        fill=(0, 0, 0, 120),
    )
    shadow = shadow.filter(ImageFilter.GaussianBlur(int(s * 0.035)))
    canvas.alpha_composite(shadow)

    # Warm gradient tile
    top = (255, 216, 152)
    bottom = (235, 137, 78)
    grad = Image.new("RGBA", (s, s), (0, 0, 0, 0))
    gd = ImageDraw.Draw(grad)
    for y in range(margin, s - margin):
        t = (y - margin) / max(1, (s - 2 * margin - 1))
        color = tuple(round(a + (b - a) * t) for a, b in zip(top, bottom)) + (255,)
        gd.line((margin, y, s - margin, y), fill=color)
    mask = Image.new("L", (s, s), 0)
    ImageDraw.Draw(mask).rounded_rectangle(
        (margin, margin, s - margin, s - margin), radius=radius, fill=255
    )
    canvas.alpha_composite(Image.composite(grad, Image.new("RGBA", (s, s)), mask))

    d = ImageDraw.Draw(canvas)
    inset = margin + max(1, int(s * 0.018))
    d.rounded_rectangle(
        (inset, inset, s - inset, s - inset),
        radius=max(1, radius - int(s * 0.018)),
        outline=(255, 244, 225, 115),
        width=max(1, int(s * 0.014)),
    )

    inner = int(s * 0.19)
    box = (inner, inner, s - inner, s - inner)
    dark = (56, 36, 24)
    if size >= 64:
        text = "2048"
        face = font(int(s * 0.315))
        bounds = d.textbbox((0, 0), text, font=face)
        tw, th = bounds[2] - bounds[0], bounds[3] - bounds[1]
        x = (s - tw) / 2 - bounds[0]
        y = (s - th) / 2 - bounds[1] - s * 0.008
        d.text((x, y), text, font=face, fill=dark + (255,))
    else:
        # At small sizes a crisp 2x2 tile motif stays legible.
        colors = [(255, 249, 238), (255, 236, 210), (112, 72, 48), (255, 249, 238)]
        gap = max(2, int(s * 0.045))
        tile = (s - 2 * inner - gap) // 2
        for index, color in enumerate(colors):
            col, row = index % 2, index // 2
            x0 = inner + col * (tile + gap)
            y0 = inner + row * (tile + gap)
            d.rounded_rectangle(
                (x0, y0, x0 + tile, y0 + tile),
                radius=max(1, int(s * 0.055)),
                fill=color + (255,),
            )

    return canvas.resize((size, size), Image.Resampling.LANCZOS)


def pack_ico(images: list[Image.Image]) -> bytes:
    header = struct.pack("<HHH", 0, 1, len(images))
    directory = bytearray()
    data = bytearray()
    offset = 6 + 16 * len(images)
    for image in images:
        buffer = io.BytesIO()
        image.save(buffer, format="PNG", optimize=True)
        blob = buffer.getvalue()
        width, height = image.size
        directory += struct.pack(
            "<BBBBHHII",
            0 if width >= 256 else width,
            0 if height >= 256 else height,
            0,
            0,
            1,
            32,
            len(blob),
            offset,
        )
        data += blob
        offset += len(blob)
    return header + bytes(directory) + bytes(data)


def main() -> None:
    sizes = [16, 20, 24, 32, 40, 48, 64, 128, 256]
    images = [make_icon(size) for size in sizes]
    OUT.parent.mkdir(parents=True, exist_ok=True)
    OUT.write_bytes(pack_ico(images))
    images[-1].save(PREVIEW)
    print(f"wrote {OUT} ({OUT.stat().st_size} bytes)")


if __name__ == "__main__":
    main()
