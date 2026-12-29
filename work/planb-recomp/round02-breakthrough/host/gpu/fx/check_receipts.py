"""Compare ordered tags and require clean guest-marker completion, not just exit 0."""
import argparse
import json
from pathlib import Path
import re

ROOT = Path(__file__).resolve().parent
STATUS = "PASS cases=54 bytes=127401984 bad_bytes=0"


def require(condition, message):
    if not condition:
        raise ValueError(message)


def verify(pc, nx, run):
    require(run["mode"] == "Headless" and run["exitCode"] == 0 and
            run["timedOut"] is False and run["windowHandleObserved"] is False,
            "unexpected launcher status")
    require("RYUBING_DEBUG_STOP reason=guest-marker" in nx, "missing stop reason")
    require(pc.splitlines().count(STATUS) == 1 and
            "PASS negative control detected alpha error" in pc, "desktop incomplete")
    require(nx.count("FXPACK " + STATUS) == 1 and "FXPACK FAIL" not in nx, "NRO incomplete")
    names = re.findall(r"^ok=([^\s]+) layers=[0-9]+$", pc, re.M)
    guest = re.findall(r"FXPACK OK ([0-9]+) ([^\s]+)", nx)
    require(len(names) == 54 and len(set(names)) == 54, "desktop case list")
    require(guest == [(str(i), name) for i, name in enumerate(names, 1)],
            "missing, duplicate or reordered case")
    require(nx.index("FXPACK OK 54 ") < nx.index("FXPACK " + STATUS) <
            nx.index("RYUBING_DEBUG_STOP reason=guest-marker"), "wrong completion order")


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--run", type=Path, help="fresh Ryubing launcher directory")
    p.add_argument("--pc", type=Path, default=ROOT / "d3d11.txt")
    a = p.parse_args()
    pc = a.pc.read_text(encoding="utf-8-sig")
    if a.run:
        nx = (a.run / "stdout.log").read_text(encoding="utf-8-sig", errors="replace")
        run = json.loads((a.run / "result.json").read_text(encoding="utf-8-sig"))
    else:
        nx = (ROOT / "ryubing.txt").read_text(encoding="utf-8-sig")
        run = json.loads(nx.splitlines()[2])
        dk, nro = nx.splitlines()[1].split()[0], nx.splitlines()[0].split()[0]
        require(dk.lower() in pc.lower() and nro.lower() in pc.lower(), "build mismatch")
    verify(pc, nx, run)
    print("PASS 54 matching ordered cases, clean marker exit, negative control detected")


if __name__ == "__main__":
    main()
