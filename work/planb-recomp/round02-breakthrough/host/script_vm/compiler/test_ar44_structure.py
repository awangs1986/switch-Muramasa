#!/usr/bin/env python3
"""Synthetic self-tests for the AR44 structural indexer.

All fixtures are generated in memory; no game data, saves, profiles, or
archive files are read.
"""

from __future__ import annotations

import json
import sys
import unittest
from pathlib import Path

sys.dont_write_bytecode = True

HERE = Path(__file__).resolve().parent
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))

import ar44_structure  # noqa: E402


def gbk(text: str) -> bytes:
    return text.encode("gbk")


def cp932(text: str) -> bytes:
    return text.encode("cp932")


def find_gbk_backslash_trail() -> bytes:
    for lead in range(0x81, 0xFF):
        pair = bytes((lead, 0x5C))
        try:
            if len(pair.decode("gbk")) == 1:
                return pair
        except UnicodeDecodeError:
            continue
    raise AssertionError("no GBK pair with 0x5c trail found")


class StructureTests(unittest.TestCase):
    def test_cp936_real_aggregate_shapes(self) -> None:
        trail = find_gbk_backslash_trail()
        raw = b"".join(
            [
                b"// line comment { } \" // [text9999] " + trail + b"\n",
                gbk("/* block comment \"unclosed\n")
                + gbk("   nested /* inner 内层 */ still comment } //\n")
                + b"*/\n",
                gbk("chapter 序章 {\n"),
                b"  scene main.route_01 {\n",
                b"    function Helper($arg, #flag) {\n",
                b"      $latch = true\n",
                b"      #count += 1\n",
                b"      label start\n",
                b'      SetTextA("prose '
                + trail
                + b' // not comment { } [text7777] <PRE>")\n',
                b"      if ($latch) {\n",
                b"        Helper(1);\n",
                b"      } else {\n",
                b"        { MysteryCall(); }\n",
                b"      }\n",
                b"      while (#count < 3) {\n",
                b"        [text0001]\n",
                b"      }\n",
                b"      switch (#count) {\n",
                b"        case @choice_one:\n",
                b"          @choice_two:\n",
                b"          WaitKey();\n",
                b"        default: {\n",
                b'          SetTextAH("done");\n',
                b"        }\n",
                b"      }\n",
                b"      <PRE @box0>\n",
                b'<RUBY text=x>raw prose } " // SetTextA("fake") [text0042]\n',
                b"</PRE>\n",
                b"      done:\n",
                b"      return;\n",
                b"    }\n",
                b"    var visible = 0\n",
                b"  }\n",
                b"}\n",
            ]
        )
        result = ar44_structure.index_unit(raw, 936)
        self.assertEqual(result["format"], ar44_structure.FORMAT)
        self.assertFalse(result["full_execution"])
        self.assertEqual(result["encoding"], 936)
        self.assertEqual(result["source_sha256"], result["source_sha"])
        self.assertEqual(len(result["source_sha256"]), 64)

        decls = result["declarations"]
        self.assertEqual(
            [d["kind"] for d in decls],
            ["chapter", "scene", "function", "var"],
        )
        self.assertEqual(bytes.fromhex(decls[0]["name_hex"]).decode("gbk"), "序章")
        self.assertEqual(
            bytes.fromhex(decls[1]["name_hex"]), b"main.route_01"
        )
        self.assertEqual(bytes.fromhex(decls[2]["name_hex"]), b"Helper")
        self.assertEqual(
            [p["name_hex"] for p in decls[2]["params"]],
            [b"$arg".hex(), b"#flag".hex()],
        )
        self.assertEqual(bytes.fromhex(decls[3]["name_hex"]), b"visible")
        self.assertEqual(decls[2]["parent_decl"], 1)
        self.assertEqual(decls[3]["parent_decl"], 1)

        labels = result["labels"]
        self.assertEqual(
            [l["kind"] for l in labels], ["keyword", "choice", "plain"]
        )
        self.assertEqual(bytes.fromhex(labels[0]["name_hex"]), b"start")
        self.assertEqual(bytes.fromhex(labels[1]["name_hex"]), b"@choice_two")
        self.assertEqual(bytes.fromhex(labels[2]["name_hex"]), b"done")

        pre_blocks = result["pre_blocks"]
        self.assertEqual(len(pre_blocks), 1)
        pre = pre_blocks[0]
        self.assertTrue(pre["closed"])
        self.assertEqual(pre["attribute_count"], 1)
        self.assertEqual(pre["attributes"][0]["kind"], "at_identifier")
        self.assertEqual(
            bytes.fromhex(pre["attributes"][0]["name_hex"]), b"box0"
        )
        self.assertEqual(len(pre["text_tags"]), 1)
        self.assertEqual(
            bytes.fromhex(pre["text_tags"][0]["tag_hex"]), b"[text0042]"
        )
        self.assertIn(b"raw prose", raw[pre["body_start"] : pre["body_end"]])
        self.assertEqual(raw[pre["close_start"] : pre["close_end"]], b"</PRE>")

        stmts = result["statements"]
        self.assertTrue(any(s["kind"] == "marker" for s in stmts))
        self.assertFalse(
            any(s.get("callee_hex") == b"fake".hex() for s in stmts)
        )
        self.assertEqual(result["summary"]["pre_text_tags"], 1)
        self.assertEqual(result["summary"]["markers"], 2)

        calls = [s for s in stmts if s["kind"] == "call"]
        by_callee = {
            bytes.fromhex(s["callee_hex"]): s for s in calls
        }
        self.assertEqual(by_callee[b"Helper"]["resolution"], "script_function")
        self.assertEqual(by_callee[b"SetTextA"]["resolution"], "engine")
        self.assertEqual(by_callee[b"SetTextAH"]["resolution"], "engine")
        self.assertEqual(by_callee[b"WaitKey"]["resolution"], "engine")
        self.assertEqual(by_callee[b"MysteryCall"]["resolution"], "unresolved")
        self.assertIn("MysteryCall()", raw[by_callee[b"MysteryCall"]["src_start"] : by_callee[b"MysteryCall"]["src_end"]].decode("gbk"))

        block_stmt = next(s for s in stmts if s["kind"] == "block")
        self.assertEqual(
            by_callee[b"MysteryCall"]["parent_statement"],
            block_stmt["index"],
        )
        self.assertEqual(by_callee[b"MysteryCall"]["scope_depth"], 5)

        for group in (
            result["declarations"],
            result["statements"],
            result["labels"],
            result["pre_blocks"],
        ):
            for item in group:
                self.assertGreaterEqual(item["src_start"], 0)
                self.assertGreaterEqual(item["src_end"], item["src_start"])
                self.assertLessEqual(item["src_end"], len(raw))
                self.assertEqual(
                    item["byte_length"], item["src_end"] - item["src_start"]
                )
                self.assertEqual(
                    item["line"],
                    raw[: item["src_start"]].count(b"\n") + 1,
                )

        self.assertTrue(
            any(u["reason"] == "undefined_script_function" for u in result["unresolved"])
        )
        self.assertEqual(result["summary"]["calls_script_function"], 1)
        self.assertEqual(result["summary"]["calls_engine"], 3)
        self.assertEqual(result["summary"]["calls_unresolved"], 1)

        encoded_result = json.dumps(result, ensure_ascii=False)
        encoded_summary = json.dumps(result["summary"], ensure_ascii=False)
        for secret in ("序章", "Helper", "MysteryCall", "raw prose", "box0"):
            self.assertNotIn(secret, encoded_result)
            self.assertNotIn(secret, encoded_summary)
        self.assertEqual(result, ar44_structure.index_unit(raw, 936))

    def test_cp932_trail_0x5c_and_halfwidth(self) -> None:
        raw = b"".join(
            [
                b"// "
                + cp932("表ソ ｱｲｳ // { }")
                + b"\n",
                b"function Main($v) {\n",
                b'  SetTextA("' + cp932("表") + b' // not comment { } [text1234] <PRE>");\n',
                b"  if ($v) {\n",
                b"    Wait(120);\n",
                b"  } else {\n",
                b"    return;\n",
                b"  }\n",
                b"  <PRE @box>\n",
                cp932("表 ｱｲｳ raw prose } //\n"),
                b"</PRE>\n",
                b"}\n",
            ]
        )
        result = ar44_structure.index_unit(raw, 932)
        self.assertEqual(result["rejections"], [])
        self.assertEqual(
            [d["kind"] for d in result["declarations"]], ["function"]
        )
        self.assertEqual(
            bytes.fromhex(result["declarations"][0]["name_hex"]), b"Main"
        )
        self.assertEqual(len(result["pre_blocks"]), 1)
        self.assertTrue(result["pre_blocks"][0]["closed"])
        calls = [s for s in result["statements"] if s["kind"] == "call"]
        self.assertEqual(
            {bytes.fromhex(s["callee_hex"]) for s in calls},
            {b"SetTextA", b"Wait"},
        )
        self.assertTrue(
            all(s["resolution"] == "engine" for s in calls)
        )
        wait_stmt = next(
            s for s in calls
            if bytes.fromhex(s["callee_hex"]) == b"Wait"
        )
        wait_off = raw.index(b"Wait(120)")
        self.assertEqual(wait_stmt["src_start"], wait_off)
        self.assertEqual(wait_stmt["line"], 5)
        self.assertEqual(wait_stmt["column"], 5)
        self.assertEqual(
            raw[wait_stmt["src_start"] : wait_stmt["src_end"]], b"Wait(120)"
        )

    def test_scope_nesting_allman_and_multiline_params(self) -> None:
        raw = gbk(
            "chapter 1\n"
            "{\n"
            "  scene s.sub\n"
            "  {\n"
            "    function f(\n"
            "      a,\n"
            "      b\n"
            "    )\n"
            "    {\n"
            "      return\n"
            "    }\n"
            "  }\n"
            "}\n"
        )
        result = ar44_structure.index_unit(raw, 936)
        self.assertEqual(result["rejections"], [])
        decls = result["declarations"]
        self.assertEqual([d["kind"] for d in decls], ["chapter", "scene", "function"])
        self.assertEqual([p["name_hex"] for p in decls[2]["params"]], [b"a".hex(), b"b".hex()])
        self.assertEqual(decls[2]["parent_decl"], 1)
        fn_stmt = next(s for s in result["statements"] if s["kind"] == "return")
        self.assertEqual(fn_stmt["parent_decl"], 2)
        self.assertEqual(fn_stmt["scope_depth"], 3)

        nested = gbk(
            "if ($a) {\n"
            "  { Foo(); }\n"
            "}\n"
        )
        nres = ar44_structure.index_unit(nested, 936)
        stmts = nres["statements"]
        if_stmt = next(s for s in stmts if s["kind"] == "if")
        block_stmt = next(s for s in stmts if s["kind"] == "block")
        call_stmt = next(s for s in stmts if s["kind"] == "call")
        self.assertEqual(block_stmt["parent_statement"], if_stmt["index"])
        self.assertEqual(call_stmt["parent_statement"], block_stmt["index"])
        self.assertEqual(call_stmt["scope_depth"], 2)
        self.assertEqual(call_stmt["resolution"], "unresolved")

    def test_unknown_include_unresolved_and_unterminated_string(self) -> None:
        raw = gbk(
            "chapter A {\n"
            "  teleport target\n"
            '#include "x.nss"\n'
            "  MysteryCall();\n"
            "  if (flag) {\n"
            '    SetTextA("unterminated\n'
            "  }\n"
            "}\n"
        )
        result = ar44_structure.index_unit(raw, 936)
        unknown_slices = [
            raw[u["src_start"] : u["src_end"]] for u in result["unknowns"]
        ]
        self.assertTrue(any(b"teleport target" in s for s in unknown_slices))
        self.assertTrue(any(b"#include" in s for s in unknown_slices))
        self.assertTrue(any(b"MysteryCall" in s for s in unknown_slices))
        self.assertGreaterEqual(result["summary"]["unknowns"], 3)
        self.assertGreaterEqual(result["summary"]["unresolved"], 1)
        self.assertEqual(result["summary"]["status"], "rejected")
        reasons = {r["reason"] for r in result["rejections"]}
        self.assertIn("unterminated_string", reasons)
        string_rej = next(
            r for r in result["rejections"] if r["reason"] == "unterminated_string"
        )
        self.assertEqual(
            raw[string_rej["src_start"] : string_rej["src_end"]],
            b'"unterminated',
        )

    def test_invalid_encoding_and_opaque_unclosed_pre(self) -> None:
        raw = (
            b"function F() {\n"
            b'  SetTextA("\x81\x22");\n'
            b"  $x = \x81\x20;\n"
            b"}\n"
        )
        result = ar44_structure.index_unit(raw, 936)
        invalid = [
            r for r in result["rejections"] if r["reason"] == "invalid_encoding"
        ]
        slices = {raw[r["src_start"] : r["src_end"]] for r in invalid}
        self.assertIn(b"\x81\x22", slices)
        self.assertIn(b"\x81\x20", slices)
        self.assertTrue(any(u["reason"] == "unknown_token" for u in result["unknowns"]))
        self.assertEqual(
            [d["kind"] for d in result["declarations"]], ["function"]
        )

        pre_raw = gbk(
            "<PRE @box0>\n"
            'raw } " // SetTextA("fake") [text0001]\n'
        )
        pres = ar44_structure.index_unit(pre_raw, 936)
        self.assertEqual(len(pres["pre_blocks"]), 1)
        self.assertFalse(pres["pre_blocks"][0]["closed"])
        self.assertEqual(len(pres["pre_blocks"][0]["text_tags"]), 1)
        self.assertEqual(pres["statements"], [])
        self.assertIn(
            "unterminated_pre", {r["reason"] for r in pres["rejections"]}
        )
        self.assertFalse(
            any(s.get("callee_hex") == b"fake".hex() for s in pres["statements"])
        )

    def test_unclosed_block_and_comment(self) -> None:
        raw = gbk(
            "function F() {\n"
            '  SetTextA("ok");\n'
        )
        result = ar44_structure.index_unit(raw, 936)
        self.assertEqual(result["declarations"][0]["status"], "rejected")
        self.assertFalse(result["declarations"][0]["closed"])
        self.assertIn(
            "unterminated_block", {r["reason"] for r in result["rejections"]}
        )
        self.assertEqual(
            result["statements"][0]["parent_decl"], 0
        )

        comment_raw = gbk("/* never closed\nfunction F() {}\n")
        cresult = ar44_structure.index_unit(comment_raw, 936)
        self.assertEqual(cresult["declarations"], [])
        self.assertEqual(cresult["statements"], [])
        self.assertIn(
            "unterminated_comment",
            {r["reason"] for r in cresult["rejections"]},
        )

    def test_summary_redaction_and_argument_validation(self) -> None:
        raw = gbk(
            "function SecretName() {\n"
            "  super_secret_identifier = 7\n"
            "  return\n"
            "}\n"
        )
        result = ar44_structure.index_unit(raw, 936)
        summary_json = json.dumps(result["summary"], ensure_ascii=False)
        self.assertNotIn("SecretName", summary_json)
        self.assertNotIn("super_secret_identifier", summary_json)
        self.assertNotIn("SecretName", json.dumps(result, ensure_ascii=False))
        self.assertEqual(result["summary"]["source_sha256"], result["source_sha256"])
        with self.assertRaises(ValueError):
            ar44_structure.index_unit(b"", 65001)


if __name__ == "__main__":
    unittest.main()
