"""T40.2 / T54.1 / T54.2 (Tickets 06 and 37).

Deterministic reference replay diff, six fault-injection classes, strict
coverage gating (zero hits / unalignable samples are UNVERIFIED, never PASS),
and per-operation route accounting.

The original ``diff_traces(ref_doc, cand_doc)`` contract is retained.  Extra
result keys are additive; existing callers that inspect ``ok``, ``reason`` and
``first_diff`` keep working.
"""
from __future__ import annotations

import argparse
import copy
import hashlib
import json
from pathlib import Path
from typing import Any, Iterable, Mapping


KEY_FIELDS = (
    "seq",
    "entry",
    "caller_site",
    "logical_obj_id",
    "instance_id",
    "generation",
    "input_bytes",
    "input_digest",
    "clock_source",
    "effect_order",
    "branch_value",
    "origin",
    "before",
    "after",
)

# Fields used by T54 same-phase alignment.  They are compared after the
# historical KEY_FIELDS (which already contains most of them) so existing
# first-diff expectations remain stable.
ALIGNMENT_FIELDS = (
    "access_seq",
    "logical_time",
    "visible_chars",
    "visible_count",
    "glyph_count",
    "glyph_hash",
    "frame_hash",
    "wait_ticks",
    "legal_advance",
    "advance_allowed",
)

FAULT_EVENT_REORDER = "event_reorder"
FAULT_PARAM_DRIFT = "param_drift"
FAULT_COMMAND_PRESENCE = "command_missing_or_duplicate"
FAULT_STATE_DRIFT = "state_or_variable_drift"
FAULT_WAIT_ADVANCE = "wait_early_or_wrong_advance"
FAULT_HASH_MISMATCH = "frame_or_glyph_hash_mismatch"

FAULT_TYPES = (
    FAULT_EVENT_REORDER,
    FAULT_PARAM_DRIFT,
    FAULT_COMMAND_PRESENCE,
    FAULT_STATE_DRIFT,
    FAULT_WAIT_ADVANCE,
    FAULT_HASH_MISMATCH,
)

FAULT_LABELS = {
    FAULT_EVENT_REORDER: "事件错序",
    FAULT_PARAM_DRIFT: "参数偏差",
    FAULT_COMMAND_PRESENCE: "漏发/双发命令",
    FAULT_STATE_DRIFT: "状态/变量偏移",
    FAULT_WAIT_ADVANCE: "等待提前/错推",
    FAULT_HASH_MISMATCH: "画面/字形哈希失配",
}

_FAULT_ALIASES = {
    FAULT_EVENT_REORDER: FAULT_EVENT_REORDER,
    "event_order": FAULT_EVENT_REORDER,
    "reorder": FAULT_EVENT_REORDER,
    "事件错序": FAULT_EVENT_REORDER,
    "错序": FAULT_EVENT_REORDER,
    FAULT_PARAM_DRIFT: FAULT_PARAM_DRIFT,
    "param": FAULT_PARAM_DRIFT,
    "parameter": FAULT_PARAM_DRIFT,
    "param_offset": FAULT_PARAM_DRIFT,
    "参数偏差": FAULT_PARAM_DRIFT,
    "参数偏移": FAULT_PARAM_DRIFT,
    FAULT_COMMAND_PRESENCE: FAULT_COMMAND_PRESENCE,
    "command_presence": FAULT_COMMAND_PRESENCE,
    "command_missing": FAULT_COMMAND_PRESENCE,
    "command_duplicate": FAULT_COMMAND_PRESENCE,
    "missing_or_duplicate": FAULT_COMMAND_PRESENCE,
    "漏发": FAULT_COMMAND_PRESENCE,
    "双发": FAULT_COMMAND_PRESENCE,
    "漏发/双发命令": FAULT_COMMAND_PRESENCE,
    "漏发/双发": FAULT_COMMAND_PRESENCE,
    FAULT_STATE_DRIFT: FAULT_STATE_DRIFT,
    "state_offset": FAULT_STATE_DRIFT,
    "state_drift": FAULT_STATE_DRIFT,
    "variable_offset": FAULT_STATE_DRIFT,
    "状态偏移": FAULT_STATE_DRIFT,
    "变量偏移": FAULT_STATE_DRIFT,
    "状态/变量偏移": FAULT_STATE_DRIFT,
    FAULT_WAIT_ADVANCE: FAULT_WAIT_ADVANCE,
    "wait_early": FAULT_WAIT_ADVANCE,
    "wrong_advance": FAULT_WAIT_ADVANCE,
    "wait_advance": FAULT_WAIT_ADVANCE,
    "等待提前": FAULT_WAIT_ADVANCE,
    "错推": FAULT_WAIT_ADVANCE,
    "等待提前/错推": FAULT_WAIT_ADVANCE,
    FAULT_HASH_MISMATCH: FAULT_HASH_MISMATCH,
    "frame_hash": FAULT_HASH_MISMATCH,
    "glyph_hash": FAULT_HASH_MISMATCH,
    "frame_or_glyph_hash_mismatch": FAULT_HASH_MISMATCH,
    "画面哈希失配": FAULT_HASH_MISMATCH,
    "字形哈希失配": FAULT_HASH_MISMATCH,
    "画面/字形哈希失配": FAULT_HASH_MISMATCH,
}

_MISSING = object()

_SENSITIVE_KEYS = {
    "raw_text",
    "script_text",
    "source_text",
    "text",
    "body",
    "line_text",
    "pixels",
    "bgra",
    "rgb",
    "raw_bytes",
    "script",
    "path",
    "file",
    "filename",
    "file_path",
    "screenshot_path",
    "token",
    "secret",
    "password",
    "credential",
}

_CONTEXT_KEYS = (
    "seq",
    "access_seq",
    "entry",
    "event",
    "type",
    "operation",
    "op",
    "command",
    "caller_site",
    "logical_obj_id",
    "instance_id",
    "generation",
    "origin",
    "logical_time",
    "visible_chars",
    "visible_count",
    "glyph_count",
    "glyph_hash",
    "frame_hash",
    "effect_order",
    "branch_value",
    "clock_source",
    "wait_ticks",
    "waiting",
    "legal_advance",
    "advance_allowed",
    "before",
    "after",
)

_ROUTE_KEYS = ("compiled", "executed", "fallback", "fault", "uncovered")


def _canonical_json(value: Any) -> str:
    return json.dumps(value, ensure_ascii=False, sort_keys=True, separators=(",", ":"))


def _sha256_text(value: str) -> str:
    return hashlib.sha256(value.encode("utf-8", "replace")).hexdigest()


def _redact_value(value: Any, key: str | None = None) -> Any:
    """Return a bounded, desensitized copy suitable for handover context."""
    if key is not None and key.lower() in _SENSITIVE_KEYS:
        return "<redacted:sha256=" + _sha256_text(_canonical_json(value))[:12] + ">"
    if isinstance(value, dict):
        return {
            str(k): _redact_value(v, str(k))
            for k, v in sorted(value.items(), key=lambda item: str(item[0]))
        }
    if isinstance(value, (list, tuple)):
        return [_redact_value(item) for item in value]
    if isinstance(value, (bytes, bytearray)):
        return "<redacted:bytes=" + hashlib.sha256(bytes(value)).hexdigest()[:12] + ">"
    if isinstance(value, str):
        if len(value) > 128:
            return "<redacted:str_len=%d_sha256=%s>" % (len(value), _sha256_text(value)[:12])
        return value
    if isinstance(value, (int, float, bool)) or value is None:
        return value
    return _redact_value(str(value))


def _normalize_fault_type(fault_type: str) -> str:
    if not isinstance(fault_type, str):
        raise ValueError(f"unsupported fault type: {fault_type!r}")
    key = fault_type.strip()
    if key in _FAULT_ALIASES:
        return _FAULT_ALIASES[key]
    lowered = key.lower().replace("-", "_").replace(" ", "_")
    if lowered in _FAULT_ALIASES:
        return _FAULT_ALIASES[lowered]
    raise ValueError(f"unsupported fault type: {fault_type!r}")


def _first_nested_diff(
    ref_value: Any, cand_value: Any, path: tuple[str, ...]
) -> tuple[tuple[str, ...], Any, Any]:
    if ref_value is _MISSING or cand_value is _MISSING:
        return path, (None if ref_value is _MISSING else ref_value), (
            None if cand_value is _MISSING else cand_value
        )
    if isinstance(ref_value, dict) and isinstance(cand_value, dict):
        keys = sorted(set(ref_value) | set(cand_value), key=str)
        for key in keys:
            if ref_value.get(key, _MISSING) != cand_value.get(key, _MISSING):
                return _first_nested_diff(
                    ref_value.get(key, _MISSING),
                    cand_value.get(key, _MISSING),
                    path + (str(key),),
                )
    if isinstance(ref_value, list) and isinstance(cand_value, list):
        for idx in range(min(len(ref_value), len(cand_value))):
            if ref_value[idx] != cand_value[idx]:
                return _first_nested_diff(
                    ref_value[idx], cand_value[idx], path + (str(idx),)
                )
        if len(ref_value) != len(cand_value):
            return path + ("length",), len(ref_value), len(cand_value)
    return path, ref_value, cand_value


def _compare_event(ref_event: Mapping[str, Any], cand_event: Mapping[str, Any]) -> dict | None:
    ordered = list(KEY_FIELDS)
    ordered.extend(field for field in ALIGNMENT_FIELDS if field not in ordered)
    extras = sorted(
        (set(ref_event) | set(cand_event)) - set(ordered),
        key=str,
    )
    ordered.extend(extras)
    for field in ordered:
        ref_value = ref_event.get(field, _MISSING)
        cand_value = cand_event.get(field, _MISSING)
        if ref_value != cand_value:
            path, leaf_ref, leaf_cand = _first_nested_diff(
                ref_value, cand_value, (field,)
            )
            displayed_ref = None if leaf_ref is _MISSING else leaf_ref
            displayed_cand = None if leaf_cand is _MISSING else leaf_cand
            if any(part.lower() in _SENSITIVE_KEYS for part in path):
                displayed_ref = _redact_value(displayed_ref, path[-1])
                displayed_cand = _redact_value(displayed_cand, path[-1])
            return {
                "field": field,
                "path": ".".join(path),
                "reference": displayed_ref,
                "candidate": displayed_cand,
                "expected": displayed_ref,
                "actual": displayed_cand,
                "reference_value": _redact_value(
                    None if ref_value is _MISSING else ref_value, field
                ),
                "candidate_value": _redact_value(
                    None if cand_value is _MISSING else cand_value, field
                ),
            }
    return None


def _event_summary(event: Mapping[str, Any] | None, index: int | None = None) -> dict | None:
    if event is None:
        return None
    summary: dict[str, Any] = {"index": index}
    for key in _CONTEXT_KEYS:
        if key in event:
            value = event.get(key)
            if key in ("before", "after"):
                summary[key] = _redact_value(value)
            elif key in ("origin",):
                summary[key] = _redact_value(value)
            elif key in ("command",) and isinstance(value, (dict, list)):
                summary[key] = _redact_value(value)
            else:
                summary[key] = _redact_value(value, key)
    before = event.get("before")
    after = event.get("after")
    if isinstance(before, dict) and isinstance(after, dict):
        keys = sorted(set(before) | set(after))
        delta: dict[str, Any] = {}
        for key in keys:
            if before.get(key, _MISSING) != after.get(key, _MISSING):
                delta[key] = {
                    "before": _redact_value(before.get(key), key),
                    "after": _redact_value(after.get(key), key),
                }
        if delta:
            summary["object_change"] = delta
    output: dict[str, Any] = {}
    for key in (
        "visible_chars",
        "visible_count",
        "glyph_count",
        "glyph_hash",
        "frame_hash",
        "text_id",
        "output_digest",
        "visible_digest",
    ):
        if key in event:
            output[key] = _redact_value(event.get(key), key)
    if output:
        summary["visible_output"] = output
    return summary


def _build_context(
    ref_events: list[Mapping[str, Any]],
    cand_events: list[Mapping[str, Any]],
    index: int,
) -> dict:
    def pick(events: list[Mapping[str, Any]], at: int) -> dict | None:
        if 0 <= at < len(events):
            return _event_summary(events[at], at)
        return None

    return {
        "previous": {
            "reference": pick(ref_events, index - 1),
            "candidate": pick(cand_events, index - 1),
        },
        "current": {
            "reference": pick(ref_events, index),
            "candidate": pick(cand_events, index),
        },
        "next": {
            "reference": pick(ref_events, index + 1),
            "candidate": pick(cand_events, index + 1),
        },
    }


def _same_event_content(a: Mapping[str, Any], b: Mapping[str, Any]) -> bool:
    ignore = {"seq", "index"}
    return {k: v for k, v in a.items() if k not in ignore} == {
        k: v for k, v in b.items() if k not in ignore
    }


def _normalize_fault_from_meta(doc: Mapping[str, Any] | None) -> str | None:
    if not isinstance(doc, Mapping):
        return None
    meta = doc.get("_injected_fault")
    raw = None
    if isinstance(meta, Mapping):
        raw = meta.get("type") or meta.get("fault_type")
    if raw is None:
        raw = doc.get("fault_type")
    if raw is None:
        return None
    try:
        return _normalize_fault_type(str(raw))
    except ValueError:
        return None


def _infer_fault_class(
    ref_doc: Mapping[str, Any],
    cand_doc: Mapping[str, Any],
    ref_events: list[Mapping[str, Any]],
    cand_events: list[Mapping[str, Any]],
    index: int,
    field: str | None,
    path: str | None,
    reason: str,
) -> str:
    inferred_by_shape: str | None = None
    if index < len(ref_events) and index < len(cand_events):
        a = ref_events[index]
        b = cand_events[index]
        if _same_event_content(a, b):
            inferred_by_shape = None
        elif index + 1 < len(ref_events) and _same_event_content(b, ref_events[index + 1]):
            if index + 1 < len(cand_events) and _same_event_content(a, cand_events[index + 1]):
                inferred_by_shape = FAULT_EVENT_REORDER
            else:
                inferred_by_shape = FAULT_COMMAND_PRESENCE
        elif index > 0 and _same_event_content(b, cand_events[index - 1]):
            inferred_by_shape = FAULT_COMMAND_PRESENCE
        elif index > 0 and index < len(ref_events) and _same_event_content(
            a, ref_events[index - 1]
        ) and b is not a:
            inferred_by_shape = FAULT_COMMAND_PRESENCE
    elif reason == "length_mismatch":
        inferred_by_shape = FAULT_COMMAND_PRESENCE

    explicit = _normalize_fault_from_meta(cand_doc) or _normalize_fault_from_meta(ref_doc)
    if explicit:
        return explicit
    if inferred_by_shape:
        return inferred_by_shape

    text = ".".join(part for part in (field, path) if part).lower()
    if any(
        token in text
        for token in (
            "glyph",
            "frame",
            "hash",
            "digest",
            "pixel",
            "sha256",
            "visible_chars",
            "glyph_count",
        )
    ):
        return FAULT_HASH_MISMATCH
    if any(
        token in text
        for token in (
            "wait",
            "tick",
            "deadline",
            "logical_time",
            "advance",
            "input",
            "consumed",
            "legal",
        )
    ):
        return FAULT_WAIT_ADVANCE
    if field in ("seq", "access_seq", "index") or reason in ("length_mismatch", "dropped_events"):
        return FAULT_EVENT_REORDER
    if any(
        token in text
        for token in (
            "before",
            "after",
            "state",
            "variable",
            "vars",
            "flag",
            "stack",
            "pc",
            "generation",
            "effect_count",
        )
    ):
        return FAULT_STATE_DRIFT
    if any(
        token in text
        for token in (
            "param",
            "arg",
            "operand",
            "command",
            "branch",
            "value",
            "choice",
            "result",
        )
    ):
        return FAULT_PARAM_DRIFT
    return "unknown"


def _doc_alignment_failure(doc: Mapping[str, Any], label: str) -> str | None:
    if doc.get("alignable") is False or doc.get("aligned") is False:
        return f"{label}_unalignable"
    if doc.get("phase_match") is False or doc.get("phase_mismatch") is True:
        return f"{label}_phase_mismatch"
    alignment = doc.get("alignment")
    if alignment is False:
        return f"{label}_unalignable"
    if isinstance(alignment, str):
        if alignment.strip().lower() not in {
            "ok",
            "aligned",
            "same_phase",
            "match",
            "pass",
            "verified",
        }:
            return f"{label}_alignment_{alignment}"
    if isinstance(alignment, Mapping):
        if alignment.get("ok") is False or alignment.get("aligned") is False:
            return f"{label}_unalignable"
        status = alignment.get("status")
        if isinstance(status, str) and status.strip().lower() not in {
            "ok",
            "aligned",
            "same_phase",
            "match",
            "pass",
            "verified",
        }:
            return f"{label}_alignment_{status}"
        if alignment.get("reason") in {
            "zero_hits",
            "unalignable",
            "alignment_failed",
            "phase_mismatch",
        }:
            return f"{label}_{alignment.get('reason')}"
    return None


def _doc_zero_hits(doc: Mapping[str, Any]) -> tuple[bool, str | None]:
    for key in ("hit_count", "hits", "matched_events", "matched"):
        if key in doc:
            try:
                if int(doc.get(key)) == 0:
                    return True, key
            except (TypeError, ValueError):
                pass
    coverage = doc.get("coverage")
    if isinstance(coverage, Mapping):
        for key in ("hit_count", "hits", "matched", "covered"):
            if key in coverage:
                try:
                    if int(coverage.get(key)) == 0:
                        return True, f"coverage.{key}"
                except (TypeError, ValueError):
                    pass
    return False, None


def _unverified_result(reason: str, detail: str, **extra: Any) -> dict:
    result = {
        "ok": False,
        "status": "UNVERIFIED",
        "verified": False,
        "reason": reason,
        "detail": detail,
        "first_diff": None,
    }
    result.update(extra)
    return result


def diff_traces(
    ref_doc: Mapping[str, Any],
    cand_doc: Mapping[str, Any],
    *,
    strict_alignment: bool = False,
) -> dict:
    """Compare reference and candidate traces with fail-closed gating.

    A match requires non-zero aligned evidence.  Zero-hit samples and samples
    explicitly marked unalignable return ``status == "UNVERIFIED"`` with
    ``ok == False``; they are never reported as PASS.
    """
    if not isinstance(ref_doc, Mapping) or not isinstance(cand_doc, Mapping):
        return _unverified_result(
            "invalid_document", "reference and candidate must be JSON objects"
        )

    ref_events = ref_doc.get("events", [])
    cand_events = cand_doc.get("events", [])
    if not isinstance(ref_events, list) or not isinstance(cand_events, list):
        return _unverified_result(
            "invalid_events", "events must be a JSON array on both sides"
        )
    ref_drops = int(ref_doc.get("dropped_events", 0) or 0)
    cand_drops = int(cand_doc.get("dropped_events", 0) or 0)
    if ref_drops or cand_drops:
        return {
            "ok": False,
            "status": "FAIL",
            "verified": True,
            "reason": "dropped_events",
            "ref_dropped": ref_drops,
            "cand_dropped": cand_drops,
            "first_diff": None,
            "context": {"reference_dropped": ref_drops, "candidate_dropped": cand_drops},
        }

    alignment_failure = _doc_alignment_failure(ref_doc, "reference") or _doc_alignment_failure(
        cand_doc, "candidate"
    )
    if alignment_failure is None:
        for key in ("phase", "logical_frame", "phase_id"):
            if key in ref_doc and key in cand_doc and ref_doc.get(key) != cand_doc.get(key):
                alignment_failure = f"{key}_mismatch(参考={ref_doc.get(key)!r},实测={cand_doc.get(key)!r})"
                break
    if strict_alignment and alignment_failure is None:
        for label, doc in (("reference", ref_doc), ("candidate", cand_doc)):
            if doc.get("alignment") is None and not any(
                key in doc for key in ("logical_frame", "phase", "phase_id")
            ):
                alignment_failure = f"{label}_alignment_metadata_missing"
                break
    if alignment_failure:
        return _unverified_result(
            "unalignable",
            alignment_failure,
            compared_events=0,
        )

    zero_ref, zero_ref_key = _doc_zero_hits(ref_doc)
    zero_cand, zero_cand_key = _doc_zero_hits(cand_doc)
    if zero_ref or zero_cand:
        return _unverified_result(
            "zero_hits",
            "zero-hit sample declared by %s"
            % (zero_ref_key if zero_ref else zero_cand_key),
            compared_events=0,
        )
    if not ref_events or not cand_events:
        return _unverified_result(
            "zero_hits",
            "one or both traces contain zero events; no aligned hit evidence",
            compared_events=0,
        )

    n = min(len(ref_events), len(cand_events))
    for i in range(n):
        a = ref_events[i]
        b = cand_events[i]
        if not isinstance(a, Mapping) or not isinstance(b, Mapping):
            return _unverified_result(
                "invalid_event", f"event {i} is not an object", compared_events=i
            )
        mismatch = _compare_event(a, b)
        if mismatch:
            field = mismatch["field"]
            fault_class = _infer_fault_class(
                ref_doc, cand_doc, ref_events, cand_events, i, field, mismatch["path"], "field_mismatch"
            )
            first_diff = {
                "index": i,
                "event_index": i,
                "seq": a.get("seq"),
                "entry": a.get("entry"),
                "origin": a.get("origin"),
                "operation": a.get("operation") or a.get("op") or a.get("command"),
                "field": field,
                "path": mismatch["path"],
                "reference": mismatch["reference"],
                "candidate": mismatch["candidate"],
                "expected": mismatch["expected"],
                "actual": mismatch["actual"],
                "reference_value": mismatch["reference_value"],
                "candidate_value": mismatch["candidate_value"],
                "fault_class": fault_class,
                "fault_label": FAULT_LABELS.get(fault_class),
            }
            context = _build_context(ref_events, cand_events, i)
            first_diff["context"] = context
            return {
                "ok": False,
                "status": "FAIL",
                "verified": True,
                "reason": "field_mismatch",
                "fault_class": fault_class,
                "fault_label": FAULT_LABELS.get(fault_class),
                "first_diff": first_diff,
                "context": context,
            }

    if len(ref_events) != len(cand_events):
        fault_class = _infer_fault_class(
            ref_doc,
            cand_doc,
            ref_events,
            cand_events,
            n,
            "event_count",
            None,
            "length_mismatch",
        )
        context = _build_context(ref_events, cand_events, n)
        first_diff = {
            "index": n,
            "event_index": n,
            "seq": ref_events[n - 1].get("seq") if n else None,
            "entry": None,
            "origin": (
                ref_events[n].get("origin")
                if n < len(ref_events)
                else ref_events[-1].get("origin")
            ),
            "field": "event_count",
            "path": "event_count",
            "reference": len(ref_events),
            "candidate": len(cand_events),
            "expected": len(ref_events),
            "actual": len(cand_events),
            "reference_value": len(ref_events),
            "candidate_value": len(cand_events),
            "fault_class": fault_class,
            "fault_label": FAULT_LABELS.get(fault_class),
            "context": context,
        }
        return {
            "ok": False,
            "status": "FAIL",
            "verified": True,
            "reason": "length_mismatch",
            "fault_class": fault_class,
            "fault_label": FAULT_LABELS.get(fault_class),
            "first_diff": first_diff,
            "context": context,
        }

    return {
        "ok": True,
        "status": "PASS",
        "verified": True,
        "reason": "match",
        "compared_events": n,
        "first_diff": None,
        "fault_class": None,
    }


# ---------------------------------------------------------------------------
# Fault injection (six classes)
# ---------------------------------------------------------------------------


def _join_path(path: tuple[str, ...]) -> str:
    return ".".join(path)


def _get_path(obj: Any, path: tuple[str, ...]) -> Any:
    cur = obj
    for part in path:
        if isinstance(cur, Mapping):
            cur = cur[part]
        elif isinstance(cur, list):
            cur = cur[int(part)]
        else:
            raise KeyError(path)
    return cur


def _set_path(obj: Any, path: tuple[str, ...], value: Any) -> None:
    cur = obj
    for part in path[:-1]:
        if isinstance(cur, dict):
            cur = cur.setdefault(part, {})
        elif isinstance(cur, list):
            cur = cur[int(part)]
        else:
            raise TypeError(path)
    last = path[-1]
    if isinstance(cur, dict):
        cur[last] = value
    elif isinstance(cur, list):
        cur[int(last)] = value
    else:
        raise TypeError(path)


def _mutate_scalar(value: Any, *, mode: str | None = None) -> Any:
    if isinstance(value, bool):
        return not value
    if isinstance(value, int):
        if mode == "decrement":
            return value - 1
        return value + 1
    if isinstance(value, float):
        if mode == "decrement":
            return value - 0.5
        return value + 0.5
    if isinstance(value, str):
        if len(value) >= 2 and all(ch in "0123456789abcdefABCDEF" for ch in value):
            replacement = "0" if value[-1].lower() != "0" else "1"
            return value[:-1] + replacement
        return value + "_fault"
    if value is None:
        return 1
    return f"{value}_fault"


_PATH_PREFERRED_KEYS = (
    "text_id",
    "voice_id",
    "id",
    "count",
    "index",
    "pc",
    "stack_depth",
    "visible_flag",
    "effect_count",
    "value",
    "choice",
    "result",
)


def _first_mutable_path(value: Any, prefix: tuple[str, ...] = ()) -> tuple[str, ...] | None:
    if isinstance(value, dict):
        ordered = [key for key in _PATH_PREFERRED_KEYS if key in value]
        ordered.extend(
            key
            for key in sorted(value, key=str)
            if key not in ordered and str(key).lower() not in _SENSITIVE_KEYS
        )
        ordered.extend(
            key
            for key in sorted(value, key=str)
            if key not in ordered
        )
        for key in ordered:
            found = _first_mutable_path(value[key], prefix + (str(key),))
            if found:
                return found
        return None
    if isinstance(value, list):
        for idx, item in enumerate(value):
            found = _first_mutable_path(item, prefix + (str(idx),))
            if found:
                return found
        return None
    return prefix


def _find_event_index(
    events: list[dict],
    preferred_keys: Iterable[str],
    *,
    preferred_entries: Iterable[str] = (),
    event_index: int | None = None,
) -> int:
    if event_index is not None:
        if event_index < 0 or event_index >= len(events):
            raise IndexError(f"event_index out of range: {event_index}")
        return event_index
    entry_tokens = tuple(token.upper() for token in preferred_entries)
    for idx, event in enumerate(events):
        entry = str(
            event.get("entry") or event.get("type") or event.get("event") or ""
        ).upper()
        if any(token in entry for token in entry_tokens):
            return idx
    for idx, event in enumerate(events):
        for key in preferred_keys:
            if key in event and event.get(key) not in (None, "", [], {}):
                return idx
    return 0


def _command_event_index(events: list[dict], event_index: int | None) -> int:
    if event_index is not None:
        if event_index < 0 or event_index >= len(events):
            raise IndexError(f"event_index out of range: {event_index}")
        return event_index
    for idx, event in enumerate(events):
        entry = str(
            event.get("entry") or event.get("type") or event.get("event") or ""
        ).upper()
        if any(token in entry for token in ("ENGINE_CMD", "ENGINE_COMMAND", "COMMAND", "CMD")):
            return idx
    for idx, event in enumerate(events):
        if any(
            key in event for key in ("command", "command_name", "effect", "params")
        ):
            return idx
    for idx, event in enumerate(events):
        entry = str(event.get("entry") or "").upper()
        if entry not in ("CFG_PARSE_473280", "SCRIPT_EVAL_438820", "BRANCH"):
            return idx
    return 0


def _inject_reorder(events: list[dict], event_index: int | None) -> dict:
    if len(events) < 2:
        raise ValueError("event_reorder requires at least two events")
    if event_index is None:
        index = 0
        for i in range(len(events) - 1):
            if not _same_event_content(events[i], events[i + 1]):
                index = i
                break
    else:
        index = event_index if event_index < len(events) - 1 else event_index - 1
        if index < 0:
            raise IndexError("event_index out of range for swap")
    events[index], events[index + 1] = events[index + 1], events[index]
    return {
        "mode": "swap",
        "event_index": index,
        "swapped_with": index + 1,
        "path": f"events[{index}]<->events[{index + 1}]",
        "first_diff_index": index,
        "first_diff_field": "seq",
    }


def _inject_param(events: list[dict], event_index: int | None, field: str | None, value: Any) -> dict:
    container_keys = (
        "params",
        "args",
        "arguments",
        "parameters",
        "command_args",
        "operands",
    )
    if event_index is None and field is None:
        index = None
        for idx, candidate in enumerate(events):
            if any(
                key in candidate and isinstance(candidate[key], (dict, list))
                for key in container_keys
            ):
                index = idx
                break
        if index is None:
            index = _find_event_index(
                events,
                (
                    "params",
                    "args",
                    "arguments",
                    "parameters",
                    "command_args",
                    "operands",
                    "branch_value",
                    "value",
                    "choice",
                ),
                preferred_entries=("ENGINE_CMD", "COMMAND", "BRANCH"),
                event_index=None,
            )
    else:
        index = _find_event_index(
            events,
            (
                "params",
                "args",
                "arguments",
                "parameters",
                "command_args",
                "operands",
                "branch_value",
                "value",
                "choice",
            ),
            preferred_entries=("ENGINE_CMD", "COMMAND", "BRANCH"),
            event_index=event_index,
        )
    event = events[index]
    if field:
        path = tuple(field.split("."))
        old = _get_path(event, path)
        new = value if value is not None else _mutate_scalar(old)
        _set_path(event, path, new)
        root = path[0]
        return {
            "mode": "explicit_field",
            "event_index": index,
            "path": _join_path(path),
            "original": old,
            "injected": new,
            "first_diff_index": index,
            "first_diff_field": root,
        }
    for key in container_keys:
        if key in event and isinstance(event[key], (dict, list)):
            path = _first_mutable_path(event[key], (key,))
            if path:
                old = _get_path(event, path)
                new = value if value is not None else _mutate_scalar(old)
                _set_path(event, path, new)
                return {
                    "mode": "nested_parameter",
                    "event_index": index,
                    "path": _join_path(path),
                    "original": old,
                    "injected": new,
                    "first_diff_index": index,
                    "first_diff_field": key,
                }
        if key in event and value is not None:
            old = event[key]
            event[key] = value
            return {
                "mode": "direct_parameter",
                "event_index": index,
                "path": key,
                "original": old,
                "injected": value,
                "first_diff_index": index,
                "first_diff_field": key,
            }
    for key in ("branch_value", "value", "choice", "result"):
        if key in event:
            old = event[key]
            new = value if value is not None else _mutate_scalar(old)
            event[key] = new
            return {
                "mode": "scalar_parameter",
                "event_index": index,
                "path": key,
                "original": old,
                "injected": new,
                "first_diff_index": index,
                "first_diff_field": key,
            }
    old = event.get("params")
    new = {"value": 1 if value is None else value}
    event["params"] = new
    return {
        "mode": "inserted_parameter",
        "event_index": index,
        "path": "params.value",
        "original": old,
        "injected": new["value"],
        "first_diff_index": index,
        "first_diff_field": "params",
    }


def _inject_command_presence(
    events: list[dict], event_index: int | None, mode: str | None
) -> dict:
    index = _command_event_index(events, event_index)
    mode_norm = (mode or "missing").strip().lower()
    if mode_norm in ("drop", "remove", "missing", "omit", "漏发"):
        removed = events.pop(index)
        return {
            "mode": "missing",
            "event_index": index,
            "removed_event": _event_summary(removed, index),
            "path": f"events[{index}]",
            "first_diff_index": index,
            "first_diff_field": "event_count",
            "first_diff_field_hint": "seq_or_event_count",
        }
    if mode_norm in ("double", "duplicate", "dup", "双发"):
        events.insert(index + 1, copy.deepcopy(events[index]))
        return {
            "mode": "duplicate",
            "event_index": index,
            "duplicated_to": index + 1,
            "path": f"events[{index + 1}]",
            "first_diff_index": index + 1,
            "first_diff_field": "event_count",
            "first_diff_field_hint": "seq_or_event_count",
        }
    raise ValueError(f"unsupported command fault mode: {mode!r}")


def _inject_state(events: list[dict], event_index: int | None, field: str | None, value: Any) -> dict:
    index = _find_event_index(
        events,
        ("after", "before", "variables", "state", "vars", "flags", "context"),
        preferred_entries=("SCRIPT_EVAL", "BRANCH", "ADVANCE"),
        event_index=event_index,
    )
    event = events[index]
    if field:
        path = tuple(field.split("."))
        old = _get_path(event, path)
        new = value if value is not None else _mutate_scalar(old)
        _set_path(event, path, new)
        return {
            "mode": "explicit_state_field",
            "event_index": index,
            "path": _join_path(path),
            "original": old,
            "injected": new,
            "first_diff_index": index,
            "first_diff_field": path[0],
        }
    for key in ("after", "variables", "state", "vars", "flags", "context", "before"):
        if key in event and isinstance(event[key], dict):
            path = _first_mutable_path(event[key], (key,))
            if path:
                old = _get_path(event, path)
                new = value if value is not None else _mutate_scalar(old)
                _set_path(event, path, new)
                return {
                    "mode": "nested_state_offset",
                    "event_index": index,
                    "path": _join_path(path),
                    "original": old,
                    "injected": new,
                    "first_diff_index": index,
                    "first_diff_field": key,
                }
    old = event.get("after")
    new = {"value": 1 if value is None else value}
    event["after"] = new
    return {
        "mode": "inserted_state",
        "event_index": index,
        "path": "after.value",
        "original": old,
        "injected": new["value"],
        "first_diff_index": index,
        "first_diff_field": "after",
    }


def _inject_wait(events: list[dict], event_index: int | None, mode: str | None, field: str | None, value: Any) -> dict:
    index = _find_event_index(
        events,
        (
            "wait_ticks",
            "wait_frames",
            "remaining_ticks",
            "deadline",
            "logical_time",
            "legal_advance",
            "advance_allowed",
            "waiting",
        ),
        preferred_entries=("WAIT", "ADVANCE", "INPUT"),
        event_index=event_index,
    )
    event = events[index]
    mode_norm = (mode or "early").strip().lower()
    wrong_advance = mode_norm in ("wrong", "wrong_advance", "wrong_push", "错推", "提前推进")
    if field:
        path = tuple(field.split("."))
        old = _get_path(event, path)
        if value is not None:
            new = value
        elif wrong_advance and isinstance(old, bool):
            new = False
        else:
            new = _mutate_scalar(old, mode="decrement" if not wrong_advance else None)
        _set_path(event, path, new)
        return {
            "mode": "wrong_advance" if wrong_advance else "wait_early",
            "event_index": index,
            "path": _join_path(path),
            "original": old,
            "injected": new,
            "first_diff_index": index,
            "first_diff_field": path[0],
        }
    if wrong_advance:
        for key in ("legal_advance", "advance_allowed", "legal", "input_legal", "consumed", "accepted", "advance"):
            if key in event:
                old = event[key]
                if value is not None:
                    new = value
                elif isinstance(old, bool):
                    new = not old
                else:
                    new = _mutate_scalar(old)
                event[key] = new
                return {
                    "mode": "wrong_advance",
                    "event_index": index,
                    "path": key,
                    "original": old,
                    "injected": new,
                    "first_diff_index": index,
                    "first_diff_field": key,
                }
        old = event.get("legal_advance")
        event["legal_advance"] = True if value is None else value
        return {
            "mode": "wrong_advance",
            "event_index": index,
            "path": "legal_advance",
            "original": old,
            "injected": event["legal_advance"],
            "first_diff_index": index,
            "first_diff_field": "legal_advance",
        }
    for key in ("wait_ticks", "wait_frames", "remaining_ticks", "deadline", "logical_time", "tick", "waiting_since"):
        if key in event and isinstance(event[key], (int, float)) and not isinstance(event[key], bool):
            old = event[key]
            new = old - 1 if value is None else value
            event[key] = new
            return {
                "mode": "wait_early",
                "event_index": index,
                "path": key,
                "original": old,
                "injected": new,
                "first_diff_index": index,
                "first_diff_field": key,
            }
    for key in ("waiting", "legal_advance", "advance_allowed"):
        if key in event and isinstance(event[key], bool):
            old = event[key]
            new = not old if value is None else bool(value)
            event[key] = new
            return {
                "mode": "wait_early",
                "event_index": index,
                "path": key,
                "original": old,
                "injected": new,
                "first_diff_index": index,
                "first_diff_field": key,
            }
    old = event.get("wait_ticks")
    event["wait_ticks"] = 1 if value is None else value
    return {
        "mode": "wait_early",
        "event_index": index,
        "path": "wait_ticks",
        "original": old,
        "injected": event["wait_ticks"],
        "first_diff_index": index,
        "first_diff_field": "wait_ticks",
    }


def _find_hash_path(value: Any, prefix: tuple[str, ...] = ()) -> tuple[str, ...] | None:
    preferred = (
        "glyph_hash",
        "frame_hash",
        "shape_digest",
        "visible_hash",
        "pixel_hash",
        "frame_digest",
        "glyph_digest",
        "output_digest",
        "hash",
    )
    if isinstance(value, Mapping):
        for key in preferred:
            if key in value and not isinstance(value[key], (dict, list)):
                return prefix + (key,)
        for key in sorted(value, key=str):
            if isinstance(value[key], (dict, list)):
                found = _find_hash_path(value[key], prefix + (str(key),))
                if found:
                    return found
    if isinstance(value, list):
        for idx, item in enumerate(value):
            if isinstance(item, (dict, list)):
                found = _find_hash_path(item, prefix + (str(idx),))
                if found:
                    return found
    return None


def _inject_hash(events: list[dict], event_index: int | None, field: str | None, value: Any) -> dict:
    if event_index is None:
        index = None
        for idx, event in enumerate(events):
            if _find_hash_path(event):
                index = idx
                break
        if index is None:
            index = _find_event_index(
                events,
                ("glyph_hash", "frame_hash", "output_digest"),
                preferred_entries=("PRESENT_FRAME", "TEXT_MILESTONE", "GLYPH"),
                event_index=None,
            )
    else:
        index = event_index
        if index < 0 or index >= len(events):
            raise IndexError(f"event_index out of range: {event_index}")
    event = events[index]
    if field:
        path = tuple(field.split("."))
        old = _get_path(event, path)
        new = value if value is not None else _mutate_scalar(old)
        _set_path(event, path, new)
        return {
            "mode": "explicit_hash_field",
            "event_index": index,
            "path": _join_path(path),
            "original": old,
            "injected": new,
            "first_diff_index": index,
            "first_diff_field": path[0],
        }
    path = _find_hash_path(event)
    if path:
        old = _get_path(event, path)
        new = value if value is not None else _mutate_scalar(old)
        _set_path(event, path, new)
        return {
            "mode": "hash_mismatch",
            "event_index": index,
            "path": _join_path(path),
            "original": old,
            "injected": new,
            "first_diff_index": index,
            "first_diff_field": path[0],
        }
    old = event.get("glyph_hash")
    new = "fault_hash" if value is None else value
    event["glyph_hash"] = new
    return {
        "mode": "inserted_hash",
        "event_index": index,
        "path": "glyph_hash",
        "original": old,
        "injected": new,
        "first_diff_index": index,
        "first_diff_field": "glyph_hash",
    }


def inject_fault_with_meta(
    trace_doc: Mapping[str, Any],
    fault_type: str,
    *,
    event_index: int | None = None,
    mode: str | None = None,
    field: str | None = None,
    value: Any = None,
) -> tuple[dict, dict]:
    """Return ``(mutated_trace, injection_metadata)`` for one fault class."""
    canonical = _normalize_fault_type(fault_type)
    mutated = copy.deepcopy(dict(trace_doc))
    events = mutated.get("events")
    if not isinstance(events, list) or not events:
        raise ValueError("fault injection requires a non-empty events array")
    if canonical == FAULT_EVENT_REORDER:
        meta = _inject_reorder(events, event_index)
    elif canonical == FAULT_PARAM_DRIFT:
        meta = _inject_param(events, event_index, field, value)
    elif canonical == FAULT_COMMAND_PRESENCE:
        meta = _inject_command_presence(events, event_index, mode)
    elif canonical == FAULT_STATE_DRIFT:
        meta = _inject_state(events, event_index, field, value)
    elif canonical == FAULT_WAIT_ADVANCE:
        meta = _inject_wait(events, event_index, mode, field, value)
    elif canonical == FAULT_HASH_MISMATCH:
        meta = _inject_hash(events, event_index, field, value)
    else:  # pragma: no cover - _normalize_fault_type guards this
        raise ValueError(f"unsupported fault type: {fault_type!r}")
    meta = {
        "type": canonical,
        "label": FAULT_LABELS[canonical],
        **meta,
    }
    path_parts = str(meta.get("path") or "").replace("[", ".").replace("]", "").split(".")
    if any(part.lower() in _SENSITIVE_KEYS for part in path_parts):
        if "original" in meta:
            meta["original"] = _redact_value(meta["original"], path_parts[-1])
        if "injected" in meta:
            meta["injected"] = _redact_value(meta["injected"], path_parts[-1])
    mutated["_injected_fault"] = {
        "type": canonical,
        "mode": meta.get("mode"),
        "event_index": meta.get("event_index"),
        "path": meta.get("path"),
        "first_diff_index": meta.get("first_diff_index"),
    }
    return mutated, meta


def inject_fault(
    trace_doc: Mapping[str, Any],
    fault_type: str,
    *,
    event_index: int | None = None,
    mode: str | None = None,
    field: str | None = None,
    value: Any = None,
) -> dict:
    """Return a deep-copied trace with one deterministic fault injected."""
    return inject_fault_with_meta(
        trace_doc,
        fault_type,
        event_index=event_index,
        mode=mode,
        field=field,
        value=value,
    )[0]


def verify_injected_faults(trace_doc: Mapping[str, Any]) -> dict:
    """Inject all six classes (including loss and duplicate subcases) and diff."""
    specs = [
        (FAULT_EVENT_REORDER, None),
        (FAULT_PARAM_DRIFT, None),
        (FAULT_COMMAND_PRESENCE, "missing"),
        (FAULT_COMMAND_PRESENCE, "duplicate"),
        (FAULT_STATE_DRIFT, None),
        (FAULT_WAIT_ADVANCE, "early"),
        (FAULT_WAIT_ADVANCE, "wrong_advance"),
        (FAULT_HASH_MISMATCH, None),
    ]
    grouped: dict[str, dict] = {}
    for canonical in FAULT_TYPES:
        grouped[canonical] = {
            "fault_type": canonical,
            "label": FAULT_LABELS[canonical],
            "ok": True,
            "detected": True,
            "subcases": [],
        }
    for canonical, mode in specs:
        candidate, injection = inject_fault_with_meta(trace_doc, canonical, mode=mode)
        result = diff_traces(trace_doc, candidate)
        first_diff = result.get("first_diff")
        expected_index = injection.get("first_diff_index")
        index_ok = bool(first_diff) and first_diff.get("index") == expected_index
        detected = (
            result.get("ok") is False
            and result.get("status") in ("FAIL", "UNVERIFIED")
            and isinstance(first_diff, dict)
            and first_diff.get("field") is not None
            and "reference" in first_diff
            and "candidate" in first_diff
        )
        subcase_ok = detected and index_ok
        subcase = {
            "mode": mode or injection.get("mode"),
            "ok": subcase_ok,
            "detected": detected,
            "expected_first_diff_index": expected_index,
            "injection": injection,
            "diff": result,
            "first_diff": first_diff,
        }
        group = grouped[canonical]
        group["subcases"].append(subcase)
        group["ok"] = group["ok"] and subcase_ok
        group["detected"] = group["detected"] and detected
        if not subcase_ok and group.get("failed_subcase") is None:
            group["failed_subcase"] = subcase
    all_ok = all(group["ok"] for group in grouped.values())
    return {
        "ok": all_ok,
        "status": "PASS" if all_ok else "FAIL",
        "fault_count": len(FAULT_TYPES),
        "categories": grouped,
        "cases": list(grouped.values()),
        "all_detected": all(group["detected"] for group in grouped.values()),
    }


# Public aliases used by callers/reports.
run_fault_matrix = verify_injected_faults
fault_matrix = verify_injected_faults


# ---------------------------------------------------------------------------
# Strict coverage gate and per-operation route accounting
# ---------------------------------------------------------------------------


def _status_word(value: Any) -> str:
    return str(value).strip().lower() if value is not None else ""


def _sample_zero_hit(sample: Mapping[str, Any]) -> tuple[bool, str | None]:
    for key in ("hit_count", "hits", "matched_events", "matched"):
        if key in sample:
            try:
                if int(sample.get(key)) == 0:
                    return True, key
            except (TypeError, ValueError):
                pass
    counts = sample.get("counts")
    if isinstance(counts, Mapping):
        for key in ("hit_count", "hits", "matched", "covered"):
            if key in counts:
                try:
                    if int(counts.get(key)) == 0:
                        return True, f"counts.{key}"
                except (TypeError, ValueError):
                    pass
    events = sample.get("events")
    if isinstance(events, list) and len(events) == 0:
        return True, "events"
    return False, None


def _sample_unalignable(sample: Mapping[str, Any]) -> tuple[bool, str | None]:
    if sample.get("aligned") is False or sample.get("alignable") is False:
        return True, "alignment_flag"
    if sample.get("phase_match") is False or sample.get("phase_mismatch") is True:
        return True, "phase_mismatch"
    alignment = sample.get("alignment")
    if alignment is False:
        return True, "alignment_false"
    if isinstance(alignment, str) and _status_word(alignment) not in {
        "ok",
        "aligned",
        "same_phase",
        "match",
        "pass",
        "verified",
    }:
        return True, f"alignment_{alignment}"
    if isinstance(alignment, Mapping):
        if alignment.get("ok") is False or alignment.get("aligned") is False:
            return True, "alignment_failed"
        status = _status_word(alignment.get("status"))
        if status and status not in {
            "ok",
            "aligned",
            "same_phase",
            "match",
            "pass",
            "verified",
        }:
            return True, f"alignment_{status}"
    reason = _status_word(sample.get("reason"))
    if reason in {"unalignable", "alignment_failed", "phase_mismatch", "misaligned", "wrong_phase"}:
        return True, reason
    return False, None


def _route_counts_for_sample(sample: Mapping[str, Any]) -> dict[str, int]:
    counts = {key: 0 for key in _ROUTE_KEYS}
    for key in _ROUTE_KEYS:
        value = sample.get(key)
        if isinstance(value, bool):
            counts[key] += int(value)
        elif isinstance(value, (int, float)):
            counts[key] += int(value)
    if isinstance(sample.get("counts"), Mapping):
        for key in _ROUTE_KEYS:
            value = sample["counts"].get(key)
            if isinstance(value, (int, float)) and not isinstance(value, bool):
                counts[key] = max(counts[key], int(value))
    words = []
    for key in ("status", "state", "result", "route", "disposition"):
        if key in sample:
            words.append(_status_word(sample.get(key)))
    for word in words:
        if "uncovered" in word or "未覆盖" in word or "unsupported" in word:
            counts["uncovered"] += 1
            break
        if "fault" in word or "故障" in word:
            counts["fault"] += 1
            break
        if "fallback" in word or "reference" in word or "退回" in word:
            counts["fallback"] += 1
            break
        if "compiled" in word or "已编译" in word:
            counts["compiled"] += 1
            if "executed" in word:
                counts["executed"] += 1
            break
        if "executed" in word or "native" in word or "执行" in word:
            counts["executed"] += 1
            break
    return counts


def _evaluate_sample(sample: Mapping[str, Any], index: int) -> dict:
    sample_id = str(
        sample.get("sample_id")
        or sample.get("id")
        or sample.get("name")
        or f"sample_{index}"
    )
    operation = str(
        sample.get("operation")
        or sample.get("op")
        or sample.get("command")
        or "unspecified"
    )
    route_counts = _route_counts_for_sample(sample)
    zero_hit, zero_key = _sample_zero_hit(sample)
    unalignable, align_key = _sample_unalignable(sample)

    diff = sample.get("diff")
    if diff is None:
        diff = sample.get("comparison")
    diff_mapping = diff if isinstance(diff, Mapping) else None
    if diff_mapping is None:
        if any(key in sample for key in ("first_diff", "semantic_equal", "semantic_match")):
            diff_mapping = sample

    status = "UNVERIFIED"
    reason = "insufficient_evidence"
    detail = "no semantic diff evidence supplied"
    first_diff = None
    if diff_mapping is not None:
        explicit_status = _status_word(diff_mapping.get("status"))
        diff_ok = diff_mapping.get("ok")
        if diff_ok is False or explicit_status in {"fail", "failed", "mismatch"}:
            if diff_mapping.get("first_diff") is not None or explicit_status in {"fail", "failed", "mismatch"}:
                status = "FAIL"
                reason = str(diff_mapping.get("reason") or "semantic_mismatch")
                detail = "semantic diff reported a first divergence or failure"
                first_diff = diff_mapping.get("first_diff")
            else:
                status = "UNVERIFIED"
                reason = str(diff_mapping.get("reason") or "diff_failed_without_first_diff")
                detail = "diff failed without a structured first_diff"
        elif explicit_status == "unverified" or _status_word(diff_mapping.get("reason")) in {
            "zero_hits",
            "unalignable",
            "alignment_failed",
            "phase_mismatch",
        }:
            status = "UNVERIFIED"
            reason = str(diff_mapping.get("reason") or "unverified_diff")
            detail = str(diff_mapping.get("detail") or "diff evidence is unverified")
        elif diff_ok is True or explicit_status in {"pass", "match", "verified"}:
            compared = diff_mapping.get("compared_events")
            if compared is None and diff_mapping is not sample:
                compared = sample.get("compared_events")
            if compared is not None:
                try:
                    compared = int(compared)
                except (TypeError, ValueError):
                    compared = None
            if compared == 0:
                status = "UNVERIFIED"
                reason = "zero_hits"
                detail = "diff matched zero compared events"
            else:
                status = "PASS"
                reason = "aligned_match"
                detail = "aligned non-empty semantic trace matched"
        elif diff_mapping.get("semantic_equal") is True or diff_mapping.get("semantic_match") is True:
            status = "PASS"
            reason = "explicit_semantic_match"
            detail = "caller supplied explicit semantic match"
        elif diff_mapping.get("semantic_equal") is False or diff_mapping.get("semantic_match") is False:
            status = "FAIL"
            reason = "explicit_semantic_mismatch"
            detail = "caller supplied explicit semantic mismatch"
    elif isinstance(diff, bool):
        if diff:
            status = "PASS"
            reason = "explicit_semantic_match"
            detail = "caller supplied explicit semantic match"
        else:
            status = "FAIL"
            reason = "explicit_semantic_mismatch"
            detail = "caller supplied explicit semantic mismatch"
    elif sample.get("semantic_equal") is True or sample.get("semantic_match") is True:
        status = "PASS"
        reason = "explicit_semantic_match"
        detail = "caller supplied explicit semantic match"
    elif sample.get("fault") is True or _status_word(sample.get("status")) in {"fault", "failed"}:
        status = "FAIL"
        reason = "operation_fault"
        detail = "operation reported a fault"
    elif sample.get("counts_equal") is True or (
        "ref_count" in sample
        and "cand_count" in sample
        and sample.get("ref_count") == sample.get("cand_count")
    ):
        status = "UNVERIFIED"
        reason = "count_only"
        detail = "equal counts alone are not semantic equivalence"

    if zero_hit:
        status = "UNVERIFIED"
        reason = "zero_hits"
        detail = f"zero-hit sample ({zero_key}); cannot prove coverage or equivalence"
        first_diff = None
    elif unalignable:
        status = "UNVERIFIED"
        reason = "unalignable"
        detail = f"sample cannot be aligned ({align_key}); never report PASS"
        first_diff = None

    return {
        "sample_id": sample_id,
        "operation": operation,
        "status": status,
        "ok": status == "PASS",
        "passed": status == "PASS",
        "verified": status in ("PASS", "FAIL"),
        "reason": reason,
        "detail": detail,
        "first_diff": first_diff,
        "route_counts": route_counts,
    }


def evaluate_coverage(samples: Iterable[Mapping[str, Any]] | Mapping[str, Any]) -> dict:
    """Evaluate a sample matrix with a strict fail-closed coverage gate.

    Zero-hit samples and samples that cannot be aligned are always UNVERIFIED.
    Equal counts without semantic diff evidence are also UNVERIFIED.
    """
    if isinstance(samples, Mapping):
        if isinstance(samples.get("samples"), list):
            sample_list = list(samples["samples"])
        else:
            sample_list = [samples]
    else:
        sample_list = list(samples)

    results = [
        _evaluate_sample(sample if isinstance(sample, Mapping) else {}, index)
        for index, sample in enumerate(sample_list)
    ]
    summary = {"PASS": 0, "FAIL": 0, "UNVERIFIED": 0}
    totals = {key: 0 for key in _ROUTE_KEYS}
    by_operation: dict[str, dict[str, Any]] = {}
    for result in results:
        summary[result["status"]] += 1
        operation = result["operation"]
        op_entry = by_operation.setdefault(
            operation,
            {
                "samples": 0,
                "PASS": 0,
                "FAIL": 0,
                "UNVERIFIED": 0,
                **{key: 0 for key in _ROUTE_KEYS},
            },
        )
        op_entry["samples"] += 1
        op_entry[result["status"]] += 1
        for key in _ROUTE_KEYS:
            count = result["route_counts"][key]
            op_entry[key] += count
            totals[key] += count

    if not results:
        overall = "UNVERIFIED"
        reason = "no_samples"
    elif summary["FAIL"]:
        overall = "FAIL"
        reason = "semantic_or_operation_failure"
    elif summary["UNVERIFIED"]:
        overall = "UNVERIFIED"
        reason = "unverified_samples_present"
    else:
        overall = "PASS"
        reason = "all_samples_aligned_and_verified"

    return {
        "ok": overall == "PASS",
        "status": overall,
        "reason": reason,
        "sample_count": len(results),
        "summary": summary,
        "samples": results,
        "operations": by_operation,
        "by_operation": by_operation,
        "totals": totals,
    }


coverage_gate = evaluate_coverage
gate_coverage = evaluate_coverage


def _event_operation_name(event: Mapping[str, Any]) -> str:
    for key in ("operation", "op", "command_name", "command", "effect"):
        value = event.get(key)
        if isinstance(value, Mapping):
            value = value.get("name") or value.get("op") or value.get("kind")
        if isinstance(value, str) and value.strip():
            return value.strip()
    return str(event.get("entry") or event.get("type") or event.get("event") or "unknown")


def summarize_operations(trace_doc: Mapping[str, Any]) -> dict:
    """Count compiled/executed/fallback/fault/uncovered by operation type."""
    events = trace_doc.get("events", []) if isinstance(trace_doc, Mapping) else []
    if not isinstance(events, list):
        events = []
    by_operation: dict[str, dict[str, Any]] = {}
    totals = {key: 0 for key in _ROUTE_KEYS}
    for event in events:
        if not isinstance(event, Mapping):
            continue
        operation = _event_operation_name(event)
        entry = by_operation.setdefault(
            operation, {"events": 0, **{key: 0 for key in _ROUTE_KEYS}}
        )
        entry["events"] += 1
        classified = False
        for key in _ROUTE_KEYS:
            value = event.get(key)
            if isinstance(value, bool):
                count = int(value)
            elif isinstance(value, (int, float)) and not isinstance(value, bool):
                count = int(value)
            else:
                count = 0
            if count:
                entry[key] += count
                totals[key] += count
                classified = True
        if not classified:
            status = _status_word(event.get("status") or event.get("state") or event.get("route"))
            if "uncovered" in status or "未覆盖" in status or "unsupported" in status:
                key = "uncovered"
            elif "fault" in status or "故障" in status:
                key = "fault"
            elif "fallback" in status or "reference" in status or "退回" in status:
                key = "fallback"
            elif "compiled" in status or "已编译" in status:
                key = "compiled"
            else:
                key = "executed"
            entry[key] += 1
            totals[key] += 1
    return {
        "ok": len(events) > 0,
        "status": "VERIFIED" if events else "UNVERIFIED",
        "event_count": len(events),
        "totals": totals,
        "operations": by_operation,
        "by_operation": by_operation,
        "labels": {
            "compiled": "已编译",
            "executed": "执行",
            "fallback": "退回",
            "fault": "故障",
            "uncovered": "未覆盖",
        },
    }


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(
        description="Compare reference and candidate script traces and gate coverage."
    )
    ap.add_argument("--reference", required=True)
    ap.add_argument("--candidate", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument(
        "--strict-alignment",
        action="store_true",
        help="require explicit alignment metadata on both traces",
    )
    ap.add_argument(
        "--fault-matrix",
        action="store_true",
        help="also inject six fault classes into reference and report detection",
    )
    args = ap.parse_args(argv)
    ref_doc = json.loads(Path(args.reference).read_text(encoding="utf-8"))
    cand_doc = json.loads(Path(args.candidate).read_text(encoding="utf-8"))
    res = diff_traces(ref_doc, cand_doc, strict_alignment=args.strict_alignment)
    if args.fault_matrix:
        res["fault_matrix"] = verify_injected_faults(ref_doc)
    out = Path(args.out)
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(json.dumps(res, indent=2, sort_keys=True) + "\n", encoding="utf-8")
    return 0 if res["ok"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
