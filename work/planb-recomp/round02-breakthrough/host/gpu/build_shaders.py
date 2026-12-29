from pathlib import Path
import argparse
import subprocess

base = Path(__file__).resolve().parent
p = argparse.ArgumentParser()
p.add_argument("--uam", required=True)
p.add_argument("--out", required=True, type=Path)
p.add_argument("--fsr", type=Path)
args = p.parse_args()
out = args.out.resolve()
out.mkdir(parents=True, exist_ok=True)

def compile_shader(stage, source, dst):
    subprocess.run([args.uam, "-s", stage, "-o", str(dst), str(source)],
                   check=True)
    if not dst.is_file() or dst.stat().st_size == 0:
        raise RuntimeError(f"empty module: {dst}")

compile_shader("frag", base / "cursor.frag", out / "cursor.dksh")
compile_shader("comp", base / "blend_batch.comp", out / "blend_batch.dksh")
compile_shader("comp", base / "fx" / "effects.comp", out / "fx_effects.dksh")
compile_shader("comp", base / "fx" / "t29b_add.comp", out / "t29b_add.dksh")
compile_shader("vert", base / "fullscreen.vert", out / "fullscreen.dksh")
template = (base / "scale.frag.in").read_text(encoding="utf-8")
headers = ""
if args.fsr:
    headers = "\n".join((args.fsr / name).read_text(encoding="utf-8-sig")
                         for name in ("ffx_a.h", "ffx_fsr1.h"))

for w, h in ((1280, 720), (1920, 1080)):
    for mode, name in enumerate(("exact", "linear", "easu", "rcas")):
        if mode >= 2 and not args.fsr:
            continue
        defs = [f"#define MODE {mode}", f"#define OUT_W {w}",
                f"#define OUT_H {h}"]
        if mode >= 2:
            defs += ["#define A_GPU 1", "#define A_GLSL 1",
                     "#define FSR_EASU_F 1" if mode == 2 else "#define FSR_RCAS_F 1"]
        text = template.replace("// @OPTIONS@", "\n".join(defs))
        text = text.replace("// @AMD_HEADERS@", headers if mode >= 2 else "")
        frag = out / f"scale_{name}_{h}.frag"
        frag.write_text(text, encoding="utf-8")
        compile_shader("frag", frag, out / f"scale_{name}_{h}.dksh")

# Embed exactly the modules from this invocation, including the basic-only case.
names = ["fullscreen", "cursor", "blend_batch", "fx_effects", "t29b_add"]
for h in (720, 1080):
    for variant in (["exact", "linear", "easu", "rcas"] if args.fsr else ["exact", "linear"]):
        names.append(f"scale_{variant}_{h}")
with (out / "gpu_shaders.h").open("w", encoding="ascii") as f:
    f.write("#pragma once\n")
    for name in names:
        data = (out / (name + ".dksh")).read_bytes()
        f.write(f"static const unsigned char code_{name}[] = {{\n")
        for i in range(0, len(data), 24):
            f.write(",".join(str(x) for x in data[i:i+24]) + ",\n")
        f.write("};\n")
    if args.fsr:
        f.write("#define B04_HAVE_FSR1 1\n")
