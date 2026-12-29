"""Build isolated shader sources and a reference from the pinned T15 checkout."""
import argparse
import hashlib
from pathlib import Path
import re
import subprocess

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
KERNELS = """b04_blit_mul b04_blit_mix b04_blit_px_mul b04_blit_px_blend
b04_blit_px_add b04_b52_lerp b04_b52_mul b04_b52_pair_421 b04_b52_one_421
b04_b422_bilerp b04_b422_pair b04_b422_one""".split()


def pinned(name, expected):
    data = (ROOT / name).read_bytes().replace(b"\r\n", b"\n")
    if hashlib.sha256(data).hexdigest() != expected:
        raise ValueError("Use clean T15 57fd28c reference for " + name)
    return data.decode("utf-8")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--uam", required=True, type=Path)
    args = parser.parse_args()
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    src = pinned("b04_probe.c", "b4aa63a38a11a2168b96e28d9b2bbbec29bc9649f53d7a636dd0d81242126e96")
    add = pinned("host/t14_add_native.inc", "c4925ac5c741be87dbdd2d10b73b7b911692524243237b18db84c375d6da8d43")
    pinned("host/gpu/blend_rows.h", "caca04f925fdaf0e86365043464e027ec974585dfe15539b846b390cbad589d9")
    t11 = pinned("host/gpu/t11.h", "83672b88ad84d367f14c2e73f0546f5d5284aca770451df5ace121f5b3e8f2d4")
    # Import only the two POD definitions. t11.h also includes live worker state.
    refs = [t11[t11.index("typedef struct {"):t11.index("} T11Draw;")+len("} T11Draw;")]]
    for name in KERNELS:
        matches = re.findall(r"^static B04_ALWAYS_INLINE (?:void|uint32_t) " + name +
                             r"\([^;]+?\)\s*\{.*?^\}", src, re.M | re.S)
        if len(matches) != 1:
            raise ValueError("ambiguous reference " + name)
        refs.append(matches[0].replace("B04_ALWAYS_INLINE", "inline"))
    refs.append("enum { T14_SOLID, T14_PAGE, T14_LINEAR };")
    refs.append(add)
    (out / "reference.inc").write_text("\n".join(refs), encoding="utf-8")
    shader = HERE / "effects.comp"
    gl = shader.read_text(encoding="utf-8")
    if gl.count("// BEGIN SHARED") != 1 or gl.count("// END SHARED") != 1:
        raise ValueError("missing shared kernel")
    common = gl.split("// BEGIN SHARED")[1].split("// END SHARED")[0]
    hlsl = """#define V4 uint4
StructuredBuffer<uint> cmd : register(t0);
StructuredBuffer<uint> tex : register(t1);
StructuredBuffer<uint> initialPx : register(t2);
RWStructuredBuffer<uint> resultPx : register(u0);
""" + common + """
[numthreads(16,8,1)]
void main(uint3 xy:SV_DispatchThreadID) { shadeCanvas(xy.x,xy.y); }
"""
    (out / "effects.hlsl").write_text(hlsl, encoding="ascii")
    # Deliberately break preservation of destination alpha, outside the positive run.
    if hlsl.count("outPx.w=d.w;") != 1:
        raise ValueError("missing mask negative control")
    neg = out / "negative"
    neg.mkdir()
    (neg / "effects.hlsl").write_text(hlsl.replace("outPx.w=d.w;", "outPx.w=0u;"),
                                      encoding="ascii")
    module = out / "effects.dksh"
    subprocess.run([str(args.uam), "-s", "comp", "-o", str(module), str(shader)], check=True)
    if not module.stat().st_size:
        raise ValueError("empty module")
    print("DKSH", module.stat().st_size, hashlib.sha256(module.read_bytes()).hexdigest())


if __name__ == "__main__":
    main()
