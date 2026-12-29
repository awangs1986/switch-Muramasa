"""Prepare isolated T29-B shader artifacts and desktop D3D11 translation.

The GLSL compute shader is compiled with the project's existing uam.exe.  Only
the shared arithmetic block is copied into the HLSL translation used by the
optional headless D3D11 differential harness, so both paths cannot drift.
"""
import argparse
import hashlib
from pathlib import Path
import subprocess

HERE = Path(__file__).resolve().parent


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", required=True, type=Path)
    ap.add_argument("--uam", required=False, type=Path)
    args = ap.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=True)
    comp = HERE / "t29b_add.comp"
    text = comp.read_text(encoding="utf-8")
    if text.count("// BEGIN SHARED") != 1 or text.count("// END SHARED") != 1:
        raise ValueError("missing shared block in t29b_add.comp")
    shared = text.split("// BEGIN SHARED", 1)[1].split("// END SHARED", 1)[0]
    hlsl = """#define V4 uint4
StructuredBuffer<uint> cmd : register(t0);
StructuredBuffer<uint> src : register(t1);
StructuredBuffer<uint> beforePx : register(t2);
RWStructuredBuffer<uint> afterPx : register(u0);
""" + shared + """
[numthreads(64,1,1)]
void main(uint3 xy:SV_DispatchThreadID) { t29b_apply(xy.x); }
"""
    (out / "t29b_add.hlsl").write_text(hlsl, encoding="ascii")
    if args.uam:
        dksh = out / "t29b_add.dksh"
        subprocess.run([str(args.uam), "-s", "comp", "-o", str(dksh), str(comp)],
                       check=True)
        if not dksh.is_file() or dksh.stat().st_size == 0:
            raise RuntimeError("empty dksh")
        print("DKSH", dksh.stat().st_size,
              hashlib.sha256(dksh.read_bytes()).hexdigest())
    print("HLSL", (out / "t29b_add.hlsl").stat().st_size)


if __name__ == "__main__":
    main()
