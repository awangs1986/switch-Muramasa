#!/usr/bin/env python3
"""Deterministic self-check for real_seg_compile.py.

Every input is a synthetic NSS snippet generated at runtime under
D:/muramasa-t35/int18-01/l01/tmp-real-seg (or INT18_L01_TMP_DIR).  No game
script, archive, binary package, or log belongs in the repository.
"""

from __future__ import annotations

import hashlib
import json
import os
import shutil
import subprocess
import sys
from pathlib import Path
from typing import Any, Callable, Optional

sys.dont_write_bytecode = True

HERE = Path(__file__).resolve().parent
PACK = HERE.parent / "pack"
REWRITE = HERE.parent / "rewrite"
for _p in (HERE, PACK, REWRITE):
    if str(_p) not in sys.path:
        sys.path.insert(0, str(_p))

import real_seg_compile as rsc  # noqa: E402
import rewrite_map  # noqa: E402
import test_compiler as legacy  # noqa: E402
from script_pack import read_pack  # noqa: E402

CLI = HERE / "real_seg_compile.py"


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


# ---------------------------------------------------------------------------
# Two completely different synthetic real-syntax NSS samples

ALPHA_TEXT = """// alpha synthetic real-syntax NSS (GBK 注释)
/* nested /* block 内层 */ comment with "quote" */
chapter main {
  scene ma_alpha.nss_MAIN {
    function main() {
      var route = 3
      route = true
      SetTextA("序场 [text00AA] <RUBY text=x>开场</RUBY>")
      if (route) {
        <PRE @box0>
[text0042]
第一句测试。
第二行测试。
SetTextA( 保留字面 )
        </PRE>
        SetTextEXR();
        TypeBeginRIO();
        WaitKey();
      }
      SetTextEXCColor("RED");
      SetTextEXL();
      TypeBeginCIO();
      return;
    }
  }
}
"""

BETA_TEXT = """// beta independent synthetic NSS, Allman braces, CP932
chapter 2
{
  scene beta_scene
  {
    function betaEntry()
    {
      $latch = false
      $latch = true
      if ($latch)
      {
        SetTextA("βテスト ソ ｱ [text00BC]")
        SetTextEXC("明示テキスト ソ")
        TypeBeginLIO()
        Wait(120)
      }
      return
    }
  }
}
"""


def sha_hex(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def write_source(work: Path, name: str, data: bytes) -> Path:
    src_dir = work / "src"
    src_dir.mkdir(parents=True, exist_ok=True)
    path = src_dir / name
    path.write_bytes(data)
    return path


def run_cli(
    work: Path,
    name: str,
    raw: bytes,
    guest_path: str,
    *,
    encoding: str = "auto",
    expected_rc: int = 0,
) -> tuple[Path, Path, subprocess.CompletedProcess[str]]:
    src = write_source(work, name, raw)
    out_pkg = work / "out" / (name + ".sp35")
    out_table = work / "out" / (name + ".table.json")
    cmd = [
        sys.executable,
        "-B",
        str(CLI),
        "--source",
        str(src),
        "--guest-path",
        guest_path,
        "--out",
        str(out_pkg),
        "--table",
        str(out_table),
        "--encoding",
        encoding,
    ]
    result = subprocess.run(
        cmd,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        timeout=120,
    )
    H.check(
        result.returncode == expected_rc,
        f"CLI rc={result.returncode} expected={expected_rc} "
        f"cmd={cmd} stdout={result.stdout!r} stderr={result.stderr!r}",
    )
    return out_pkg, out_table, result


def load_json(path: Path) -> Any:
    return json.loads(path.read_text(encoding="ascii"))


def verify_package_independently(
    raw: bytes,
    guest_path: str,
    encoding: int,
    result: dict[str, Any],
) -> None:
    blob = result["blob"]
    H.check(isinstance(blob, (bytes, bytearray)), "compiled result must carry blob")
    blob = bytes(blob)
    rw = rewrite_map.rewrite(raw, guest_path)
    package = result["package"]
    H.eq(result["source"]["byte_length"], len(raw), "source byte length")
    H.eq(result["source"]["sha256"], sha_hex(raw), "source sha256")
    H.eq(result["source"]["sha256_bytes"], 32, "sha256 byte length")
    H.eq(result["rewrite"]["source_sha256"], sha_hex(raw), "rewrite source sha")
    H.eq(
        result["rewrite"]["converted_sha256"],
        sha_hex(rw.converted),
        "rewrite converted sha",
    )
    H.eq(result["rewrite"]["changes"], rw.changes, "rewrite changes")
    H.eq(
        result["rewrite"]["converted_byte_length"],
        len(rw.converted),
        "rewrite converted length",
    )
    H.eq(package["source_sha256"], sha_hex(raw), "package source sha")
    H.eq(package["sha256"], sha_hex(blob), "package sha")
    H.eq(package["byte_length"], len(blob), "package byte length")
    H.eq(package["encoding"], encoding, "package encoding")
    H.eq(package["original_bytes"], len(raw), "header original length")
    H.eq(package["converted_bytes"], len(rw.converted), "header converted length")
    H.eq(package["rewrite_version"], 1, "header rewrite version")

    caps = 0
    for opcode, _operand, _src, _dst in [
        (row["opcode"], row["operand"], row["source_offset"], row["converted_offset"])
        for row in result["rows"]
    ]:
        caps |= {1: 1, 2: 1, 3: 2, 4: 4, 5: 0}[opcode]
    H.eq(package["capabilities"], caps, "capabilities exact")

    head, rows, strings = read_pack(
        blob,
        hashlib.sha256(raw).digest(),
        caps,
        encoding=encoding,
        rewrite=1,
    )
    H.eq(
        head,
        (len(result["rows"]), caps, len(raw), len(rw.converted)),
        "SP35 header read-back",
    )
    H.eq(len(rows), len(result["rows"]), "row count read-back")
    H.eq(strings[-1:] == b"\x00", True, "string pool terminates with NUL")
    H.eq(len(strings), package["string_bytes"], "string pool length")
    H.eq(rows[-1][0], 5, "final opcode is SP_RETURN")
    for index, (op, operand, src, dst) in enumerate(rows):
        row = result["rows"][index]
        H.eq(row["row"], index, "row index")
        H.eq(row["opcode"], op, "row opcode")
        H.eq(row["opcode_name"], rsc.OP_NAMES[op], "row opcode name")
        H.eq(row["operand"], operand, "row operand")
        H.eq(row["source_offset"], src, "row source offset")
        H.eq(row["converted_offset"], dst, "row converted offset")
        H.check(0 <= src < len(raw), "source offset in original bytes")
        H.check(0 <= dst < len(rw.converted), "converted offset in converted bytes")
        H.eq(dst, rw.orig_to_conv(src), "converted offset matches rewrite map")
        H.eq(
            row["source_slice_sha256"],
            sha_hex(raw[src : row["source_end"]]),
            "row source slice sha",
        )
        H.check(
            row["converted_end"] <= len(rw.converted),
            "row converted end in bounds",
        )
        H.check(row["source_end"] > src, "row source slice non-empty")
        H.check(row["converted_end"] > dst, "row converted slice non-empty")
    # blob header literally carries the 32-byte SHA-256 of the input.
    H.eq(blob[40:72], hashlib.sha256(raw).digest(), "header identity bytes")
    H.eq(blob[:4], b"SP35", "SP35 magic")
    for seg in result["segments"]:
        H.check(
            0 <= seg["source_start"] <= seg["source_end"] <= len(raw),
            f"segment source range: {seg}",
        )
        H.check(
            0 <= seg["converted_start"] <= seg["converted_end"] <= len(rw.converted),
            f"segment converted range: {seg}",
        )
        H.eq(
            seg["converted_start"],
            rw.orig_to_conv(seg["source_start"]),
            "segment converted start",
        )
        for row_index in seg["rows"]:
            H.check(
                0 <= row_index < len(result["rows"]),
                f"segment row index out of range: {seg}",
            )
            H.check(
                seg["id"] in result["rows"][row_index]["segment_ids"],
                "row links back to segment",
            )
    for ref in result["references"]:
        H.check(
            0 <= ref["source_offset"] < ref["source_end"] <= len(raw),
            f"reference source span: {ref}",
        )
        H.eq(
            ref["converted_offset"],
            rw.orig_to_conv(ref["source_offset"]),
            "reference converted offset",
        )
        start = ref["source_offset"]
        end = ref["source_end"]
        H.eq(ref["slice_sha256"], sha_hex(raw[start:end]), "reference slice sha")


def run_c_reader(
    exe: Path,
    work: Path,
    tag: str,
    raw: bytes,
    result: dict[str, Any],
) -> None:
    pkg_path = work / f"c_{tag}.sp35"
    pkg_path.write_bytes(bytes(result["blob"]))
    identity_path = work / f"c_{tag}.identity"
    identity_path.write_bytes(hashlib.sha256(raw).digest())
    proc = subprocess.run(
        [
            str(exe),
            str(pkg_path),
            str(identity_path),
            str(result["package"]["capabilities"]),
        ],
        capture_output=True,
        text=True,
        encoding="ascii",
        errors="replace",
        timeout=60,
    )
    H.eq(proc.returncode, 0, f"C reader rc stderr={proc.stderr!r}")
    lines = proc.stdout.splitlines()
    H.eq(
        lines[0],
        "ok %u %u %u %u"
        % (
            len(result["rows"]),
            result["package"]["capabilities"],
            len(raw),
            result["rewrite"]["converted_byte_length"],
        ),
        "C reader header line",
    )
    for index, row in enumerate(result["rows"]):
        H.eq(
            lines[1 + index],
            f"{row['opcode']} {row['operand']} {row['source_offset']} {row['converted_offset']}",
            f"C reader row {index}",
        )
    expected_strings = read_pack(
        bytes(result["blob"]),
        hashlib.sha256(raw).digest(),
        result["package"]["capabilities"],
        encoding=result["package"]["encoding"],
        rewrite=1,
    )[2]
    H.eq(
        lines[1 + len(result["rows"])],
        expected_strings.hex(),
        "C reader string pool",
    )


# ---------------------------------------------------------------------------
# Case 1: CP936 real syntax sample with PRE, rewrite growth/shrink, C reader


def case_alpha(root: Path) -> None:
    work = root / "alpha"
    if work.exists():
        shutil.rmtree(work)
    work.mkdir(parents=True)
    raw = gbk(ALPHA_TEXT)
    guest = "nss/ma_alpha.nss"

    first = rsc.compile_real_segment(raw, guest)
    second = rsc.compile_real_segment(raw, guest)
    H.eq(first["status"], "compiled", f"alpha rejected: {first['rejections']}")
    H.eq(first["rejections"], [], "alpha no rejections")
    H.eq(first["blob"], second["blob"], "alpha deterministic blob")
    H.eq(rsc.json_table_bytes(first), rsc.json_table_bytes(second), "alpha deterministic table")
    verify_package_independently(raw, guest, 936, first)

    rw = rewrite_map.rewrite(raw, guest)
    H.check(rw.changes >= 6, f"alpha rewrite changes: {rw.changes}")
    H.check(len(rw.converted) != len(raw), "alpha rewrite changes byte length")

    # Exact opcode lowering and real operand values from source.
    H.eq(
        [row["opcode"] for row in first["rows"]],
        [3, 1, 2, 3, 4, 4, 4, 5],
        "alpha opcode sequence",
    )
    show_literal = first["rows"][0]
    read_row = first["rows"][1]
    jump_row = first["rows"][2]
    pre_show = first["rows"][3]
    H.eq(read_row["operand"], 3, "alpha READ slot comes from declared slot")
    H.eq(jump_row["operand"], 6 * 16, "alpha branch target after if body")
    H.eq(show_literal["source_offset"], raw.index(b"SetTextA("), "alpha literal show offset")
    H.eq(
        show_literal["converted_offset"],
        rw.orig_to_conv(show_literal["source_offset"]),
        "alpha literal converted offset",
    )
    H.check(
        first["rows"][3]["converted_offset"]
        != first["rows"][3]["source_offset"],
        "alpha offsets after the growing rewrite must shift",
    )
    pre_text_start = raw.index(gbk("第一句测试"))
    H.eq(pre_show["source_offset"], pre_text_start, "alpha PRE row real text offset")
    H.eq(pre_show["converted_offset"], rw.orig_to_conv(pre_text_start), "alpha PRE converted offset")
    H.eq(
        first["rows"][6]["source_offset"],
        raw.index(b"TypeBeginCIO"),
        "alpha TypeBeginCIO row offset",
    )
    H.eq(
        first["rows"][7]["source_offset"],
        raw.rindex(b"return"),
        "alpha return offset",
    )

    # Real strings in the package reflect converted source bytes.
    _head, _rows, strings = read_pack(
        bytes(first["blob"]),
        hashlib.sha256(raw).digest(),
        first["package"]["capabilities"],
        encoding=936,
        rewrite=1,
    )
    normalized = strings.replace(b"\x00", b"|")
    H.check(gbk("序场 [text00AA] <RUBY text=x>开场</RUBY>") in normalized, "alpha literal text in pool")
    H.check(gbk("第一句测试。") in normalized, "alpha PRE first line in pool")
    H.check(gbk("第二行测试。") in normalized, "alpha PRE second line in pool")
    H.check(
        gbk("SetTextAH( 保留字面 )") in normalized,
        "alpha PRE text carries byte-level rewrite result",
    )

    # Segment table: actual text, parsed references, style and engine params.
    pre_seg = next(
        s for s in first["segments"] if s["kind"] == "pre_dialogue"
    )
    H.eq(pre_seg["tag"], "text0042", "alpha PRE tag")
    H.eq([a["raw"] for a in pre_seg["pre_attributes"]], ["@box0"], "alpha PRE attrs")
    H.check("第一句测试。" in pre_seg["text"], "alpha segment actual text")
    H.check("SetTextAH( 保留字面 )" in pre_seg["text"], "alpha segment rewritten text")
    H.check("SetTextA( 保留字面 )" in pre_seg["original_text"], "alpha segment original text")
    H.eq(pre_seg["text_sha256"], sha_hex(pre_seg["text"].encode("gbk")), "alpha segment text sha")
    H.eq(pre_seg["original_text_sha256"], sha_hex(pre_seg["original_text"].encode("gbk")), "alpha original text sha")
    H.eq(pre_seg["style"]["text_call"]["source_form"], "SetTextEXR", "alpha linked text style")
    H.eq(pre_seg["style"]["text_call"]["rewritten_form"], "SetTextEXH", "alpha linked rewritten style")
    H.eq(pre_seg["style"]["typing"]["source_form"], "TypeBeginRIO", "alpha linked typing style")
    H.eq(pre_seg["style"]["typing"]["rewritten_form"], "TypeBeginHIO", "alpha rewritten typing")
    H.check(pre_seg["style"]["typing"]["style"]["horizontal_wrapper"], "alpha horizontal typing flag")
    H.check(pre_seg["style"]["typing"]["style"]["rewritten"]["intro"], "alpha typing intro")
    H.check(pre_seg["style"]["typing"]["style"]["rewritten"]["outro"], "alpha typing outro")
    H.eq(len(pre_seg["rows"]), 1, "alpha PRE segment row link")

    ref_kinds = [r["kind"] for r in first["references"]]
    H.check("text_tag" in ref_kinds, "alpha text_tag reference")
    H.check("pre_attribute" in ref_kinds, "alpha pre_attribute reference")
    H.check("inline_tag" in ref_kinds, "alpha inline tag reference")
    H.check("variable" in ref_kinds, "alpha variable reference")
    tag_ref = next(r for r in first["references"] if r["kind"] == "text_tag")
    H.eq(tag_ref["tag"], "text00AA", "alpha literal text tag parsed")
    pre_tag_ref = next(
        r for r in first["references"]
        if r["kind"] == "text_tag" and r["tag"] == "text0042"
    )
    H.eq(raw[pre_tag_ref["source_offset"] : pre_tag_ref["source_end"]], b"[text0042]", "alpha tag real slice")
    H.check(
        all(r["kind"] for r in first["references"]),
        "alpha references carry kinds",
    )
    H.eq(
        [r["name"] for r in first["references"] if r["kind"] == "inline_tag"],
        ["RUBY"],
        "alpha inline tag name",
    )
    H.eq(
        [(s["source_form"], s["rewritten_form"]) for s in first["styles"]],
        [
            ("SetTextA", "SetTextAH"),
            ("SetTextEXR", "SetTextEXH"),
            ("TypeBeginRIO", "TypeBeginHIO"),
            ("SetTextEXCColor", "SetTextEXH"),
            ("SetTextEXL", "SetTextEXH"),
            ("TypeBeginCIO", "TypeBeginHIO"),
        ],
        "alpha rewrite mapping styles",
    )
    H.eq(
        [(p["call"], p["rewritten_call"]) for p in first["engine_params"]],
        [
            ("SetTextA", "SetTextAH"),
            ("SetTextEXR", "SetTextEXH"),
            ("TypeBeginRIO", "TypeBeginHIO"),
            ("WaitKey", "WaitKey"),
            ("SetTextEXCColor", "SetTextEXH"),
            ("SetTextEXL", "SetTextEXH"),
            ("TypeBeginCIO", "TypeBeginHIO"),
        ],
        "alpha engine param call mapping",
    )
    color_param = next(
        p for p in first["engine_params"] if p["call"] == "SetTextEXCColor"
    )
    H.eq(color_param["args"][0]["kind"], "string", "alpha color arg kind")
    H.eq(color_param["args"][0]["value"], "RED", "alpha color arg value")
    H.eq(
        first["variables"][0]["name"],
        "route",
        "alpha variable name",
    )
    H.eq(first["variables"][0]["slot"], 3, "alpha explicit source slot")
    H.eq(
        first["variables"][0]["assignments"][0]["value"],
        True,
        "alpha recorded source assignment",
    )
    H.eq(
        [b["name"] for b in first["blocks"] if b["name"] is not None],
        ["main", "ma_alpha.nss_MAIN", "main"],
        "alpha block entries",
    )

    # CLI determinism and no absolute temp paths in JSON table.
    pkg1, table1, _p1 = run_cli(work / "cli1", "ma_alpha.nss", raw, guest)
    pkg2, table2, _p2 = run_cli(work / "cli2", "ma_alpha.nss", raw, guest)
    H.eq(pkg1.read_bytes(), pkg2.read_bytes(), "alpha CLI deterministic package")
    H.eq(table1.read_bytes(), table2.read_bytes(), "alpha CLI deterministic table")
    H.eq(pkg1.read_bytes(), bytes(first["blob"]), "alpha CLI package equals API")
    H.eq(load_json(table1), first["table"], "alpha CLI table equals API table")
    H.check(
        str(work).encode("utf-8") not in table1.read_bytes(),
        "alpha table must not embed temp path",
    )

    # Independent Win64 C pack_reader interop.
    c_work = work / "c_reader"
    c_work.mkdir(parents=True, exist_ok=True)
    try:
        exe = legacy.build_c_reader(c_work)
    except legacy.Failure as exc:
        raise Failure(f"C reader build failed: {exc}") from exc
    if exe is None:
        print("NOTE c-reader skipped: no MSVC toolchain found")
        H.ctx["c_reader_available"] = False
    else:
        run_c_reader(exe, c_work, "alpha", raw, first)
        H.ctx["c_reader_available"] = True
        H.ctx["packages_checked"] = 1


# ---------------------------------------------------------------------------
# Case 2: independent CP932 sample with implicit variables and explicit text


def case_beta(root: Path) -> None:
    work = root / "beta"
    if work.exists():
        shutil.rmtree(work)
    work.mkdir(parents=True)
    raw = sjis(BETA_TEXT)
    H.check(b"\x83\\" in raw, "beta fixture contains CP932 trail 0x5c")
    guest = "nss/ma_beta.nss"

    result = rsc.compile_real_segment(raw, guest, encoding=932)
    H.eq(result["status"], "compiled", f"beta rejected: {result['rejections']}")
    verify_package_independently(raw, guest, 932, result)
    H.eq(result["encoding"], 932, "beta encoding")
    H.eq(
        [row["opcode"] for row in result["rows"]],
        [1, 2, 3, 3, 4, 4, 5],
        "beta opcodes",
    )
    H.eq(result["rows"][0]["operand"], 0, "beta implicit slot zero")
    H.eq(result["rows"][1]["operand"], 6 * 16, "beta jump targets return")
    H.eq(
        result["rows"][0]["source_offset"],
        raw.index(b"if ($latch)") + len(b"if ("),
        "beta condition offset",
    )
    H.eq(result["rows"][2]["source_offset"], raw.index(b"SetTextA("), "beta first show offset")
    H.eq(result["rows"][3]["source_offset"], raw.index(b"SetTextEXC("), "beta second show offset")
    H.eq(result["rows"][4]["source_offset"], raw.index(b"TypeBeginLIO"), "beta typing offset")
    H.eq(result["rows"][5]["source_offset"], raw.index(b"Wait("), "beta wait offset")
    H.eq(result["rows"][6]["source_offset"], raw.rindex(b"return"), "beta return offset")
    H.eq(result["variables"][0]["name"], "$latch", "beta implicit variable name")
    H.eq(result["variables"][0]["binding"], "implicit", "beta implicit binding")
    H.eq(
        [a["value"] for a in result["variables"][0]["assignments"]],
        [False, True],
        "beta recorded assignments",
    )
    H.eq(
        [(s["source_form"], s["rewritten_form"]) for s in result["styles"]],
        [
            ("SetTextA", "SetTextAH"),
            ("SetTextEXC", "SetTextEXH"),
            ("TypeBeginLIO", "TypeBeginHIO"),
        ],
        "beta styles",
    )
    H.eq(
        [(p["call"], [a["value"] for a in p["args"]]) for p in result["engine_params"]],
        [
            ("SetTextA", ["βテスト ソ ｱ [text00BC]"]),
            ("SetTextEXC", ["明示テキスト ソ"]),
            ("TypeBeginLIO", []),
            ("Wait", [120]),
        ],
        "beta engine parameters",
    )
    H.eq(
        [r["kind"] for r in result["references"]],
        ["variable", "variable", "variable", "text_tag"],
        "beta references",
    )
    _head, _rows, strings = read_pack(
        bytes(result["blob"]),
        hashlib.sha256(raw).digest(),
        result["package"]["capabilities"],
        encoding=932,
        rewrite=1,
    )
    H.eq(
        strings,
        sjis("βテスト ソ ｱ [text00BC]")
        + b"\x00"
        + sjis("明示テキスト ソ")
        + b"\x00",
        "beta CP932 string pool",
    )
    H.check(b"\x83\\" in strings, "beta CP932 trail 0x5c preserved")
    H.check(
        result["rewrite"]["converted_byte_length"] == len(raw) + 1,
        "beta growth from SetTextA rewrite only",
    )
    # CLI with explicit 932 also compiles and writes the same artifact.
    pkg, table, _proc = run_cli(
        work, "ma_beta.nss", raw, guest, encoding="932"
    )
    H.eq(pkg.read_bytes(), bytes(result["blob"]), "beta CLI package")
    H.eq(load_json(table), result["table"], "beta CLI table")


# ---------------------------------------------------------------------------
# Case 3: non-story passthrough is strict b04 behavior


def case_non_story(root: Path) -> None:
    work = root / "nonstory"
    if work.exists():
        shutil.rmtree(work)
    work.mkdir(parents=True)
    raw = gbk('SetTextA("plain")\nWaitKey()\nreturn\n')
    result = rsc.compile_real_segment(raw, "nss/function.nss")
    H.eq(result["status"], "compiled", f"non-story rejected: {result['rejections']}")
    H.eq(result["rewrite"]["story_script"], False, "non-story path flag")
    H.eq(result["rewrite"]["changes"], 0, "non-story rewrite changes")
    H.eq(result["rewrite"]["converted_sha256"], sha_hex(raw), "non-story identity hash")
    verify_package_independently(raw, "nss/function.nss", 936, result)
    for row in result["rows"]:
        H.eq(row["converted_offset"], row["source_offset"], "non-story identity offset")
    H.eq(
        [(s["source_form"], s["rewritten_form"]) for s in result["styles"]],
        [("SetTextA", "SetTextA")],
        "non-story no rewrite style",
    )


# ---------------------------------------------------------------------------
# Case 4: explicit rejection before row/package generation


def case_rejections(root: Path) -> None:
    work = root / "reject"
    if work.exists():
        shutil.rmtree(work)
    work.mkdir(parents=True)

    def expect(
        name: str,
        raw: bytes,
        guest: str,
        reason: str,
        offset_bytes: Optional[bytes] = None,
        *,
        encoding: str = "auto",
    ) -> dict[str, Any]:
        result = rsc.compile_real_segment(raw, guest, encoding=encoding)
        H.eq(result["status"], "rejected", f"{name}: status")
        H.eq(result["blob"], None, f"{name}: no package blob")
        H.eq(result["package"], None, f"{name}: no package meta")
        H.eq(result["rows"], [], f"{name}: no executable rows")
        H.eq(result["segments"], [], f"{name}: no segments")
        H.check(len(result["rejections"]) >= 1, f"{name}: rejection exists")
        rej = result["rejections"][0]
        H.eq(rej["reason"], reason, f"{name}: reason")
        if offset_bytes is not None:
            expected_offset = raw.index(offset_bytes)
            H.eq(rej["src_start"], expected_offset, f"{name}: rejection offset")
        H.eq(
            rej["slice_sha256"],
            sha_hex(raw[rej["src_start"] : rej["src_end"]]),
            f"{name}: rejection slice sha",
        )
        H.check(rej["detail"], f"{name}: rejection detail")
        return result

    expect(
        "unsupported_typing_macro",
        gbk('SetTextA("ok")\nTypeBeginBogus()\nreturn\n'),
        "nss/ma_bad.nss",
        "unsupported_call",
        b"TypeBeginBogus",
    )
    expect(
        "undefined_call",
        gbk('SetTextA("ok")\nMysteryCall(1)\nreturn\n'),
        "nss/ma_bad.nss",
        "undefined_call",
        b"MysteryCall",
    )
    expect(
        "dynamic_arg",
        gbk('SetTextA($message)\nreturn\n'),
        "nss/ma_bad.nss",
        "dynamic_expression",
        b"$message",
    )
    expect(
        "negated_condition",
        gbk("if (!flag) {\n  SetTextA(\"x\")\n}\nreturn\n"),
        "nss/ma_bad.nss",
        "unsupported_condition",
        b"!",
    )
    expect(
        "while_loop",
        gbk('while (flag) {\n  SetTextA("x")\n}\nreturn\n'),
        "nss/ma_bad.nss",
        "unsupported_control_flow",
        b"while",
    )
    expect(
        "else_branch",
        gbk('if (flag) {\n  SetTextA("a")\n} else {\n  SetTextA("b")\n}\nreturn\n'),
        "nss/ma_bad.nss",
        "unsupported_control_flow",
        b"else",
    )
    expect(
        "unterminated_pre",
        gbk("<PRE @box0>\n[text0001]\nbody\nSetTextA(\"x\")\n"),
        "nss/ma_bad.nss",
        "unterminated_pre",
        b"<PRE",
    )
    expect(
        "unterminated_string",
        gbk('SetTextA("unterminated\nreturn\n'),
        "nss/ma_bad.nss",
        "unterminated_string",
        b'"unterminated',
    )
    expect(
        "missing_return",
        gbk('SetTextA("x")\n'),
        "nss/ma_bad.nss",
        "missing_return",
    )
    expect(
        "invalid_encoding",
        b'SetTextA("\x81\x20")\nreturn\n',
        "nss/ma_bad.nss",
        "invalid_encoding",
        b"\x81\x20",
    )
    expect(
        "dynamic_member",
        gbk("actor.Speak(1)\nreturn\n"),
        "nss/ma_bad.nss",
        "dynamic_call",
        b"actor.Speak",
    )
    expect(
        "include_unsupported",
        gbk('#include "nss/other.nss"\nreturn\n'),
        "nss/ma_bad.nss",
        "unsupported_include",
        b"#include",
    )
    expect(
        "undefined_call_forward",
        gbk("NotDefined()\nreturn\n"),
        "nss/ma_bad.nss",
        "undefined_call",
        b"NotDefined",
    )

    # CLI rejection removes a stale package and emits a deterministic table.
    bad_raw = gbk("MysteryCall(1)\nreturn\n")
    stale = work / "cli" / "out" / "ma_reject.nss.sp35"
    stale.parent.mkdir(parents=True, exist_ok=True)
    stale.write_bytes(b"stale package must be removed")
    pkg, table, proc = run_cli(
        work / "cli", "ma_reject.nss", bad_raw, "nss/ma_reject.nss", expected_rc=1
    )
    H.check(not pkg.exists(), "reject CLI removes stale package")
    data = load_json(table)
    H.eq(data["status"], "rejected", "reject CLI table status")
    H.eq(data["rows"], [], "reject CLI table rows")
    H.check("REJECT" in proc.stdout, "reject CLI reports rejection")


def main() -> int:
    default_root = Path(
        os.environ.get(
            "INT18_L01_TMP_DIR", "D:/muramasa-t35/int18-01/l01/tmp-real-seg"
        )
    )
    root = default_root
    if root.exists():
        shutil.rmtree(root)
    root.mkdir(parents=True, exist_ok=True)
    try:
        H.run_case("alpha_cp936_real_segment", case_alpha, root)
        H.run_case("beta_cp932_second_sample", case_beta, root)
        H.run_case("non_story_passthrough", case_non_story, root)
        H.run_case("fail_closed_rejections", case_rejections, root)
    finally:
        if os.environ.get("INT18_L01_KEEP_TMP") != "1":
            shutil.rmtree(root, ignore_errors=True)
    if H.failures:
        print(f"REAL_SEG_COMPILE_SELFTEST FAIL cases={H.cases} failures={len(H.failures)}")
        for name, message in H.failures:
            print(f"  {name}: {message}")
        return 1
    c_state = (
        "available" if H.ctx.get("c_reader_available") else "skipped"
    )
    print(
        f"REAL_SEG_COMPILE_SELFTEST PASS cases={H.cases} "
        f"assertions={H.assertions} c_reader={c_state} "
        f"packages_checked={H.ctx.get('packages_checked', 0)}"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
