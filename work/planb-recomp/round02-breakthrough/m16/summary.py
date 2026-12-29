"""Read M16 logs only. One output row per recorded sample, no extrapolation."""
import argparse
import csv
from pathlib import Path
import re
import sys


def samples(path):
    run = 0
    mount = {}
    phases = {}
    with path.open(encoding="utf-8", errors="replace") as f:
        for line_no, line in enumerate(f, 1):
            item = re.search(r"\b(P2_PHASE|M16_MOUNT|M16_STATS)\s+(.+)", line)
            if not item:
                continue
            kind, payload = item.groups()
            fields = dict(re.findall(r"(\w+)=([^\s]+)", payload))
            if kind == "P2_PHASE":
                stage = fields.get("stage")
                if stage == "main":
                    phases, mount = {}, {}
                if stage in ("first_white_csa", "first_title_cg"):
                    phases[stage+"_ms"] = fields.get("t_ms", "")
            elif kind == "M16_MOUNT":
                run += 1
                mount = fields
            else:
                yield dict(log=str(path), run=run, line=line_no, **phases) | mount | fields


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("logs", type=Path, nargs="+")
    args = ap.parse_args()
    rows = [r for path in args.logs for r in samples(path)]
    if not rows:
        ap.error("no M16_STATS samples; inspect mode, pack and capture logs")
    writer = csv.DictWriter(sys.stdout, fieldnames=list(dict.fromkeys(k for r in rows for k in r)))
    writer.writeheader()
    writer.writerows(rows)
    if any(r.get("bad", "0") != "0" or r.get("invalid", "0") != "0" for r in rows):
        print("M16 errors present; do not enable cache", file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
