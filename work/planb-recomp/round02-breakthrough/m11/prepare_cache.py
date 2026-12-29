"""M11. Build a bounded, read-only boot pack from the user's own data on PC."""
from __future__ import annotations

import argparse
from collections import Counter
import ctypes as ct
import hashlib
import json
import os
from pathlib import Path
import re
import struct
import sys
import tempfile
import zlib

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
sys.path.insert(0, str(ROOT.parents[2] / "tools"))
from npa_probe import NpaError, read_archive, read_entry  # noqa: E402

MAGIC = b"M11PACK1"
ARCHIVES = {"nss": 1, "system": 2}
MAX_SOURCE = 64 << 20
MAX_BODY = 32 << 20
MAX_MEMBER = 16 << 20
RECORD = struct.Struct("<8I")
WORD = struct.Struct("<B31s")
HEADER = struct.Struct("<8s10I")
REWRITE_ABI = 1
IDENT = re.compile(rb"[A-Za-z_][A-Za-z0-9_]{5,30}")


def fingerprint(path: Path) -> tuple[int, int, str]:
    crc = total = 0
    sha = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(262144), b""):
            total += len(chunk)
            if total > MAX_SOURCE:
                raise ValueError(f"{path.name} exceeds 64 MiB source budget")
            sha.update(chunk)
            crc = zlib.crc32(chunk, crc)
    return total, crc, sha.hexdigest()


def horizontal(path: Path):
    lib = ct.CDLL(str(path.resolve(strict=True)))
    lib.m11_rewrite_abi.restype = ct.c_uint32
    if lib.m11_rewrite_abi() != REWRITE_ABI:
        raise ValueError("Rebuild the M11 horizontal helper from the same checkout")
    fn = lib.m11_rewrite
    fn.argtypes = [ct.c_char_p, ct.c_uint32, ct.c_void_p, ct.c_uint32]
    fn.restype = ct.c_uint32

    def rewrite(src: bytes) -> bytes:
        dest = ct.create_string_buffer(len(src) + len(src)//4 + 64)
        n = fn(src, len(src), dest, len(dest))
        if not n or n > len(dest):
            raise ValueError("horizontal conversion failed")
        return dest.raw[:n]
    return rewrite


def dictionary(counts: Counter) -> bytes:
    # One candidate per prefix bucket, identical formula in m11_cache.inc.
    chosen = {}
    for word, freq in counts.items():
        bucket = ((int.from_bytes(word[:4], "little") * 2654435761) & 0xffffffff) >> 20
        score = (freq * (len(word) - 4), word)
        if bucket not in chosen or score > chosen[bucket]:
            chosen[bucket] = score
    return b"".join(WORD.pack(len(w), w) for _, (_, w) in sorted(chosen.items()))


def publish(dst: Path, chunks: tuple[bytes, ...]) -> None:
    # Immutable named generation. Never replace an existing game file or pack.
    with tempfile.NamedTemporaryFile(dir=dst.parent, delete=False) as tmp:
        name = Path(tmp.name)
        try:
            for chunk in chunks:
                tmp.write(chunk)
            tmp.flush()
            os.fsync(tmp.fileno())
        except BaseException:
            tmp.close()
            name.unlink(missing_ok=True)
            raise
    try:
        if dst.exists():
            raise FileExistsError(dst)
        name.rename(dst)
    finally:
        name.unlink(missing_ok=True)


def build(game: Path, dest: Path, archive: str, limit: int, rewrite) -> dict:
    source = game / (archive + ".npa")
    size, crc, sha = fingerprint(source)
    info, entries = read_archive(source)
    if not entries or info["directory_bytes"] > 4 << 20:
        raise ValueError("unsupported directory")
    table_text = (ROOT / "npa_decoder_table.inc").read_text(encoding="ascii")
    table = bytes(map(int, re.findall(r"\d+", table_text.split("{", 1)[1].split("}", 1)[0])))
    if len(table) != 256 or len(set(table)) != 256:
        raise ValueError("invalid source decoder table")
    index = bytearray(len(entries) * RECORD.size)
    payload = bytearray()
    counts = Counter()
    skipped = Counter()
    used = converted = 0
    # Keep the original directory ordinal even when prioritising boot scripts.
    def priority(pair):
        i, ent = pair
        base = ent.raw_name.lower().replace(b"\\", b"/").split(b"/")[-1]
        return (base.startswith(b"m"), i)
    for i, ent in sorted(enumerate(entries), key=priority):
        if ent.kind != 2:
            continue
        base = ent.raw_name.lower().replace(b"\\", b"/").split(b"/")[-1]
        if not base.endswith((b".nss", b".ini", b".cfg", b".txt", b".csv")):
            skipped["non_text"] += 1
            continue
        if not (0 < ent.size <= MAX_MEMBER and 0 < ent.unpacked_size <= MAX_MEMBER):
            skipped["member_limit"] += 1
            continue
        try:
            raw = read_entry(source, info, ent, table)
        except NpaError:
            skipped["decode_declined"] += 1
            continue
        story = base.startswith(b"m") and base.endswith(b".nss")
        data = rewrite(raw) if story and rewrite else raw
        changed = int(data != raw)
        if len(data) > MAX_MEMBER or len(index)+len(payload)+len(data)+4096*WORD.size > limit:
            skipped["budget"] += 1
            continue
        RECORD.pack_into(index, i*RECORD.size, ent.offset, ent.size, len(raw),
                         len(payload), len(data), zlib.crc32(data), changed, 0)
        if archive == "nss":
            for match in IDENT.finditer(data):
                token = match.group()
                if token in counts or len(counts) < 65536:
                    counts[token] += 1
        payload.extend(data)
        used += 1
        converted += changed
    if not used:
        raise ValueError(f"{archive}: no eligible text members, no pack written")
    if fingerprint(source) != (size, crc, sha):
        raise ValueError("archive changed while building")
    words = dictionary(counts)
    body = bytes(index) + words + bytes(payload)
    meta = (MAGIC, ARCHIVES[archive], size, crc, len(entries), RECORD.size,
            len(words)//WORD.size, len(payload), zlib.crc32(body), REWRITE_ABI)
    header = HEADER.pack(*meta, zlib.crc32(HEADER.pack(*meta, 0)[:-4]))
    publish(dest / f"{archive}.m11", (header, body))
    return dict(archive=archive, source_sha256=sha, source_bytes=size, source_crc32=crc,
                members=used, converted=converted, skipped=dict(skipped),
                words=len(words)//WORD.size, pack_bytes=len(header)+len(body),
                pack_sha256=hashlib.sha256(header+body).hexdigest())


def main() -> None:
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--game", required=True, type=Path)
    p.add_argument("--out", required=True, type=Path, help="New, non-existing generation directory")
    p.add_argument("--archive", choices=ARCHIVES, action="append")
    p.add_argument("--budget-mib", type=int, choices=range(4, 33), default=32)
    p.add_argument("--horizontal-dll", type=Path, help="Optional local C rewrite bridge")
    args = p.parse_args()
    game, dest = args.game.resolve(strict=True), args.out.resolve()
    if game == dest or game in dest.parents:
        p.error("build outside the game root")
    rewrite = horizontal(args.horizontal_dll) if args.horizontal_dll else None
    dest.mkdir(parents=True, exist_ok=False)
    result = [build(game, dest, a, args.budget_mib << 20, rewrite)
              for a in dict.fromkeys(args.archive or ["nss"])]
    manifest = json.dumps({"version": 1, "packs": result}, indent=2)
    publish(dest / "manifest.json", ((manifest + "\n").encode(),))
    print(manifest)


if __name__ == "__main__":
    main()
