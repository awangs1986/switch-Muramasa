#!/usr/bin/env python3
"""Synthetic self-tests for AR44 typed IR lowering.

All fixtures are generated in memory.  No game assets, raw script files,
profiles, saves, or external tools are read or executed.
"""

from __future__ import annotations

import hashlib
import json
import sys
import unittest
from pathlib import Path

sys.dont_write_bytecode = True

HERE = Path(__file__).resolve().parent
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))

import ar44_lower  # noqa: E402
import ar44_structure  # noqa: E402


def gbk(text: str) -> bytes:
    return text.encode("gbk")


def cp932(text: str) -> bytes:
    return text.encode("cp932")


def find_pair(encoding: int, trail: int) -> bytes:
    codec = "gbk" if encoding == 936 else "cp932"
    for lead in range(0x81, 0xFF):
        pair = bytes((lead, trail))
        try:
            text = pair.decode(codec)
        except UnicodeDecodeError:
            continue
        if len(text) == 1 and text.encode(codec) == pair:
            return pair
    raise AssertionError(f"no pair for trail {trail:#x} in {codec}")


def walk_nodes(nodes):
    for node in nodes:
        yield node
        for child in node.get("body", []):
            yield from walk_nodes([child])


def all_ir_nodes(result):
    yield from walk_nodes(result["root"]["body"])
    for declaration in result["declarations"]:
        yield from walk_nodes(declaration["body"])


def call_by_callee(result, name: bytes):
    for call in result["calls"]:
        if call.get("callee_hex") == name.hex():
            return call
    raise AssertionError(f"call not found: {name!r}")


def node_by_kind(nodes, kind: str):
    for node in nodes:
        if node.get("kind") == kind:
            return node
    raise AssertionError(f"node kind not found: {kind!r}")


class LowerTests(unittest.TestCase):
    def test_cp936_hierarchy_pre_conditions_and_calls(self) -> None:
        raw = b"".join(
            [
                b"// synthetic unit\n",
                gbk(
                    "chapter 序章 {\n"
                    "  scene main.route {\n"
                    "    function Helper($a, #b) {\n"
                ),
                b"      <PRE @box0>\n"
                b'      prose [text0042] " } //\n'
                b"      </PRE>\n",
                gbk(
                    "      var visible = 0\n"
                    "      visible = visible + 1\n"
                    "      if (visible && Helper(1, 2)) {\n"
                    "        { Wait(10); }\n"
                    "      } else {\n"
                ),
                b'        SetTextA("ok");\n',
                gbk(
                    "      }\n"
                    "      label done\n"
                    "      return\n"
                    "    }\n"
                    "    method Other() {\n"
                ),
                b"      Helper(1, 2);\n",
                gbk(
                    "    }\n"
                    "  }\n"
                    "}\n"
                ),
            ]
        )

        result = ar44_lower.lower_unit(7, raw, 936)
        self.assertEqual(result["format"], ar44_lower.FORMAT)
        self.assertEqual(result["ordinal"], 7)
        self.assertFalse(result["full_execution"])
        self.assertFalse(result["ready"])
        self.assertFalse(result["execution_ready"])
        self.assertEqual(result["execution_claim"], "none")
        self.assertEqual(result["binding_claim"], "none")
        self.assertEqual(
            result["source_sha256"], hashlib.sha256(raw).hexdigest()
        )
        self.assertTrue(result["lowering_complete"])
        self.assertEqual(result["status"], "lowered")
        self.assertEqual(result, ar44_lower.lower_unit(7, raw, 936))

        decls = result["declarations"]
        self.assertEqual(
            [d["kind"] for d in decls],
            ["chapter", "scene", "function", "var", "method"],
        )
        chapter, scene, helper, visible, other = decls
        self.assertTrue(all(d["supported"] for d in decls))
        self.assertTrue(all(d["lowering_complete"] for d in decls))
        self.assertEqual(chapter["parent_decl"], None)
        self.assertEqual(scene["parent_decl"], chapter["declaration_index"])
        self.assertEqual(
            helper["parent_decl"], scene["declaration_index"]
        )
        self.assertEqual(
            visible["parent_decl"], helper["declaration_index"]
        )
        self.assertEqual(other["parent_decl"], scene["declaration_index"])
        self.assertEqual(
            bytes.fromhex(chapter["name_hex"]).decode("gbk"), "序章"
        )
        self.assertEqual(
            [bytes.fromhex(p["name_hex"]) for p in helper["params"]],
            [b"$a", b"#b"],
        )
        self.assertEqual(visible["initializer"]["expr_hex"], b"0".hex())
        self.assertEqual(visible["initializer_operator"], "=")

        # Definitions are never flattened into their parent or root bodies.
        root_body = result["root"]["body"]
        self.assertEqual(
            [n["node_kind"] for n in root_body], ["declaration_ref"]
        )
        self.assertEqual(
            root_body[0]["declaration_index"], chapter["declaration_index"]
        )
        self.assertEqual(
            [n["node_kind"] for n in chapter["body"]], ["declaration_ref"]
        )
        self.assertEqual(
            [n["node_kind"] for n in scene["body"]],
            ["declaration_ref", "declaration_ref"],
        )
        self.assertEqual(
            [n["declaration_kind"] for n in scene["body"]],
            ["function", "method"],
        )
        self.assertNotIn("body", scene["body"][0])

        helper_body = helper["body"]
        self.assertEqual(
            [n["node_kind"] for n in helper_body],
            [
                "pre",
                "declaration_ref",
                "assignment",
                "control",
                "control",
                "label",
                "statement",
            ],
        )
        self.assertEqual(
            [n["order"] for n in helper_body],
            sorted(n["order"] for n in helper_body),
        )
        self.assertNotIn(
            b"Wait".hex(),
            [n.get("callee_hex") for n in helper_body],
        )

        pre = result["pre_blocks"][0]
        self.assertTrue(pre["closed"])
        self.assertEqual(
            raw[pre["open_start"] : pre["open_end"]], b"<PRE @box0>"
        )
        self.assertEqual(
            raw[pre["close_start"] : pre["close_end"]], b"</PRE>"
        )
        self.assertEqual(
            pre["body_sha256"],
            hashlib.sha256(
                raw[pre["body_start"] : pre["body_end"]]
            ).hexdigest(),
        )
        self.assertEqual(
            pre["attributes"][0]["name_hex"].lower(), b"box0".hex()
        )
        self.assertEqual(
            pre["text_tags"][0]["tag_hex"], b"[text0042]".hex()
        )

        assignment = next(
            n for n in helper_body if n["node_kind"] == "assignment"
        )
        self.assertEqual(assignment["target_hex"], b"visible".hex())
        self.assertEqual(assignment["operator"], "=")
        self.assertEqual(
            raw[assignment["rhs_start"] : assignment["rhs_end"]],
            b"visible + 1",
        )
        self.assertEqual(assignment["rhs"]["syntax"], "expression")

        if_node = next(
            n
            for n in helper_body
            if n["node_kind"] == "control" and n["kind"] == "if"
        )
        cond = if_node["condition"]
        self.assertTrue(cond["present"])
        self.assertTrue(cond["grouped"])
        self.assertEqual(
            raw[cond["src_start"] : cond["src_end"]],
            b"visible && Helper(1, 2)",
        )
        self.assertEqual(
            raw[cond["condition_start"] : cond["condition_end"]],
            b"(visible && Helper(1, 2))",
        )
        self.assertTrue(cond["nested"])
        self.assertTrue(cond["balanced"])
        self.assertEqual(if_node["body"][0]["node_kind"], "block")
        self.assertEqual(
            call_by_callee(result, b"Wait")["statement_index"],
            if_node["body"][0]["body"][0]["statement_index"],
        )
        else_node = next(
            n
            for n in helper_body
            if n["node_kind"] == "control" and n["kind"] == "else"
        )
        self.assertFalse(else_node["condition"]["present"])
        self.assertEqual(else_node["body"][0]["node_kind"], "call")

        helper_call = call_by_callee(result, b"Helper")
        self.assertTrue(helper_call["linked"])
        self.assertFalse(helper_call["unresolved"])
        self.assertEqual(
            helper_call["linked_definition"]["declaration_index"],
            helper["declaration_index"],
        )
        self.assertEqual(helper_call["binding_status"], "not_bound")
        self.assertEqual(
            [a["present"] for a in helper_call["args"]], [True, True]
        )
        self.assertEqual(
            call_by_callee(result, b"SetTextA")["link_class"],
            "engine_external",
        )
        self.assertEqual(len(result["linked"]), 2)
        self.assertEqual(result["unresolved"], [])
        self.assertEqual(result["unsupported"], [])

        for node in all_ir_nodes(result):
            self.assertLessEqual(0, node["src_start"])
            self.assertGreaterEqual(node["src_end"], node["src_start"])
            self.assertLessEqual(node["src_end"], len(raw))
            self.assertEqual(
                node["byte_length"], node["src_end"] - node["src_start"]
            )
            self.assertEqual(
                node["line"], raw[: node["src_start"]].count(b"\n") + 1
            )

        summary_json = json.dumps(result["summary"], ensure_ascii=False)
        for secret in (
            "序章",
            "Helper",
            "SetTextA",
            "visible",
            "main.route",
            "done",
        ):
            self.assertNotIn(secret, summary_json)
        full_json = json.dumps(result, ensure_ascii=False, sort_keys=True)
        self.assertIn('"binding_claim":"none"', json.dumps(result, sort_keys=True, separators=(",", ":")))
        self.assertTrue(full_json)
        self.assertEqual(result["summary"]["declarations"], 5)
        self.assertEqual(result["summary"]["block_declarations"], 4)
        self.assertEqual(result["summary"]["variable_declarations"], 1)
        self.assertEqual(result["summary"]["script_declarations"], 2)
        self.assertEqual(result["summary"]["calls"], 4)
        self.assertEqual(result["summary"]["calls_linked"], 2)
        self.assertEqual(result["summary"]["calls_engine_external"], 2)
        self.assertFalse(result["summary"]["ready"])

    def test_argument_split_missing_nested_quotes_multibyte(self) -> None:
        pair = find_pair(936, 0x5C)
        raw = b"".join(
            [
                b"function F() {\n",
                b'  Dispatch("a,b", , Nested(1 /* , */, [2, 3], {k: 4}), '
                b'"x\\"y", "'
                + pair
                + b'", $v, )\n',
                b"}\n",
            ]
        )
        result = ar44_lower.lower_unit(0, raw, 936)
        call = call_by_callee(result, b"Dispatch")
        args = call["args"]
        self.assertEqual(len(args), 7)
        self.assertEqual(call["arg_count"], 7)
        self.assertEqual(call["arg_slot_count"], 7)
        self.assertEqual(
            [a["missing"] for a in args],
            [False, True, False, False, False, False, True],
        )
        self.assertEqual(
            [a["present"] for a in args],
            [True, False, True, True, True, True, False],
        )
        self.assertEqual(
            [a["syntax"] for a in args],
            [
                "string",
                "missing",
                "nested_expression",
                "string",
                "string",
                "variable",
                "missing",
            ],
        )
        self.assertEqual(raw[args[0]["src_start"] : args[0]["src_end"]], b'"a,b"')
        self.assertEqual(args[0]["expr_hex"], b'"a,b"'.hex())
        self.assertIsNone(args[1]["src_start"])
        self.assertIsNone(args[1]["expr_hex"])
        self.assertGreater(args[1]["slot_end"], args[1]["slot_start"])
        self.assertEqual(
            raw[args[2]["src_start"] : args[2]["src_end"]],
            b"Nested(1 /* , */, [2, 3], {k: 4})",
        )
        self.assertTrue(args[2]["nested"])
        self.assertEqual(
            args[2]["nesting"], {"paren": 1, "bracket": 1, "brace": 1}
        )
        self.assertTrue(args[2]["balanced"])
        self.assertIn(b"/* , */".hex(), args[2]["expr_hex"])
        self.assertEqual(
            raw[args[3]["src_start"] : args[3]["src_end"]], b'"x\\"y"'
        )
        self.assertEqual(raw[args[4]["src_start"] : args[4]["src_end"]], b'"' + pair + b'"')
        self.assertEqual(
            raw[args[5]["src_start"] : args[5]["src_end"]], b"$v"
        )
        self.assertIsNone(args[6]["src_start"])
        self.assertLessEqual(args[6]["slot_start"], args[6]["slot_end"])
        self.assertEqual(args[6]["slot_end"], call["rparen_start"])
        for arg in args:
            if arg["present"]:
                self.assertEqual(
                    arg["slice_sha256"],
                    hashlib.sha256(
                        raw[arg["src_start"] : arg["src_end"]]
                    ).hexdigest(),
                )
                self.assertTrue(arg["for_expr_compile"]["present"])
        self.assertTrue(call["unresolved"])
        self.assertIn("missing_call_argument", call["unsupported_reasons"])
        self.assertIn(
            "undefined_script_function",
            {entry.get("reason") for entry in result["unresolved"]},
        )
        self.assertNotIn(
            call["callee_hex"],
            [entry.get("callee_hex") for entry in result["linked"]],
        )

    def test_linked_unresolved_dynamic_ambiguous_and_engine(self) -> None:
        raw = gbk(
            "function Target($a, $b) {\n"
            "  return\n"
            "}\n"
            "function Caller() {\n"
            "  Target(1, 2);\n"
            "  Missing(3);\n"
            "  $fn(4);\n"
            "  obj.method(5);\n"
            '  SetTextA("hi");\n'
            "}\n"
        )
        result = ar44_lower.lower_unit(3, raw, 936)
        target_call = call_by_callee(result, b"Target")
        self.assertTrue(target_call["linked"])
        self.assertFalse(target_call["unresolved"])
        self.assertEqual(
            target_call["link_state"],
            "candidate_script_unique_same_unit",
        )
        self.assertEqual(
            target_call["linked_definition"]["declaration_index"],
            next(
                d["declaration_index"]
                for d in result["declarations"]
                if d["name_hex"] == b"Target".hex()
            ),
        )
        self.assertEqual(len(result["linked"]), 1)

        missing = call_by_callee(result, b"Missing")
        self.assertFalse(missing["linked"])
        self.assertTrue(missing["unresolved"])
        self.assertEqual(missing["link_class"], "unresolved")
        self.assertTrue(missing["supported"])
        self.assertFalse(missing["lowering_complete"])
        self.assertIn("undefined_script_function", missing["unresolved_reason"])

        dynamic_local = call_by_callee(result, b"$fn")
        self.assertTrue(dynamic_local["dynamic"])
        self.assertTrue(dynamic_local["unresolved"])
        self.assertFalse(dynamic_local["supported"])
        self.assertIn("dynamic_call_target", dynamic_local["unsupported_reasons"])

        dynamic_member = call_by_callee(result, b"obj")
        self.assertTrue(dynamic_member["dynamic"])
        self.assertTrue(dynamic_member["unresolved"])
        self.assertIn(
            "member_or_index_call", dynamic_member["unsupported_reasons"]
        )

        engine = call_by_callee(result, b"SetTextA")
        self.assertTrue(engine["engine_external"])
        self.assertFalse(engine["linked"])
        self.assertFalse(engine["unresolved"])
        self.assertEqual(engine["link_class"], "engine_external")
        self.assertTrue(engine["supported"])

        self.assertEqual(len(result["unresolved"]), 3)
        self.assertEqual(
            {entry["callee_hex"] for entry in result["unresolved"]},
            {b"Missing".hex(), b"$fn".hex(), b"obj".hex()},
        )
        self.assertTrue(result["unsupported"])
        self.assertFalse(result["lowering_complete"])
        self.assertFalse(result["ready"])
        self.assertEqual(result["summary"]["calls_linked"], 1)
        self.assertEqual(result["summary"]["calls_unresolved"], 3)
        self.assertEqual(result["summary"]["calls_engine_external"], 1)
        self.assertEqual(result["summary"]["calls_dynamic"], 2)
        self.assertNotIn(
            "Target", json.dumps(result["summary"], ensure_ascii=False)
        )

        ambiguous_raw = gbk(
            "function Dup($a) {\n"
            "  return\n"
            "}\n"
            "function Dup($a, $b) {\n"
            "  return\n"
            "}\n"
            "Dup(1);\n"
        )
        ambiguous = ar44_lower.lower_unit(4, ambiguous_raw, 936)
        dup_call = call_by_callee(ambiguous, b"Dup")
        self.assertFalse(dup_call["linked"])
        self.assertTrue(dup_call["unresolved"])
        self.assertTrue(dup_call["ambiguous"])
        self.assertEqual(
            dup_call["unresolved_reason"], "candidate_script_ambiguous"
        )
        self.assertEqual(
            dup_call["link_state"], "candidate_script_ambiguous"
        )
        self.assertEqual(ambiguous["summary"]["calls_ambiguous"], 1)
        self.assertEqual(len(ambiguous["unresolved"]), 1)
        self.assertEqual(len(ambiguous["linked"]), 0)

    def test_unsupported_constructs_assignments_and_rejections(self) -> None:
        raw = gbk(
            "function Bad() {\n"
            "  var x = 0\n"
            "  x = x + 1\n"
            "  x %= 2\n"
            "  x =\n"
            "  for (x = 0; x < 2; x += 1) {\n"
            "    x++;\n"
            "  }\n"
            "  switch (x) {\n"
            "    case 1:\n"
            "      x++;\n"
            "      break;\n"
            "    default:\n"
            "      x--;\n"
            "  }\n"
            "  while (x > 0) {\n"
            "    x = x - 1;\n"
            "  }\n"
            "  UnknownThing(1,,2);\n"
            "  <PRE @box>\n"
            "  raw [text0001]\n"
            "  </PRE>\n"
            "  if (x) {\n"
            "    return 1;\n"
            "  }\n"
            "}\n"
        )
        result = ar44_lower.lower_unit(0, raw, 936)
        assignments = result["assignments"]
        self.assertGreaterEqual(len(assignments), 6)
        modulo = next(
            n for n in assignments if n.get("operator") == "%="
        )
        self.assertFalse(modulo["supported"])
        self.assertIn(
            "unsupported_assignment_operator", modulo["unsupported_reasons"]
        )
        missing_rhs = next(
            n
            for n in assignments
            if n.get("operator") == "="
            and isinstance(n.get("rhs"), dict)
            and not n["rhs"]["present"]
        )
        self.assertFalse(missing_rhs["supported"])
        self.assertIn(
            "missing_assignment_rhs", missing_rhs["unsupported_reasons"]
        )
        postfix = [
            n for n in assignments if n.get("operator") in ("++", "--")
        ]
        self.assertEqual(len(postfix), 3)
        self.assertTrue(all(n["supported"] for n in postfix))

        for_node = next(
            n for n in all_ir_nodes(result) if n.get("kind") == "for"
        )
        self.assertEqual(for_node["ir_kind"], "condition")
        self.assertTrue(for_node["condition"]["present"])
        self.assertIn(
            "unsupported_control_kind", for_node["unsupported_reasons"]
        )
        self.assertTrue(for_node["body"])
        switch_node = next(
            n for n in all_ir_nodes(result) if n.get("kind") == "switch"
        )
        self.assertIn(
            "unsupported_control_kind", switch_node["unsupported_reasons"]
        )
        while_node = next(
            n for n in all_ir_nodes(result) if n.get("kind") == "while"
        )
        self.assertTrue(while_node["supported"])
        self.assertEqual(
            raw[while_node["condition"]["src_start"] : while_node["condition"]["src_end"]],
            b"x > 0",
        )
        ret = next(
            n
            for n in all_ir_nodes(result)
            if n.get("node_kind") == "statement"
            and n.get("kind") == "return"
        )
        self.assertEqual(
            raw[ret["operand"]["src_start"] : ret["operand"]["src_end"]],
            b"1",
        )
        self.assertTrue(ret["supported"])

        unknown_call = call_by_callee(result, b"UnknownThing")
        self.assertEqual(len(unknown_call["args"]), 3)
        self.assertEqual(
            [a["missing"] for a in unknown_call["args"]],
            [False, True, False],
        )
        self.assertIn(
            "missing_call_argument", unknown_call["unsupported_reasons"]
        )
        self.assertTrue(result["unresolved"])
        self.assertFalse(result["lowering_complete"])
        self.assertFalse(result["ready"])
        var_decl = next(d for d in result["declarations"] if d["kind"] == "var")
        self.assertTrue(var_decl["supported"])

        no_init = ar44_lower.lower_unit(0, gbk("var noinit\n"), 936)
        self.assertEqual(no_init["declarations"][0]["kind"], "var")
        self.assertFalse(no_init["declarations"][0]["supported"])
        self.assertIn(
            "missing_initializer",
            no_init["declarations"][0]["unsupported_reasons"],
        )
        self.assertFalse(no_init["ready"])

        reasons = {
            reason
            for entry in result["unsupported"]
            for reason in entry.get("reasons", [])
        }
        self.assertIn("unsupported_control_kind", reasons)
        self.assertIn("unsupported_assignment_operator", reasons)
        self.assertIn("missing_assignment_rhs", reasons)
        self.assertIn("missing_call_argument", reasons)

        # Unclosed declaration and unclosed PRE propagate rejections and flags.
        unclosed = gbk(
            "function Broken() {\n"
            '  SetTextA("x");\n'
        )
        broken = ar44_lower.lower_unit(0, unclosed, 936)
        self.assertTrue(broken["rejections"])
        self.assertEqual(broken["status"], "rejected")
        self.assertFalse(broken["lowering_complete"])
        self.assertFalse(broken["declarations"][0]["supported"])
        self.assertFalse(broken["declarations"][0]["closed"])
        self.assertIn(
            "unterminated_block",
            {r.get("reason") for r in broken["rejections"]},
        )
        self.assertIn(
            "unclosed_declaration_body",
            broken["declarations"][0]["unsupported_reasons"],
        )
        self.assertFalse(broken["root"]["body"][0]["supported"])

        pre_bad = gbk("<PRE @box>\nbody [text0001]\n")
        bad_pre = ar44_lower.lower_unit(0, pre_bad, 936)
        self.assertEqual(bad_pre["status"], "rejected")
        self.assertEqual(len(bad_pre["pre_blocks"]), 1)
        self.assertFalse(bad_pre["pre_blocks"][0]["closed"])
        self.assertFalse(bad_pre["pre_blocks"][0]["supported"])
        self.assertIn(
            "unterminated_pre",
            {r.get("reason") for r in bad_pre["rejections"]},
        )
        self.assertFalse(bad_pre["ready"])

    def test_cp932_quotes_halfwidth_validation_and_json_safety(self) -> None:
        raw = b"".join(
            [
                b"function Main($v) {\n",
                b'  SetTextA("'
                + cp932("表ｱｲｳ, // not comment { }")
                + b'", 1);\n',
                b"}\n",
            ]
        )
        result = ar44_lower.lower_unit(9, raw, 932)
        self.assertEqual(result["encoding"], 932)
        self.assertEqual(result["rejections"], [])
        self.assertEqual(result["status"], "lowered")
        self.assertTrue(result["lowering_complete"])
        self.assertFalse(result["ready"])
        call = call_by_callee(result, b"SetTextA")
        self.assertEqual(len(call["args"]), 2)
        self.assertEqual(call["args"][0]["syntax"], "string")
        self.assertEqual(call["args"][1]["syntax"], "number")
        self.assertEqual(
            raw[
                call["args"][0]["src_start"] : call["args"][0]["src_end"]
            ],
            b'"' + cp932("表ｱｲｳ, // not comment { }") + b'"',
        )
        self.assertTrue(call["engine_external"])
        self.assertEqual(result["summary"]["calls_engine_external"], 1)
        self.assertFalse(result["summary"]["ready"])

        encoded = json.dumps(
            result, ensure_ascii=False, sort_keys=True, separators=(",", ":")
        )
        self.assertTrue(encoded)
        self.assertNotIn("表ｱｲｳ", json.dumps(result["summary"], ensure_ascii=False))
        self.assertNotIn("SetTextA", json.dumps(result["summary"], ensure_ascii=False))

        with self.assertRaises(TypeError):
            ar44_lower.lower_unit(True, raw, 936)  # type: ignore[arg-type]
        with self.assertRaises(TypeError):
            ar44_lower.lower_unit(0, "not bytes", 936)  # type: ignore[arg-type]
        with self.assertRaises(ValueError):
            ar44_lower.lower_unit(0, raw, 65001)


if __name__ == "__main__":
    unittest.main()
