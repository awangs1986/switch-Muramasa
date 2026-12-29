"""T18 / T54 redacted JSONL trajectory analyzer (t18-ref-capture-v1).

The analyzer accepts a synthetic or redacted capture stream whose first record
is a ``header`` with ``schema == "t18-ref-capture-v1"``.  Supported records:

``header``, ``nss_load``, ``cfg_473280_*``, ``eval_438820_*``,
``text_milestone``, ``glyph_burst``, ``present_frame``, ``input_edge``,
``wait_edge`` and ``summary``.

It emits only whitelisted, desensitized fields and automatically summarizes:

* 0x473280 config parses whose identical content targets distinct logical
  objects (same-content/different-object binding), and
* the first-sentence chain eval_438820 -> glyph_burst -> wait_edge ->
  legal input_edge/advance (with optional text milestone/present frame).

Strict ablation: missing hits, missing legality evidence, malformed records,
unknown event kinds, dropped events and unalignable phase/order evidence are
reported as ``UNVERIFIED`` or ``FAIL`` -- never as a false ``VERIFIED``.
"""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import re
import sys
from typing import Any, Iterable, Mapping


SCHEMA = "t18-ref-capture-v1"
ANALYZER_POLICY = "t18-redacted-whitelist-v1"

_EXACT_TYPES = {
    "header",
    "nss_load",
    "text_milestone",
    "glyph_burst",
    "present_frame",
    "input_edge",
    "wait_edge",
    "summary",
}
_HEX_RE = re.compile(r"^[0-9a-fA-F]{8,128}$")
_TOKEN_RE = re.compile(r"^[A-Za-z0-9_.:+-]{1,96}$")
_ADDRESS_RE = re.compile(r"^0x[0-9a-fA-F]+$")

_SENSITIVE_KEYS = {
    "raw_text",
    "script_text",
    "source_text",
    "text",
    "body",
    "line",
    "lines",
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
    "payload",
}


def _canonical(value: Any) -> str:
    return json.dumps(value, ensure_ascii=False, sort_keys=True, separators=(",", ":"))


def _digest(value: Any, length: int = 16) -> str:
    if isinstance(value, str):
        payload = value
    elif isinstance(value, (bytes, bytearray)):
        return hashlib.sha256(bytes(value)).hexdigest()[:length]
    else:
        payload = _canonical(value)
    return hashlib.sha256(payload.encode("utf-8", "replace")).hexdigest()[:length]


def _safe_token(value: Any, prefix: str = "id") -> str | None:
    if value is None:
        return None
    if isinstance(value, bool):
        return str(value).lower()
    if isinstance(value, int):
        if abs(value) >= 0x100000:
            return f"{prefix}:addr-{_digest(value)}"
        return f"{prefix}:{value}"
    text = str(value).strip()
    if not text:
        return None
    if _ADDRESS_RE.match(text):
        return f"{prefix}:addr-{_digest(text)}"
    if _HEX_RE.match(text):
        return f"{prefix}:hash-{text.lower()[:16]}"
    if _TOKEN_RE.match(text) and len(text) <= 64:
        return f"{prefix}:{text}"
    return f"{prefix}:anon-{_digest(text)}"


def _safe_hash(value: Any) -> str | None:
    if value is None:
        return None
    if isinstance(value, str):
        if _HEX_RE.match(value):
            return f"h:{value.lower()[:24]}"
        if _TOKEN_RE.match(value) and len(value) <= 64:
            return f"h:{value}"
    if isinstance(value, int):
        return f"h:{_digest(value)}"
    return f"h:{_digest(value)}"


def _safe_int(value: Any) -> int | None:
    if isinstance(value, bool):
        return int(value)
    if isinstance(value, int):
        return value
    if isinstance(value, float) and value.is_integer():
        return int(value)
    if isinstance(value, str) and value.strip().lstrip("-").isdigit():
        return int(value.strip())
    return None


def _safe_bool(value: Any) -> bool | None:
    if isinstance(value, bool):
        return value
    if isinstance(value, (int, float)):
        return bool(value)
    if isinstance(value, str):
        lowered = value.strip().lower()
        if lowered in ("true", "yes", "1", "ok", "pass", "passed"):
            return True
        if lowered in ("false", "no", "0", "fail", "failed"):
            return False
    return None


def _get_any(mapping: Mapping[str, Any], keys: Iterable[str]) -> Any:
    for key in keys:
        if key in mapping and mapping[key] is not None:
            return mapping[key]
    return None


def _nested_lookup(mapping: Mapping[str, Any], keys: Iterable[str]) -> Any:
    value = _get_any(mapping, keys)
    if value is not None:
        return value
    for nested_key in ("input", "content", "payload", "nss", "binding", "target", "object", "file"):
        nested = mapping.get(nested_key)
        if isinstance(nested, Mapping):
            value = _get_any(nested, keys)
            if value is not None:
                return value
    return None


def _event_type(record: Mapping[str, Any]) -> str:
    raw = (
        record.get("type")
        or record.get("event")
        or record.get("kind")
        or record.get("record")
        or record.get("record_type")
    )
    if raw is None and record.get("schema") == SCHEMA:
        return "header"
    return str(raw or "unknown").strip()


def _type_category(event_type: str) -> str:
    lowered = event_type.lower()
    if lowered == "header":
        return "header"
    if lowered == "nss_load":
        return "nss_load"
    if lowered.startswith("cfg_473280_"):
        return "cfg_473280"
    if lowered.startswith("eval_438820_"):
        return "eval_438820"
    if lowered in _EXACT_TYPES:
        return lowered
    return "unknown"


def _safe_type_name(event_type: str) -> str:
    if event_type == "__malformed__":
        return event_type
    if _TOKEN_RE.match(event_type) and len(event_type) <= 64 and "/" not in event_type:
        return event_type
    return "type:" + _digest(event_type)[:12]


def _extract_digest(record: Mapping[str, Any]) -> Any:
    return _nested_lookup(
        record,
        (
            "input_digest",
            "content_digest",
            "content_hash",
            "input_hash",
            "input_sha256",
            "content_sha256",
            "payload_digest",
            "digest",
            "sha256",
            "fnv1a64",
            "fingerprint",
            "fingerprint_hash",
            "content_id",
        ),
    )


def _extract_bytes(record: Mapping[str, Any]) -> int | None:
    return _safe_int(
        _nested_lookup(
            record,
            (
                "input_bytes",
                "input_len",
                "byte_length",
                "content_bytes",
                "payload_bytes",
                "length",
                "size",
                "bytes",
            ),
        )
    )


def _extract_obj(record: Mapping[str, Any]) -> Any:
    value = _nested_lookup(
        record,
        (
            "logical_obj_id",
            "logical_object_id",
            "obj_id",
            "object_id",
            "obj",
            "target_obj_id",
            "target_object_id",
            "target_id",
            "target_obj",
            "target_object",
            "target",
            "object",
            "instance_id",
        ),
    )
    if isinstance(value, Mapping):
        value = _get_any(
            value,
            ("logical_obj_id", "logical_object_id", "id", "object_id", "obj_id", "instance_id"),
        )
    return value


def _extract_caller(record: Mapping[str, Any]) -> Any:
    value = _nested_lookup(
        record,
        (
            "caller_site",
            "caller",
            "caller_pc",
            "caller_addr",
            "return_site",
            "return_address",
            "ret_addr",
            "callsite",
            "site",
        ),
    )
    if isinstance(value, Mapping):
        value = _get_any(value, ("site", "pc", "return_site", "address", "caller_site"))
    return value


def _extract_seq(record: Mapping[str, Any], fallback: int) -> int:
    value = _safe_int(
        _get_any(
            record,
            (
                "seq",
                "event_seq",
                "access_seq",
                "ordinal",
                "monotonic_seq",
                "sequence",
            ),
        )
    )
    return value if value is not None else fallback


def _extract_logical_time(record: Mapping[str, Any]) -> int | None:
    return _safe_int(
        _get_any(
            record,
            (
                "logical_time",
                "logical_ticks",
                "tick",
                "ticks",
                "logical_frame",
                "frame_index",
                "time_ticks",
            ),
        )
    )


def _extract_origin(record: Mapping[str, Any]) -> dict | None:
    origin = record.get("origin")
    if not isinstance(origin, Mapping):
        origin = record.get("position") if isinstance(record.get("position"), Mapping) else None
    source: Mapping[str, Any]
    if isinstance(origin, Mapping):
        source = origin
    else:
        source = record
    result: dict[str, Any] = {}
    for key in (
        "script_id",
        "source_offset",
        "converted_offset",
        "statement_no",
        "line_no",
        "pc",
    ):
        value = source.get(key)
        num = _safe_int(value)
        if num is not None:
            result[key] = num
        elif key == "script_id" and value is not None:
            token = _safe_token(value, "script")
            if token:
                result[key] = token
    return result or None


def _redaction_audit(record: Mapping[str, Any]) -> int:
    count = 0
    for key in record:
        if str(key).lower() in _SENSITIVE_KEYS:
            count += 1
    return count


def _safe_event(record: Mapping[str, Any], line_no: int, index: int) -> dict:
    event_type = _event_type(record)
    summary: dict[str, Any] = {
        "line": line_no,
        "event_index": index,
        "type": event_type,
        "category": _type_category(event_type),
        "seq": _extract_seq(record, line_no),
    }
    origin = _extract_origin(record)
    if origin:
        summary["origin"] = origin
    logical_time = _extract_logical_time(record)
    if logical_time is not None:
        summary["logical_time"] = logical_time
    for key, safe_fn in (
        ("logical_obj_id", lambda v: _safe_token(v, "obj")),
        ("instance_id", lambda v: _safe_token(v, "inst")),
        ("caller_site", lambda v: _safe_token(v, "site")),
        ("phase", lambda v: _safe_token(v, "phase")),
        ("phase_id", lambda v: _safe_token(v, "phase")),
        ("operation", lambda v: _safe_token(v, "op")),
        ("op", lambda v: _safe_token(v, "op")),
        ("action", lambda v: _safe_token(v, "act")),
        ("edge", lambda v: _safe_token(v, "edge")),
        ("result", lambda v: _safe_token(v, "res")),
    ):
        value = record.get(key)
        if value is not None and not isinstance(value, (dict, list)):
            safe = safe_fn(value)
            if safe is not None:
                summary[key] = safe
    for key in (
        "visible_chars",
        "visible_count",
        "glyph_count",
        "glyphs",
        "count",
        "wait_ticks",
        "wait_frames",
        "remaining_ticks",
        "frame_index",
        "logical_frame",
        "effect_order",
        "dropped_events",
    ):
        value = _safe_int(record.get(key))
        if value is not None:
            summary[key] = value
    for key in (
        "glyph_hash",
        "frame_hash",
        "shape_digest",
        "visible_hash",
        "pixel_hash",
        "frame_digest",
        "glyph_digest",
        "output_digest",
        "visible_digest",
        "input_digest",
        "content_digest",
        "digest",
    ):
        if key in record and not isinstance(record[key], (dict, list)):
            summary[key] = _safe_hash(record[key])
    for key in (
        "waiting",
        "legal",
        "legal_advance",
        "advance_allowed",
        "advance",
        "consumed",
        "accepted",
        "aligned",
        "alignable",
        "phase_match",
        "truncated",
        "incomplete",
    ):
        value = _safe_bool(record.get(key))
        if value is not None:
            summary[key] = value
    return summary


def _correlation_key(record: Mapping[str, Any]) -> Any:
    return _get_any(
        record,
        (
            "call_id",
            "binding_id",
            "request_id",
            "call_seq",
            "event_id",
            "span_id",
            "eval_id",
        ),
    )


def _merge_cfg_records(
    cfg_events: list[tuple[int, int, Mapping[str, Any]]]
) -> list[dict]:
    grouped: dict[str, dict] = {}
    passthrough: list[dict] = []
    for line_no, index, record in cfg_events:
        key = _correlation_key(record)
        base = {
            "line": line_no,
            "event_index": index,
            "event_type": _event_type(record),
            "digest": _extract_digest(record),
            "bytes": _extract_bytes(record),
            "obj": _extract_obj(record),
            "caller": _extract_caller(record),
            "origin": _extract_origin(record),
            "seq": _extract_seq(record, line_no),
        }
        if key is None:
            passthrough.append(base)
            continue
        group_key = str(key)
        if group_key not in grouped:
            grouped[group_key] = base
            continue
        target = grouped[group_key]
        for field in ("digest", "bytes", "obj", "caller", "origin"):
            if target.get(field) is None and base.get(field) is not None:
                target[field] = base[field]
        target["line"] = min(target["line"], base["line"])
        target["event_index"] = min(target["event_index"], base["event_index"])
        target["event_type"] = target["event_type"] + "+" + base["event_type"]
    return passthrough + list(grouped.values())


def _summarize_cfg(
    cfg_events: list[tuple[int, int, Mapping[str, Any]]]
) -> dict:
    merged = _merge_cfg_records(cfg_events)
    missing_identity = 0
    missing_content = 0
    groups: dict[tuple, list[dict]] = {}
    for item in merged:
        digest = item.get("digest")
        obj = item.get("obj")
        if digest is None:
            missing_content += 1
        if obj is None:
            missing_identity += 1
        if digest is None:
            continue
        content_key = (
            _canonical(digest) if not isinstance(digest, (str, int, float)) else str(digest),
            item.get("bytes"),
        )
        groups.setdefault(content_key, []).append(item)

    different_object: list[dict] = []
    same_object: list[dict] = []
    for items in groups.values():
        if len(items) < 2:
            continue
        objects: dict[str, Any] = {}
        callers: dict[str, Any] = {}
        obj_display: dict[str, str] = {}
        caller_display: dict[str, str] = {}
        for item in items:
            if item.get("obj") is not None:
                token = _safe_token(item["obj"], "obj")
                if token:
                    objects[token] = item["obj"]
                    obj_display[token] = token
            if item.get("caller") is not None:
                token = _safe_token(item["caller"], "site")
                if token:
                    callers[token] = item["caller"]
                    caller_display[token] = token
        content_id = "sha256:" + _digest(items[0].get("digest"))
        record_summary = {
            "content_id": content_id,
            "input_bytes": items[0].get("bytes"),
            "event_count": len(items),
            "first_line": min(item["line"] for item in items),
            "first_event_index": min(item["event_index"] for item in items),
            "seqs": sorted({item.get("seq") for item in items}),
            "logical_obj_ids": sorted(objects),
            "distinct_object_count": len(objects),
            "caller_sites": sorted(callers),
            "distinct_caller_count": len(callers),
        }
        if len(objects) >= 2:
            record_summary["binding_relation"] = "same_content_different_object"
            different_object.append(record_summary)
        elif len(objects) == 1:
            record_summary["binding_relation"] = "same_content_same_object"
            same_object.append(record_summary)

    different_object.sort(key=lambda item: (item["first_line"], item["content_id"]))
    same_object.sort(key=lambda item: (item["first_line"], item["content_id"]))
    if not cfg_events:
        status = "UNVERIFIED"
        reason = "zero_cfg_473280_events"
    elif missing_content or missing_identity:
        status = "UNVERIFIED"
        reason = (
            "cfg_identity_incomplete:"
            f"missing_content={missing_content},missing_object={missing_identity}"
        )
    else:
        status = "VERIFIED"
        reason = "all_cfg_events_have_content_and_object_identity"
    return {
        "status": status,
        "reason": reason,
        "event_count": len(cfg_events),
        "call_count": len(merged),
        "content_group_count": len(groups),
        "same_content_different_object": different_object,
        "same_content_same_object": same_object,
        "distinct_object_binding_detected": bool(different_object),
        "missing_content_identity": missing_content,
        "missing_object_identity": missing_identity,
    }


def _extract_glyph_count(record: Mapping[str, Any]) -> int | None:
    return _safe_int(
        _get_any(
            record,
            (
                "glyph_count",
                "glyphs",
                "visible_chars",
                "visible_count",
                "char_count",
                "count",
            ),
        )
    )


def _wait_edge_is_start(record: Mapping[str, Any]) -> tuple[bool, str]:
    for key in ("edge", "direction", "action", "phase", "kind"):
        value = record.get(key)
        if value is None:
            continue
        word = str(value).strip().lower()
        if word in ("exit", "end", "leave", "resume", "consumed", "input", "advance"):
            return False, f"{key}={word}"
        if word in ("enter", "begin", "start", "wait_start", "blocked", "hold"):
            return True, f"{key}={word}"
    entered = _safe_bool(_get_any(record, ("waiting", "entered", "started", "blocked")))
    if entered is not None:
        return entered, "waiting_flag"
    return True, "wait_edge"


def _advance_legality(record: Mapping[str, Any]) -> tuple[str, str]:
    for key in (
        "legal",
        "legal_advance",
        "advance_allowed",
        "is_legal",
        "valid",
        "consumed",
        "accepted",
        "advance",
    ):
        if key in record:
            value = _safe_bool(record[key])
            if value is True:
                return "legal", f"{key}=true"
            if value is False:
                return "illegal", f"{key}=false"
    for key in ("preconsumed", "premature", "forced", "bypass", "rejected"):
        if _safe_bool(record.get(key)) is True:
            return "illegal", f"{key}=true"
    for key in ("result", "action", "edge", "kind", "status"):
        value = record.get(key)
        if value is None:
            continue
        word = str(value).strip().lower()
        if word in ("legal", "legal_advance", "advance", "advanced", "next", "resume", "consumed", "accepted"):
            return "legal", f"{key}={word}"
        if word in ("illegal", "premature", "rejected", "blocked", "ignored", "preconsumed"):
            return "illegal", f"{key}={word}"
    return "unknown", "no explicit legality field"


def _chain_alignment_check(
    chain: list[tuple[int, int, Mapping[str, Any]]],
    header: Mapping[str, Any],
) -> tuple[bool, str | None]:
    if header and header.get("aligned") is False:
        return False, "header_aligned_false"
    if header and header.get("alignable") is False:
        return False, "header_alignable_false"
    if header and header.get("phase_match") is False:
        return False, "header_phase_match_false"
    seqs: list[int] = []
    times: list[int] = []
    for _, _, record in chain:
        if _safe_bool(record.get("aligned")) is False:
            return False, "event_aligned_false"
        if _safe_bool(record.get("phase_match")) is False:
            return False, "event_phase_match_false"
        seq = _get_any(record, ("seq", "event_seq", "access_seq", "ordinal", "sequence"))
        if seq is not None:
            parsed = _safe_int(seq)
            if parsed is not None:
                seqs.append(parsed)
        logical_time = _extract_logical_time(record)
        if logical_time is not None:
            times.append(logical_time)
    for prev, cur in zip(seqs, seqs[1:]):
        if cur <= prev:
            return False, f"non_monotonic_seq:{prev}->{cur}"
    for prev, cur in zip(times, times[1:]):
        if cur < prev:
            return False, f"non_monotonic_logical_time:{prev}->{cur}"
    return True, None


def _summarize_chain(
    indexed_events: list[tuple[int, int, Mapping[str, Any], str]],
    header: Mapping[str, Any],
) -> dict:
    def by_category(category: str) -> list[tuple[int, int, Mapping[str, Any]]]:
        return [
            (line_no, index, record)
            for line_no, index, record, cat in indexed_events
            if cat == category
        ]

    eval_events = by_category("eval_438820")
    glyph_events = by_category("glyph_burst")
    text_events = by_category("text_milestone")
    frame_events = by_category("present_frame")
    wait_events = by_category("wait_edge")
    input_events = by_category("input_edge")

    missing: list[str] = []
    links: list[dict] = []
    if not eval_events:
        missing.append("eval_438820")
    if not glyph_events:
        missing.append("glyph_burst")
    if not wait_events:
        missing.append("wait_edge")
    if not input_events:
        missing.append("input_edge")

    eval_item = eval_events[0] if eval_events else None
    glyph_item = None
    if eval_item is not None:
        for item in glyph_events:
            if item[0] > eval_item[0]:
                glyph_item = item
                break
    elif glyph_events:
        glyph_item = glyph_events[0]

    if glyph_item is not None and eval_item is not None:
        links.append(
            {
                "from": "eval_438820",
                "to": "glyph_burst",
                "status": "ok",
                "from_line": eval_item[0],
                "to_line": glyph_item[0],
            }
        )
    elif glyph_item is None:
        links.append(
            {
                "from": "eval_438820",
                "to": "glyph_burst",
                "status": "missing" if not glyph_events else "out_of_order",
            }
        )

    wait_item = None
    if glyph_item is not None:
        for item in wait_events:
            if item[0] <= glyph_item[0]:
                continue
            is_start, _ = _wait_edge_is_start(item[2])
            if is_start:
                wait_item = item
                break
    elif eval_item is not None:
        for item in wait_events:
            if item[0] > eval_item[0]:
                is_start, _ = _wait_edge_is_start(item[2])
                if is_start:
                    wait_item = item
                    break

    if wait_item is not None and glyph_item is not None:
        links.append(
            {
                "from": "glyph_burst",
                "to": "wait_edge",
                "status": "ok",
                "from_line": glyph_item[0],
                "to_line": wait_item[0],
            }
        )
    elif wait_item is None:
        links.append(
            {
                "from": "glyph_burst",
                "to": "wait_edge",
                "status": "missing" if not wait_events else "no_wait_start_after_glyph",
            }
        )

    premature_inputs = []
    if wait_item is not None:
        premature_inputs = [item for item in input_events if item[0] <= wait_item[0]]
    input_item = None
    input_state = "missing"
    input_reason = "no input_edge after wait"
    if wait_item is not None:
        for item in input_events:
            if item[0] <= wait_item[0]:
                continue
            input_item = item
            input_state, input_reason = _advance_legality(item[2])
            break
        if input_item is not None:
            links.append(
                {
                    "from": "wait_edge",
                    "to": "input_edge",
                    "status": (
                        "ok"
                        if input_state == "legal"
                        else ("illegal" if input_state == "illegal" else "unverified")
                    ),
                    "from_line": wait_item[0],
                    "to_line": input_item[0],
                    "legal_advance": input_state,
                    "detail": input_reason,
                }
            )
        else:
            links.append(
                {
                    "from": "wait_edge",
                    "to": "input_edge",
                    "status": "out_of_order" if input_events else "missing",
                }
            )
    elif input_events:
        links.append(
            {
                "from": "wait_edge",
                "to": "input_edge",
                "status": "out_of_order",
            }
        )

    text_item = None
    if eval_item is not None:
        for item in text_events:
            if item[0] > eval_item[0]:
                text_item = item
                break
    frame_item = None
    if glyph_item is not None:
        for item in frame_events:
            if item[0] > glyph_item[0]:
                frame_item = item
                break

    visible_text_chars = None
    if text_item is not None:
        visible_text_chars = _safe_int(
            _get_any(
                text_item[2],
                ("visible_chars", "visible_count", "char_count", "chars", "count"),
            )
        )
    glyph_count = _extract_glyph_count(glyph_item[2]) if glyph_item else None

    chain_records = [
        item
        for item in (eval_item, glyph_item, wait_item, input_item)
        if item is not None
    ]
    alignment_ok, alignment_reason = _chain_alignment_check(chain_records, header)

    status = "VERIFIED"
    reason = "eval_438820->glyph->wait->legal_advance"
    ok = True
    if not alignment_ok:
        status = "UNVERIFIED"
        reason = alignment_reason or "chain_unalignable"
        ok = False
    elif missing:
        status = "UNVERIFIED"
        reason = "zero_or_missing_hits:" + ",".join(missing)
        ok = False
    elif glyph_count == 0:
        status = "UNVERIFIED"
        reason = "zero_glyph_hit"
        ok = False
    elif text_item is not None and visible_text_chars == 0:
        status = "UNVERIFIED"
        reason = "zero_visible_text_hit"
        ok = False
    elif premature_inputs:
        status = "FAIL"
        reason = "premature_input_before_wait"
        ok = False
    elif input_item is None:
        status = "UNVERIFIED"
        reason = "missing_wait_to_input_chain"
        ok = False
    elif input_state == "illegal":
        status = "FAIL"
        reason = "illegal_or_premature_advance:" + input_reason
        ok = False
    elif input_state != "legal":
        status = "UNVERIFIED"
        reason = "advance_legality_unverified:" + input_reason
        ok = False
    elif wait_item is None:
        status = "UNVERIFIED"
        reason = "missing_wait_start"
        ok = False
    elif glyph_item is None or eval_item is None:
        status = "UNVERIFIED"
        reason = "missing_eval_or_glyph"
        ok = False

    def safe_item(item: tuple[int, int, Mapping[str, Any]] | None) -> dict | None:
        if item is None:
            return None
        return _safe_event(item[2], item[0], item[1])

    return {
        "ok": ok,
        "status": status,
        "reason": reason,
        "links": links,
        "missing": missing,
        "eval_438820": safe_item(eval_item),
        "glyph_burst": safe_item(glyph_item),
        "text_milestone": safe_item(text_item),
        "present_frame": safe_item(frame_item),
        "wait_edge": safe_item(wait_item),
        "input_edge": safe_item(input_item),
        "premature_inputs": [safe_item(item) for item in premature_inputs],
        "advance": {
            "legality": input_state,
            "detail": input_reason,
            "legal": input_state == "legal",
        },
        "visible_glyphs": glyph_count,
        "visible_text_chars": visible_text_chars,
        "alignment": {
            "ok": alignment_ok,
            "reason": alignment_reason,
        },
        "counts": {
            "eval_438820": len(eval_events),
            "glyph_burst": len(glyph_events),
            "text_milestone": len(text_events),
            "present_frame": len(frame_events),
            "wait_edge": len(wait_events),
            "input_edge": len(input_events),
        },
    }


def _summarize_nss(indexed_events: list[tuple[int, int, Mapping[str, Any], str]]) -> dict:
    items: list[dict] = []
    missing_identity = 0
    for line_no, index, record, category in indexed_events:
        if category != "nss_load":
            continue
        digest = _extract_digest(record)
        size = _extract_bytes(record)
        source = _get_any(
            record,
            ("source", "archive", "file_name", "filename", "name", "path", "mount"),
        )
        obj = _extract_obj(record)
        if digest is None and size is None and source is None and obj is None:
            missing_identity += 1
        entry: dict[str, Any] = {
            "line": line_no,
            "event_index": index,
            "seq": _extract_seq(record, line_no),
        }
        if digest is not None:
            entry["content_id"] = "sha256:" + _digest(digest)
        if size is not None:
            entry["input_bytes"] = size
        if source is not None:
            entry["source_id"] = "nss:" + _digest(source)
        if obj is not None:
            entry["logical_obj_id"] = _safe_token(obj, "obj")
        caller = _extract_caller(record)
        if caller is not None:
            entry["caller_site"] = _safe_token(caller, "site")
        if _safe_bool(record.get("aligned")) is not None:
            entry["aligned"] = _safe_bool(record.get("aligned"))
        items.append(entry)
    if not items:
        status = "UNVERIFIED"
        reason = "zero_nss_load_events"
    elif missing_identity:
        status = "UNVERIFIED"
        reason = f"nss_missing_identity={missing_identity}"
    else:
        status = "VERIFIED"
        reason = "nss_load_events_summarized"
    return {
        "status": status,
        "reason": reason,
        "count": len(items),
        "items": items,
    }


def _summarize_declared_summary(
    indexed_events: list[tuple[int, int, Mapping[str, Any], str]]
) -> dict:
    decls: list[dict] = []
    dropped = 0
    for line_no, index, record, category in indexed_events:
        if category != "summary":
            continue
        safe: dict[str, Any] = {"line": line_no, "event_index": index}
        for key in (
            "dropped_events",
            "event_count",
            "events",
            "cfg_473280",
            "eval_438820",
            "nss_load",
            "text_milestone",
            "glyph_burst",
            "present_frame",
            "input_edges",
            "wait_edges",
            "audio_events",
            "audio_counts",
            "frames",
            "screenshots",
            "submissions",
            "logical_frame",
        ):
            value = record.get(key)
            if isinstance(value, bool):
                safe[key] = value
            elif isinstance(value, (int, float)):
                safe[key] = int(value)
                if key == "dropped_events" and int(value) > 0:
                    dropped += int(value)
            elif isinstance(value, Mapping):
                nested = {}
                for nk, nv in value.items():
                    if isinstance(nv, (int, float)) and not isinstance(nv, bool):
                        nested[str(nk)[:48]] = int(nv)
                if nested:
                    safe[key] = nested
            elif isinstance(value, str):
                token = _safe_token(value, "val")
                if token:
                    safe[key] = token
        token = _safe_token(record.get("status"), "status")
        if token:
            safe["status"] = token
        decls.append(safe)
    return {"count": len(decls), "dropped_events": dropped, "items": decls}


def analyze_records(records: Iterable[tuple[int, Mapping[str, Any]] | Mapping[str, Any]]) -> dict:
    """Analyze parsed records with source line numbers or plain mappings."""
    parsed: list[tuple[int, Mapping[str, Any]]] = []
    for idx, item in enumerate(records, 1):
        if isinstance(item, tuple) and len(item) == 2 and isinstance(item[1], Mapping):
            parsed.append((int(item[0]), item[1]))
        elif isinstance(item, Mapping):
            parsed.append((idx, item))
        else:
            parsed.append((idx, {"type": "__malformed__"}))

    header: Mapping[str, Any] | None = None
    indexed_events: list[tuple[int, int, Mapping[str, Any], str]] = []
    counts_by_type: dict[str, int] = {}
    category_counts: dict[str, int] = {
        "header": 0,
        "nss_load": 0,
        "cfg_473280": 0,
        "eval_438820": 0,
        "text_milestone": 0,
        "glyph_burst": 0,
        "present_frame": 0,
        "input_edge": 0,
        "wait_edge": 0,
        "summary": 0,
        "unknown": 0,
    }
    unknown_types: set[str] = set()
    issues: list[str] = []
    dropped_declared = 0
    redacted_field_count = 0

    for index, (line_no, record) in enumerate(parsed):
        redacted_field_count += _redaction_audit(record)
        event_type = _event_type(record)
        category = _type_category(event_type)
        if event_type == "__malformed__":
            category = "unknown"
            unknown_types.add("__malformed__")
        display_type = event_type if category != "unknown" else _safe_type_name(event_type)
        counts_by_type[display_type] = counts_by_type.get(display_type, 0) + 1
        category_counts[category] = category_counts.get(category, 0) + 1
        if category == "header" and header is None:
            header = record
            continue
        if category == "unknown":
            unknown_types.add(event_type)
        dropped_value = _safe_int(record.get("dropped_events"))
        if dropped_value and dropped_value > 0:
            dropped_declared += dropped_value
        indexed_events.append((line_no, index, record, category))

    schema = header.get("schema") if header is not None else None
    schema_display = schema
    if schema is not None and schema != SCHEMA:
        schema_display = _safe_token(schema, "schema") or "invalid_schema"
    header_ok = header is not None and schema == SCHEMA
    if header is None:
        issues.append("missing_header")
    elif schema != SCHEMA:
        issues.append(f"schema_mismatch:{schema_display}")
    if header is not None:
        if _safe_bool(header.get("complete")) is False or _safe_bool(header.get("incomplete")) is True:
            issues.append("header_marks_capture_incomplete")
        if _safe_bool(header.get("truncated")) is True:
            issues.append("header_marks_capture_truncated")
        if _safe_bool(header.get("aligned")) is False:
            issues.append("header_aligned_false")
        if _safe_bool(header.get("alignable")) is False:
            issues.append("header_alignable_false")
        dropped_header = _safe_int(header.get("dropped_events"))
        if dropped_header and dropped_header > 0:
            dropped_declared += dropped_header
    if dropped_declared:
        issues.append(f"dropped_events={dropped_declared}")
    safe_unknown_types = sorted({_safe_type_name(name) for name in unknown_types})
    if safe_unknown_types:
        issues.append("unknown_event_types=" + ",".join(safe_unknown_types))

    cfg_events = [
        (line_no, index, record)
        for line_no, index, record, category in indexed_events
        if category == "cfg_473280"
    ]
    cfg_summary = _summarize_cfg(cfg_events)
    chain_summary = _summarize_chain(indexed_events, header or {})
    nss_summary = _summarize_nss(indexed_events)
    declared_summary = _summarize_declared_summary(indexed_events)
    if declared_summary["dropped_events"]:
        issues.append(f"summary_dropped_events={declared_summary['dropped_events']}")

    if issues or not header_ok:
        overall = "UNVERIFIED"
        reason = ";".join(issues) if issues else "invalid_header"
    elif chain_summary["status"] == "FAIL":
        overall = "FAIL"
        reason = chain_summary["reason"]
    elif chain_summary["status"] != "VERIFIED":
        overall = "UNVERIFIED"
        reason = "first_sentence_chain:" + chain_summary["reason"]
    elif cfg_summary["status"] != "VERIFIED":
        overall = "UNVERIFIED"
        reason = "cfg_473280_binding:" + cfg_summary["reason"]
    else:
        overall = "VERIFIED"
        reason = "capture_summary_verified"

    return {
        "schema": SCHEMA,
        "status": overall,
        "ok": overall == "VERIFIED",
        "reason": reason,
        "coverage": {
            "header_present": header is not None,
            "header_ok": header_ok,
            "schema_seen": schema_display,
            "event_count": len(indexed_events),
            "total_records": len(parsed),
            "counts_by_type": dict(sorted(counts_by_type.items())),
            "categories": category_counts,
            "unknown_types": safe_unknown_types,
            "dropped_events_declared": dropped_declared,
            "issues": issues,
            "supported_events_only": not safe_unknown_types,
        },
        "nss_load": nss_summary,
        "cfg_473280": cfg_summary,
        "cfg_473280_bindings": cfg_summary,
        "first_sentence_chain": chain_summary,
        "declared_summary": declared_summary,
        "redaction": {
            "policy": ANALYZER_POLICY,
            "raw_text_included": False,
            "absolute_address_tokens_masked": True,
            "sensitive_field_occurrences_dropped": redacted_field_count,
            "output_whitelist_only": True,
        },
    }


def analyze_jsonl_text(text: str) -> dict:
    """Parse JSONL text (fail-closed on malformed lines) and analyze it."""
    records: list[tuple[int, Mapping[str, Any]]] = []
    malformed_lines: list[int] = []
    for line_no, line in enumerate(text.splitlines(), 1):
        if not line.strip():
            continue
        try:
            value = json.loads(line)
        except (json.JSONDecodeError, ValueError):
            malformed_lines.append(line_no)
            continue
        if not isinstance(value, dict):
            malformed_lines.append(line_no)
            continue
        records.append((line_no, value))
    report = analyze_records(records)
    if malformed_lines:
        report["coverage"]["malformed_lines"] = malformed_lines
        report["coverage"]["issues"] = list(report["coverage"]["issues"]) + [
            "malformed_jsonl_lines=" + ",".join(str(n) for n in malformed_lines)
        ]
        report["status"] = "UNVERIFIED"
        report["ok"] = False
        report["reason"] = "malformed_jsonl"
    return report


def analyze_jsonl_file(path: str | Path) -> dict:
    return analyze_jsonl_text(Path(path).read_text(encoding="utf-8"))


# Convenient aliases.
analyze_capture = analyze_records


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(
        description="Analyze a t18-ref-capture-v1 JSONL capture without leaking raw text."
    )
    ap.add_argument("input", nargs="?", help="input JSONL path")
    ap.add_argument("-i", "--input", dest="input_opt", help="input JSONL path")
    ap.add_argument("-o", "--out", help="write redacted JSON summary to this path")
    ap.add_argument(
        "--allow-unverified",
        action="store_true",
        help="return exit 0 even when the capture is UNVERIFIED/FAIL",
    )
    args = ap.parse_args(argv)
    input_path = args.input_opt or args.input
    if not input_path:
        ap.error("input JSONL path is required")
    try:
        report = analyze_jsonl_file(input_path)
    except OSError as exc:
        print(f"analyze_t18_ref_capture: {exc}", file=sys.stderr)
        return 2
    rendered = json.dumps(report, indent=2, sort_keys=True, ensure_ascii=False) + "\n"
    if args.out:
        out_path = Path(args.out)
        out_path.parent.mkdir(parents=True, exist_ok=True)
        out_path.write_text(rendered, encoding="utf-8")
    else:
        sys.stdout.write(rendered)
    if args.allow_unverified:
        return 0
    return 0 if report["ok"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
