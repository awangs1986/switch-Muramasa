#!/usr/bin/env python3
"""Self-check for the expanded NSS frontend and ticket 42 inventory CLI.

Run with ``python -B test_nss_frontend.py``.  Every fixture is synthetic and
generated at runtime under D:/muramasa-t35/l42 (or L42_TMP_DIR); nothing is
committed except this test source.  The independent Win64 C pack_reader is
built when MSVC is available and validates every compiled CP936 NSS package.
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
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))
if str(PACK) not in sys.path:
    sys.path.insert(0, str(PACK))

from script_pack import read_pack  # noqa: E402
import test_compiler as legacy  # noqa: E402  (reuse MSVC discovery only)

COMPILER = HERE / "script_compile.py"
INVENTORY = HERE / "nss_inventory.py"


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
            raise Failure(
                f"{message}: actual={actual!r} expected={expected!r}"
            )

    def run_case(
        self, name: str, fn: Callable[[Path], None], root: Path
    ) -> None:
        self.cases += 1
        try:
            fn(root)
        except Failure as exc:
            self.failures.append((name, str(exc)))
            print(f"FAIL {name}: {exc}")
        else:
            print(f"PASS {name}")


H = Harness()


def gbk(text: str) -> bytes:
    return text.encode("gbk")


def sjis(text: str) -> bytes:
    return text.encode("cp932")


def write_tree(root: Path, files: dict[str, bytes]) -> None:
    if root.exists():
        shutil.rmtree(root)
    for rel, data in files.items():
        target = root / Path(*rel.split("/"))
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(data)


def tree_bytes(root: Path) -> dict[str, bytes]:
    result: dict[str, bytes] = {}
    for path in sorted(root.rglob("*")):
        if path.is_file():
            result[path.relative_to(root).as_posix()] = path.read_bytes()
    return result


def load_json(path: Path) -> Any:
    return json.loads(path.read_text(encoding="ascii"))


def run_cmd(cmd: list[str], expect: int = 0) -> subprocess.CompletedProcess[str]:
    result = subprocess.run(
        cmd,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        timeout=120,
    )
    H.check(
        result.returncode == expect,
        f"cmd={cmd} exit={result.returncode} expect={expect} "
        f"stdout={result.stdout!r} stderr={result.stderr!r}",
    )
    return result


def run_compiler(
    source: Path,
    out: Path,
    manifest: Path,
    *,
    order: Optional[str] = None,
    encoding: Optional[str] = None,
    inventory: Optional[Path] = None,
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
    if inventory is not None:
        cmd.extend(["--inventory", str(inventory)])
    return run_cmd(cmd)


def run_inventory(
    source: Path,
    report: Path,
    *,
    order: Optional[str] = None,
    encoding: Optional[str] = None,
) -> subprocess.CompletedProcess[str]:
    cmd = [
        sys.executable,
        "-B",
        str(INVENTORY),
        "--source",
        str(source),
        "--report",
        str(report),
    ]
    if order is not None:
        cmd.extend(["--order", order])
    if encoding is not None:
        cmd.extend(["--encoding", encoding])
    return run_cmd(cmd)


def verify_coverage(raw: bytes, coverage: list[dict[str, Any]]) -> None:
    if not raw:
        H.eq(coverage, [], "empty source coverage")
        return
    cursor = 0
    for entry in coverage:
        H.check(
            entry["src_start"] == cursor,
            f"coverage gap/overlap at {cursor}: {entry}",
        )
        H.check(entry["src_end"] > entry["src_start"], f"empty span: {entry}")
        H.check(entry["src_end"] <= len(raw), f"coverage out of range: {entry}")
        H.check(
            entry["status"]
            in (
                "compiled",
                "static",
                "resolved",
                "ignored",
                "rejected",
                "blocked",
            ),
            f"bad coverage status: {entry}",
        )
        if entry["status"] == "compiled":
            H.check("row" in entry and "opcode" in entry, f"compiled span: {entry}")
        cursor = entry["src_end"]
    H.eq(cursor, len(raw), "coverage must end at source length")


def require_rejection(
    raw: bytes,
    manifest: dict[str, Any],
    path: str,
    start: int,
    end: int,
    reason: str,
) -> dict[str, Any]:
    rejections = manifest["rejections"][path]
    matched = [
        rej
        for rej in rejections
        if rej["src_start"] == start
        and rej["src_end"] == end
        and rej["reason"] == reason
    ]
    H.eq(
        len(matched),
        1,
        f"{path}: expected one rejection [{start},{end}) {reason}, got {rejections}",
    )
    rej = matched[0]
    H.eq(
        rej["slice_sha256"],
        hashlib.sha256(raw[start:end]).hexdigest(),
        f"{path}: rejection slice sha",
    )
    H.eq(rej["byte_length"], end - start, f"{path}: rejection length")
    coverage = manifest["coverage"][path]
    cov_match = [
        entry
        for entry in coverage
        if entry["src_start"] == start
        and entry["src_end"] == end
        and entry["status"] == "rejected"
        and entry["reason"] == reason
    ]
    H.eq(
        len(cov_match),
        1,
        f"{path}: rejected coverage entry missing for [{start},{end}) {reason}",
    )
    return rej


MAIN_NSS_TEXT = """// NSS synthetic fixture with GBK 注释 中文
/* block comment: "unclosed quote is harmless" and // slash
   nested /* inner GBK 内层 */ still outer */
chapter 1 "序章" {
  scene opening {
    function Helper(x) {
      SetTextA("helper 乗")
    }
    function main() {
      var visible = 0
      <PRE>
      [text00FF]
      visible = 1
      if (visible) {
        SetTextA("你好 // 不是注释 /* 保留 */ 乗 [text0001] <PRE>")
      }
      SetTextAH("第二句 结束")
      TypeBegin(1)
      CreateTexture("tex", 1, 2, 0)
      Move(1, 0, 0, 100)
      Fade(1, 0, 1000)
      Helper(2)
      Wait(100)
      WaitKey()
      return
    }
    method Alternate() {
      Fade(1, 0, 500)
    }
  }
}
"""

MAIN_FIRST = "你好 // 不是注释 /* 保留 */ 乗 [text0001] <PRE>"
MAIN_HELPER = "helper 乗"
MAIN_SECOND = "第二句 结束"

SECOND_NSS_TEXT = """// second independent NSS fixture with Allman braces
chapter 2
{
  function secondEntry()
  {
    var gate = 3
    read gate
    SetTextAH("独立脚本")
    if (gate)
    {
      WaitKey()
    }
    return
  }
}
"""

SJIS_NSS_TEXT = """/* Shift-JIS 表 ｱｲｳ こんにちは */
chapter 1 {
  scene sjis_scene {
    function main() {
      SetTextA("表 ｱｲｳ こんにちは // /* 保留 */ 乗")
      if (flag) {
        SetTextAH("二番目")
      }
      WaitKey()
      return
    }
  }
}
"""

SJIS_MAIN_STRING = "表 ｱｲｳ こんにちは // /* 保留 */ 乗"
SJIS_SECOND_STRING = "二番目"


def case_nss_compile(root: Path) -> None:
    work = root / "nss_compile"
    src = work / "src"
    files = {
        "main.nss": gbk(MAIN_NSS_TEXT),
        "second.nss": gbk(SECOND_NSS_TEXT),
        "sjis/cp932.nss": sjis(SJIS_NSS_TEXT),
    }
    write_tree(src, files)
    out_normal = work / "out_normal"
    out_reverse = work / "out_reverse"
    out_repeat = work / "out_repeat"
    man_normal = work / "normal.json"
    man_reverse = work / "reverse.json"
    man_repeat = work / "repeat.json"
    run_compiler(src, out_normal, man_normal, order="normal")
    run_compiler(src, out_reverse, man_reverse, order="reverse")
    run_compiler(src, out_repeat, man_repeat, order="normal")

    data_normal = man_normal.read_bytes()
    H.eq(data_normal, man_reverse.read_bytes(), "NSS manifest normal vs reverse")
    H.eq(data_normal, man_repeat.read_bytes(), "NSS manifest repeat")
    H.eq(tree_bytes(out_normal), tree_bytes(out_reverse), "NSS output tree reverse")
    H.eq(tree_bytes(out_normal), tree_bytes(out_repeat), "NSS output tree repeat")
    H.check(str(root).encode() not in data_normal, "manifest must not contain temp root")

    manifest = load_json(man_normal)
    H.eq(
        manifest["counts"],
        {"sources": 3, "compiled": 3, "rejected": 0},
        "NSS compile counts",
    )
    entries = {entry["path"]: entry for entry in manifest["scripts"]}
    H.eq(entries["main.nss"]["encoding"], 936, "main encoding")
    H.eq(entries["sjis/cp932.nss"]["encoding"], 932, "sjis auto encoding")
    for rel, raw in files.items():
        coverage = manifest["coverage"][rel]
        verify_coverage(raw, coverage)
        structure = manifest["structure"][rel]
        H.eq(structure["instruction_count"], len(structure["rows"]), f"{rel}: rows")
        H.eq(len(structure["rows"]), len(manifest["structure"][rel]["rows"]), f"{rel}: rows count")
        blob = (out_normal / (rel + ".sp35")).read_bytes()
        _head, rows, strings = read_pack(
            blob,
            hashlib.sha256(raw).digest(),
            entries[rel]["capabilities"],
            encoding=entries[rel]["encoding"],
            rewrite=1,
        )
        H.eq(
            rows[-1][0],
            5,
            f"{rel}: final SP_RETURN",
        )
        for row in structure["rows"]:
            H.check(
                row["converted_offset"] == row["source_offset"],
                f"{rel}: identity mapping",
            )
        H.check(len(strings) == entries[rel]["string_bytes"], f"{rel}: string bytes")

    # Exact main lowering, markers, blocks and effects.
    main_raw = files["main.nss"]
    main_struct = manifest["structure"]["main.nss"]
    helper_show = main_raw.index(b'SetTextA("helper')
    if_addr = main_raw.index(b"if (visible)")
    cond_addr = if_addr + len(b"if (")
    show_first = main_raw.index(b'SetTextA("\xc4\xe3')
    show_second = main_raw.index(b'SetTextAH("')
    wait_addr = main_raw.index(b"Wait(100)")
    waitkey_addr = main_raw.index(b"WaitKey()")
    return_addr = main_raw.index(b"return", main_raw.index(b"WaitKey()"))
    expected_rows = [
        {"row": 0, "opcode": 3, "opcode_name": "SP_SHOW", "operand": 0, "source_offset": helper_show, "converted_offset": helper_show},
        {"row": 1, "opcode": 1, "opcode_name": "SP_READ", "operand": 0, "source_offset": cond_addr, "converted_offset": cond_addr},
        {"row": 2, "opcode": 2, "opcode_name": "SP_JUMP_FALSE", "operand": 64, "source_offset": if_addr, "converted_offset": if_addr},
        {"row": 3, "opcode": 3, "opcode_name": "SP_SHOW", "operand": 10, "source_offset": show_first, "converted_offset": show_first},
        {"row": 4, "opcode": 3, "opcode_name": "SP_SHOW", "operand": 58, "source_offset": show_second, "converted_offset": show_second},
        {"row": 5, "opcode": 4, "opcode_name": "SP_WAIT_INPUT", "operand": 0, "source_offset": wait_addr, "converted_offset": wait_addr},
        {"row": 6, "opcode": 4, "opcode_name": "SP_WAIT_INPUT", "operand": 0, "source_offset": waitkey_addr, "converted_offset": waitkey_addr},
        {"row": 7, "opcode": 5, "opcode_name": "SP_RETURN", "operand": 0, "source_offset": return_addr, "converted_offset": return_addr},
    ]
    H.eq(main_struct["rows"], expected_rows, "main exact NSS rows")
    H.eq(main_struct["capabilities"], 7, "main capabilities")
    expected_strings = (
        gbk(MAIN_HELPER)
        + b"\x00"
        + gbk(MAIN_FIRST)
        + b"\x00"
        + gbk(MAIN_SECOND)
        + b"\x00"
    )
    main_blob = (out_normal / "main.nss.sp35").read_bytes()
    _head, _rows, main_strings = read_pack(
        main_blob,
        hashlib.sha256(main_raw).digest(),
        7,
        encoding=936,
        rewrite=1,
    )
    H.eq(main_strings, expected_strings, "main exact NSS string pool")
    H.check(b"\x81\x5c" in main_strings, "GBK trail 0x5c preserved in NSS text")
    H.check(b"<PRE>" in main_strings, "marker inside string stays literal")
    H.check(b"[text0001]" in main_strings, "text marker inside string stays literal")
    H.check(b"//" in main_strings and b"/*" in main_strings, "quote comments stay literal")

    H.eq(
        [(e["block_kind"], e["name"]) for e in main_struct["entries"]],
        [
            ("chapter", None),
            ("scene", "opening"),
            ("function", "Helper"),
            ("function", "main"),
            ("method", "Alternate"),
        ],
        "main block entries",
    )
    cov_main = manifest["coverage"]["main.nss"]
    markers = [e for e in cov_main if e["kind"] == "marker"]
    H.eq(len(markers), 2, "only standalone markers are marker entries")
    H.eq(
        [m["marker_kind"] for m in markers],
        ["pre", "text_tag"],
        "marker kinds",
    )
    H.eq(
        main_raw[markers[0]["src_start"] : markers[0]["src_end"]],
        b"<PRE>",
        "pre marker exact span",
    )
    H.eq(
        main_raw[markers[1]["src_start"] : markers[1]["src_end"]],
        b"[text00FF]",
        "text marker exact span",
    )
    effects = [
        e for e in cov_main if e.get("statement_kind") == "effect"
    ]
    H.eq(len(effects), 5, "static effect calls tracked in coverage")
    H.check(all(e["status"] == "static" for e in effects), "effects are static descriptors")
    assignments = [
        e for e in cov_main if e.get("statement_kind") == "assignment"
    ]
    H.eq(len(assignments), 1, "static assignment tracked")
    H.eq(assignments[0]["status"], "static", "assignment status")
    if_entry = next(e for e in cov_main if e.get("statement_kind") == "if")
    H.eq(if_entry["status"], "compiled", "if coverage status")
    H.eq(if_entry["row"], 1, "if primary row")
    H.eq(if_entry["opcode"], 1, "if primary opcode")
    H.eq(if_entry["jump_row"], 2, "if jump row")
    H.eq(if_entry["jump_operand"], 64, "if jump operand")
    H.eq(if_entry["target_row"], 4, "if jump target row")

    # CP932 package preserves SJIS double-byte trail 0x5c.
    sjis_raw = files["sjis/cp932.nss"]
    sjis_blob = (out_normal / "sjis/cp932.nss.sp35").read_bytes()
    _head, sjis_rows, sjis_strings = read_pack(
        sjis_blob,
        hashlib.sha256(sjis_raw).digest(),
        entries["sjis/cp932.nss"]["capabilities"],
        encoding=932,
        rewrite=1,
    )
    H.eq(
        sjis_strings,
        sjis(SJIS_MAIN_STRING) + b"\x00" + sjis(SJIS_SECOND_STRING) + b"\x00",
        "SJIS NSS string pool",
    )
    H.check(b"\x95\x5c" in sjis_strings, "SJIS trail 0x5c preserved")
    H.check(b"\xb1\xb2\xb3" in sjis_strings, "SJIS half-width katakana preserved")
    H.eq([row[0] for row in sjis_rows], [3, 1, 2, 3, 4, 5], "SJIS NSS opcodes")
    H.check(
        sjis_raw[sjis_rows[3][2] : sjis_rows[3][2] + len("SetTextAH".encode())] == b"SetTextAH",
        "SJIS conditional body maps to SetTextAH statement",
    )

    # Independent C pack_reader validates all compiled CP936 NSS packages.
    c_work = work / "c_reader"
    c_work.mkdir(parents=True, exist_ok=True)
    try:
        exe = legacy.build_c_reader(c_work)
    except legacy.Failure as exc:
        raise Failure(f"C reader build failed: {exc}") from exc
    if exe is None:
        print("NOTE c-reader skipped: no MSVC toolchain found")
        H.ctx["c_reader"] = {"available": False, "packages_checked": 0}
    else:
        checked = 0
        for rel, raw in files.items():
            if entries[rel]["encoding"] != 936:
                continue
            blob = (out_normal / (rel + ".sp35")).read_bytes()
            identity = c_work / f"identity_{checked}.bin"
            identity.write_bytes(hashlib.sha256(raw).digest())
            caps = entries[rel]["capabilities"]
            result = subprocess.run(
                [str(exe), str(out_normal / (rel + ".sp35")), str(identity), str(caps)],
                capture_output=True,
                timeout=30,
            )
            H.eq(result.returncode, 0, f"C reader rejected {rel}: {result.stdout!r}")
            _h, rows, strings = read_pack(
                blob,
                hashlib.sha256(raw).digest(),
                caps,
                encoding=936,
                rewrite=1,
            )
            expected = [f"ok {len(rows)} {caps} {len(raw)} {len(raw)}"]
            expected += [" ".join(str(v) for v in row) for row in rows]
            expected.append(strings.hex())
            H.eq(
                result.stdout.decode("ascii", errors="replace").splitlines(),
                expected,
                f"C reader exact output for {rel}",
            )
            checked += 1
        H.eq(checked, 2, "C reader validated both CP936 NSS packages")
        H.ctx["c_reader"] = {
            "available": True,
            "exe": exe.name,
            "packages_checked": checked,
        }

    # Constant mutation: same byte length text changes only the target package.
    mutated_first = MAIN_FIRST.replace("你", "我", 1)
    H.check(mutated_first != MAIN_FIRST, "mutation text must differ")
    H.eq(
        len(gbk(mutated_first)),
        len(gbk(MAIN_FIRST)),
        "mutation must keep GBK byte length",
    )
    mut_src = work / "mut_src"
    mut_files = dict(files)
    mut_files["main.nss"] = files["main.nss"].replace(
        gbk(MAIN_FIRST), gbk(mutated_first), 1
    )
    write_tree(mut_src, mut_files)
    mut_out = work / "mut_out"
    mut_man_path = work / "mut_manifest.json"
    run_compiler(mut_src, mut_out, mut_man_path)
    mut_manifest = load_json(mut_man_path)
    H.eq(
        mut_manifest["structure"]["main.nss"]["rows"],
        main_struct["rows"],
        "same-length text mutation keeps NSS row offsets/operands",
    )
    mut_blob = (mut_out / "main.nss.sp35").read_bytes()
    H.check(mut_blob != main_blob, "mutated NSS text must change package bytes")
    _h, _r, mut_strings = read_pack(
        mut_blob,
        hashlib.sha256(mut_files["main.nss"]).digest(),
        7,
        encoding=936,
        rewrite=1,
    )
    H.check(gbk("我") in mut_strings, "mutated GBK bytes visible in string pool")
    H.check(
        (mut_out / "second.nss.sp35").read_bytes()
        == (out_normal / "second.nss.sp35").read_bytes(),
        "unrelated NSS package unchanged by mutation",
    )
    H.check(
        (mut_out / "sjis/cp932.nss.sp35").read_bytes()
        == (out_normal / "sjis/cp932.nss.sp35").read_bytes(),
        "unrelated CP932 package unchanged by mutation",
    )


REJECT_FIXTURES: dict[str, tuple[str, bytes, str]] = {
    "unknown.nss": (
        "chapter 1 {\n  function main() {\n    mystery_call(1);\n    return\n  }\n}\n",
        b"mystery_call(1)",
        "unsupported_syntax",
    ),
    "unknown_bare.nss": (
        "function main() {\n  teleport target\n  return\n}\n",
        b"teleport target",
        "unsupported_syntax",
    ),
    "dynamic_call.nss": (
        'function main() {\n  actor.Speak("x");\n  return\n}\n',
        b'actor.Speak("x")',
        "dynamic_call",
    ),
    "dynamic_cond.nss": (
        'var a = 0\nvar b = 0\nif (a && b) {\n  SetTextA("x")\n}\nreturn\n',
        b"if (a && b) {",
        "dynamic_condition",
    ),
    "dynamic_assign.nss": (
        "var x = 0\nx = y + 1\nreturn\n",
        b"x = y + 1",
        "dynamic_expression",
    ),
    "dynamic_effect.nss": (
        "Move(obj, 0, 0, 1);\nreturn\n",
        b"Move(obj, 0, 0, 1)",
        "dynamic_expression",
    ),
    "dynamic_text.nss": (
        "SetTextA($msg);\nreturn\n",
        b"SetTextA($msg)",
        "dynamic_expression",
    ),
    "else_branch.nss": (
        'var a = 0\nif (a) {\n  SetTextA("a")\n} else {\n  SetTextA("b")\n}\nreturn\n',
        b"else {",
        "unsupported_control_flow",
    ),
    "while_loop.nss": (
        'var n = 0\nwhile (n) {\n  SetTextA("x")\n}\nreturn\n',
        b"while (n) {",
        "unsupported_control_flow",
    ),
    "unclosed.nss": (
        "function main() {\n  return\n",
        b"function main() {",
        "unterminated_block",
    ),
    "duplicate_entry.nss": (
        "function same() { return }\nfunction same() { return }\n",
        b"function same() {",
        "duplicate_entry",
    ),
    "undefined_call.nss": (
        "function main() {\n  Missing(1);\n  return\n}\n",
        b"Missing(1)",
        "unsupported_syntax",
    ),
    "stray_brace.nss": (
        "return\n}\n",
        b"}",
        "unsupported_syntax",
    ),
}


def case_nss_rejections(root: Path) -> None:
    work = root / "nss_rejections"
    src = work / "src"
    files: dict[str, bytes] = {}
    for rel, (text, _span, _reason) in REJECT_FIXTURES.items():
        files[rel] = gbk(text)
    files["bad_trail_quote.nss"] = b'SetTextA("\x81\x22")\nreturn\n'
    files["valid.nss"] = gbk('SetTextA("ok")\nreturn\n')
    write_tree(src, files)
    out = work / "out"
    out.mkdir(parents=True, exist_ok=True)
    stale = out / "unknown.nss.sp35"
    stale.write_bytes(b"stale-package")
    manifest_path = work / "manifest.json"
    run_compiler(src, out, manifest_path)
    manifest = load_json(manifest_path)
    expected_rejected = len(files) - 1
    H.eq(
        manifest["counts"],
        {"sources": len(files), "compiled": 1, "rejected": expected_rejected},
        "rejection counts",
    )
    H.check(not stale.exists(), "stale package for rejected script must be removed")
    H.check(
        (out / "valid.nss.sp35").is_file(),
        "valid script still emits package",
    )
    H.check(
        (out / "valid.nss.sp35").is_file()
        and len([p for p in out.glob("*.sp35") if p.is_file()]) == 1,
        "only compiled script package remains",
    )

    for rel, (text, target, reason) in REJECT_FIXTURES.items():
        raw = files[rel]
        start = raw.index(target)
        # duplicate_entry points at the second function definition.
        if rel == "duplicate_entry.nss":
            start = raw.rindex(target)
        require_rejection(raw, manifest, rel, start, start + len(target), reason)
        verify_coverage(raw, manifest["coverage"][rel])
        structure = manifest["structure"][rel]
        H.eq(structure["status"], "rejected", f"{rel}: structure rejected")
        H.eq(structure["rows"], [], f"{rel}: rejected script has no rows")
        H.check(not (out / (rel + ".sp35")).exists(), f"{rel}: no package")
        H.eq(manifest["scripts"][[e["path"] for e in manifest["scripts"]].index(rel)]["status"], "rejected", f"{rel}: status")

    # Dynamic condition must not execute/compile the guarded body early.
    dyn_raw = files["dynamic_cond.nss"]
    H.eq(manifest["structure"]["dynamic_cond.nss"]["instruction_count"], 0, "dynamic cond no instructions")
    H.check(
        not (out / "dynamic_cond.nss.sp35").exists(),
        "dynamic condition produces no partial package",
    )
    dyn_cov = manifest["coverage"]["dynamic_cond.nss"]
    H.check(
        any(
            e.get("statement_kind") == "show" and e["status"] == "blocked"
            for e in dyn_cov
        ),
        "body of dynamic condition is blocked, not compiled",
    )

    # Invalid CP936/CP932 trail 0x22 must fail encoding, not close the quote.
    bad_raw = files["bad_trail_quote.nss"]
    bad_pos = bad_raw.index(b"\x81\x22")
    require_rejection(
        bad_raw, manifest, "bad_trail_quote.nss", bad_pos, bad_pos + 2, "invalid_encoding"
    )
    verify_coverage(bad_raw, manifest["coverage"]["bad_trail_quote.nss"])
    H.check(
        not (out / "bad_trail_quote.nss.sp35").exists(),
        "bad trail byte emits no package",
    )


SUPPORTED_INV_TEXT = """// inventory supported fixture 中文
chapter 1 "第一章" {
  scene opening {
    function Helper(x) {
      SetTextA("helper")
    }
    function main() {
      var visible = 0
      <PRE>
      [text0042]
      visible = 1
      if (visible) {
        SetTextA("你好")
      }
      SetTextAH("结束")
      TypeBegin(1)
      CreateTexture("tex", 1, 2, 0)
      Move(1, 0, 0, 100)
      Fade(1, 0, 1000)
      Helper(2)
      Wait(100)
      WaitKey()
      return
    }
    method Alternate() {
      Fade(1, 0, 500)
    }
  }
}
"""

FAULT_INV_TEXT = """// HIDDEN_COMMENT_SENTINEL
chapter 1 {
  function hidden_function_SENTINEL() {
    SetTextA("SECRET_TEXT_SENTINEL")
    opaque_syntax_SENTINEL(1);
    actor.Speak("x");
    if (a && b) {
      return
    }
    while (loop_var_SENTINEL) {
      return
    }
    x = y + 1;
    return
  }
}
"""


def case_inventory(root: Path) -> None:
    work = root / "inventory"
    src = work / "src"
    files = {
        "supported.nss": gbk(SUPPORTED_INV_TEXT),
        "fault.nss": gbk(FAULT_INV_TEXT),
    }
    write_tree(src, files)
    report_normal = work / "report_normal.json"
    report_reverse = work / "report_reverse.json"
    report_repeat = work / "report_repeat.json"
    run_inventory(src, report_normal, order="normal")
    run_inventory(src, report_reverse, order="reverse")
    run_inventory(src, report_repeat, order="normal")
    data_normal = report_normal.read_bytes()
    H.eq(data_normal, report_reverse.read_bytes(), "inventory normal vs reverse")
    H.eq(data_normal, report_repeat.read_bytes(), "inventory repeat")
    H.check(str(root).encode() not in data_normal, "inventory must not leak temp root")

    # Redaction: no raw text, comments, identifiers, unknown keywords or detail.
    report_text = data_normal.decode("ascii")
    for forbidden in (
        "SECRET_TEXT_SENTINEL",
        "HIDDEN_COMMENT_SENTINEL",
        "hidden_function_SENTINEL",
        "opaque_syntax_SENTINEL",
        "loop_var_SENTINEL",
        "actor",
        "Speak",
        "你好",
        "helper",
        "第一章",
        '"detail"',
    ):
        H.check(forbidden not in report_text, f"inventory leaked {forbidden!r}")
    # ASCII JSON escapes non-ASCII, so also check decoded string values.
    decoded_text = json.dumps(
        json.loads(report_text), ensure_ascii=False, sort_keys=True
    )
    for forbidden in (
        "SECRET_TEXT_SENTINEL",
        "HIDDEN_COMMENT_SENTINEL",
        "hidden_function_SENTINEL",
        "opaque_syntax_SENTINEL",
        "loop_var_SENTINEL",
        "actor",
        "Speak",
        "你好",
        "helper",
        "第一章",
    ):
        H.check(forbidden not in decoded_text, f"inventory decoded leak {forbidden!r}")

    report = load_json(report_normal)
    H.eq(report["inventory_format"], "planb-t58-nss-inventory-v1", "inventory format")
    H.eq(
        report["scope"],
        {
            "basis": "provided_source_files_only",
            "unprovided_inputs": "not_extrapolated",
            "runtime_layers": "not_measured_in_static_inventory",
        },
        "inventory scope",
    )
    H.eq([s["path"] for s in report["scripts"]], ["fault.nss", "supported.nss"], "inventory paths")
    H.eq(report["totals"]["scripts"], 2, "inventory scripts")
    H.eq(report["totals"]["compiled"], 1, "inventory compiled")
    H.eq(report["totals"]["rejected"], 1, "inventory rejected")
    H.eq(report["totals"]["entries"], 7, "inventory entries non-extrapolated")
    H.eq(report["totals"]["branches"], 2, "inventory branches")
    H.eq(report["totals"]["loops"], 1, "inventory loops")
    H.eq(report["totals"]["dynamic_calls"], 1, "inventory dynamic calls")
    H.eq(report["totals"]["unknown_statements"], 1, "inventory unknown statements")
    H.eq(report["totals"]["markers"], 2, "inventory markers")

    by_path = {s["path"]: s for s in report["scripts"]}
    supported = by_path["supported.nss"]
    fault = by_path["fault.nss"]
    H.eq(supported["status"], "compiled", "supported inventory status")
    H.eq(supported["coverage_state"], "compiled", "supported coverage state")
    H.eq(fault["status"], "rejected", "fault inventory status")
    H.eq(fault["coverage_state"], "reference_fallback", "fault coverage state")
    H.eq(
        [e["kind"] for e in supported["entries"]],
        ["chapter", "scene", "function", "function", "method"],
        "supported entry kinds",
    )
    H.eq(len(supported["branches"]), 1, "supported branch count")
    H.eq(
        supported["branches"][0]["condition_kind"],
        "static_slot",
        "supported branch condition",
    )
    H.eq(
        supported["branches"][0]["status"],
        "compiled",
        "supported branch status",
    )
    H.eq(supported["statistics"]["loops"], 0, "supported loops")
    H.eq(
        supported["statistics"]["constructs"]["SetTextA"]["compiled"],
        2,
        "supported SetTextA count",
    )
    H.eq(
        supported["statistics"]["constructs"]["effect_CreateTexture"]["static"],
        1,
        "supported CreateTexture count",
    )
    H.eq(
        supported["statistics"]["constructs"]["marker"]["static"],
        2,
        "supported marker count",
    )

    fault_raw = files["fault.nss"]
    unknown = fault["unknown_statements"]
    H.eq(len(unknown), 1, "fault unknown statement")
    unknown_target = b"opaque_syntax_SENTINEL(1)"
    unknown_start = fault_raw.index(unknown_target)
    H.eq(unknown[0]["src_start"], unknown_start, "unknown span start")
    H.eq(unknown[0]["src_end"], unknown_start + len(unknown_target), "unknown span end")
    H.eq(unknown[0]["reason"], "unsupported_syntax", "unknown reason")
    H.eq(
        unknown[0]["slice_sha256"],
        hashlib.sha256(unknown_target).hexdigest(),
        "unknown slice hash",
    )
    H.eq(unknown[0]["line"], 5, "unknown line")
    H.eq(unknown[0]["column"], 5, "unknown column")
    H.eq(len(fault["dynamic_calls"]), 1, "fault dynamic call")
    call_target = b'actor.Speak("x")'
    call_start = fault_raw.index(call_target)
    H.eq(fault["dynamic_calls"][0]["src_start"], call_start, "dynamic call start")
    H.eq(
        fault["dynamic_calls"][0]["src_end"],
        call_start + len(call_target),
        "dynamic call end",
    )
    H.eq(fault["dynamic_calls"][0]["reason"], "dynamic_call", "dynamic call reason")
    H.eq(
        sorted(r["reason"] for r in fault["dynamic_segments"]),
        ["dynamic_call", "dynamic_condition", "dynamic_expression"],
        "fault dynamic segment reasons",
    )
    H.eq(len(fault["loops"]), 1, "fault loop count")
    H.eq(
        fault["loops"][0]["reason"],
        "unsupported_control_flow",
        "loop fallback reason",
    )
    H.eq(fault["loops"][0]["status"], "reference_fallback", "loop status")
    H.eq(len(fault["branches"]), 1, "fault branch count")
    H.eq(
        fault["branches"][0]["kind"],
        "if",
        "fault branch kind",
    )
    H.eq(
        fault["branches"][0]["reason"],
        "dynamic_condition",
        "fault branch reason",
    )
    hidden_name = "hidden_function_SENTINEL"
    hidden_entry = next(
        e for e in fault["entries"] if e["kind"] == "function"
    )
    H.eq(
        hidden_entry["symbol_sha256"],
        hashlib.sha256(hidden_name.encode("utf-8")).hexdigest(),
        "entry symbol hash",
    )

    for rel, raw in files.items():
        script = by_path[rel]
        coverage = script["coverage"]
        verify_coverage(raw, coverage)
        bytes_stats = script["statistics"]["bytes_by_status"]
        H.eq(bytes_stats["total"], len(raw), f"{rel}: bytes total")
        H.eq(bytes_stats["coverage_total"], len(raw), f"{rel}: coverage total")
        H.eq(
            bytes_stats["total"],
            sum(
                bytes_stats[key]
                for key in (
                    "compiled",
                    "static",
                    "resolved",
                    "ignored",
                    "rejected",
                    "blocked",
                )
            ),
            f"{rel}: bytes status reconciliation",
        )
        for entry in coverage:
            H.check("detail" not in entry, f"{rel}: coverage leaks detail")
            H.check("text_bytes" not in entry, f"{rel}: coverage leaks text size")

    # Optional --inventory flag produces the exact standalone report.
    out = work / "compile_out"
    manifest_path = work / "compile_manifest.json"
    embedded_report = work / "embedded_inventory.json"
    run_compiler(src, out, manifest_path, inventory=embedded_report)
    H.eq(
        embedded_report.read_bytes(),
        data_normal,
        "script_compile --inventory matches standalone inventory CLI",
    )


def main() -> int:
    preferred = Path(os.environ.get("L42_TMP_DIR", r"D:/muramasa-t35/l42"))
    try:
        preferred.mkdir(parents=True, exist_ok=True)
        temp_root = preferred
    except OSError:
        temp_root = Path(tempfile.gettempdir())
        temp_root.mkdir(parents=True, exist_ok=True)

    with tempfile.TemporaryDirectory(
        prefix="t35-nss-selftest-",
        dir=str(temp_root),
        ignore_cleanup_errors=True,
    ) as tmp:
        root = Path(tmp)
        H.run_case("nss_compile_determinism_and_c_reader", case_nss_compile, root)
        H.run_case("nss_rejections_fail_closed", case_nss_rejections, root)
        H.run_case("ticket42_inventory_redacted", case_inventory, root)

    c_reader = H.ctx.get(
        "c_reader", {"available": False, "packages_checked": 0}
    )
    print(
        "c_reader="
        + ("available" if c_reader.get("available") else "unavailable")
        + f" packages_checked={c_reader.get('packages_checked', 0)}"
    )
    if H.failures:
        print(
            f"T35_NSS_SELFTEST FAIL cases={H.cases} "
            f"assertions={H.assertions} failures={len(H.failures)}"
        )
        for name, message in H.failures:
            print(f"  {name}: {message}")
        return 1
    print(
        f"T35_NSS_SELFTEST PASS cases={H.cases} "
        f"assertions={H.assertions} failures=0"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
