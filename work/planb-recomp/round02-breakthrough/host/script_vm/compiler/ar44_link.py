#!/usr/bin/env python3
"""Deterministic offline symbol-candidate linker for AR44 structural indexes.

The linker consumes ``ar44_structure.index_unit`` results and never executes,
lowers, rewrites, or binds a script.  Names are compared as exact bytes; no
Unicode decoding, case folding, prefix matching, or engine-name inference is
performed here.

Two phases are used so a corpus can be supplied as a one-shot iterable:

1. Extract compact declaration, scope and call-site records from each unit.
   The original index dictionaries are not retained.
2. Build the corpus-wide exact-byte symbol index and attach ordered candidates
   to every call site.

``link_units`` returns ``(result, summary)``.  ``result`` is a JSON-safe private
dictionary containing hexadecimal byte names, identities and candidate details.
``summary`` is a separate JSON-safe dictionary containing fixed category keys
and numeric counts only.  A candidate is not a binding; every call record is
marked ``binding_status: "not_bound"`` and the result declares
``binding_claim: "none"``.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import sys
from collections.abc import Iterable, Iterator, Mapping
from typing import Any, Optional, TextIO

FORMAT = "planb-ar44-link-v1"
SUMMARY_FORMAT = "planb-ar44-link-summary-v1"
STRUCTURE_FORMAT = "planb-ar44-structure-v1"

BLOCK_KINDS = frozenset({"chapter", "scene", "function", "method", "cut"})
SCRIPT_KINDS = frozenset({"function", "method"})

SCOPE_RELATION_TIER = {
    "same_script": 0,
    "same_scene": 1,
    "same_chapter": 2,
    "same_unit": 3,
    "cross_unit": 4,
}

LINK_STATE_KEYS = (
    "dynamic",
    "missing_name",
    "candidate_script_unique_same_unit",
    "candidate_script_unique_cross_unit",
    "candidate_script_ambiguous",
    "candidate_engine_heuristic_only",
    "unresolved_no_candidate",
)

__all__ = ["FORMAT", "SUMMARY_FORMAT", "link_units", "main"]


def _sha256(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _optional_int(value: Any, what: str, ordinal: int) -> Optional[int]:
    if value is None:
        return None
    if isinstance(value, bool) or not isinstance(value, int):
        raise ValueError(f"{what} must be an integer in unit {ordinal}")
    return value


def _required_int(value: Any, default: int, what: str, ordinal: int) -> int:
    if value is None:
        return default
    if isinstance(value, bool) or not isinstance(value, int):
        raise ValueError(f"{what} must be an integer in unit {ordinal}")
    return value


def _optional_str(value: Any) -> Optional[str]:
    return value if isinstance(value, str) else None


def _decode_hex(value: Any, what: str, ordinal: int) -> Optional[bytes]:
    if value is None:
        return None
    if not isinstance(value, str):
        raise ValueError(f"{what} must be a hexadecimal string in unit {ordinal}")
    try:
        raw = bytes.fromhex(value)
    except ValueError as exc:
        raise ValueError(
            f"{what} is not valid hexadecimal in unit {ordinal}"
        ) from exc
    # bytes.fromhex accepts whitespace; exact byte matching requires a clean
    # lowercase/uppercase hexadecimal spelling with no embedded separators.
    if raw.hex() != value.lower():
        raise ValueError(
            f"{what} must contain hexadecimal digits only in unit {ordinal}"
        )
    return raw


def _arg_count(stmt: Mapping[str, Any], ordinal: int) -> Optional[int]:
    value = stmt.get("arg_count")
    if value is None:
        return None
    if isinstance(value, bool) or not isinstance(value, int) or value < 0:
        raise ValueError(f"arg_count must be a non-negative integer in unit {ordinal}")
    return value


def _bool_field(value: Any) -> bool:
    return bool(value)


def _resolve_ancestors(
    decls: list[dict[str, Any]],
    by_index: dict[int, int],
    start_parent: Optional[int],
) -> tuple[
    Optional[int],
    Optional[int],
    Optional[int],
    Optional[int],
    tuple[str, ...],
]:
    """Return (chapter_pos, scene_pos, script_pos, nearest_block_pos, issues)."""
    chapter_pos: Optional[int] = None
    scene_pos: Optional[int] = None
    script_pos: Optional[int] = None
    nearest_block_pos: Optional[int] = None
    issues: list[str] = []
    seen: set[int] = set()
    current = start_parent
    while current is not None:
        if current in seen:
            issues.append("parent_cycle")
            break
        seen.add(current)
        pos = by_index.get(current)
        if pos is None:
            issues.append("parent_missing")
            break
        decl = decls[pos]
        kind = decl["kind"]
        if nearest_block_pos is None and kind in BLOCK_KINDS:
            nearest_block_pos = pos
        if chapter_pos is None and kind == "chapter":
            chapter_pos = pos
        if scene_pos is None and kind == "scene":
            scene_pos = pos
        if script_pos is None and kind in SCRIPT_KINDS:
            script_pos = pos
        current = decl["parent_decl"]
    return (
        chapter_pos,
        scene_pos,
        script_pos,
        nearest_block_pos,
        tuple(issues),
    )


def _extract_unit(ordinal: int, index_unit: Any) -> dict[str, Any]:
    if not isinstance(index_unit, Mapping):
        raise TypeError(
            f"unit {ordinal} must be a mapping produced by ar44_structure.index_unit"
        )
    fmt = index_unit.get("format")
    if fmt is not None and fmt != STRUCTURE_FORMAT:
        raise ValueError(f"unit {ordinal} has unsupported index format {fmt!r}")

    declarations_raw = index_unit.get("declarations", [])
    statements_raw = index_unit.get("statements", [])
    if not isinstance(declarations_raw, (list, tuple)):
        raise ValueError(f"unit {ordinal} declarations must be a list")
    if not isinstance(statements_raw, (list, tuple)):
        raise ValueError(f"unit {ordinal} statements must be a list")

    source_sha = index_unit.get("source_sha256")
    if source_sha is None:
        source_sha = index_unit.get("source_sha")
    if source_sha is not None and not isinstance(source_sha, str):
        raise ValueError(f"unit {ordinal} source_sha256 must be a string or null")
    encoding = _optional_int(index_unit.get("encoding"), "encoding", ordinal)
    source_bytes = _optional_int(
        index_unit.get("source_bytes"), "source_bytes", ordinal
    )

    decls: list[dict[str, Any]] = []
    by_index: dict[int, int] = {}
    for decl_pos, raw_decl in enumerate(declarations_raw):
        if not isinstance(raw_decl, Mapping):
            raise ValueError(
                f"declaration {decl_pos} must be a mapping in unit {ordinal}"
            )
        decl_index = _required_int(
            raw_decl.get("index"),
            decl_pos,
            f"declaration[{decl_pos}].index",
            ordinal,
        )
        if decl_index in by_index:
            raise ValueError(
                f"duplicate declaration index {decl_index} in unit {ordinal}"
            )
        by_index[decl_index] = decl_pos
        decl_order = _required_int(
            raw_decl.get("order"),
            decl_pos,
            f"declaration[{decl_pos}].order",
            ordinal,
        )
        kind_value = raw_decl.get("kind")
        kind = kind_value if isinstance(kind_value, str) else "unknown"
        name_bytes = _decode_hex(
            raw_decl.get("name_hex"),
            f"declaration[{decl_pos}].name_hex",
            ordinal,
        )
        name_missing = name_bytes is None or len(name_bytes) == 0

        params_raw = raw_decl.get("params", [])
        param_names_hex: list[Optional[str]] = []
        if params_raw is None:
            params_raw = []
        if not isinstance(params_raw, (list, tuple)):
            raise ValueError(
                f"declaration[{decl_pos}].params must be a list in unit {ordinal}"
            )
        for param_pos, param in enumerate(params_raw):
            if not isinstance(param, Mapping):
                param_names_hex.append(None)
                continue
            param_name = _decode_hex(
                param.get("name_hex"),
                f"declaration[{decl_pos}].params[{param_pos}].name_hex",
                ordinal,
            )
            param_names_hex.append(
                param_name.hex() if param_name is not None else None
            )
        param_count_value = raw_decl.get("param_count")
        if param_count_value is None:
            param_count: Optional[int] = len(params_raw)
        elif isinstance(param_count_value, bool) or not isinstance(
            param_count_value, int
        ):
            raise ValueError(
                f"declaration[{decl_pos}].param_count must be an integer "
                f"in unit {ordinal}"
            )
        else:
            param_count = param_count_value

        parent_decl = _optional_int(
            raw_decl.get("parent_decl"),
            f"declaration[{decl_pos}].parent_decl",
            ordinal,
        )
        decls.append(
            {
                "pos": decl_pos,
                "index": decl_index,
                "order": decl_order,
                "kind": kind,
                "name": name_bytes,
                "name_missing": name_missing,
                "parent_decl": parent_decl,
                "param_count": param_count,
                "param_names_hex": param_names_hex,
                "status": _optional_str(raw_decl.get("status")),
                "closed": _bool_field(raw_decl.get("closed", False)),
                "has_body": _bool_field(raw_decl.get("has_body", False)),
                "scope_depth": _optional_int(
                    raw_decl.get("scope_depth"),
                    f"declaration[{decl_pos}].scope_depth",
                    ordinal,
                ),
            }
        )

    ancestor_cache: dict[Optional[int], tuple[Any, ...]] = {}

    def resolve(start_parent: Optional[int]) -> tuple[Any, ...]:
        if start_parent not in ancestor_cache:
            ancestor_cache[start_parent] = _resolve_ancestors(
                decls, by_index, start_parent
            )
        return ancestor_cache[start_parent]

    local_scopes: list[dict[str, Any]] = []
    for decl in decls:
        if decl["kind"] not in BLOCK_KINDS:
            continue
        chapter_pos, scene_pos, script_pos, parent_block_pos, issues = resolve(
            decl["parent_decl"]
        )
        local_scopes.append(
            {
                "decl_pos": decl["pos"],
                "declaration_index": decl["index"],
                "declaration_order": decl["order"],
                "kind": decl["kind"],
                "name": decl["name"],
                "name_missing": decl["name_missing"],
                "parent_decl": decl["parent_decl"],
                "parent_block_pos": parent_block_pos,
                "chapter_pos": chapter_pos,
                "scene_pos": scene_pos,
                "enclosing_script_pos": script_pos,
                "scope_depth": decl["scope_depth"],
                "status": decl["status"],
                "closed": decl["closed"],
                "has_body": decl["has_body"],
                "param_count": decl["param_count"],
                "scope_chain_issues": list(issues),
            }
        )

    local_missing: list[dict[str, Any]] = []
    for decl in decls:
        if not decl["name_missing"]:
            continue
        local_missing.append(
            {
                "decl_pos": decl["pos"],
                "declaration_index": decl["index"],
                "declaration_order": decl["order"],
                "kind": decl["kind"],
                "parent_decl": decl["parent_decl"],
            }
        )

    local_defs: list[dict[str, Any]] = []
    for decl in decls:
        if decl["kind"] not in SCRIPT_KINDS:
            continue
        chapter_pos, scene_pos, outer_script_pos, _, issues = resolve(
            decl["parent_decl"]
        )
        local_defs.append(
            {
                "decl_pos": decl["pos"],
                "declaration_index": decl["index"],
                "declaration_order": decl["order"],
                "kind": decl["kind"],
                "name": decl["name"],
                "name_missing": decl["name_missing"],
                "parent_decl": decl["parent_decl"],
                "chapter_pos": chapter_pos,
                "scene_pos": scene_pos,
                "outer_script_pos": outer_script_pos,
                "param_count": decl["param_count"],
                "param_names_hex": decl["param_names_hex"],
                "status": decl["status"],
                "closed": decl["closed"],
                "has_body": decl["has_body"],
                "scope_chain_issues": list(issues),
            }
        )

    local_calls: list[dict[str, Any]] = []
    for stmt_pos, stmt in enumerate(statements_raw):
        if not isinstance(stmt, Mapping):
            raise ValueError(
                f"statement {stmt_pos} must be a mapping in unit {ordinal}"
            )
        if stmt.get("kind") != "call":
            continue
        stmt_index = _required_int(
            stmt.get("index"),
            stmt_pos,
            f"statement[{stmt_pos}].index",
            ordinal,
        )
        stmt_order = _required_int(
            stmt.get("order"),
            stmt_pos,
            f"statement[{stmt_pos}].order",
            ordinal,
        )
        source_start = _optional_int(
            stmt.get("src_start"),
            f"statement[{stmt_pos}].src_start",
            ordinal,
        )
        source_end = _optional_int(
            stmt.get("src_end"),
            f"statement[{stmt_pos}].src_end",
            ordinal,
        )
        byte_length = _optional_int(
            stmt.get("byte_length"),
            f"statement[{stmt_pos}].byte_length",
            ordinal,
        )
        if byte_length is None and source_start is not None and source_end is not None:
            byte_length = max(0, source_end - source_start)
        callee_bytes = _decode_hex(
            stmt.get("callee_hex"),
            f"statement[{stmt_pos}].callee_hex",
            ordinal,
        )
        missing_name = callee_bytes is None or len(callee_bytes) == 0
        is_dynamic = bool(stmt.get("is_dynamic", False))
        source_resolution = _optional_str(stmt.get("resolution"))
        source_callee_kind = _optional_str(stmt.get("callee_kind"))
        source_reason = _optional_str(stmt.get("reason"))
        parent_decl = _optional_int(
            stmt.get("parent_decl"),
            f"statement[{stmt_pos}].parent_decl",
            ordinal,
        )
        chapter_pos, scene_pos, caller_script_pos, _, issues = resolve(parent_decl)
        local_calls.append(
            {
                "stmt_pos": stmt_pos,
                "statement_index": stmt_index,
                "statement_order": stmt_order,
                "src_start": source_start,
                "src_end": source_end,
                "byte_length": byte_length,
                "line": _optional_int(
                    stmt.get("line"), f"statement[{stmt_pos}].line", ordinal
                ),
                "column": _optional_int(
                    stmt.get("column"),
                    f"statement[{stmt_pos}].column",
                    ordinal,
                ),
                "callee": callee_bytes,
                "missing_name": missing_name,
                "arg_count": _arg_count(stmt, ordinal),
                "is_dynamic": is_dynamic,
                "dynamic_reason": source_reason if is_dynamic else None,
                "source_resolution": source_resolution,
                "source_callee_kind": source_callee_kind,
                "source_reason": source_reason,
                "source_statement_status": _optional_str(stmt.get("status")),
                "lexical_scope_id": _optional_int(
                    stmt.get("scope_id"),
                    f"statement[{stmt_pos}].scope_id",
                    ordinal,
                ),
                "lexical_scope_kind": _optional_str(stmt.get("scope_kind")),
                "lexical_scope_depth": _optional_int(
                    stmt.get("scope_depth"),
                    f"statement[{stmt_pos}].scope_depth",
                    ordinal,
                ),
                "parent_decl": parent_decl,
                "parent_statement": _optional_int(
                    stmt.get("parent_statement"),
                    f"statement[{stmt_pos}].parent_statement",
                    ordinal,
                ),
                "caller_script_pos": caller_script_pos,
                "chapter_pos": chapter_pos,
                "scene_pos": scene_pos,
                "scope_chain_issues": list(issues),
            }
        )

    return {
        "ordinal": ordinal,
        "source_sha256": source_sha,
        "encoding": encoding,
        "source_bytes": source_bytes,
        "declaration_count": len(decls),
        "statement_count": len(statements_raw),
        "scopes": local_scopes,
        "definitions": local_defs,
        "calls": local_calls,
        "missing": local_missing,
    }


def _scope_id(
    mapping: dict[tuple[int, int], int],
    ordinal: int,
    decl_pos: Optional[int],
) -> Optional[int]:
    if decl_pos is None:
        return None
    return mapping[(ordinal, decl_pos)]


def _arity_match(arg_count: Optional[int], param_count: Optional[int]) -> str:
    if arg_count is None or param_count is None:
        return "unknown"
    return "match" if arg_count == param_count else "mismatch"


def _scope_relation(
    call_ordinal: int,
    caller_script_id: Optional[int],
    chapter_scope_id: Optional[int],
    scene_scope_id: Optional[int],
    definition: Mapping[str, Any],
) -> str:
    if definition["unit_ordinal"] != call_ordinal:
        return "cross_unit"
    if (
        caller_script_id is not None
        and definition["scope_id"] == caller_script_id
    ):
        return "same_script"
    if (
        scene_scope_id is not None
        and definition["scene_scope_id"] == scene_scope_id
    ):
        return "same_scene"
    if (
        chapter_scope_id is not None
        and definition["chapter_scope_id"] == chapter_scope_id
    ):
        return "same_chapter"
    return "same_unit"


def _build_summary(
    units: list[dict[str, Any]],
    scopes: list[dict[str, Any]],
    definitions: list[dict[str, Any]],
    calls: list[dict[str, Any]],
    missing_declarations: list[dict[str, Any]],
    duplicate_names: list[dict[str, Any]],
) -> dict[str, Any]:
    link_states = {state: 0 for state in LINK_STATE_KEYS}
    for call in calls:
        state = call["link_state"]
        link_states[state] = link_states.get(state, 0) + 1

    definitions_named = sum(
        1 for definition in definitions if not definition["name_missing"]
    )
    arity_counts = {"match": 0, "mismatch": 0, "mixed": 0, "unknown": 0}
    for call in calls:
        state = call["arity"]["state"]
        arity_counts[state] = arity_counts.get(state, 0) + 1

    return {
        "format": SUMMARY_FORMAT,
        "scope": "sanitized_counts_only",
        "execution_claim": "none",
        "full_execution": False,
        "binding_claim": "none",
        "units": len(units),
        "declarations": sum(unit["declarations"] for unit in units),
        "statements": sum(unit["statements"] for unit in units),
        "scopes": len(scopes),
        "definitions_total": len(definitions),
        "definitions_named": definitions_named,
        "definitions_missing_name": len(definitions) - definitions_named,
        "declarations_missing_name": len(missing_declarations),
        "duplicate_names": len(duplicate_names),
        "duplicate_definition_extras": sum(
            group["definition_count"] - 1 for group in duplicate_names
        ),
        "calls_total": len(calls),
        "calls_static": sum(
            1
            for call in calls
            if not call["is_dynamic"] and not call["missing_name"]
        ),
        "calls_dynamic": sum(1 for call in calls if call["is_dynamic"]),
        "calls_missing_name": sum(1 for call in calls if call["missing_name"]),
        "calls_source_engine": sum(
            1 for call in calls if call["source_engine_heuristic"]
        ),
        "calls_source_script_function": sum(
            1
            for call in calls
            if call["source_resolution"] == "script_function"
        ),
        "calls_source_unresolved": sum(
            1 for call in calls if call["source_unresolved"]
        ),
        "calls_source_engine_with_script_definitions": sum(
            1
            for call in calls
            if call["source_engine_heuristic"]
            and call["script_candidate_count"] > 0
        ),
        "calls_source_unresolved_with_unique_cross_unit_definition": sum(
            1
            for call in calls
            if call["source_unresolved"]
            and call["script_candidate_count"] == 1
            and call["cross_unit_candidate_count"] == 1
            and call["same_unit_candidate_count"] == 0
        ),
        "calls_with_script_candidates": sum(
            1 for call in calls if call["script_candidate_count"] > 0
        ),
        "calls_with_unique_script_candidate": sum(
            1 for call in calls if call["script_candidate_count"] == 1
        ),
        "calls_with_ambiguous_script_candidates": sum(
            1 for call in calls if call["script_candidate_count"] > 1
        ),
        "calls_same_unit_unique_script_candidate": sum(
            1
            for call in calls
            if call["link_state"] == "candidate_script_unique_same_unit"
        ),
        "calls_cross_unit_unique_script_candidate": sum(
            1
            for call in calls
            if call["link_state"] == "candidate_script_unique_cross_unit"
        ),
        "calls_ambiguous": sum(1 for call in calls if call["ambiguous"]),
        "calls_engine_heuristic_candidates": sum(
            1 for call in calls if call["engine_heuristic_candidate"]
        ),
        "calls_engine_heuristic_superseded": sum(
            1 for call in calls if call["engine_heuristic_superseded"]
        ),
        "calls_engine_heuristic_collision": sum(
            1 for call in calls if call["engine_heuristic_collision"]
        ),
        "calls_arity_match": arity_counts["match"],
        "calls_arity_mismatch": arity_counts["mismatch"],
        "calls_arity_mixed": arity_counts["mixed"],
        "calls_arity_unknown": arity_counts["unknown"],
        "calls_no_candidate": link_states["unresolved_no_candidate"],
        "calls_requires_review": sum(
            1 for call in calls if call["requires_review"]
        ),
        "calls_scope_chain_issues": sum(
            1 for call in calls if call["scope_chain_issues"]
        ),
        "link_states": link_states,
    }


def link_units(
    units: Iterable[tuple[int, dict[str, Any]]],
) -> tuple[dict[str, Any], dict[str, Any]]:
    """Link compact symbol candidates over an iterable of indexed units.

    ``units`` yields ``(ordinal, index_unit_dict)`` pairs where each dictionary
    is an ``ar44_structure.index_unit`` result.  Ordinals must be unique
    integers and define deterministic corpus order.

    Returns ``(result, summary)``.  The private result is JSON-safe and uses
    hexadecimal byte names throughout; the sanitized summary contains only
    fixed keys and counts.  No call is bound or executed.
    """
    if units is None:
        raise TypeError("units must be an iterable of (ordinal, index_unit_dict)")

    unit_records: list[dict[str, Any]] = []
    seen_ordinals: set[int] = set()
    for item in units:
        try:
            ordinal, index_unit = item
        except (TypeError, ValueError) as exc:
            raise ValueError(
                "each unit must be a pair of (ordinal, index_unit_dict)"
            ) from exc
        if isinstance(ordinal, bool) or not isinstance(ordinal, int):
            raise TypeError("unit ordinal must be an integer")
        if ordinal in seen_ordinals:
            raise ValueError(f"duplicate unit ordinal {ordinal}")
        seen_ordinals.add(ordinal)
        unit_records.append(_extract_unit(ordinal, index_unit))

    unit_records.sort(key=lambda unit: unit["ordinal"])

    scope_ids: dict[tuple[int, int], int] = {}
    next_scope_id = 0
    for unit in unit_records:
        ordinal = unit["ordinal"]
        for local_scope in unit["scopes"]:
            scope_ids[(ordinal, local_scope["decl_pos"])] = next_scope_id
            next_scope_id += 1

    definition_ids: dict[tuple[int, int], int] = {}
    next_definition_id = 0
    for unit in unit_records:
        ordinal = unit["ordinal"]
        for local_def in unit["definitions"]:
            definition_ids[(ordinal, local_def["decl_pos"])] = next_definition_id
            next_definition_id += 1

    units_out: list[dict[str, Any]] = []
    scopes_out: list[dict[str, Any]] = []
    definitions_out: list[dict[str, Any]] = []
    definition_name_bytes: list[Optional[bytes]] = []
    missing_out: list[dict[str, Any]] = []

    for unit in unit_records:
        ordinal = unit["ordinal"]
        unit_sha = unit["source_sha256"]
        units_out.append(
            {
                "ordinal": ordinal,
                "source_sha256": unit_sha,
                "encoding": unit["encoding"],
                "source_bytes": unit["source_bytes"],
                "declarations": unit["declaration_count"],
                "statements": unit["statement_count"],
                "scopes": len(unit["scopes"]),
                "definitions": len(unit["definitions"]),
                "calls": len(unit["calls"]),
                "missing_declarations": len(unit["missing"]),
            }
        )

        for local_scope in unit["scopes"]:
            scope_id = scope_ids[(ordinal, local_scope["decl_pos"])]
            parent_scope_id = _scope_id(
                scope_ids, ordinal, local_scope["parent_block_pos"]
            )
            chapter_scope_id = _scope_id(
                scope_ids, ordinal, local_scope["chapter_pos"]
            )
            scene_scope_id = _scope_id(
                scope_ids, ordinal, local_scope["scene_pos"]
            )
            enclosing_script_scope_id = _scope_id(
                scope_ids, ordinal, local_scope["enclosing_script_pos"]
            )
            name = local_scope["name"]
            scopes_out.append(
                {
                    "scope_id": scope_id,
                    "unit_ordinal": ordinal,
                    "unit_source_sha256": unit_sha,
                    "declaration_index": local_scope["declaration_index"],
                    "declaration_order": local_scope["declaration_order"],
                    "kind": local_scope["kind"],
                    "name_hex": name.hex() if name is not None else None,
                    "name_sha256": _sha256(name) if name is not None else None,
                    "name_missing": local_scope["name_missing"],
                    "parent_decl": local_scope["parent_decl"],
                    "parent_scope_id": parent_scope_id,
                    "chapter_scope_id": chapter_scope_id,
                    "scene_scope_id": scene_scope_id,
                    "enclosing_script_scope_id": enclosing_script_scope_id,
                    "scope_depth": local_scope["scope_depth"],
                    "status": local_scope["status"],
                    "closed": local_scope["closed"],
                    "has_body": local_scope["has_body"],
                    "param_count": local_scope["param_count"],
                    "scope_chain_issues": local_scope["scope_chain_issues"],
                }
            )

        for local_def in unit["definitions"]:
            definition_id = definition_ids[(ordinal, local_def["decl_pos"])]
            own_scope_id = scope_ids[(ordinal, local_def["decl_pos"])]
            chapter_scope_id = _scope_id(
                scope_ids, ordinal, local_def["chapter_pos"]
            )
            scene_scope_id = _scope_id(
                scope_ids, ordinal, local_def["scene_pos"]
            )
            enclosing_script_scope_id = _scope_id(
                scope_ids, ordinal, local_def["outer_script_pos"]
            )
            name = local_def["name"]
            name_missing = bool(local_def["name_missing"])
            definitions_out.append(
                {
                    "definition_id": definition_id,
                    "definition_order": definition_id,
                    "unit_ordinal": ordinal,
                    "unit_source_sha256": unit_sha,
                    "declaration_index": local_def["declaration_index"],
                    "declaration_order": local_def["declaration_order"],
                    "kind": local_def["kind"],
                    "scope_id": own_scope_id,
                    "script_scope_id": own_scope_id,
                    "chapter_scope_id": chapter_scope_id,
                    "scene_scope_id": scene_scope_id,
                    "enclosing_script_scope_id": enclosing_script_scope_id,
                    "name_hex": name.hex() if name is not None else None,
                    "name_sha256": _sha256(name) if name is not None else None,
                    "name_missing": name_missing,
                    "param_count": local_def["param_count"],
                    "param_names_hex": local_def["param_names_hex"],
                    "parent_decl": local_def["parent_decl"],
                    "status": local_def["status"],
                    "closed": local_def["closed"],
                    "has_body": local_def["has_body"],
                    "scope_chain_issues": local_def["scope_chain_issues"],
                    "duplicate_name_count": 0,
                    "duplicate_unit_count": 0,
                    "duplicate_same_unit_count": 0,
                    "duplicate_name": False,
                    "duplicate_same_unit": False,
                }
            )
            definition_name_bytes.append(
                None if name_missing or name is None else name
            )

        for local_missing in unit["missing"]:
            key = (ordinal, local_missing["decl_pos"])
            missing_out.append(
                {
                    "unit_ordinal": ordinal,
                    "unit_source_sha256": unit_sha,
                    "declaration_index": local_missing["declaration_index"],
                    "declaration_order": local_missing["declaration_order"],
                    "kind": local_missing["kind"],
                    "name_missing": True,
                    "parent_decl": local_missing["parent_decl"],
                    "scope_id": scope_ids.get(key),
                    "definition_id": definition_ids.get(key),
                }
            )

    name_to_defs: dict[bytes, list[int]] = {}
    for definition_id, name in enumerate(definition_name_bytes):
        if name is not None:
            name_to_defs.setdefault(name, []).append(definition_id)

    duplicate_names_out: list[dict[str, Any]] = []
    for name, ids in name_to_defs.items():
        definition_count = len(ids)
        if definition_count <= 1:
            continue
        unit_counts: dict[int, int] = {}
        unit_ordinals: list[int] = []
        for definition_id in ids:
            unit_ordinal = definitions_out[definition_id]["unit_ordinal"]
            if unit_ordinal not in unit_counts:
                unit_ordinals.append(unit_ordinal)
            unit_counts[unit_ordinal] = unit_counts.get(unit_ordinal, 0) + 1
        for definition_id in ids:
            definition = definitions_out[definition_id]
            unit_ordinal = definition["unit_ordinal"]
            definition["duplicate_name_count"] = definition_count
            definition["duplicate_unit_count"] = len(unit_counts)
            definition["duplicate_same_unit_count"] = unit_counts[unit_ordinal]
            definition["duplicate_name"] = True
            definition["duplicate_same_unit"] = unit_counts[unit_ordinal] > 1
        duplicate_names_out.append(
            {
                "name_hex": name.hex(),
                "name_sha256": _sha256(name),
                "definition_count": definition_count,
                "unit_count": len(unit_counts),
                "definition_ids": list(ids),
                "unit_ordinals": unit_ordinals,
                "ambiguous": True,
            }
        )
    duplicate_names_out.sort(key=lambda group: group["definition_ids"][0])

    calls_out: list[dict[str, Any]] = []
    for unit in unit_records:
        ordinal = unit["ordinal"]
        unit_sha = unit["source_sha256"]
        for local_call in unit["calls"]:
            call_id = len(calls_out)
            caller_script_id = _scope_id(
                scope_ids, ordinal, local_call["caller_script_pos"]
            )
            chapter_scope_id = _scope_id(
                scope_ids, ordinal, local_call["chapter_pos"]
            )
            scene_scope_id = _scope_id(
                scope_ids, ordinal, local_call["scene_pos"]
            )
            callee = local_call["callee"]
            missing_name = bool(local_call["missing_name"])
            is_dynamic = bool(local_call["is_dynamic"])
            callee_hex = callee.hex() if callee is not None else None
            callee_sha256 = _sha256(callee) if callee is not None else None
            arg_count = local_call["arg_count"]
            source_resolution = local_call["source_resolution"]
            source_callee_kind = local_call["source_callee_kind"]
            source_unresolved = (
                source_resolution == "unresolved"
                or source_callee_kind == "unresolved"
            )
            source_engine_heuristic = (
                source_resolution == "engine"
                or source_callee_kind == "engine"
            )

            script_matches: list[tuple[int, int, str, str]] = []
            if not is_dynamic and not missing_name and callee is not None:
                for definition_id in name_to_defs.get(callee, []):
                    definition = definitions_out[definition_id]
                    relation = _scope_relation(
                        ordinal,
                        caller_script_id,
                        chapter_scope_id,
                        scene_scope_id,
                        definition,
                    )
                    arity_match = _arity_match(
                        arg_count, definition["param_count"]
                    )
                    script_matches.append(
                        (
                            SCOPE_RELATION_TIER[relation],
                            definition_id,
                            relation,
                            arity_match,
                        )
                    )
            script_matches.sort(key=lambda item: (item[0], item[1]))

            candidates: list[dict[str, Any]] = []
            for rank, (_, definition_id, relation, arity_match) in enumerate(
                script_matches, 1
            ):
                definition = definitions_out[definition_id]
                candidates.append(
                    {
                        "rank": rank,
                        "candidate_kind": "script_definition",
                        "proven": True,
                        "source_evidence": "exact_name_declaration",
                        "definition_id": definition_id,
                        "unit_ordinal": definition["unit_ordinal"],
                        "unit_source_sha256": definition["unit_source_sha256"],
                        "declaration_index": definition["declaration_index"],
                        "declaration_order": definition["declaration_order"],
                        "scope_id": definition["scope_id"],
                        "scope_relation": relation,
                        "kind": definition["kind"],
                        "name_hex": definition["name_hex"],
                        "name_sha256": definition["name_sha256"],
                        "param_count": definition["param_count"],
                        "arity_match": arity_match,
                        "definition_status": definition["status"],
                        "closed": definition["closed"],
                        "has_body": definition["has_body"],
                        "duplicate_name_count": definition[
                            "duplicate_name_count"
                        ],
                        "duplicate_name": definition["duplicate_name"],
                    }
                )

            engine_heuristic_candidate = (
                source_engine_heuristic and not is_dynamic and not missing_name
            )
            if engine_heuristic_candidate:
                candidates.append(
                    {
                        "rank": len(candidates) + 1,
                        "candidate_kind": "engine_prefix_heuristic",
                        "proven": False,
                        "source_evidence": "ar44_structure_prefix_heuristic",
                        "definition_id": None,
                        "unit_ordinal": None,
                        "unit_source_sha256": None,
                        "declaration_index": None,
                        "declaration_order": None,
                        "scope_id": None,
                        "scope_relation": "not_applicable",
                        "kind": None,
                        "name_hex": callee_hex,
                        "name_sha256": callee_sha256,
                        "param_count": None,
                        "arity_match": "unknown",
                        "definition_status": None,
                        "closed": None,
                        "has_body": None,
                        "duplicate_name_count": 0,
                        "duplicate_name": False,
                    }
                )

            script_candidate_count = len(script_matches)
            ambiguous = script_candidate_count > 1
            same_unit_count = sum(
                1 for item in script_matches if item[2] != "cross_unit"
            )
            cross_unit_count = script_candidate_count - same_unit_count
            engine_collision = (
                engine_heuristic_candidate and script_candidate_count > 0
            )
            engine_superseded = engine_collision

            if is_dynamic:
                link_state = "dynamic"
            elif missing_name:
                link_state = "missing_name"
            elif script_candidate_count == 1:
                if cross_unit_count:
                    link_state = "candidate_script_unique_cross_unit"
                else:
                    link_state = "candidate_script_unique_same_unit"
            elif script_candidate_count > 1:
                link_state = "candidate_script_ambiguous"
            elif engine_heuristic_candidate:
                link_state = "candidate_engine_heuristic_only"
            else:
                link_state = "unresolved_no_candidate"

            arity_match_count = sum(
                1 for item in script_matches if item[3] == "match"
            )
            arity_mismatch_count = sum(
                1 for item in script_matches if item[3] == "mismatch"
            )
            arity_unknown_count = (
                script_candidate_count
                - arity_match_count
                - arity_mismatch_count
            )
            expected_param_counts = sorted(
                {
                    definitions_out[item[1]]["param_count"]
                    for item in script_matches
                    if isinstance(definitions_out[item[1]]["param_count"], int)
                    and not isinstance(
                        definitions_out[item[1]]["param_count"], bool
                    )
                }
            )
            if (
                arg_count is None
                or script_candidate_count == 0
                or (
                    arity_match_count == 0
                    and arity_mismatch_count == 0
                )
            ):
                arity_state = "unknown"
            elif arity_mismatch_count == 0 and arity_unknown_count == 0:
                arity_state = "match"
            elif arity_match_count == 0 and arity_unknown_count == 0:
                arity_state = "mismatch"
            else:
                arity_state = "mixed"

            requires_review = bool(
                is_dynamic
                or missing_name
                or ambiguous
                or script_candidate_count != 1
                or link_state == "candidate_script_unique_cross_unit"
                or engine_collision
                or source_unresolved
                or arity_state != "match"
            )

            calls_out.append(
                {
                    "call_id": call_id,
                    "unit_ordinal": ordinal,
                    "unit_source_sha256": unit_sha,
                    "statement_index": local_call["statement_index"],
                    "statement_order": local_call["statement_order"],
                    "src_start": local_call["src_start"],
                    "src_end": local_call["src_end"],
                    "byte_length": local_call["byte_length"],
                    "line": local_call["line"],
                    "column": local_call["column"],
                    "callee_hex": callee_hex,
                    "callee_sha256": callee_sha256,
                    "missing_name": missing_name,
                    "arg_count": arg_count,
                    "is_dynamic": is_dynamic,
                    "dynamic_reason": local_call["dynamic_reason"],
                    "source_resolution": source_resolution,
                    "source_callee_kind": source_callee_kind,
                    "source_reason": local_call["source_reason"],
                    "source_statement_status": local_call[
                        "source_statement_status"
                    ],
                    "source_unresolved": source_unresolved,
                    "source_engine_heuristic": source_engine_heuristic,
                    "lexical_scope_id": local_call["lexical_scope_id"],
                    "lexical_scope_kind": local_call["lexical_scope_kind"],
                    "lexical_scope_depth": local_call["lexical_scope_depth"],
                    "parent_decl": local_call["parent_decl"],
                    "parent_statement": local_call["parent_statement"],
                    "caller_script_id": caller_script_id,
                    "chapter_scope_id": chapter_scope_id,
                    "scene_scope_id": scene_scope_id,
                    "scope_chain_issues": local_call["scope_chain_issues"],
                    "match_mode": "exact_bytes",
                    "link_state": link_state,
                    "candidate_count": len(candidates),
                    "script_candidate_count": script_candidate_count,
                    "heuristic_candidate_count": (
                        1 if engine_heuristic_candidate else 0
                    ),
                    "same_unit_candidate_count": same_unit_count,
                    "cross_unit_candidate_count": cross_unit_count,
                    "ambiguous": ambiguous,
                    "duplicate_script_definitions": ambiguous,
                    "engine_heuristic_candidate": engine_heuristic_candidate,
                    "engine_heuristic_superseded": engine_superseded,
                    "engine_heuristic_collision": engine_collision,
                    "arity": {
                        "arg_count": arg_count,
                        "state": arity_state,
                        "expected_param_counts": expected_param_counts,
                        "match_candidates": arity_match_count,
                        "mismatch_candidates": arity_mismatch_count,
                        "unknown_candidates": arity_unknown_count,
                    },
                    "candidates": candidates,
                    "requires_review": requires_review,
                    "binding_status": "not_bound",
                }
            )

    result = {
        "format": FORMAT,
        "scope": "offline_symbol_candidate_link_only",
        "execution_claim": "none",
        "full_execution": False,
        "binding_claim": "none",
        "match_mode": "exact_bytes",
        "units": units_out,
        "scopes": scopes_out,
        "definitions": definitions_out,
        "calls": calls_out,
        "missing_declarations": missing_out,
        "duplicate_names": duplicate_names_out,
    }
    summary = _build_summary(
        units_out,
        scopes_out,
        definitions_out,
        calls_out,
        missing_out,
        duplicate_names_out,
    )
    return result, summary


def _iter_cli_units(stream: TextIO) -> Iterator[tuple[int, Any]]:
    """Read JSONL records: [ordinal, unit] or {"ordinal": n, "unit": unit}."""
    for line_number, line in enumerate(stream, 1):
        text = line.strip()
        if not text:
            continue
        try:
            record = json.loads(text)
        except json.JSONDecodeError as exc:
            raise ValueError(
                f"line {line_number}: invalid JSON ({exc.msg})"
            ) from exc
        if isinstance(record, list):
            if len(record) != 2:
                raise ValueError(
                    f"line {line_number}: array record must be [ordinal, unit]"
                )
            ordinal, unit = record
        elif isinstance(record, dict):
            if "ordinal" not in record or "unit" not in record:
                raise ValueError(
                    f"line {line_number}: object record requires ordinal and unit"
                )
            ordinal, unit = record["ordinal"], record["unit"]
        else:
            raise ValueError(
                f"line {line_number}: record must be an array or object"
            )
        yield ordinal, unit


def main(argv: Optional[list[str]] = None) -> int:
    parser = argparse.ArgumentParser(
        description=(
            "Offline AR44 byte-exact symbol-candidate linker. Reads JSONL "
            "unit records from stdin or --input and never executes scripts."
        )
    )
    parser.add_argument(
        "--input",
        default=None,
        help="JSONL input path (default: stdin). Each line: [ordinal, unit] "
        'or {"ordinal": n, "unit": unit}.',
    )
    parser.add_argument(
        "--summary-only",
        action="store_true",
        help="emit only the sanitized counts summary",
    )
    args = parser.parse_args(argv)

    try:
        if args.input is None:
            result, summary = link_units(_iter_cli_units(sys.stdin))
        else:
            with open(args.input, "r", encoding="utf-8") as handle:
                result, summary = link_units(_iter_cli_units(handle))
    except (OSError, TypeError, ValueError) as exc:
        print(f"ar44_link: {exc}", file=sys.stderr)
        return 2

    payload: Any
    if args.summary_only:
        payload = summary
    else:
        payload = {"result": result, "summary": summary}
    json.dump(
        payload,
        sys.stdout,
        ensure_ascii=False,
        sort_keys=True,
        separators=(",", ":"),
    )
    sys.stdout.write("\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
