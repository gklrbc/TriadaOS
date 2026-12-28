#!/usr/bin/env python3
"""Make a custom TriadaOS desktop wallpaper.

Usage:
    python make_wall.py IMAGE [--out wall.raw] [--preview preview.png]
    python make_wall.py --default [--out wall.raw] [--preview preview.png]

Output is a 320x170 RGB565 little-endian raw file (108800 bytes) ready for the
SD card at /triadaos/wall.raw.  TriadaOS pre-dims it on load so the clock and
widgets stay readable; use a dark, not-too-busy picture for best results.
"""
import argparse
import sys

try:
    from PIL import Image, ImageDraw, ImageFilter
except ImportError:
    sys.exit("Pillow is required: pip install pillow")

W, H = 320, 170


def pack_rgb565(img: Image.Image, dither: bool = True) -> bytes:
    """RGB image -> RGB565 little-endian bytes with optional Floyd-Steinberg dithering."""
    rgb = img.convert("RGB")
    px = rgb.load()
    out = bytearray()
    for y in range(H):
        for x in range(W):
            r, g, b = px[x, y]
            # quantise to 5/6/5 bits, distributing the error to neighbours
            def q(v, bits):
                step = 255 // ((1 << bits) - 1)
                levels = (1 << bits) - 1
                qi = min(levels, max(0, (v + step // 2) // step))
                return qi, v - qi * step

            rq, re = q(r, 5)
            gq, ge = q(g, 6)
            bq, be = q(b, 5)
            val = (rq << 11) | (gq << 5) | bq
            out += int(val).to_bytes(2, "little")
            if dither:
                for dx, dy, f in ((1, 0, 7 / 16), (-1, 1, 3 / 16), (0, 1, 5 / 16), (1, 1, 1 / 16)):
                    nx, ny = x + dx, y + dy
                    if 0 <= nx < W and 0 <= ny < H:
                        nr, ng, nb = px[nx, ny]
                        px[nx, ny] = (
                            min(255, max(0, int(nr + re * f))),
                            min(255, max(0, int(ng + ge * f))),
                            min(255, max(0, int(nb + be * f))),
                        )
    return bytes(out)


def cover_resize(img: Image.Image) -> Image.Image:
    src_w, src_h = img.size
    scale = max(W / src_w, H / src_h)
    nw, nh = max(W, int(round(src_w * scale))), max(H, int(round(src_h * scale)))
    img = img.resize((nw, nh), Image.LANCZOS)
    left = (nw - W) // 2
    top = (nh - H) // 2
    return img.crop((left, top, left + W, top + H))


def make_default() -> Image.Image:
    """TriadaOS wallpaper: flat dark grid with a thin corner bracket."""
    img = Image.new("RGB", (W, H), (8, 11, 16))
    d = ImageDraw.Draw(img)
    for gy in range(8, H, 16):
        for gx in range(8, W, 16):
            d.point((gx, gy), fill=(26, 34, 46))
    # corner brackets (thin, 1 px)
    c = (52, 74, 104)
    d.line((W - 34, 10, W - 10, 10), fill=c)
    d.line((W - 10, 10, W - 10, 30), fill=c)
    d.line((10, H - 30, 10, H - 10), fill=c)
    d.line((10, H - 10, 34, H - 10), fill=c)
    return img


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("image", nargs="?", help="source image (PNG/JPG/...)")
    ap.add_argument("--default", action="store_true", help="generate the built-in design")
    ap.add_argument("--out", default="wall.raw", help="output raw file (default: wall.raw)")
    ap.add_argument("--preview", default=None, help="optional PNG preview path")
    ap.add_argument("--no-dither", action="store_true", help="disable Floyd-Steinberg dithering")
    args = ap.parse_args()

    if args.default:
        img = make_default()
    elif args.image:
        img = cover_resize(Image.open(args.image))
    else:
        ap.error("give an image path or --default")

    raw = pack_rgb565(img, dither=not args.no_dither)
    with open(args.out, "wb") as f:
        f.write(raw)
    print(f"wrote {args.out}: {len(raw)} bytes")

    if args.preview:
        # decode what the device will show (before its own dim overlay)
        prev = Image.new("RGB", (W, H))
        pp = prev.load()
        for i in range(W * H):
            v = int.from_bytes(raw[i * 2:i * 2 + 2], "little")
            pp[i % W, i // W] = (((v >> 11) & 31) * 255 // 31, ((v >> 5) & 63) * 255 // 63, (v & 31) * 255 // 31)
        prev.resize((W * 2, H * 2), Image.NEAREST).save(args.preview)
        print(f"wrote {args.preview}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
