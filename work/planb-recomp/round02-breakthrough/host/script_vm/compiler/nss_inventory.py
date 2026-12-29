#!/usr/bin/env python3
"""Ticket 42 (T58.1) redacted NSS static inventory CLI.

Scans only the source files present in ``--source`` and emits a deterministic
JSON report with entry points, branches, loops, dynamic segments, unknown
statements, construct counts, and byte-coverage intervals.  Raw source text,
comments, literal strings, identifiers, and rejection detail strings are never
written to the report.
"""

from __future__ import annotations

import argparse
import sys
from pathlib import Path
from typing import Optional

sys.dont_write_bytecode = True

HERE = Path(__file__).resolve().parent
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))

from script_compile import (  # noqa: E402
    _write_json,
    build_inventory,
    normalize_encoding_arg,
)


def build_arg_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description=(
            "Static NSS inventory (ticket 42): redacted JSON coverage report "
            "for exactly the provided source files."
        )
    )
    parser.add_argument("--source", required=True, help="source directory")
    parser.add_argument("--report", required=True, help="inventory JSON path")
    parser.add_argument(
        "--order",
        choices=("normal", "reverse"),
        default="normal",
        help="raw directory enumeration order (canonical report is identical)",
    )
    parser.add_argument(
        "--encoding",
        type=normalize_encoding_arg,
        default="auto",
        help="auto (default), 936/gbk, or 932/sjis",
    )
    return parser


def main(argv: Optional[list[str]] = None) -> int:
    args = build_arg_parser().parse_args(argv)
    try:
        report = build_inventory(
            Path(args.source),
            order=args.order,
            requested_encoding=args.encoding,
        )
        _write_json(Path(args.report), report)
    except (OSError, ValueError) as exc:
        print(f"NSS inventory failed: {exc}", file=sys.stderr)
        return 2
    totals = report["totals"]
    print(
        "NSS inventory complete: "
        f"sources={totals['scripts']} "
        f"compiled={totals['compiled']} "
        f"rejected={totals['rejected']} "
        f"entries={totals['entries']} "
        f"branches={totals['branches']} "
        f"loops={totals['loops']} "
        f"unknown={totals['unknown_statements']}"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
