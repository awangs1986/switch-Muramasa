#!/usr/bin/env python3
"""Synthetic self-tests for the AR44 exact-byte symbol-candidate linker.

All fixtures are generated in memory with ``ar44_structure.index_unit``; no
game data, saves, profiles, or archive files are read or executed.
"""

from __future__ import annotations

import copy
import json
import sys
import unittest
from pathlib import Path

sys.dont_write_bytecode = True

HERE = Path(__file__).resolve().parent
if str(HERE) not in sys.path:
    sys.path.insert(0, str(HERE))

import ar44_link  # noqa: E402
import ar44_structure  # noqa: E402


def gbk(text: str) -> bytes:
    return text.encode("gbk")


def unit(raw: bytes, encoding: int = 936) -> dict:
    return ar44_structure.index_unit(raw, encoding)


def call_by_callee(result: dict, name: bytes) -> dict:
    for call in result["calls"]:
        if call["callee_hex"] == name.hex():
            return call
    raise AssertionError(f"call not found: {name!r}")


class LinkTests(unittest.TestCase):
    def test_engine_label_collision_gives_script_precedence(self) -> None:
        definition = unit(
            gbk(
                "function SetTextA($a) {\n"
                "  return;\n"
                "}\n"
            )
        )
        caller = unit(
            gbk(
                "function Caller() {\n"
                "  SetTextA(1);\n"
                "  SetTextUnknown(2);\n"
                "}\n"
            )
        )
        result, summary = ar44_link.link_units(
            [(0, definition), (1, caller)]
        )

        collision = call_by_callee(result, b"SetTextA")
        self.assertEqual(collision["source_resolution"], "engine")
        self.assertTrue(collision["source_engine_heuristic"])
        self.assertEqual(collision["script_candidate_count"], 1)
        self.assertEqual(collision["heuristic_candidate_count"], 1)
        self.assertFalse(collision["ambiguous"])
        self.assertTrue(collision["engine_heuristic_collision"])
        self.assertTrue(collision["engine_heuristic_superseded"])
        self.assertEqual(
            collision["link_state"], "candidate_script_unique_cross_unit"
        )
        self.assertEqual(
            [c["candidate_kind"] for c in collision["candidates"]],
            ["script_definition", "engine_prefix_heuristic"],
        )
        first, heuristic = collision["candidates"]
        self.assertTrue(first["proven"])
        self.assertEqual(first["scope_relation"], "cross_unit")
        self.assertEqual(first["arity_match"], "match")
        self.assertFalse(heuristic["proven"])
        self.assertEqual(heuristic["source_evidence"], "ar44_structure_prefix_heuristic")
        self.assertEqual(heuristic["arity_match"], "unknown")
        self.assertEqual(collision["arity"]["state"], "match")
        self.assertEqual(collision["arity"]["expected_param_counts"], [1])
        self.assertEqual(collision["binding_status"], "not_bound")
        self.assertTrue(collision["requires_review"])

        unknown = call_by_callee(result, b"SetTextUnknown")
        self.assertEqual(unknown["source_resolution"], "engine")
        self.assertEqual(unknown["script_candidate_count"], 0)
        self.assertEqual(unknown["heuristic_candidate_count"], 1)
        self.assertEqual(
            unknown["link_state"], "candidate_engine_heuristic_only"
        )
        self.assertEqual(unknown["candidates"][0]["candidate_kind"], "engine_prefix_heuristic")
        self.assertFalse(unknown["candidates"][0]["proven"])
        self.assertEqual(unknown["arity"]["state"], "unknown")
        self.assertTrue(unknown["requires_review"])

        self.assertEqual(result["binding_claim"], "none")
        self.assertFalse(result["full_execution"])
        self.assertEqual(summary["calls_source_engine"], 2)
        self.assertEqual(
            summary["calls_source_engine_with_script_definitions"], 1
        )
        self.assertEqual(summary["calls_engine_heuristic_superseded"], 1)
        self.assertEqual(summary["calls_engine_heuristic_collision"], 1)
        self.assertEqual(summary["calls_engine_heuristic_candidates"], 2)
        self.assertEqual(summary["link_states"]["candidate_engine_heuristic_only"], 1)

    def test_cross_unit_unique_candidate_dynamic_and_unresolved(self) -> None:
        target = unit(
            gbk(
                "function Target($a, $b) {\n"
                "  return;\n"
                "}\n"
            )
        )
        consumer = unit(
            gbk(
                "function obj() {\n"
                "  return;\n"
                "}\n"
                "function Consumer() {\n"
                "  Target(1, 2);\n"
                "  target(1);\n"
                "  Unknown(3);\n"
                "  $fn(4);\n"
                "  obj.method(5);\n"
                "}\n"
            )
        )
        before = json.dumps(consumer, sort_keys=True)
        units = iter([(7, target), (2, consumer)])
        result, summary = ar44_link.link_units(units)
        self.assertEqual(before, json.dumps(consumer, sort_keys=True))

        self.assertEqual([u["ordinal"] for u in result["units"]], [2, 7])
        self.assertEqual(
            [d["name_hex"] for d in result["definitions"]],
            [b"obj".hex(), b"Consumer".hex(), b"Target".hex()],
        )
        self.assertEqual(
            [d["definition_id"] for d in result["definitions"]], [0, 1, 2]
        )

        matched = call_by_callee(result, b"Target")
        self.assertEqual(matched["source_resolution"], "unresolved")
        self.assertTrue(matched["source_unresolved"])
        self.assertEqual(matched["script_candidate_count"], 1)
        self.assertEqual(matched["cross_unit_candidate_count"], 1)
        self.assertFalse(matched["ambiguous"])
        self.assertEqual(
            matched["link_state"], "candidate_script_unique_cross_unit"
        )
        self.assertEqual(matched["candidates"][0]["definition_id"], 2)
        self.assertTrue(matched["candidates"][0]["proven"])
        self.assertEqual(
            matched["candidates"][0]["source_evidence"],
            "exact_name_declaration",
        )
        self.assertEqual(matched["arity"]["state"], "match")
        self.assertEqual(matched["arity"]["expected_param_counts"], [2])

        case_miss = call_by_callee(result, b"target")
        self.assertEqual(case_miss["script_candidate_count"], 0)
        self.assertEqual(case_miss["link_state"], "unresolved_no_candidate")
        self.assertTrue(case_miss["source_unresolved"])

        missing = call_by_callee(result, b"Unknown")
        self.assertEqual(missing["link_state"], "unresolved_no_candidate")
        self.assertEqual(missing["candidates"], [])
        self.assertEqual(missing["arity"]["state"], "unknown")
        self.assertTrue(missing["requires_review"])

        dynamic_local = call_by_callee(result, b"$fn")
        self.assertTrue(dynamic_local["is_dynamic"])
        self.assertEqual(dynamic_local["dynamic_reason"], "dynamic_call_target")
        self.assertEqual(dynamic_local["link_state"], "dynamic")
        self.assertEqual(dynamic_local["candidates"], [])
        self.assertEqual(dynamic_local["script_candidate_count"], 0)
        self.assertEqual(dynamic_local["binding_status"], "not_bound")

        # The member base bytes equal the same-unit function "obj", but the
        # dynamic call must not be linked to that declaration.
        dynamic_member = call_by_callee(result, b"obj")
        self.assertTrue(dynamic_member["is_dynamic"])
        self.assertEqual(
            dynamic_member["dynamic_reason"], "member_or_index_call"
        )
        self.assertEqual(dynamic_member["link_state"], "dynamic")
        self.assertEqual(dynamic_member["candidates"], [])
        self.assertEqual(dynamic_member["script_candidate_count"], 0)

        consumer_scope = next(
            scope
            for scope in result["scopes"]
            if scope["kind"] == "function"
            and scope["name_hex"] == b"Consumer".hex()
        )
        self.assertEqual(matched["caller_script_id"], consumer_scope["scope_id"])
        self.assertEqual(summary["calls_source_unresolved"], 5)
        self.assertEqual(
            summary["calls_source_unresolved_with_unique_cross_unit_definition"],
            1,
        )
        self.assertEqual(summary["calls_dynamic"], 2)
        self.assertEqual(summary["calls_no_candidate"], 2)
        self.assertNotIn("Target", json.dumps(summary, ensure_ascii=False))
        self.assertNotIn("Unknown", json.dumps(summary, ensure_ascii=False))
        self.assertNotIn(b"Target".hex(), json.dumps(summary))

    def test_scoped_duplicate_names_identity_and_arity(self) -> None:
        raw = gbk(
            "chapter 序章 {\n"
            "  scene route.a {\n"
            "    function Dup($a) {\n"
            "      Dup($a);\n"
            "    }\n"
            "  }\n"
            "  scene route.b {\n"
            "    function Dup($a, $b) {\n"
            "      Dup($a, $b);\n"
            "    }\n"
            "  }\n"
            "}\n"
        )
        result, summary = ar44_link.link_units([(0, unit(raw))])

        defs = result["definitions"]
        self.assertEqual(len(defs), 2)
        self.assertEqual([d["definition_id"] for d in defs], [0, 1])
        self.assertEqual(
            [d["definition_order"] for d in defs], [0, 1]
        )
        self.assertEqual([d["param_count"] for d in defs], [1, 2])
        self.assertEqual([d["name_hex"] for d in defs], [b"Dup".hex()] * 2)
        self.assertTrue(all(d["duplicate_name"] for d in defs))
        self.assertTrue(all(d["duplicate_same_unit"] for d in defs))
        self.assertEqual(
            [d["duplicate_name_count"] for d in defs], [2, 2]
        )

        scopes = {scope["scope_id"]: scope for scope in result["scopes"]}
        chapter_hex = gbk("序章").hex()
        scene_a_hex = b"route.a".hex()
        scene_b_hex = b"route.b".hex()
        self.assertEqual(
            scopes[defs[0]["chapter_scope_id"]]["name_hex"], chapter_hex
        )
        self.assertEqual(
            scopes[defs[1]["chapter_scope_id"]]["name_hex"], chapter_hex
        )
        self.assertEqual(
            scopes[defs[0]["scene_scope_id"]]["name_hex"], scene_a_hex
        )
        self.assertEqual(
            scopes[defs[1]["scene_scope_id"]]["name_hex"], scene_b_hex
        )
        self.assertEqual(defs[0]["script_scope_id"], defs[0]["scope_id"])
        self.assertEqual(defs[1]["script_scope_id"], defs[1]["scope_id"])
        self.assertIsNone(defs[0]["enclosing_script_scope_id"])

        dup_calls = [
            call
            for call in result["calls"]
            if call["callee_hex"] == b"Dup".hex()
        ]
        self.assertEqual(len(dup_calls), 2)
        for call in dup_calls:
            self.assertTrue(call["ambiguous"])
            self.assertTrue(call["duplicate_script_definitions"])
            self.assertEqual(call["script_candidate_count"], 2)
            self.assertEqual(
                call["link_state"], "candidate_script_ambiguous"
            )
            self.assertEqual(call["arity"]["state"], "mixed")
            self.assertEqual(call["arity"]["expected_param_counts"], [1, 2])
            self.assertEqual(
                [c["candidate_kind"] for c in call["candidates"]],
                ["script_definition", "script_definition"],
            )
            self.assertEqual(
                call["candidates"][0]["scope_relation"], "same_script"
            )
            self.assertEqual(
                call["candidates"][1]["scope_relation"], "same_chapter"
            )
            self.assertTrue(call["requires_review"])

        first_call = dup_calls[0]
        self.assertEqual(first_call["caller_script_id"], defs[0]["scope_id"])
        self.assertEqual(first_call["scene_scope_id"], defs[0]["scene_scope_id"])
        self.assertEqual(first_call["candidates"][0]["definition_id"], 0)
        self.assertEqual(first_call["candidates"][1]["definition_id"], 1)
        second_call = dup_calls[1]
        self.assertEqual(second_call["caller_script_id"], defs[1]["scope_id"])
        self.assertEqual(second_call["candidates"][0]["definition_id"], 1)
        self.assertEqual(second_call["candidates"][1]["definition_id"], 0)

        self.assertEqual(len(result["duplicate_names"]), 1)
        duplicate = result["duplicate_names"][0]
        self.assertEqual(duplicate["name_hex"], b"Dup".hex())
        self.assertEqual(duplicate["definition_count"], 2)
        self.assertEqual(duplicate["unit_count"], 1)
        self.assertEqual(duplicate["definition_ids"], [0, 1])
        self.assertEqual(duplicate["unit_ordinals"], [0])
        self.assertTrue(duplicate["ambiguous"])
        self.assertEqual(summary["duplicate_names"], 1)
        self.assertEqual(summary["duplicate_definition_extras"], 1)
        self.assertEqual(summary["calls_ambiguous"], 2)
        self.assertEqual(summary["calls_with_ambiguous_script_candidates"], 2)
        self.assertEqual(summary["calls_arity_mixed"], 2)
        self.assertNotIn("Dup", json.dumps(summary, ensure_ascii=False))
        self.assertNotIn("route.a", json.dumps(summary, ensure_ascii=False))

    def test_missing_declaration_and_missing_call_name(self) -> None:
        missing_decl = unit(
            gbk(
                "function () {\n"
                "  return;\n"
                "}\n"
            )
        )
        result, summary = ar44_link.link_units([(0, missing_decl)])
        self.assertEqual(len(result["definitions"]), 1)
        definition = result["definitions"][0]
        self.assertTrue(definition["name_missing"])
        self.assertIsNone(definition["name_hex"])
        self.assertEqual(len(result["missing_declarations"]), 1)
        self.assertEqual(
            result["missing_declarations"][0]["definition_id"], 0
        )
        self.assertEqual(summary["definitions_total"], 1)
        self.assertEqual(summary["definitions_named"], 0)
        self.assertEqual(summary["definitions_missing_name"], 1)
        self.assertEqual(summary["declarations_missing_name"], 1)

        indexed = unit(
            gbk(
                "function F() {\n"
                "  Mystery(1);\n"
                "}\n"
            )
        )
        altered = copy.deepcopy(indexed)
        call_stmt = next(
            stmt for stmt in altered["statements"] if stmt["kind"] == "call"
        )
        call_stmt["callee_hex"] = None
        call_stmt.pop("callee_sha256", None)
        result2, summary2 = ar44_link.link_units([(0, altered)])
        call = result2["calls"][0]
        self.assertTrue(call["missing_name"])
        self.assertIsNone(call["callee_hex"])
        self.assertEqual(call["link_state"], "missing_name")
        self.assertEqual(call["candidates"], [])
        self.assertEqual(call["arity"]["state"], "unknown")
        self.assertTrue(call["requires_review"])
        self.assertEqual(summary2["calls_missing_name"], 1)

    def test_json_safe_output_and_ordinal_validation(self) -> None:
        raw_unit = unit(
            gbk(
                "function F($x) {\n"
                "  F(1);\n"
                "}\n"
            )
        )
        result, summary = ar44_link.link_units(iter([(3, raw_unit)]))
        encoded_result = json.dumps(
            result,
            ensure_ascii=False,
            sort_keys=True,
            separators=(",", ":"),
        )
        encoded_summary = json.dumps(
            summary,
            ensure_ascii=False,
            sort_keys=True,
            separators=(",", ":"),
        )
        self.assertIn('"binding_claim":"none"', encoded_result)
        self.assertIn('"execution_claim":"none"', encoded_summary)
        self.assertNotIn("F", encoded_result)
        self.assertEqual(result["calls"][0]["source_resolution"], "script_function")
        self.assertEqual(
            result["calls"][0]["link_state"],
            "candidate_script_unique_same_unit",
        )
        self.assertFalse(result["calls"][0]["requires_review"])
        self.assertEqual(result["calls"][0]["arity"]["state"], "match")

        with self.assertRaises(ValueError):
            ar44_link.link_units([(1, raw_unit), (1, raw_unit)])
        with self.assertRaises(TypeError):
            ar44_link.link_units([(True, raw_unit)])  # type: ignore[list-item]
        with self.assertRaises(TypeError):
            ar44_link.link_units([("1", raw_unit)])  # type: ignore[list-item]


if __name__ == "__main__":
    unittest.main()
