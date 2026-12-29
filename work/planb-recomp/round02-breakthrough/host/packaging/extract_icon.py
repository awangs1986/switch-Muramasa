#!/usr/bin/env python3
"""
Extract the highest-resolution RT_ICON from the user's legally owned
Muramasa_chs.exe and convert it into a 256x256 JPEG icon suitable for
Nintendo Switch NRO (elf2nro --icon) and NSP (control/icon_*.dat).

Usage:
    python extract_icon.py --exe path/to/Muramasa_chs.exe --out muramasa_icon.jpg
"""
import argparse
import io
import struct
from pathlib import Path
from PIL import Image


def extract_best_icon(exe_path: Path) -> Image.Image:
    data = exe_path.read_bytes()
    pe_off = struct.unpack_from("<I", data, 0x3C)[0]
    num_sec = struct.unpack_from("<H", data, pe_off + 6)[0]
    opt_sz = struct.unpack_from("<H", data, pe_off + 20)[0]
    rsrc_rva, _ = struct.unpack_from("<II", data, pe_off + 24 + 96 + 16)
    sec_off = pe_off + 24 + opt_sz

    rsrc_raw = rsrc_base_rva = rsrc_base_raw = None
    for i in range(num_sec):
        o = sec_off + i * 40
        vsz, vrva, rsz, rptr = struct.unpack_from("<IIII", data, o + 8)
        if vrva <= rsrc_rva < vrva + max(vsz, rsz):
            rsrc_raw = rptr + (rsrc_rva - vrva)
            rsrc_base_rva = vrva
            rsrc_base_raw = rptr
            break

    if rsrc_raw is None:
        raise RuntimeError("No PE resource section found in executable")

    def read_dir(off: int):
        named, ided = struct.unpack_from("<HH", data, off + 12)
        return [
            struct.unpack_from("<II", data, off + 16 + i * 8)
            for i in range(named + ided)
        ]

    best_img = None
    best_score = -1
    for rtype, rptr in read_dir(rsrc_raw):
        if rtype == 3 and (rptr & 0x80000000):  # RT_ICON = 3
            for _iid, iptr in read_dir(rsrc_raw + (rptr & 0x7FFFFFFF)):
                if iptr & 0x80000000:
                    for _lang, lptr in read_dir(rsrc_raw + (iptr & 0x7FFFFFFF)):
                        drva, dsz = struct.unpack_from("<II", data, rsrc_raw + lptr)
                        raw = rsrc_base_raw + (drva - rsrc_base_rva)
                        blob = data[raw : raw + dsz]
                        if blob[:8] == b"\x89PNG\r\n\x1a\n":
                            im = Image.open(io.BytesIO(blob)).convert("RGBA")
                            score = im.size[0] * im.size[1] * 100
                        else:
                            _hdr, w, h2, planes, bpp = struct.unpack_from("<IiiHH", blob, 0)
                            h = abs(h2) // 2
                            ico_hdr = struct.pack("<HHH", 0, 1, 1)
                            ico_ent = struct.pack(
                                "<BBBBHHII",
                                w if w < 256 else 0,
                                h if h < 256 else 0,
                                0, 0, planes, bpp, len(blob), 22,
                            )
                            im = Image.open(io.BytesIO(ico_hdr + ico_ent + blob)).convert("RGBA")
                            score = w * h * bpp
                        if score > best_score:
                            best_score = score
                            best_img = im

    if best_img is None:
        raise RuntimeError("No RT_ICON resource found in executable")
    return best_img


def main():
    ap = argparse.ArgumentParser(description="Extract 256x256 Switch JPEG icon from Muramasa_chs.exe")
    ap.add_argument("--exe", required=True, type=Path, help="Path to Muramasa_chs.exe")
    ap.add_argument("--out", required=True, type=Path, help="Output 256x256 JPEG path")
    args = ap.parse_args()

    best = extract_best_icon(args.exe)
    bg = Image.new("RGBA", best.size, (18, 12, 16, 255))
    comp = Image.alpha_composite(bg, best).convert("RGB")
    icon256 = comp.resize((256, 256), Image.Resampling.LANCZOS)
    args.out.parent.mkdir(parents=True, exist_ok=True)
    icon256.save(args.out, "JPEG", quality=92, optimize=True)
    print(f"Saved 256x256 Switch icon: {args.out} ({args.out.stat().st_size} bytes)")


if __name__ == "__main__":
    main()
