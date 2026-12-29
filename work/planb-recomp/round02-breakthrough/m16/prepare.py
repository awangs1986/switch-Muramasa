"""Pack Win64 decoder captures without redistributing any game assets."""
from pathlib import Path
import argparse
import hashlib
import json
import struct
import zlib

HEADER = struct.Struct("<8s5I")
ENTRY = struct.Struct("<10I")
LIMIT = 512 << 20
MAX = 16 << 20


def encode(raw, codec):
    if codec == "lz4":
        import lz4.block
        payload = lz4.block.compress(raw, store_size=False)
        code = 1
    elif codec == "zlib":
        payload = zlib.compress(raw, 1)
        code = 2
    else:
        return 0, raw
    return (code, payload) if len(payload) < len(raw) else (0, raw)


def recipes(folder):
    # Each line is an observed, side-effect-free M3 scan (excluding ';').
    # Keep one full match per prefix. Never persist guest addresses.
    from collections import Counter
    counts = Counter()
    for path in sorted(folder.glob("tokens-*.txt")):
        with path.open("rb") as f:
            for token in f:
                token = token.rstrip(b"\r\n")
                if not 4 <= len(token) <= 120 or any(
                    c < 32 or c > 126 or c in b'";{\\' for c in token
                ):
                    continue
                counts[token] += 1
                if len(counts) >= 65536:
                    break
    table = bytearray(4096 * 256)
    for token, _ in counts.most_common():
        slot = ((int.from_bytes(token[:4], "little") * 2654435761) & 0xffffffff) >> 20
        pos = slot * 256
        if not table[pos] and token.strip():
            table[pos] = len(token)
            table[pos+1:pos+1+len(token)] = token
            cooked = token.replace(b" ", b"")
            table[pos+128] = len(cooked)
            table[pos+129:pos+129+len(cooked)] = cooked
    return bytes(table)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("captures", type=Path)
    ap.add_argument("output", type=Path)
    ap.add_argument("--codec", choices=("raw", "lz4", "zlib"), default="raw")
    ap.add_argument("--budget-mib", type=int, default=128)
    args = ap.parse_args()
    if not args.captures.is_dir() or not 1 <= args.budget_mib <= 512:
        ap.error("need an existing capture directory and 1..512 MiB")
    table = recipes(args.captures)
    index, data = bytearray(), bytearray()
    known, manifest = {}, []
    for path in sorted(args.captures.glob("image-*.bin")):
        if not 32 <= path.stat().st_size <= 32 + 2*MAX:
            raise ValueError(path)
        buf = path.read_bytes()
        magic, n, w, h, fmt, key, crc = struct.unpack_from("<8s6I", buf)
        src, raw = buf[32:32+n], buf[32+n:]
        if (magic != b"M16CAP01" or not 12 <= n <= MAX or len(src) != n
                or not 0 < w <= 4096 or not 0 < h <= 4096
                or fmt not in (1, 7, 257) or len(raw) != w*h*4 or len(raw) > MAX
                or zlib.crc32(src) != key or zlib.crc32(raw) != crc):
            raise ValueError(f"invalid or truncated capture {path}")
        digest = hashlib.sha256(src).hexdigest()
        signature = (w, h, fmt, hashlib.sha256(raw).hexdigest())
        if digest in known:
            if known[digest] != signature:
                raise ValueError(f"same encoded image has differing output: {path}")
            continue
        known[digest] = signature
        code, stored = encode(raw, args.codec)
        total = HEADER.size + len(table) + len(index) + ENTRY.size + len(data) + n + len(stored)
        if total > min(LIMIT, args.budget_mib << 20) or len(manifest) >= 4096:
            continue
        index.extend(ENTRY.pack(key,n,w,h,fmt,len(data),len(stored),code,crc,zlib.crc32(stored)))
        data.extend(src)
        data.extend(stored)
        manifest.append(dict(source=digest,width=w,height=h,fmt=fmt,raw_sha256=signature[3],
                             codec=code,stored=len(stored),capture=path.name))
    directory = bytearray()
    seen = set()
    for path in sorted(args.captures.glob("index-*.bin")):
        if not 16 < path.stat().st_size <= 400016:
            raise ValueError(path)
        body = path.read_bytes()
        if len(body) != 16 + 4*struct.unpack_from("<I", body, 4)[0]:
            raise ValueError(path)
        if body[:16] not in seen and len(directory)+len(body) <= 4 << 20:
            seen.add(body[:16])
            directory.extend(body)
    if not manifest and not any(table) and not directory:
        ap.error("no usable captures")
    meta = index + table
    head = HEADER.pack(b"M16PAK01",len(manifest),len(meta),len(data),zlib.crc32(meta),0)
    head = head[:-4] + struct.pack("<I",zlib.crc32(head[:-4]))
    args.output.mkdir(parents=True, exist_ok=False)
    out = args.output / "boot.m16"
    sha = hashlib.sha256()
    with out.open("xb") as f:
        for block in (head,meta,data):
            f.write(block)
            sha.update(block)
    if directory:
        with (args.output / "index.m16").open("xb") as f:
            f.write(struct.pack("<8sII", b"M16IDX01", len(directory), zlib.crc32(directory)))
            f.write(directory)
    report = dict(indices=len(seen), pack_sha256=sha.hexdigest(),bytes=out.stat().st_size,
                  recipes=sum(bool(x) for x in table[::256]),images=manifest)
    (args.output / "manifest.json").write_text(json.dumps(report,indent=2), encoding="utf-8")
    print(len(manifest), "images,", report["recipes"], "recipes,", report["bytes"], "bytes")


if __name__ == "__main__":
    main()
