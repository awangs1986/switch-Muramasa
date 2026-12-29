#!/usr/bin/env python3
"""Self-check for the T35 minimal SP35 compiler.

Run with ``python -B test_compiler.py``.  All synthetic inputs are generated at
runtime under D:/muramasa-t35/l09 (or T35_TMP_DIR) and are never committed.
The test validates Python read_pack and the independent Win64 C reader when the
MSVC toolchain is available in the environment.
"""

from __future__ import annotations

import hashlib
import json
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path
from typing import Any, Callable, Optional

sys.dont_write_bytecode = True

HERE = Path(__file__).resolve().parent
PACK = HERE.parent / "pack"
if str(PACK) not in sys.path:
    sys.path.insert(0, str(PACK))

from script_pack import read_pack  # noqa: E402

COMPILER = HERE / "script_compile.py"
PACK_C = PACK / "pack.c"
PACK_READER_C = PACK / "pack_reader.c"

# ---------------------------------------------------------------------------
# Synthetic fixtures (all independent of any game data)


ALPHA_TEXT = """// alpha synthetic script with GBK 注释 中文
/* block comment: "unclosed quote is harmless" and // slash
   nested /* inner GBK 内层 */ still outer */
var visible = 0
label start
read visible
jump_false done
show "你好，世界 // 不是注释 /* 仍保留 */ 乗"   // trailing comment 中文
wait_input
return
label done
return
"""

ALPHA_STRING = "你好，世界 // 不是注释 /* 仍保留 */ 乗"

BETA_TEXT = """// beta: 第二份独立脚本
/* nested /* 内层 */ outer */
var gate = 7
var last = 255
read gate
jump_false finish
show "第二段 // 引号内 /* 保留 */ 结束"
wait_input
return
label finish
return
"""

BETA_STRING = "第二段 // 引号内 /* 保留 */ 结束"

LITERAL_TEXT = """var visible = 0
read visible
show "value=$visible not expanded // keep /* keep */"
wait_input
return
"""

LITERAL_STRING = "value=$visible not expanded // keep /* keep */"

DUP_X_TEXT = "read 1\nreturn\n"
DUP_Y_TEXT = 'read 2\nshow "Y"\nreturn\n'

DYN_COND_TEXT = """var visible = 0
show "before"
jump_false (visible && ready)
wait_input
return
"""

UNSUPPORTED_TEXT = "read 0\nteleport target\nreturn\n"
DYN_SHOW_TEXT = "show $message\nreturn\n"
DYN_READ_TEXT = "read 0 + next\nreturn\n"
AMBIGUOUS_TEXT = "read 0 return\n"
TRUNCATED_STRING_TEXT = 'read 0\nshow "unterminated\nreturn\n'
MISSING_RETURN_TEXT = 'read 0\nshow "x"\n'
BAD_ENCODING_BYTES = b'read 0\nshow "\x81\x20"\nreturn\n'

SJIS_TEXT = """/* Shift-JIS 表 ｱｲｳ こんにちは */
var slot_a = 3
read slot_a
show "表 ｱｲｳ こんにちは // /* 保留 */"
return
"""

SJIS_STRING = "表 ｱｲｳ こんにちは // /* 保留 */"


def gbk(text: str) -> bytes:
    return text.encode("gbk")


def make_main_sources() -> dict[str, bytes]:
    return {
        "alpha.txt": gbk(ALPHA_TEXT),
        "nested/beta.nss": gbk(BETA_TEXT),
        "literal/literal.txt": gbk(LITERAL_TEXT),
        "negative/ambiguous.txt": gbk(AMBIGUOUS_TEXT),
        "negative/bad_encoding.txt": BAD_ENCODING_BYTES,
        "negative/dynamic_cond.txt": gbk(DYN_COND_TEXT),
        "negative/dynamic_read.txt": gbk(DYN_READ_TEXT),
        "negative/dynamic_show.txt": gbk(DYN_SHOW_TEXT),
        "negative/missing_return.txt": gbk(MISSING_RETURN_TEXT),
        "negative/truncated_string.txt": gbk(TRUNCATED_STRING_TEXT),
        "negative/unsupported.txt": gbk(UNSUPPORTED_TEXT),
        "x/dup.txt": gbk(DUP_X_TEXT),
        "y/dup.txt": gbk(DUP_Y_TEXT),
    }


# ---------------------------------------------------------------------------
# Test harness

class Failure(Exception):
    pass


class Harness:
    def __init__(self) -> None:
        self.cases = 0
        self.assertions = 0
        self.failures: list[tuple[str, str]] = []
        self.ctx: dict[str, Any] = {}

    def check(self, condition: bool, message: str) -> None:
        self.assertions += 1
        if not condition:
            raise Failure(message)

    def eq(self, actual: Any, expected: Any, message: str) -> None:
        self.assertions += 1
        if actual != expected:
            raise Failure(f"{message}: actual={actual!r} expected={expected!r}")

    def run_case(self, name: str, fn: Callable[[Path], None], root: Path) -> None:
        self.cases += 1
        try:
            fn(root)
        except Failure as exc:
            self.failures.append((name, str(exc)))
            print(f"FAIL {name}: {exc}")
        else:
            print(f"PASS {name}")


C = Harness()


def write_tree(root: Path, files: dict[str, bytes]) -> None:
    if root.exists():
        shutil.rmtree(root)
    for rel, data in files.items():
        target = root / Path(*rel.split("/"))
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(data)


def run_cli(
    source: Path,
    out: Path,
    manifest: Path,
    *,
    order: Optional[str] = None,
    encoding: Optional[str] = None,
) -> subprocess.CompletedProcess[str]:
    cmd = [
        sys.executable,
        "-B",
        str(COMPILER),
        "--source",
        str(source),
        "--out",
        str(out),
        "--manifest",
        str(manifest),
    ]
    if order is not None:
        cmd.extend(["--order", order])
    if encoding is not None:
        cmd.extend(["--encoding", encoding])
    result = subprocess.run(
        cmd,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        timeout=60,
    )
    C.check(
        result.returncode == 0,
        f"compiler exit={result.returncode} cmd={cmd} stderr={result.stderr!r} stdout={result.stdout!r}",
    )
    return result


def load_json(path: Path) -> Any:
    return json.loads(path.read_text(encoding="ascii"))


def tree_bytes(root: Path) -> dict[str, bytes]:
    result: dict[str, bytes] = {}
    for path in sorted(root.rglob("*")):
        if path.is_file():
            result[path.relative_to(root).as_posix()] = path.read_bytes()
    return result


def verify_rejection(raw: bytes, rej: dict[str, Any], expected_reason: Optional[str] = None) -> None:
    for key in ("src_start", "src_end", "line", "column", "reason", "detail", "slice_sha256", "byte_length"):
        C.check(key in rej, f"rejection missing key {key}: {rej}")
    start, end = rej["src_start"], rej["src_end"]
    C.check(0 <= start <= end <= len(raw), f"rejection range outside source: {rej}")
    C.eq(rej["byte_length"], end - start, "rejection byte_length")
    C.eq(
        rej["slice_sha256"],
        hashlib.sha256(raw[start:end]).hexdigest(),
        "rejection slice_sha256",
    )
    C.check(rej["line"] >= 1 and rej["column"] >= 1, f"bad line/column: {rej}")
    C.check(isinstance(rej["reason"], str) and rej["reason"], f"empty rejection reason: {rej}")
    C.check(isinstance(rej["detail"], str) and rej["detail"], f"empty rejection detail: {rej}")
    if expected_reason is not None:
        C.eq(rej["reason"], expected_reason, "rejection reason")


def verify_coverage(raw: bytes, coverage: list[dict[str, Any]], script_status: str) -> None:
    if len(raw) == 0:
        C.eq(coverage, [], "empty source must have empty coverage")
        return
    C.check(len(coverage) > 0, "non-empty source must have coverage")
    cursor = 0
    for entry in coverage:
        for key in ("src_start", "src_end", "kind", "status", "reason", "detail"):
            C.check(key in entry, f"coverage entry missing {key}: {entry}")
        C.check(entry["src_start"] == cursor, f"coverage gap/overlap at {cursor}: {entry}")
        C.check(entry["src_end"] > entry["src_start"], f"empty coverage entry: {entry}")
        C.check(entry["src_end"] <= len(raw), f"coverage out of range: {entry}")
        status = entry["status"]
        C.check(
            status in ("compiled", "static", "resolved", "ignored", "rejected", "blocked"),
            f"unknown coverage status: {entry}",
        )
        if status == "rejected":
            C.check(bool(entry["reason"]), f"rejected coverage entry lacks reason: {entry}")
        if status == "ignored":
            C.check(entry["kind"] in ("comment", "trivia"), f"ignored entry kind: {entry}")
        if status in ("compiled", "blocked"):
            C.check(
                bool(entry["reason"]) if status == "blocked" else entry["reason"] is None,
                f"blocked/compiled reason invariant: {entry}",
            )
        if status == "compiled":
            C.check("row" in entry and "opcode" in entry, f"compiled entry missing row/opcode: {entry}")
        if script_status == "compiled":
            C.check(status != "blocked", f"accepted script has blocked coverage entry: {entry}")
        cursor = entry["src_end"]
    C.eq(cursor, len(raw), "coverage does not end at source length")


def verify_manifest_result(
    path: str,
    raw: bytes,
    manifest: dict[str, Any],
    out_dir: Path,
) -> None:
    entries = {e["path"]: e for e in manifest["scripts"]}
    C.check(path in entries, f"script missing from manifest: {path}")
    entry = entries[path]
    structure = manifest["structure"][path]
    coverage = manifest["coverage"][path]
    rejections = manifest["rejections"][path]
    sha_record = manifest["sha256"][path]

    C.eq(entry["source_sha256"], hashlib.sha256(raw).hexdigest(), f"{path}: source sha256")
    C.eq(entry["source_bytes"], len(raw), f"{path}: source bytes")
    C.eq(entry["rewrite_version"], 1, f"{path}: rewrite version")
    C.eq(sha_record["source"], entry["source_sha256"], f"{path}: sha table source")
    C.eq(structure["source_bytes"], len(raw), f"{path}: structure source bytes")
    C.eq(structure["encoding"], entry["encoding"], f"{path}: structure encoding")
    verify_coverage(raw, coverage, entry["status"])

    package_file = out_dir / Path(*(path + ".sp35").split("/"))
    if entry["status"] == "compiled":
        C.eq(rejections, [], f"{path}: compiled script must have no rejections")
        C.check(entry["package"] is not None, f"{path}: missing package name")
        C.eq(entry["package"], path + ".sp35", f"{path}: package path")
        C.check(package_file.is_file(), f"{path}: package file absent")
        blob = package_file.read_bytes()
        C.eq(len(blob), entry["package_bytes"], f"{path}: package bytes")
        C.eq(
            hashlib.sha256(blob).hexdigest(),
            entry["package_sha256"],
            f"{path}: package sha",
        )
        C.eq(sha_record["package"], entry["package_sha256"], f"{path}: sha table package")
        C.eq(sha_record["package_bytes"], len(blob), f"{path}: sha table package bytes")
        identity = hashlib.sha256(raw).digest()
        head, rows, strings = read_pack(
            blob,
            identity,
            7,
            encoding=entry["encoding"],
            rewrite=1,
        )
        C.eq(head, (entry["instruction_count"], entry["capabilities"], len(raw), len(raw)), f"{path}: header")
        C.eq(len(rows), structure["instruction_count"], f"{path}: row count")
        C.eq(len(strings), entry["string_bytes"], f"{path}: string bytes")
        C.eq(len(rows), len(structure["rows"]), f"{path}: structure rows count")
        for index, row in enumerate(rows):
            row_dict = structure["rows"][index]
            C.eq(tuple(row_dict[k] for k in ("opcode", "operand", "source_offset", "converted_offset")), row, f"{path}: row {index}")
            C.eq(row_dict["row"], index, f"{path}: row index")
            C.check(row_dict["converted_offset"] == row_dict["source_offset"], f"{path}: identity converted offset")
        C.eq(rows[-1][0], 5, f"{path}: final opcode must be SP_RETURN")
        needed = 0
        for opcode, _operand, _src, _dst in rows:
            needed |= {1: 1, 2: 1, 3: 2, 4: 4, 5: 0}[opcode]
        C.eq(entry["capabilities"], needed, f"{path}: capabilities exact")
    else:
        C.eq(entry["status"], "rejected", f"{path}: unexpected status")
        C.check(entry["package"] is None, f"{path}: rejected script must not name package")
        C.check(not package_file.exists(), f"{path}: rejected script must not emit package")
        C.eq(entry["instruction_count"], 0, f"{path}: rejected instruction count")
        C.eq(entry["string_bytes"], 0, f"{path}: rejected string bytes")
        C.eq(structure["rows"], [], f"{path}: rejected rows must be empty")
        C.check(len(rejections) > 0, f"{path}: rejected script needs rejection entry")
        for rej in rejections:
            verify_rejection(raw, rej)
        rejected_cov = [e for e in coverage if e["status"] == "rejected"]
        if len(raw) > 0:
            C.check(len(rejected_cov) > 0, f"{path}: rejected script coverage needs rejected marker")


def verify_all_invariants(
    source_dir: Path,
    out_dir: Path,
    manifest: dict[str, Any],
) -> None:
    files = tree_bytes(source_dir)
    raw_by_rel = {
        rel: data
        for rel, data in files.items()
    }
    scripts = manifest["scripts"]
    paths = [e["path"] for e in scripts]
    C.eq(paths, sorted(paths, key=lambda p: p.encode("utf-8")), "scripts manifest order")
    C.eq(paths, sorted(raw_by_rel.keys(), key=lambda p: p.encode("utf-8")), "all source files represented")
    C.eq(set(manifest["structure"].keys()), set(paths), "structure keys")
    C.eq(set(manifest["coverage"].keys()), set(paths), "coverage keys")
    C.eq(set(manifest["rejections"].keys()), set(paths), "rejections keys")
    C.eq(set(manifest["sha256"].keys()), set(paths), "sha256 keys")
    compiled = sum(1 for e in scripts if e["status"] == "compiled")
    rejected = sum(1 for e in scripts if e["status"] == "rejected")
    C.eq(manifest["counts"], {"sources": len(paths), "compiled": compiled, "rejected": rejected}, "manifest counts")
    for entry in scripts:
        path = entry["path"]
        verify_manifest_result(path, raw_by_rel[path], manifest, out_dir)
        C.eq(entry["rejection_count"], len(manifest["rejections"][path]), f"{path}: rejection count")

    C.eq(load_json(out_dir / "structure.json"), manifest["structure"], "structure sidecar")
    C.eq(load_json(out_dir / "coverage.json"), manifest["coverage"], "coverage sidecar")
    C.eq(load_json(out_dir / "rejections.json"), manifest["rejections"], "rejections sidecar")
    C.eq(load_json(out_dir / "sha256.json"), manifest["sha256"], "sha256 sidecar")


def require_rejection(
    raw: bytes,
    manifest: dict[str, Any],
    path: str,
    start: int,
    end: int,
    reason: str,
) -> dict[str, Any]:
    rejections = manifest["rejections"][path]
    C.check(len(rejections) >= 1, f"{path}: no rejection recorded")
    matched = [
        r for r in rejections
        if r["src_start"] == start and r["src_end"] == end and r["reason"] == reason
    ]
    C.check(len(matched) == 1, f"{path}: expected rejection [{start},{end}) {reason}, got {rejections}")
    rej = matched[0]
    verify_rejection(raw, rej, reason)
    cov = manifest["coverage"][path]
    cov_match = [
        e for e in cov
        if e["src_start"] == start
        and e["src_end"] == end
        and e["status"] == "rejected"
        and e["reason"] == reason
    ]
    C.check(len(cov_match) == 1, f"{path}: rejected coverage entry missing for [{start},{end}) {reason}: {cov}")
    return rej


# ---------------------------------------------------------------------------
# Case 1: baseline, determinism, exact contract checks


def case_baseline(root: Path) -> None:
    work = root / "baseline"
    sources = make_main_sources()
    src = work / "src"
    write_tree(src, sources)
    out_normal = work / "out_normal"
    out_reverse = work / "out_reverse"
    out_normal2 = work / "out_normal2"
    man_normal = work / "normal.json"
    man_reverse = work / "reverse.json"
    man_normal2 = work / "normal2.json"

    run_cli(src, out_normal, man_normal, order="normal")
    run_cli(src, out_reverse, man_reverse, order="reverse")
    run_cli(src, out_normal2, man_normal2, order="normal")

    data_normal = man_normal.read_bytes()
    data_reverse = man_reverse.read_bytes()
    data_normal2 = man_normal2.read_bytes()
    C.eq(data_normal, data_reverse, "manifest bytes normal vs reverse")
    C.eq(data_normal, data_normal2, "manifest bytes repeated normal")
    C.eq(tree_bytes(out_normal), tree_bytes(out_reverse), "output tree normal vs reverse")
    C.eq(tree_bytes(out_normal), tree_bytes(out_normal2), "output tree repeated normal")
    C.check(str(root).encode() not in data_normal, "manifest must not contain absolute temp path")

    manifest = load_json(man_normal)
    C.eq(manifest["counts"], {"sources": 13, "compiled": 5, "rejected": 8}, "baseline counts")
    verify_all_invariants(src, out_normal, manifest)
    C.eq(manifest["output_tables"], {
        "structure": "structure.json",
        "coverage": "coverage.json",
        "rejections": "rejections.json",
        "sha256": "sha256.json",
    }, "output tables mapping")

    # Exact alpha package semantics.
    alpha_raw = sources["alpha.txt"]
    alpha = manifest["structure"]["alpha.txt"]
    alpha_read = alpha_raw.index(b"read visible")
    alpha_jump = alpha_raw.index(b"jump_false done")
    alpha_show = alpha_raw.index(b'show "')
    alpha_wait = alpha_raw.index(b"wait_input")
    alpha_ret1 = alpha_raw.index(b"return", alpha_wait)
    alpha_ret2 = alpha_raw.rindex(b"return")
    expected_alpha_rows = [
        {"row": 0, "opcode": 1, "opcode_name": "SP_READ", "operand": 0, "source_offset": alpha_read, "converted_offset": alpha_read},
        {"row": 1, "opcode": 2, "opcode_name": "SP_JUMP_FALSE", "operand": 80, "source_offset": alpha_jump, "converted_offset": alpha_jump},
        {"row": 2, "opcode": 3, "opcode_name": "SP_SHOW", "operand": 0, "source_offset": alpha_show, "converted_offset": alpha_show},
        {"row": 3, "opcode": 4, "opcode_name": "SP_WAIT_INPUT", "operand": 0, "source_offset": alpha_wait, "converted_offset": alpha_wait},
        {"row": 4, "opcode": 5, "opcode_name": "SP_RETURN", "operand": 0, "source_offset": alpha_ret1, "converted_offset": alpha_ret1},
        {"row": 5, "opcode": 5, "opcode_name": "SP_RETURN", "operand": 0, "source_offset": alpha_ret2, "converted_offset": alpha_ret2},
    ]
    C.eq(alpha["rows"], expected_alpha_rows, "alpha exact rows")
    C.eq(alpha["capabilities"], 7, "alpha capabilities")
    C.eq(alpha["instruction_count"], 6, "alpha instruction count")
    C.eq([(l["name"], l["target_row"], l["status"]) for l in alpha["labels"]],
         [("start", 0, "resolved"), ("done", 5, "resolved")], "alpha labels")
    C.eq(alpha["declarations"][0]["name"], "visible", "alpha declaration name")
    C.eq(alpha["declarations"][0]["slot"], 0, "alpha declaration slot")
    alpha_blob = (out_normal / "alpha.txt.sp35").read_bytes()
    _head, _rows, alpha_strings = read_pack(
        alpha_blob,
        hashlib.sha256(alpha_raw).digest(),
        7,
        encoding=936,
        rewrite=1,
    )
    C.eq(alpha_strings, gbk(ALPHA_STRING) + b"\x00", "alpha string pool exact bytes")

    # Comment coverage keeps exact source bytes; quote comments are inside the
    # string and must not become comment entries.
    alpha_comments = [e for e in manifest["coverage"]["alpha.txt"] if e["kind"] == "comment"]
    comment_slices = [alpha_raw[e["src_start"]:e["src_end"]] for e in alpha_comments]
    C.check(any(s.startswith(b"// alpha") for s in comment_slices), "line comment coverage")
    C.check(any(s.startswith(b"/* block comment") and s.endswith(b"*/") for s in comment_slices), "nested block comment coverage")
    block = next(s for s in comment_slices if s.startswith(b"/* block comment"))
    C.check(b"nested /* inner GBK" in block, "nested block comment must remain one span")
    C.check(any(s.startswith(b"// trailing") for s in comment_slices), "trailing comment coverage")
    show_start = alpha_raw.index(b'show "')
    show_quote = alpha_raw.index(b'"', show_start)
    show_close = alpha_raw.index(b'"', show_quote + 1)
    for entry in alpha_comments:
        C.check(
            not (entry["src_start"] > show_quote and entry["src_start"] < show_close),
            f"comment marker inside string became comment entry: {entry}",
        )

    # Exact beta package semantics.
    beta_raw = sources["nested/beta.nss"]
    beta = manifest["structure"]["nested/beta.nss"]
    beta_read = beta_raw.index(b"read gate")
    beta_jump = beta_raw.index(b"jump_false finish")
    beta_show = beta_raw.index(b'show "')
    beta_wait = beta_raw.index(b"wait_input")
    beta_ret1 = beta_raw.index(b"return", beta_wait)
    beta_ret2 = beta_raw.rindex(b"return")
    expected_beta_rows = [
        {"row": 0, "opcode": 1, "opcode_name": "SP_READ", "operand": 7, "source_offset": beta_read, "converted_offset": beta_read},
        {"row": 1, "opcode": 2, "opcode_name": "SP_JUMP_FALSE", "operand": 80, "source_offset": beta_jump, "converted_offset": beta_jump},
        {"row": 2, "opcode": 3, "opcode_name": "SP_SHOW", "operand": 0, "source_offset": beta_show, "converted_offset": beta_show},
        {"row": 3, "opcode": 4, "opcode_name": "SP_WAIT_INPUT", "operand": 0, "source_offset": beta_wait, "converted_offset": beta_wait},
        {"row": 4, "opcode": 5, "opcode_name": "SP_RETURN", "operand": 0, "source_offset": beta_ret1, "converted_offset": beta_ret1},
        {"row": 5, "opcode": 5, "opcode_name": "SP_RETURN", "operand": 0, "source_offset": beta_ret2, "converted_offset": beta_ret2},
    ]
    C.eq(beta["rows"], expected_beta_rows, "beta exact rows")
    C.eq([(d["name"], d["slot"]) for d in beta["declarations"]],
         [("gate", 7), ("last", 255)], "beta declarations")
    C.eq([(l["name"], l["target_row"]) for l in beta["labels"]],
         [("finish", 5)], "beta labels")
    beta_blob = (out_normal / "nested/beta.nss.sp35").read_bytes()
    _h, _r, beta_strings = read_pack(
        beta_blob,
        hashlib.sha256(beta_raw).digest(),
        7,
        encoding=936,
        rewrite=1,
    )
    C.eq(beta_strings, gbk(BETA_STRING) + b"\x00", "beta string pool exact bytes")
    # GBK double-byte character whose trail byte is 0x5c (backslash).
    C.check(b"\x81\x5c" in alpha_strings, "GBK 0x81 0x5c character must be preserved")

    # Literal string: variables are not expanded and comments in quotes survive.
    literal_raw = sources["literal/literal.txt"]
    literal = manifest["structure"]["literal/literal.txt"]
    literal_blob = (out_normal / "literal/literal.txt.sp35").read_bytes()
    _h, literal_rows, literal_strings = read_pack(
        literal_blob,
        hashlib.sha256(literal_raw).digest(),
        7,
        encoding=936,
        rewrite=1,
    )
    C.eq([r[0] for r in literal_rows], [1, 3, 4, 5], "literal opcode sequence")
    C.eq(literal_rows[0][1], 0, "literal read slot")
    C.eq(literal_strings, gbk(LITERAL_STRING) + b"\x00", "literal string exact bytes")
    C.check(b"$visible" in literal_strings, "variable reference in string must stay literal")
    C.check(b"value=0" not in literal_strings, "variable must not be pre-expanded")
    C.eq(literal["rows"][1]["opcode"], 3, "literal show row")

    # Same basename from different directories stays distinct by content.
    x_entry = next(e for e in manifest["scripts"] if e["path"] == "x/dup.txt")
    y_entry = next(e for e in manifest["scripts"] if e["path"] == "y/dup.txt")
    C.check(x_entry["source_sha256"] != y_entry["source_sha256"], "duplicate basename source hash")
    C.check(x_entry["package_sha256"] != y_entry["package_sha256"], "duplicate basename package hash")
    C.eq(manifest["structure"]["x/dup.txt"]["rows"][0]["operand"], 1, "x dup slot")
    C.eq(manifest["structure"]["y/dup.txt"]["rows"][0]["operand"], 2, "y dup slot")
    C.eq(manifest["structure"]["y/dup.txt"]["rows"][1]["opcode"], 3, "y dup show")

    # Negative/unsupported fixtures: exact byte ranges and reasons.
    dyn_raw = sources["negative/dynamic_cond.txt"]
    dyn_stmt = b"jump_false (visible && ready)"
    ds = dyn_raw.index(dyn_stmt)
    require_rejection(dyn_raw, manifest, "negative/dynamic_cond.txt", ds, ds + len(dyn_stmt), "dynamic_condition")
    C.eq(dyn_raw[ds:ds + len(dyn_stmt)], dyn_stmt, "dynamic condition slice exact")

    unsup_raw = sources["negative/unsupported.txt"]
    unsup_stmt = b"teleport target"
    us = unsup_raw.index(unsup_stmt)
    require_rejection(unsup_raw, manifest, "negative/unsupported.txt", us, us + len(unsup_stmt), "unsupported_syntax")

    dynshow_raw = sources["negative/dynamic_show.txt"]
    dynshow_stmt = b"show $message"
    dss = dynshow_raw.index(dynshow_stmt)
    require_rejection(dynshow_raw, manifest, "negative/dynamic_show.txt", dss, dss + len(dynshow_stmt), "dynamic_expression")

    dynread_raw = sources["negative/dynamic_read.txt"]
    dynread_stmt = b"read 0 + next"
    drs = dynread_raw.index(dynread_stmt)
    require_rejection(dynread_raw, manifest, "negative/dynamic_read.txt", drs, drs + len(dynread_stmt), "dynamic_expression")

    amb_raw = sources["negative/ambiguous.txt"]
    amb_stmt = b"read 0 return"
    amb_s = amb_raw.index(amb_stmt)
    require_rejection(amb_raw, manifest, "negative/ambiguous.txt", amb_s, amb_s + len(amb_stmt), "ambiguous_syntax")

    trunc_raw = sources["negative/truncated_string.txt"]
    quote = trunc_raw.index(b'"')
    newline = trunc_raw.index(b"\n", quote)
    require_rejection(trunc_raw, manifest, "negative/truncated_string.txt", quote, newline, "unterminated_string")
    C.eq(trunc_raw[quote:newline], b'"unterminated', "truncated string slice")
    trunc_cov = manifest["coverage"]["negative/truncated_string.txt"]
    C.eq([e["status"] for e in trunc_cov], ["blocked", "rejected", "blocked"], "truncated string coverage statuses")
    C.eq((trunc_cov[1]["src_start"], trunc_cov[1]["src_end"]), (quote, newline), "truncated string rejected coverage span")
    C.eq(trunc_cov[1]["reason"], "unterminated_string", "truncated string rejected coverage reason")

    bad_raw = sources["negative/bad_encoding.txt"]
    bad_pos = bad_raw.index(b"\x81\x20")
    require_rejection(bad_raw, manifest, "negative/bad_encoding.txt", bad_pos, bad_pos + 2, "invalid_encoding")

    missing_raw = sources["negative/missing_return.txt"]
    missing_stmt = b'show "x"'
    ms = missing_raw.index(missing_stmt)
    require_rejection(missing_raw, manifest, "negative/missing_return.txt", ms, ms + len(missing_stmt), "missing_return")

    # Negative scripts have no emitted package.
    for rejected_path in [
        "negative/ambiguous.txt",
        "negative/bad_encoding.txt",
        "negative/dynamic_cond.txt",
        "negative/dynamic_read.txt",
        "negative/dynamic_show.txt",
        "negative/missing_return.txt",
        "negative/truncated_string.txt",
        "negative/unsupported.txt",
    ]:
        C.check(
            not (out_normal / (rejected_path + ".sp35")).exists(),
            f"stale package for rejected {rejected_path}",
        )

    # Save baseline paths for later cases inside this single temp work dir.
    C.ctx["baseline"] = {
        "root": root,
        "work": work,
        "src": src,
        "out": out_normal,
        "manifest_path": man_normal,
        "manifest": manifest,
        "sources": sources,
    }


# ---------------------------------------------------------------------------
# Case 2: changing one constant changes the package visibly


def case_mutations(root: Path) -> None:
    baseline = C.ctx.get("baseline")
    C.check(baseline is not None, "baseline case must run first")
    work = root / "mutations"
    base_manifest = baseline["manifest"]
    base_out = baseline["out"]
    base_sources = baseline["sources"]

    # Text constant mutation: same encoded byte length, one GBK character.
    new_string = ALPHA_STRING.replace("你", "我", 1)
    C.check(new_string != ALPHA_STRING, "mutation text must differ")
    C.eq(len(gbk(new_string)), len(gbk(ALPHA_STRING)), "mutation text same byte length")
    mut_text_sources = dict(base_sources)
    mut_text_sources["alpha.txt"] = mut_text_sources["alpha.txt"].replace(
        gbk(ALPHA_STRING), gbk(new_string), 1
    )
    text_src = work / "text_src"
    write_tree(text_src, mut_text_sources)
    text_out = work / "text_out"
    text_manifest_path = work / "text_manifest.json"
    run_cli(text_src, text_out, text_manifest_path)
    text_manifest = load_json(text_manifest_path)
    verify_all_invariants(text_src, text_out, text_manifest)

    base_alpha_blob = (base_out / "alpha.txt.sp35").read_bytes()
    mut_alpha_blob = (text_out / "alpha.txt.sp35").read_bytes()
    C.check(mut_alpha_blob != base_alpha_blob, "changed text must change package bytes")
    C.check(
        text_manifest["structure"]["alpha.txt"]["rows"] == base_manifest["structure"]["alpha.txt"]["rows"],
        "same-length text change keeps row offsets/operands",
    )
    _h, mut_rows, mut_strings = read_pack(
        mut_alpha_blob,
        hashlib.sha256(mut_text_sources["alpha.txt"]).digest(),
        7,
        encoding=936,
        rewrite=1,
    )
    C.eq(mut_strings, gbk(new_string) + b"\x00", "mutated text visible in string pool")
    C.check(gbk("我") in mut_strings, "mutated GBK bytes visible")
    C.eq(
        (text_out / "nested/beta.nss.sp35").read_bytes(),
        (base_out / "nested/beta.nss.sp35").read_bytes(),
        "unrelated beta package unchanged by alpha text mutation",
    )
    base_beta_sha = next(e["package_sha256"] for e in base_manifest["scripts"] if e["path"] == "nested/beta.nss")
    mut_beta_sha = next(e["package_sha256"] for e in text_manifest["scripts"] if e["path"] == "nested/beta.nss")
    C.eq(mut_beta_sha, base_beta_sha, "unrelated beta hash unchanged")

    # Slot constant mutation: declared slot 0 -> 9 changes READ operand.
    old_decl = b"var visible = 0"
    new_decl = b"var visible = 9"
    mut_slot_sources = dict(base_sources)
    C.check(mut_slot_sources["alpha.txt"].count(old_decl) == 1, "slot declaration fixture")
    mut_slot_sources["alpha.txt"] = mut_slot_sources["alpha.txt"].replace(old_decl, new_decl, 1)
    slot_src = work / "slot_src"
    write_tree(slot_src, mut_slot_sources)
    slot_out = work / "slot_out"
    slot_manifest_path = work / "slot_manifest.json"
    run_cli(slot_src, slot_out, slot_manifest_path)
    slot_manifest = load_json(slot_manifest_path)
    verify_all_invariants(slot_src, slot_out, slot_manifest)

    slot_blob = (slot_out / "alpha.txt.sp35").read_bytes()
    C.check(slot_blob != base_alpha_blob, "changed slot must change package bytes")
    _h, slot_rows, slot_strings = read_pack(
        slot_blob,
        hashlib.sha256(mut_slot_sources["alpha.txt"]).digest(),
        7,
        encoding=936,
        rewrite=1,
    )
    base_rows = base_manifest["structure"]["alpha.txt"]["rows"]
    C.eq(slot_rows[0][0], 1, "slot mutation keeps READ opcode")
    C.eq(slot_rows[0][1], 9, "slot mutation visible as READ operand 9")
    C.eq(base_rows[0]["operand"], 0, "baseline READ operand was 0")
    C.eq([row[1:] for row in slot_rows[1:]], [tuple(r[k] for k in ("operand", "source_offset", "converted_offset")) for r in base_rows[1:]], "other rows/offsets unchanged by same-length slot mutation")
    C.eq(slot_strings, gbk(ALPHA_STRING) + b"\x00", "slot mutation keeps string pool")
    C.eq(slot_manifest["structure"]["alpha.txt"]["declarations"][0]["slot"], 9, "declaration reflects slot 9")
    C.eq(slot_manifest["structure"]["alpha.txt"]["rows"][0]["operand"], 9, "structure row reflects slot 9")
    C.eq(
        (slot_out / "nested/beta.nss.sp35").read_bytes(),
        (base_out / "nested/beta.nss.sp35").read_bytes(),
        "unrelated beta unchanged by alpha slot mutation",
    )

    # Confirm the read instruction itself is not optimised away.
    C.eq(base_rows[0]["opcode"], 1, "baseline still emits READ instruction")


# ---------------------------------------------------------------------------
# Case 3: Win64 C reader (pack.c + pack_reader.c) validation


def find_bat_files() -> list[Path]:
    candidates = [
        Path(r"C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\Tools\VsDevCmd.bat"),
        Path(r"C:\Program Files\Microsoft Visual Studio\2022\BuildTools\Common7\Tools\VsDevCmd.bat"),
        Path(r"C:\Program Files\Microsoft Visual Studio\2022\Community\Common7\Tools\VsDevCmd.bat"),
        Path(r"C:\Program Files (x86)\Microsoft Visual Studio\2022\Community\Common7\Tools\VsDevCmd.bat"),
        Path(r"C:\Program Files\Microsoft Visual Studio\2022\Professional\Common7\Tools\VsDevCmd.bat"),
    ]
    vswhere = Path(r"C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe")
    if vswhere.is_file():
        try:
            result = subprocess.run(
                [str(vswhere), "-latest", "-products", "*", "-property", "installationPath"],
                capture_output=True,
                text=True,
                timeout=30,
            )
            for line in result.stdout.splitlines():
                line = line.strip()
                if line:
                    candidates.insert(0, Path(line) / "Common7" / "Tools" / "VsDevCmd.bat")
                    candidates.insert(1, Path(line) / "VC" / "Auxiliary" / "Build" / "vcvars64.bat")
        except OSError:
            pass
    return [p for p in candidates if p.is_file()]


def build_c_reader(work: Path) -> Optional[Path]:
    C.check(PACK_C.is_file() and PACK_READER_C.is_file(), "pack C sources missing")
    build_dir = work / "c_reader_build"
    build_dir.mkdir(parents=True, exist_ok=True)
    exe = build_dir / "pack_reader.exe"
    bats = find_bat_files()
    cl_path = shutil.which("cl")
    if not bats and not cl_path:
        return None
    if bats:
        bat = bats[0]
        call = f'call "{bat}"'
        if bat.name.lower() == "vsdevcmd.bat":
            call += " -no_logo -arch=x64 -host_arch=x64"
        script = build_dir / "build.cmd"
        lines = [
            "@echo off",
            f"{call} >build_env.log 2>&1",
            "if errorlevel 1 exit /b 10",
            (
                'cl /nologo /std:c11 /W4 /WX /O2 /D_CRT_SECURE_NO_WARNINGS '
                f'/Fe:"{exe}" "{PACK_C}" "{PACK_READER_C}"'
            ),
            "if errorlevel 1 exit /b 11",
            "exit /b 0",
        ]
        script.write_bytes(("\r\n".join(lines) + "\r\n").encode("ascii"))
        result = subprocess.run(
            ["cmd.exe", "/d", "/c", str(script)],
            cwd=str(build_dir),
            capture_output=True,
            timeout=180,
        )
    else:
        result = subprocess.run(
            [
                str(cl_path),
                "/nologo",
                "/std:c11",
                "/W4",
                "/WX",
                "/O2",
                "/D_CRT_SECURE_NO_WARNINGS",
                f"/Fe:{exe}",
                str(PACK_C),
                str(PACK_READER_C),
            ],
            cwd=str(build_dir),
            capture_output=True,
            timeout=180,
        )
    if result.returncode != 0 or not exe.is_file():
        out = (result.stdout + result.stderr).decode("utf-8", errors="replace")
        raise Failure(f"MSVC build failed rc={result.returncode}: {out[-3000:]}")
    return exe


def case_c_reader(root: Path) -> None:
    baseline = C.ctx.get("baseline")
    C.check(baseline is not None, "baseline case must run first")
    work = root / "c_reader"
    work.mkdir(parents=True, exist_ok=True)
    exe = build_c_reader(work)
    if exe is None:
        print("NOTE c-reader skipped: no MSVC cl.exe / VsDevCmd.bat found")
        C.ctx["c_reader"] = {"available": False, "packages_checked": 0}
        return
    manifest = baseline["manifest"]
    out_dir = baseline["out"]
    sources = baseline["sources"]
    checked = 0
    for entry in manifest["scripts"]:
        if entry["status"] != "compiled":
            continue
        rel = entry["path"]
        raw = sources[rel]
        blob = (out_dir / entry["package"]).read_bytes()
        identity = work / f"identity_{checked}.bin"
        identity.write_bytes(hashlib.sha256(raw).digest())
        _head, rows, strings = read_pack(
            blob,
            hashlib.sha256(raw).digest(),
            7,
            encoding=entry["encoding"],
            rewrite=1,
        )
        caps = entry["capabilities"]
        package_path = out_dir / entry["package"]
        result = subprocess.run(
            [str(exe), str(package_path), str(identity), str(caps)],
            capture_output=True,
            timeout=30,
        )
        C.check(result.returncode == 0, f"C reader rejected {rel}: rc={result.returncode} stdout={result.stdout!r} stderr={result.stderr!r}")
        stdout = result.stdout.decode("ascii", errors="replace").splitlines()
        expected = [
            f"ok {len(rows)} {caps} {len(raw)} {len(raw)}"
        ] + [" ".join(str(v) for v in row) for row in rows] + [strings.hex()]
        C.eq(stdout, expected, f"C reader output for {rel}")
        checked += 1
        # The C reader must reject a corrupted opcode as well.
        if rel == "alpha.txt":
            corrupt = bytearray(blob)
            corrupt[72] = 0
            corrupt_path = work / "corrupt_alpha.sp35"
            corrupt_path.write_bytes(bytes(corrupt))
            bad = subprocess.run(
                [str(exe), str(corrupt_path), str(identity), str(caps)],
                capture_output=True,
                timeout=30,
            )
            C.eq(bad.returncode, 1, "C reader corrupt return code")
            C.eq(bad.stdout.decode("ascii", errors="replace").strip(), "reject 8", "C reader corrupt reason")
    C.eq(checked, 5, "C reader validated all compiled baseline packages")
    C.check(checked >= 1, "at least one C reader package validated")
    C.ctx["c_reader"] = {
        "available": True,
        "exe": exe.name,
        "packages_checked": checked,
        "corrupt_rejected": True,
    }


# ---------------------------------------------------------------------------
# Case 4: Shift-JIS double-byte input (explicit and auto-detected CP932)


def case_sjis(root: Path) -> None:
    work = root / "sjis"
    raw = SJIS_TEXT.encode("cp932")
    # Ensure auto detection cannot silently pick CP936 for this fixture.
    try:
        raw.decode("gbk")
    except UnicodeDecodeError:
        pass
    else:
        raise Failure("SJIS fixture unexpectedly decodes as GBK")
    src = work / "src"
    write_tree(src, {"sjis.txt": raw})
    out_auto = work / "out_auto"
    man_auto = work / "auto.json"
    out_explicit = work / "out_explicit"
    man_explicit = work / "explicit.json"
    run_cli(src, out_auto, man_auto)
    run_cli(src, out_explicit, man_explicit, encoding="932")
    C.eq(man_auto.read_bytes(), man_explicit.read_bytes(), "auto vs explicit 932 manifest")
    C.eq(tree_bytes(out_auto), tree_bytes(out_explicit), "auto vs explicit 932 package")

    manifest = load_json(man_auto)
    verify_all_invariants(src, out_auto, manifest)
    entry = manifest["scripts"][0]
    C.eq(entry["status"], "compiled", "sjis compile status")
    C.eq(entry["encoding"], 932, "sjis detected encoding")
    C.eq(entry["capabilities"], 3, "sjis capabilities")
    structure = manifest["structure"]["sjis.txt"]
    C.eq([r["opcode"] for r in structure["rows"]], [1, 3, 5], "sjis opcodes")
    C.eq([r["operand"] for r in structure["rows"]], [3, 0, 0], "sjis operands")
    blob = (out_auto / "sjis.txt.sp35").read_bytes()
    _head, rows, strings = read_pack(
        blob,
        hashlib.sha256(raw).digest(),
        3,
        encoding=932,
        rewrite=1,
    )
    expected = SJIS_STRING.encode("cp932") + b"\x00"
    C.eq(strings, expected, "sjis string pool bytes")
    C.check(b"\x95\x5c" in strings, "SJIS double-byte with 0x5c trail preserved")
    C.check(b"\xb1\xb2\xb3" in strings, "SJIS half-width katakana preserved")
    # Comments with double-byte characters retain their exact bytes.
    comments = [e for e in manifest["coverage"]["sjis.txt"] if e["kind"] == "comment"]
    C.check(len(comments) == 1, "sjis block comment entry")
    C.eq(raw[comments[0]["src_start"]:comments[0]["src_end"]], SJIS_TEXT.split("\n")[0].encode("cp932"), "sjis comment exact bytes")
    # Declared 936 must reject the CP932-only bytes with a precise range.
    bad_out = work / "out_936"
    bad_man = work / "man_936.json"
    run_cli(src, bad_out, bad_man, encoding="936")
    bad_manifest = load_json(bad_man)
    C.eq(bad_manifest["scripts"][0]["status"], "rejected", "sjis under declared 936")
    rejects = bad_manifest["rejections"]["sjis.txt"]
    C.eq(len(rejects), 1, "sjis declared 936 rejection count")
    C.eq(rejects[0]["reason"], "invalid_encoding", "sjis declared 936 reason")
    start, end = rejects[0]["src_start"], rejects[0]["src_end"]
    C.eq(rejects[0]["slice_sha256"], hashlib.sha256(raw[start:end]).hexdigest(), "sjis 936 rejection slice")
    C.ctx["sjis"] = {"encoding": 932, "string_bytes": len(strings)}


# ---------------------------------------------------------------------------
# Case 5: structural and lexical edge cases


def case_edges(root: Path) -> None:
    work = root / "edges"
    files = {
        "dup_label.txt": gbk("read 0\nlabel twice\nreturn\nlabel twice\nreturn\n"),
        "undefined_label.txt": gbk("jump_false missing\nreturn\n"),
        "label_eof.txt": gbk("return\nlabel end\n"),
        "semis_crlf.txt": b'read 2; show "a // b"\r\nwait_input;\r\nreturn\r\n',
        "nul.txt": b"read 0\nret\x00urn\n",
        "nonascii_code.txt": b"read 0\n" + gbk("变量") + b"\nreturn\n",
        "unterminated_comment.txt": b"read 0\n/* never closed /* nested */\nreturn\n",
        "unterminated_string_eof.txt": b'read 0\nshow "abc',
        "dynamic_decl.txt": gbk("var x = 1 + 2\nreturn\n"),
    }
    src = work / "src"
    write_tree(src, files)
    out = work / "out"
    manifest_path = work / "manifest.json"
    run_cli(src, out, manifest_path)
    manifest = load_json(manifest_path)
    verify_all_invariants(src, out, manifest)
    C.eq(manifest["counts"], {"sources": len(files), "compiled": 1, "rejected": len(files) - 1}, "edges counts")

    # semicolon + CRLF accepted script
    raw = files["semis_crlf.txt"]
    st = manifest["structure"]["semis_crlf.txt"]
    C.eq([r["opcode"] for r in st["rows"]], [1, 3, 4, 5], "semicolon CRLF opcodes")
    C.eq([r["operand"] for r in st["rows"]], [2, 0, 0, 0], "semicolon CRLF operands")
    blob = (out / "semis_crlf.txt.sp35").read_bytes()
    _h, _r, strings = read_pack(blob, hashlib.sha256(raw).digest(), 7, encoding=936, rewrite=1)
    C.eq(strings, b"a // b\x00", "semicolon CRLF string pool")
    C.eq(st["rows"][0]["source_offset"], 0, "first statement offset")
    C.eq(st["rows"][3]["source_offset"], raw.index(b"return"), "last statement offset")

    # duplicate label rejects the second definition
    dup_raw = files["dup_label.txt"]
    second = dup_raw.rindex(b"label twice")
    require_rejection(dup_raw, manifest, "dup_label.txt", second, second + len(b"label twice"), "duplicate_label")

    undef_raw = files["undefined_label.txt"]
    js = undef_raw.index(b"jump_false missing")
    require_rejection(undef_raw, manifest, "undefined_label.txt", js, js + len(b"jump_false missing"), "undefined_label")

    eof_raw = files["label_eof.txt"]
    le = eof_raw.index(b"label end")
    require_rejection(eof_raw, manifest, "label_eof.txt", le, le + len(b"label end"), "label_out_of_range")

    nul_raw = files["nul.txt"]
    npos = nul_raw.index(b"\x00")
    require_rejection(nul_raw, manifest, "nul.txt", npos, npos + 1, "unsupported_character")

    nonascii_raw = files["nonascii_code.txt"]
    napos = nonascii_raw.index(gbk("变量"))
    require_rejection(nonascii_raw, manifest, "nonascii_code.txt", napos, napos + 2, "unsupported_character")

    uc_raw = files["unterminated_comment.txt"]
    uc_start = uc_raw.index(b"/* never closed")
    require_rejection(uc_raw, manifest, "unterminated_comment.txt", uc_start, len(uc_raw), "unterminated_comment")

    us_raw = files["unterminated_string_eof.txt"]
    us_start = us_raw.index(b'"')
    require_rejection(us_raw, manifest, "unterminated_string_eof.txt", us_start, len(us_raw), "unterminated_string")

    dd_raw = files["dynamic_decl.txt"]
    dd_stmt = b"var x = 1 + 2"
    dd_start = dd_raw.index(dd_stmt)
    require_rejection(dd_raw, manifest, "dynamic_decl.txt", dd_start, dd_start + len(dd_stmt), "dynamic_expression")


# ---------------------------------------------------------------------------
# Entry point


def main() -> int:
    preferred = Path(os.environ.get("T35_TMP_DIR", r"D:/muramasa-t35/l09"))
    try:
        preferred.mkdir(parents=True, exist_ok=True)
        temp_root = preferred
    except OSError:
        temp_root = Path(tempfile.gettempdir())
        temp_root.mkdir(parents=True, exist_ok=True)

    with tempfile.TemporaryDirectory(
        prefix="t35-compiler-selftest-",
        dir=str(temp_root),
        ignore_cleanup_errors=True,
    ) as tmp:
        root = Path(tmp)
        C.run_case("baseline_determinism_contract", case_baseline, root)
        if any(name == "baseline_determinism_contract" for name, _ in C.failures):
            # Later cases depend on baseline artifacts.
            pass
        else:
            C.run_case("constant_mutations", case_mutations, root)
            C.run_case("c_reader_pack_reader", case_c_reader, root)
            C.run_case("sjis_double_byte", case_sjis, root)
            C.run_case("structural_lexical_edges", case_edges, root)

    c_reader = C.ctx.get("c_reader", {"available": False, "packages_checked": 0})
    print(
        "c_reader="
        + ("available" if c_reader.get("available") else "unavailable")
        + f" packages_checked={c_reader.get('packages_checked', 0)}"
    )
    if C.failures:
        print(
            f"T35_COMPILER_SELFTEST FAIL cases={C.cases} "
            f"assertions={C.assertions} failures={len(C.failures)}"
        )
        for name, message in C.failures:
            print(f"  {name}: {message}")
        return 1
    print(
        f"T35_COMPILER_SELFTEST PASS cases={C.cases} "
        f"assertions={C.assertions} failures=0"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
