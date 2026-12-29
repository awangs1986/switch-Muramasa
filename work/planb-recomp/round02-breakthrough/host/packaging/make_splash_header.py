#!/usr/bin/env python3
"""
Convert a custom 16:9 splash artwork into a 1280x720 JPEG and an optional
C byte-array header (boot_splash_jpg.h) for embedding into switch_main.c
with -DB04_EMBED_BOOT_SPLASH=1.

Alternatively, copy the generated 1280x720 boot_splash.jpg directly to
sdmc:/muramasa/boot_splash.jpg without recompiling.
"""
import argparse
from pathlib import Path
from PIL import Image


def main():
    ap = argparse.ArgumentParser(description="Generate 1280x720 Switch boot splash JPEG and C header")
    ap.add_argument("--input", required=True, type=Path, help="Input image (JPG/PNG)")
    ap.add_argument("--jpg-out", required=True, type=Path, help="Output 1280x720 JPEG path")
    ap.add_argument("--header-out", type=Path, help="Optional output C header (boot_splash_jpg.h)")
    ap.add_argument("--quality", type=int, default=88, help="JPEG quality (default: 88)")
    args = ap.parse_args()

    im = Image.open(args.input).convert("RGB")
    im720 = im.resize((1280, 720), Image.Resampling.LANCZOS)
    args.jpg_out.parent.mkdir(parents=True, exist_ok=True)
    im720.save(args.jpg_out, "JPEG", quality=args.quality, optimize=True)
    data = args.jpg_out.read_bytes()
    print(f"Wrote {args.jpg_out} (1280x720, {len(data)} bytes)")

    if args.header_out:
        args.header_out.parent.mkdir(parents=True, exist_ok=True)
        with args.header_out.open("w", encoding="ascii") as f:
            f.write("/* Auto-generated 1280x720 JPEG boot splash screen */\n")
            f.write("#ifndef B04_BOOT_SPLASH_JPG_H\n#define B04_BOOT_SPLASH_JPG_H\n")
            f.write(f"static const unsigned int b04_boot_splash_jpg_len = {len(data)}u;\n")
            f.write("static const unsigned char b04_boot_splash_jpg[] = {\n")
            for i in range(0, len(data), 16):
                chunk = ",".join(f"0x{b:02x}" for b in data[i : i + 16])
                f.write("    " + chunk + (",\n" if i + 16 < len(data) else "\n"))
            f.write("};\n#endif\n")
        print(f"Wrote {args.header_out}")


if __name__ == "__main__":
    main()
