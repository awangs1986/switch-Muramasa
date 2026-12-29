#!/usr/bin/env python3
"""
Package a compiled Switch AArch64 ELF (muramasa.elf) into a standalone,
installable Nintendo Switch HOME Menu NSP (full-memory Application mode,
no Title Takeover / holding R required).

Prerequisites:
  - devkitPro tools: elf2nso, npdmtool, nacptool
  - hacBrewPack (v3.05+, https://github.com/rlaphoenix/hacBrewPack)
  - User's own Switch prod.keys (dumped from their console)
  - 256x256 JPEG icon (e.g. extracted via extract_icon.py)

Usage:
    python build_nsp.py \\
        --elf path/to/muramasa.elf \\
        --icon path/to/muramasa_icon.jpg \\
        --keys path/to/prod.keys \\
        --devkitpro /opt/devkitpro \\
        --hacbrewpack path/to/hacbrewpack \\
        --out Muramasa_AR54.nsp
"""
import argparse
import hashlib
import json
import re
import shutil
import subprocess
import tempfile
from pathlib import Path


def filter_hacbrewpack_keys(raw_keys: str) -> str:
    """
    hacBrewPack v3.05 strictly validates 32-hex-digit keys and aborts on newer
    firmware keys that have non-standard lengths. Keep only the standard
    application/header keys required by hacBrewPack.
    """
    clean = []
    for line in raw_keys.splitlines():
        s = line.strip()
        if "=" not in s or s.startswith("#"):
            continue
        k, v = [p.strip() for p in s.split("=", 1)]
        if k == "header_key" and re.fullmatch(r"[0-9a-fA-F]{64}", v):
            clean.append(f"{k} = {v}")
        elif re.fullmatch(r"(key_area_key_application|master_key)_[0-9a-fA-F]{2}", k) and re.fullmatch(r"[0-9a-fA-F]{32}", v):
            clean.append(f"{k} = {v}")
    return "\n".join(clean) + "\n"


def main():
    ap = argparse.ArgumentParser(description="Build standalone Switch HOME Menu NSP for Muramasa")
    ap.add_argument("--elf", required=True, type=Path, help="Compiled AArch64 ELF (muramasa.elf)")
    ap.add_argument("--icon", required=True, type=Path, help="256x256 JPEG icon")
    ap.add_argument("--keys", required=True, type=Path, help="Path to user's prod.keys")
    ap.add_argument("--devkitpro", required=True, type=Path, help="devkitPro root directory")
    ap.add_argument("--hacbrewpack", required=True, type=Path, help="Path to hacbrewpack executable")
    ap.add_argument("--out", required=True, type=Path, help="Output .nsp path")
    ap.add_argument("--title-id", default="0100b04000540000", help="16-hex-digit Title ID")
    ap.add_argument("--title", default="装甲恶鬼村正", help="UTF-8 HOME Menu display title")
    ap.add_argument("--publisher", default="Muramasa Switch Port", help="NACP publisher string")
    ap.add_argument("--version", default="AR54", help="NACP display version")
    args = ap.parse_args()

    tid = args.title_id.lower().removeprefix("0x")
    if not re.fullmatch(r"[0-9a-f]{16}", tid):
        raise SystemExit(f"Invalid --title-id: {args.title_id}")

    tools_bin = args.devkitpro / "tools" / "bin"
    ext = ".exe" if (tools_bin / "elf2nso.exe").exists() else ""
    elf2nso = tools_bin / f"elf2nso{ext}"
    npdmtool = tools_bin / f"npdmtool{ext}"
    nacptool = tools_bin / f"nacptool{ext}"
    npdm_template = Path(__file__).resolve().parent / "muramasa_npdm.json"

    with tempfile.TemporaryDirectory(prefix="muramasa_nsp_") as td:
        work = Path(td)
        exefs = work / "exefs"
        ctrl = work / "control"
        nca_out = work / "nca_out"
        nsp_out = work / "nsp_out"
        for d in (exefs, ctrl, nca_out, nsp_out):
            d.mkdir(parents=True)

        # 1. ELF -> NSO (exefs/main)
        subprocess.run([str(elf2nso), str(args.elf), str(exefs / "main")], check=True)

        # 2. JSON -> NPDM (exefs/main.npdm)
        cfg = json.loads(npdm_template.read_text(encoding="utf-8"))
        cfg["title_id"] = "0x" + tid
        cfg["title_id_range_min"] = "0x" + tid
        cfg["title_id_range_max"] = "0x" + tid
        npdm_json = work / "muramasa.json"
        npdm_json.write_text(json.dumps(cfg, indent=2), encoding="utf-8")
        subprocess.run([str(npdmtool), str(npdm_json), str(exefs / "main.npdm")], check=True)

        # 3. NACP + UTF-8 title patch + multi-language icons
        nacp_p = ctrl / "control.nacp"
        subprocess.run(
            [str(nacptool), "--create", "Muramasa", args.publisher, args.version, str(nacp_p), f"--titleid={tid}"],
            check=True,
        )
        nacp = bytearray(nacp_p.read_bytes())
        t_bytes = args.title.encode("utf-8")[:0x1FF]
        p_bytes = args.publisher.encode("utf-8")[:0xFF]
        for slot in range(16):
            off = slot * 0x300
            nacp[off : off + 0x200] = t_bytes + b"\x00" * (0x200 - len(t_bytes))
            nacp[off + 0x200 : off + 0x300] = p_bytes + b"\x00" * (0x100 - len(p_bytes))
        nacp_p.write_bytes(nacp)

        for lang in ("AmericanEnglish", "Japanese", "SimplifiedChinese", "TraditionalChinese"):
            shutil.copyfile(args.icon, ctrl / f"icon_{lang}.dat")

        # 4. Filtered temporary keys -> hacBrewPack -> NSP
        keys_tmp = work / "prod.keys"
        keys_tmp.write_text(filter_hacbrewpack_keys(args.keys.read_text(encoding="utf-8", errors="replace")), encoding="ascii")
        subprocess.run(
            [
                str(args.hacbrewpack),
                "-k", str(keys_tmp),
                "--titleid", tid,
                "--exefsdir", str(exefs),
                "--controldir", str(ctrl),
                "--ncadir", str(nca_out),
                "--nspdir", str(nsp_out),
                "--noromfs", "--nologo", "--nopatchnacplogo",
            ],
            cwd=str(work),
            check=True,
        )

        nsps = list(nsp_out.glob("*.nsp"))
        if len(nsps) != 1:
            raise RuntimeError(f"Expected 1 NSP in {nsp_out}, found {nsps}")
        args.out.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(nsps[0], args.out)
        sha = hashlib.sha256(args.out.read_bytes()).hexdigest()
        print(f"Built NSP: {args.out} ({args.out.stat().st_size} bytes, sha256={sha})")


if __name__ == "__main__":
    main()
