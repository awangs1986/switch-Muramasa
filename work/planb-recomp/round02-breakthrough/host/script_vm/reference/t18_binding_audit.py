"""T18 binding audit: compare a t18-ref-capture-v1 trace with a candidate report.

The auditor checks that a candidate takeover report (either a plain
``T39_REAL_REPORT`` key/value line or an extended JSON snapshot) agrees with
the real/desensitized capture stream on:

* source byte offsets and converted (rewritten) byte offsets,
* logical object IDs and object generations,
* caller sites (e.g. ``0x004729ac`` / ``0x0047051a``),
* content identity, input length, and call pairing.

It also contains explicit hardcoding / false-positive hunters for the known
bad implementations from the T39 bridge:

* ``FIXED_LENGTH_GATE`` (e.g. a hardcoded ``162096`` length gate),
* ``PRESET_VISIBLE_ONE`` (hardcoded ``visible=1``),
* ``THREE_GLYPH_GUESS`` (guessing a sentence from three glyphs / text10/text20),
* ``FIXED_THREAD_ID`` (assuming a fixed story worker thread),
* ``SOURCE_ID_FROM_PACK_HEADER`` (copying ``source_id`` from a pack header
  instead of computing it from the live source buffer),
* ``FABRICATED_SOURCE_POSITION`` (invented source/converted offsets),
* ``SAME_CONTENT_WRONG_OBJECT`` (collapsing identical content bound to
  distinct logical objects onto one object).

All output is whitelisted and redacted: raw script text, paths, pixels and
other sensitive fields are never copied into the report.  The real capture at
``D:/muramasa-t35/l18/t18-ref-001/ref_trace_story2.jsonl`` can be audited
read-only with the CLI (or ``audit_real_trace_file``); the tool never writes
the input capture anywhere.
"""
from __future__ import annotations

import argparse
from collections import Counter, defaultdict
import hashlib
import json
from pathlib import Path
import re
import sys
from typing import Any, Iterable, Mapping


TRACE_SCHEMA = "t18-ref-capture-v1"
AUDIT_SCHEMA = "t18-binding-audit-v1"
REDACTION_POLICY = "t18-binding-audit-redacted-v1"
T39_REPORT_MARKER = "T39_REAL_REPORT"
REAL_TRACE_STORY2 = "D:/muramasa-t35/l18/t18-ref-001/ref_trace_story2.jsonl"

# Failure codes (kept as constants so tests/callers can reference them).
FIXED_LENGTH_GATE = "FIXED_LENGTH_GATE"
PRESET_VISIBLE_ONE = "PRESET_VISIBLE_ONE"
THREE_GLYPH_GUESS = "THREE_GLYPH_GUESS"
FIXED_THREAD_ID = "FIXED_THREAD_ID"
SOURCE_ID_FROM_PACK_HEADER = "SOURCE_ID_FROM_PACK_HEADER"
FABRICATED_SOURCE_POSITION = "FABRICATED_SOURCE_POSITION"
SAME_CONTENT_WRONG_OBJECT = "SAME_CONTENT_WRONG_OBJECT"

UNSUPPORTED_REPORT_FORMAT = "UNSUPPORTED_REPORT_FORMAT"
MALFORMED_BINDING = "MALFORMED_BINDING"
FABRICATED_BINDING = "FABRICATED_BINDING"
DUPLICATE_BINDING = "DUPLICATE_BINDING"
CALLER_SITE_MISMATCH = "CALLER_SITE_MISMATCH"
OBJECT_ID_MISMATCH = "OBJECT_ID_MISMATCH"
OBJECT_ID_MISSING = "OBJECT_ID_MISSING"
GENERATION_MISMATCH = "GENERATION_MISMATCH"
GENERATION_MISSING = "GENERATION_MISSING"
GENERATION_UNVERIFIED = "GENERATION_UNVERIFIED"
SOURCE_OFFSET_MISMATCH = "SOURCE_OFFSET_MISMATCH"
CONVERTED_OFFSET_MISMATCH = "CONVERTED_OFFSET_MISMATCH"
OFFSET_UNVERIFIED = "OFFSET_UNVERIFIED"
CONVERTED_OFFSET_UNVERIFIED = "CONVERTED_OFFSET_UNVERIFIED"
LENGTH_MISMATCH = "LENGTH_MISMATCH"
CONTENT_DIGEST_MISMATCH = "CONTENT_DIGEST_MISMATCH"
SOURCE_ID_MISMATCH = "SOURCE_ID_MISMATCH"
SOURCE_ID_UNVERIFIED = "SOURCE_ID_UNVERIFIED"
COUNTER_MISMATCH = "COUNTER_MISMATCH"
TRACE_BINDING_NOT_COVERED = "TRACE_BINDING_NOT_COVERED"
ZERO_BINDINGS = "ZERO_BINDINGS"

TRACE_MISSING_HEADER = "TRACE_MISSING_HEADER"
TRACE_SCHEMA_MISMATCH = "TRACE_SCHEMA_MISMATCH"
TRACE_HEADER_INCOMPLETE = "TRACE_HEADER_INCOMPLETE"
TRACE_UNALIGNABLE = "TRACE_UNALIGNABLE"
TRACE_MALFORMED_JSONL = "TRACE_MALFORMED_JSONL"
TRACE_DROPPED_EVENTS = "TRACE_DROPPED_EVENTS"
TRACE_UNKNOWN_EVENT_TYPES = "TRACE_UNKNOWN_EVENT_TYPES"
TRACE_UNPAIRED_CFG_EVENT = "TRACE_UNPAIRED_CFG_EVENT"
TRACE_CFG_CORRELATION_MISMATCH = "TRACE_CFG_CORRELATION_MISMATCH"
TRACE_CFG_IDENTITY_INCOMPLETE = "TRACE_CFG_IDENTITY_INCOMPLETE"
TRACE_ZERO_CFG_EVENTS = "TRACE_ZERO_CFG_EVENTS"
TRACE_NON_MONOTONIC_SEQ = "TRACE_NON_MONOTONIC_SEQ"

_HEX_RE = re.compile(r"^[0-9a-fA-F]{8,128}$")
_TOKEN_RE = re.compile(r"^[A-Za-z0-9_.:+-]{1,96}$")
_HEX_ADDR_RE = re.compile(r"^0x[0-9a-fA-F]+$")
_INT_RE = re.compile(r"^-?\d+$")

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
    "source_excerpt",
}

_EXACT_EVENT_TYPES = {
    "header",
    "nss_load",
    "text_milestone",
    "glyph_burst",
    "present_frame",
    "input_edge",
    "wait_edge",
    "summary",
}

_OBJECT_ID_KEYS = (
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
)
_GENERATION_KEYS = (
    "generation",
    "gen",
    "obj_generation",
    "object_generation",
    "instance_generation",
    "generation_id",
    "bind_generation",
)
_CALLER_KEYS = (
    "caller_site",
    "caller",
    "caller_pc",
    "caller_addr",
    "call_site",
    "callsite",
    "ret_va",
    "return_site",
    "return_address",
    "site",
)
_CONTENT_DIGEST_KEYS = (
    "input_sha256",
    "input_digest",
    "content_id",
    "content_digest",
    "content_hash",
    "content_sha256",
    "source_sha256",
    "source_digest",
    "source_hash",
    "payload_digest",
    "payload_sha256",
    "digest",
    "sha256",
    "fingerprint",
)
_INPUT_BYTES_KEYS = (
    "input_bytes",
    "input_len",
    "byte_length",
    "content_bytes",
    "payload_bytes",
    "length",
    "len",
    "size",
    "bytes",
)
_CALL_REF_KEYS = (
    "call",
    "call_no",
    "call_id",
    "call_seq",
    "trace_call",
    "call_index",
    "binding_id",
)
_TID_KEYS = (
    "tid",
    "thread_id",
    "owner_thread",
    "worker_thread",
    "target_tid",
    "thread",
)

_SOURCE_OFFSET_KEYS = (
    "source_offset",
    "source_off",
    "src_offset",
    "raw_offset",
    "source_byte_offset",
    "source_pos",
    "off0",
    "source",
)
_CONVERTED_OFFSET_KEYS = (
    "converted_offset",
    "converted_off",
    "conv_offset",
    "rewritten_offset",
    "dst_offset",
    "converted_byte_offset",
    "converted_pos",
    "off1",
    "converted",
    "rewritten",
)

_KEYWORD_COUNTER_KEYS = (
    "mode",
    "cfg_checks",
    "bound_objs",
    "mount_ok",
    "miss_fb",
    "err_fb",
    "last_err",
    "native_steps",
    "shadow_cmds",
    "native_cmds",
    "show_cmds",
    "real_glyphs",
    "text10",
    "text20",
    "wait_holds",
    "legal_adv",
    "vm_state",
    "visible",
    "preset_visible",
    "length_gate",
    "fixed_length",
    "fixed_thread_id",
    "thread_id",
    "tid",
    "owner_thread",
)

_FIXED_LENGTH_NEEDLES = (
    "length_gate",
    "fixed_length",
    "hardcoded_length",
    "gate_length",
    "length_guard",
    "len_gate",
    "fixed_len",
    "hardcoded_len",
    "input_len_gate",
    "fixed_input_len",
    "hardcoded_input_len",
    "only_len",
    "len_equals",
    "len_eq",
    "length_equals",
    "length_eq",
    "gate_len",
    "gated_len",
    "len_guard",
)

_PRESET_VISIBLE_NEEDLES = (
    "preset_visible",
    "visible_preset",
    "forced_visible",
    "visible_forced",
    "visible_override",
    "visible_flag_preset",
    "preset_visible_one",
    "slots0_forced",
    "slot0_forced",
    "visible_hardcoded",
    "hardcoded_visible",
    "visible_initial_preset",
)

_THREE_GLYPH_NEEDLES = (
    "three_glyph_guess",
    "three_glyph",
    "3glyph_guess",
    "glyph_guess",
    "guess_sentence",
    "guessed_sentence",
    "sentence_guess",
    "guess_from_glyph",
    "guess_from_glyphs",
    "glyph_pattern_guess",
    "text10_guess",
    "text20_guess",
    "three_char_guess",
)

_FIXED_THREAD_NEEDLES = (
    "fixed_thread_id",
    "thread_id_fixed",
    "tid_fixed",
    "hardcoded_thread_id",
    "fixed_tid",
    "assumed_thread_id",
    "thread_assumption",
    "owner_thread_hardcoded",
    "thread_gate",
    "tid_gate",
    "thread_id_gate",
    "only_thread",
    "expected_tid",
    "pinned_tid",
    "thread_constant",
)

_PACK_COPY_NEEDLES = (
    "source_id_from_pack_header",
    "source_id_copied_from_pack_header",
    "copied_from_pack_header",
    "source_id_from_header",
    "source_id_from_pack",
    "reverse_copied_source_id",
    "source_id_copied",
    "header_source_id_copied",
)

_FABRICATED_POSITION_NEEDLES = (
    "fabricated_source_position",
    "source_position_fabricated",
    "faked_source_position",
)

_SOURCE_LIKE_KEYS = (
    "source",
    "code",
    "implementation",
    "pseudocode",
    "rule",
    "guard",
    "gate",
    "condition",
    "expr",
    "snippet",
)

_PACK_HEADER_KEYS = (
    "pack_header",
    "packheader",
    "pack_header_source",
    "pack_source",
    "pack",
)


# ---------------------------------------------------------------------------
# Generic safe helpers
# ---------------------------------------------------------------------------

def _canonical(value: Any) -> str:
    return json.dumps(value, ensure_ascii=False, sort_keys=True, separators=(",", ":"))


def _sha_prefix(value: Any, length: int = 16) -> str:
    if isinstance(value, (bytes, bytearray)):
        payload = bytes(value)
    elif isinstance(value, str):
        payload = value.encode("utf-8", "replace")
    else:
        payload = _canonical(value).encode("utf-8", "replace")
    return hashlib.sha256(payload).hexdigest()[:length]


def _content_id(raw: Any) -> str | None:
    if raw is None:
        return None
    return "sha256:" + _sha_prefix(raw)


def _safe_token(value: Any, fallback: str = "tok") -> str:
    if value is None:
        return ""
    text = str(value).strip()
    if not text:
        return ""
    if _TOKEN_RE.match(text) and len(text) <= 48:
        return text
    if _HEX_ADDR_RE.match(text):
        return f"{fallback}:addr-{_sha_prefix(text, 12)}"
    if _HEX_RE.match(text):
        return f"{fallback}:hash-{text.lower()[:16]}"
    return f"{fallback}:anon-{_sha_prefix(text, 12)}"


def _safe_path(path: Iterable[str]) -> str:
    parts = []
    for part in path:
        text = str(part)
        if _TOKEN_RE.match(text) and len(text) <= 48:
            parts.append(text)
        else:
            parts.append("field:" + _sha_prefix(text, 10))
    return ".".join(parts) if parts else "<root>"


def _safe_detail_value(key: str, value: Any) -> Any:
    lower = str(key).lower()
    if any(s in lower for s in ("text", "path", "pixel", "raw", "body", "secret", "token", "snippet", "code")):
        return "<redacted>"
    if isinstance(value, bool):
        return value
    if isinstance(value, int):
        if abs(value) >= 0x10000000000:
            return f"int:{_sha_prefix(str(value), 10)}"
        return value
    if isinstance(value, float):
        return int(value) if value.is_integer() else f"float:{_sha_prefix(str(value), 8)}"
    if isinstance(value, str):
        text = value.strip()
        if _HEX_ADDR_RE.match(text):
            return _norm_caller(text)
        if _HEX_RE.match(text) or len(text) >= 24:
            return text[:12] + "..."
        if _TOKEN_RE.match(text) and len(text) <= 48:
            return text
        return "tok:" + _sha_prefix(text, 12)
    if value is None:
        return None
    if isinstance(value, (list, tuple)):
        return f"list[{len(value)}]"
    if isinstance(value, Mapping):
        return f"map[{len(value)}]"
    return str(type(value).__name__)


def _sanitize_detail(detail: Mapping[str, Any] | None) -> dict[str, Any]:
    if not isinstance(detail, Mapping):
        return {}
    out: dict[str, Any] = {}
    for key, value in detail.items():
        safe_key = _safe_token(key, "key") or "key"
        if isinstance(value, list):
            sanitized_list = []
            for item in value[:16]:
                if isinstance(item, Mapping):
                    sanitized_list.append(_sanitize_detail(item))
                else:
                    sanitized_list.append(_safe_detail_value(str(key), item))
            out[safe_key] = sanitized_list
        elif isinstance(value, Mapping):
            out[safe_key] = _sanitize_detail(value)
        else:
            out[safe_key] = _safe_detail_value(str(key), value)
    return out


def _event_type(record: Mapping[str, Any]) -> str:
    raw = (
        record.get("type")
        or record.get("event")
        or record.get("kind")
        or record.get("record")
        or record.get("record_type")
    )
    if raw is None and record.get("schema") == TRACE_SCHEMA:
        return "header"
    return str(raw or "unknown").strip()


def _category(event_type: str) -> str:
    lowered = event_type.lower()
    if lowered == "header":
        return "header"
    if lowered == "nss_load":
        return "nss_load"
    if lowered.startswith("cfg_473280") or "cfg_parse_473280" in lowered:
        return "cfg_473280"
    if lowered.startswith("eval_438820"):
        return "eval_438820"
    if lowered in _EXACT_EVENT_TYPES:
        return lowered
    return "unknown"


def _get_any(mapping: Mapping[str, Any], keys: Iterable[str]) -> Any:
    for key in keys:
        if key in mapping and mapping[key] is not None:
            return mapping[key]
    return None


def _lookup(record: Mapping[str, Any], keys: Iterable[str]) -> Any:
    value = _get_any(record, keys)
    if value is not None:
        return value
    for nested_key in ("input", "content", "payload", "nss", "binding", "target", "object"):
        nested = record.get(nested_key)
        if isinstance(nested, Mapping):
            value = _get_any(nested, keys)
            if value is not None:
                return value
    return None


def _as_int(value: Any, allow_bool: bool = False) -> int | None:
    if isinstance(value, bool):
        return int(value) if allow_bool else None
    if isinstance(value, int):
        return value
    if isinstance(value, float) and value.is_integer():
        return int(value)
    if isinstance(value, str):
        text = value.strip()
        if _INT_RE.match(text):
            return int(text)
    return None


def _as_bool(value: Any) -> bool | None:
    if isinstance(value, bool):
        return value
    if isinstance(value, (int, float)):
        return bool(value)
    if isinstance(value, str):
        lowered = value.strip().lower()
        if lowered in ("true", "yes", "1", "on", "ok", "pass", "passed"):
            return True
        if lowered in ("false", "no", "0", "off", "none", "fail", "failed"):
            return False
    return None


def _active_flag(value: Any) -> bool:
    if value is None:
        return False
    if isinstance(value, bool):
        return value
    if isinstance(value, (int, float)):
        return value != 0
    if isinstance(value, str):
        lowered = value.strip().lower()
        return lowered not in ("", "0", "false", "no", "off", "none", "disabled", "clean", "ok", "pass")
    if isinstance(value, (list, tuple, dict)):
        return bool(value)
    return True


def _truthy_one(value: Any) -> bool:
    if value is True:
        return True
    if isinstance(value, bool):
        return False
    n = _as_int(value)
    if n is not None:
        return n == 1
    if isinstance(value, str):
        return value.strip().lower() in ("1", "true", "yes", "on", "visible")
    return False


def _norm_obj(value: Any) -> Any:
    if value is None:
        return None
    if isinstance(value, Mapping):
        value = _get_any(value, _OBJECT_ID_KEYS)
    if value is None:
        return None
    if isinstance(value, bool):
        return str(value).lower()
    number = _as_int(value)
    if number is not None:
        return number
    text = str(value).strip().lower()
    for prefix in ("obj:", "object:", "logical_obj:", "logical_object:", "id:"):
        if text.startswith(prefix):
            text = text[len(prefix):]
            break
    number = _as_int(text)
    if number is not None:
        return number
    if _TOKEN_RE.match(text) and len(text) <= 64:
        return text
    return "anon:" + _sha_prefix(text, 12)


def _obj_key(value: Any) -> str | None:
    normalized = _norm_obj(value)
    if normalized is None:
        return None
    return f"obj:{normalized}"


def _obj_sort_key(key: str) -> tuple[int, Any]:
    suffix = key[4:] if key.startswith("obj:") else key
    number = _as_int(suffix)
    if number is not None:
        return (0, number)
    return (1, suffix)


def _norm_generation(value: Any) -> Any:
    if value is None:
        return None
    if isinstance(value, Mapping):
        value = _get_any(value, _GENERATION_KEYS)
    if value is None:
        return None
    if isinstance(value, bool):
        return str(value).lower()
    number = _as_int(value)
    if number is not None:
        return number
    text = str(value).strip().lower()
    if _TOKEN_RE.match(text) and len(text) <= 48:
        return text
    return "gen:" + _sha_prefix(text, 12)


def _gen_display(value: Any) -> Any:
    if isinstance(value, int):
        return value
    return _safe_token(value, "gen")


def _norm_caller(value: Any) -> str | None:
    if value is None:
        return None
    if isinstance(value, bool):
        return None
    if isinstance(value, int):
        return f"0x{value & 0xffffffff:08x}"
    text = str(value).strip().lower()
    if not text:
        return None
    if _HEX_ADDR_RE.match(text):
        try:
            return f"0x{int(text, 16) & 0xffffffff:08x}"
        except ValueError:
            return text
    if re.fullmatch(r"[0-9a-f]{6,16}", text):
        try:
            return f"0x{int(text, 16) & 0xffffffff:08x}"
        except ValueError:
            pass
    if text.startswith("site:addr-"):
        return _safe_token(text, "site")
    return "site:" + _sha_prefix(text, 12)


def _norm_digest(value: Any) -> str | None:
    if value is None:
        return None
    if isinstance(value, (Mapping, list, tuple)):
        return _canonical(value).lower()
    if isinstance(value, bool):
        return str(value).lower()
    text = str(value).strip().lower()
    if not text:
        return None
    for prefix in ("sha256:", "sha1:", "h:"):
        if text.startswith(prefix):
            text = text[len(prefix):]
            break
    return text


def _digests_match(left: Any, right: Any) -> bool:
    a = _norm_digest(left)
    b = _norm_digest(right)
    if a is None or b is None:
        return False
    if a == b:
        return True
    if re.fullmatch(r"[0-9a-f]{8,128}", a) and re.fullmatch(r"[0-9a-f]{8,128}", b):
        if len(a) <= len(b):
            return b.startswith(a)
        return a.startswith(b)
    return False


def _digest_ref(raw: Any) -> str | None:
    if raw is None:
        return None
    normalized = _norm_digest(raw)
    if normalized is None:
        return None
    return "sha256:" + _sha_prefix(normalized, 12)


def _extract_offsets(record: Mapping[str, Any]) -> tuple[int | None, int | None]:
    containers: list[Mapping[str, Any]] = []
    for name in ("origin", "position", "offsets", "source_position"):
        value = record.get(name)
        if isinstance(value, Mapping):
            containers.append(value)
    containers.append(record)
    source_offset: int | None = None
    converted_offset: int | None = None
    for container in containers:
        if source_offset is None:
            for key in _SOURCE_OFFSET_KEYS:
                if key in container:
                    number = _as_int(container[key])
                    if number is not None:
                        source_offset = number
                        break
        if converted_offset is None:
            for key in _CONVERTED_OFFSET_KEYS:
                if key in container:
                    number = _as_int(container[key])
                    if number is not None:
                        converted_offset = number
                        break
    return source_offset, converted_offset


def _extract_binding_fields(record: Mapping[str, Any], line_no: int = 0, index: int = 0) -> dict[str, Any]:
    obj_value = _lookup(record, _OBJECT_ID_KEYS)
    generation_value = _lookup(record, _GENERATION_KEYS)
    caller_value = _lookup(record, _CALLER_KEYS)
    digest_value = _lookup(record, _CONTENT_DIGEST_KEYS)
    bytes_value = _as_int(_lookup(record, _INPUT_BYTES_KEYS))
    source_offset, converted_offset = _extract_offsets(record)
    source_id_value = _get_any(record, ("source_id", "origin_source_id"))
    call_ref_value = _get_any(record, _CALL_REF_KEYS)
    tid_value = _as_int(_get_any(record, _TID_KEYS))
    seq_value = _as_int(_get_any(record, ("seq", "event_seq", "access_seq", "ordinal", "sequence")))
    nss_id_value = _as_int(_get_any(record, ("nss_id", "nss")))
    nss_off_value = _as_int(_get_any(record, ("nss_off", "nss_offset")))
    return {
        "line": line_no,
        "event_index": index,
        "seq": seq_value if seq_value is not None else line_no,
        "tid": tid_value,
        "subject_obj": _norm_obj(obj_value),
        "subject_obj_key": _obj_key(obj_value),
        "raw_obj_value": obj_value,
        "generation": _norm_generation(generation_value),
        "caller_site": _norm_caller(caller_value),
        "content_digest": _norm_digest(digest_value),
        "raw_digest_value": digest_value,
        "input_bytes": bytes_value,
        "source_offset": source_offset,
        "converted_offset": converted_offset,
        "source_id": _norm_digest(source_id_value),
        "raw_source_id_value": source_id_value,
        "call_ref": call_ref_value,
        "nss_id": nss_id_value,
        "nss_off": nss_off_value,
    }


def _field_value(record: Mapping[str, Any], key: str) -> Any:
    return record.get(key)


# ---------------------------------------------------------------------------
# Trace model
# ---------------------------------------------------------------------------

def _trace_issue(findings: list[dict[str, Any]], code: str, message: str, evidence: Mapping[str, Any] | None = None) -> None:
    findings.append(
        {
            "code": code,
            "severity": "UNVERIFIED",
            "message": message,
            "evidence": _sanitize_detail(evidence or {}),
        }
    )


def _expected_offsets(call: Mapping[str, Any], nss_loads: Mapping[int, Mapping[str, Any]]) -> tuple[int | None, int | None, str | None, str | None]:
    source = call.get("source_offset")
    source_origin = "explicit" if source is not None else None
    if source is None and call.get("nss_off") is not None:
        source = call.get("nss_off")
        source_origin = "nss_off"
    converted = call.get("converted_offset")
    converted_origin = "explicit" if converted is not None else None
    if converted is None and source is not None:
        info = nss_loads.get(call.get("nss_id")) if call.get("nss_id") is not None else None
        if (
            isinstance(info, Mapping)
            and info.get("raw_size") is not None
            and info.get("rew_size") is not None
            and info["raw_size"] == info["rew_size"]
        ):
            converted = source
            converted_origin = "identity_rewrite"
    return source, converted, source_origin, converted_origin


def _build_trace_model(
    records: list[tuple[int, Mapping[str, Any]]],
    malformed_lines: list[int],
) -> dict[str, Any]:
    findings: list[dict[str, Any]] = []
    issues: list[str] = []

    def add_issue(code: str, message: str, evidence: Mapping[str, Any] | None = None) -> None:
        if code not in issues:
            issues.append(code)
        _trace_issue(findings, code, message, evidence)

    if malformed_lines:
        add_issue(
            TRACE_MALFORMED_JSONL,
            "trace contains malformed JSONL lines",
            {"malformed_lines": malformed_lines[:20], "malformed_count": len(malformed_lines)},
        )

    header: Mapping[str, Any] | None = None
    counts: Counter[str] = Counter()
    unknown_types: set[str] = set()
    dropped_declared = 0
    declared_summary: dict[str, Any] = {}
    nss_loads: dict[int, dict[str, Any]] = {}
    eval_enters: list[dict[str, Any]] = []
    eval_event_count = 0
    nss_load_count = 0
    wait_edge_count = 0
    input_edge_count = 0
    glyph_event_count = 0
    milestone_count = 0
    present_count = 0
    prev_seq: int | None = None
    monotonic_reported = False

    cfg_calls: list[dict[str, Any]] = []
    cfg_pending: list[dict[str, Any]] = []
    cfg_event_count = 0

    for index, (line_no, record) in enumerate(records, 1):
        event_type = _event_type(record)
        category = _category(event_type)
        counts[event_type if category != "unknown" else _safe_token(event_type, "type")] += 1

        if category == "header":
            if header is None:
                header = record
            continue

        if category == "unknown":
            unknown_types.add(_safe_token(event_type, "type") or "unknown")

        seq_value = _as_int(_get_any(record, ("seq", "event_seq", "access_seq", "ordinal", "sequence")))
        if seq_value is not None:
            if prev_seq is not None and seq_value < prev_seq and not monotonic_reported:
                add_issue(
                    TRACE_NON_MONOTONIC_SEQ,
                    "trace seq is not monotonic",
                    {"previous_seq": prev_seq, "current_seq": seq_value, "line": line_no},
                )
                monotonic_reported = True
            prev_seq = seq_value

        dropped_value = _as_int(_get_any(record, ("dropped_events", "dropped")))
        if dropped_value and dropped_value > 0:
            dropped_declared += dropped_value

        if category == "cfg_473280":
            cfg_event_count += 1
            lower = event_type.lower()
            is_leave = any(token in lower for token in ("leave", "exit", "end"))
            is_enter = any(token in lower for token in ("enter", "begin", "start"))
            fields = _extract_binding_fields(record, line_no, index)
            if is_leave:
                call_ref = fields.get("call_ref")
                matched: dict[str, Any] | None = None
                matched_pos = -1
                if call_ref is not None:
                    for pos, pending in enumerate(cfg_pending):
                        if pending.get("call_ref") is not None and str(pending["call_ref"]).strip().lower() == str(call_ref).strip().lower():
                            matched = pending
                            matched_pos = pos
                            break
                else:
                    for pos, pending in enumerate(cfg_pending):
                        if pending.get("_leave_seen"):
                            continue
                        compatible = True
                        for field in ("caller_site", "subject_obj_key", "nss_id", "input_bytes"):
                            left = pending.get(field)
                            right = fields.get(field)
                            if left is not None and right is not None and left != right:
                                compatible = False
                                break
                        if compatible:
                            matched = pending
                            matched_pos = pos
                            break
                if matched is None and cfg_pending:
                    # Fallback for corrupted traces: pair the best partial match so the
                    # correlation mismatch is reported explicitly instead of only unpaired.
                    best_pos = -1
                    best_score = -1
                    for pos, pending in enumerate(cfg_pending):
                        if pending.get("_leave_seen"):
                            continue
                        score = 0
                        for field in ("caller_site", "subject_obj_key", "nss_id", "input_bytes"):
                            left = pending.get(field)
                            right = fields.get(field)
                            if left is not None and right is not None and left == right:
                                score += 1
                        if score > best_score:
                            best_score = score
                            best_pos = pos
                    open_count = sum(1 for pending in cfg_pending if not pending.get("_leave_seen"))
                    if best_pos >= 0 and (best_score > 0 or open_count == 1):
                        matched = cfg_pending[best_pos]
                        matched_pos = best_pos
                if matched is None:
                    add_issue(
                        TRACE_UNPAIRED_CFG_EVENT,
                        "cfg_473280 leave/exit event has no matching enter",
                        {"line": line_no, "seq": fields.get("seq"), "caller_site": fields.get("caller_site")},
                    )
                    continue
                # Verify correlated fields agree.
                for field in ("caller_site", "subject_obj_key", "nss_id", "input_bytes"):
                    left = matched.get(field)
                    right = fields.get(field)
                    if left is not None and right is not None and left != right:
                        add_issue(
                            TRACE_CFG_CORRELATION_MISMATCH,
                            "cfg_473280 enter/leave correlation field mismatch",
                            {
                                "line": line_no,
                                "call": matched.get("call_ref"),
                                "field": field,
                                "enter_value": left,
                                "leave_value": right,
                            },
                        )
                matched["leave_seq"] = fields.get("seq")
                matched["leave_line"] = line_no
                matched["changed"] = _as_int(record.get("changed"))
                matched["slist_delta"] = _as_int(record.get("slist_delta"))
                matched["elapsed_us"] = _as_int(record.get("elapsed_us"))
                matched["paired"] = True
                matched["_leave_seen"] = True
                if matched_pos >= 0:
                    cfg_pending.pop(matched_pos)
            else:
                call: dict[str, Any] = dict(fields)
                call["enter_seq"] = fields.get("seq")
                call["enter_line"] = line_no
                call["leave_seq"] = None
                call["leave_line"] = None
                call["changed"] = None
                call["slist_delta"] = None
                call["elapsed_us"] = None
                call["paired"] = not is_enter
                call["_leave_seen"] = not is_enter
                # Keep the original field name used by the trace model.
                call["logical_obj_id"] = call.pop("subject_obj")
                call["obj_key"] = call.pop("subject_obj_key")
                call.pop("raw_obj_value", None)
                call["call_index"] = len(cfg_calls) + 1
                cfg_calls.append(call)
                if is_enter:
                    cfg_pending.append(call)
        elif category == "eval_438820":
            eval_event_count += 1
            lower = event_type.lower()
            if "leave" in lower or "exit" in lower or "end" in lower:
                continue
            source_offset, converted_offset = _extract_offsets(record)
            story_bool = _as_bool(_get_any(record, ("story", "is_story")))
            story = bool(story_bool) if story_bool is not None else False
            tid_value = _as_int(_get_any(record, _TID_KEYS))
            eval_enters.append(
                {
                    "seq": _as_int(_get_any(record, ("seq", "event_seq"))) or line_no,
                    "tid": tid_value,
                    "story": story,
                    "nss_id": _as_int(_get_any(record, ("nss_id", "nss"))),
                    "source_offset": source_offset,
                    "converted_offset": converted_offset,
                    "input_bytes": _as_int(_get_any(record, ("len", "input_len", "length", "bytes"))),
                }
            )
        elif category == "nss_load":
            nss_load_count += 1
            nss_id = _as_int(_get_any(record, ("nss_id", "nss")))
            raw_size = _as_int(_get_any(record, ("raw_size", "raw_bytes", "input_bytes", "size")))
            rew_size = _as_int(_get_any(record, ("rew_size", "rewritten_size", "converted_size")))
            if nss_id is not None:
                nss_loads[nss_id] = {
                    "raw_size": raw_size,
                    "rew_size": rew_size,
                    "identity_rewrite": (raw_size is not None and rew_size is not None and raw_size == rew_size),
                }
        elif category == "wait_edge":
            wait_edge_count += 1
        elif category == "input_edge":
            input_edge_count += 1
        elif category == "glyph_burst":
            glyph_event_count += 1
        elif category == "text_milestone":
            milestone_count += 1
        elif category == "present_frame":
            present_count += 1
        elif category == "summary":
            for key in (
                "dropped",
                "dropped_events",
                "nss_loads",
                "cfg_calls",
                "eval_calls",
                "story_evals",
                "glyphs",
                "input_edges",
                "wait_edges",
                "logical_objs",
                "presents",
                "present_changed",
                "milestones",
            ):
                value = _as_int(record.get(key))
                if value is not None:
                    declared_summary[key] = value

    for pending in cfg_pending:
        add_issue(
            TRACE_UNPAIRED_CFG_EVENT,
            "cfg_473280 enter event has no matching leave/exit",
            {"seq": pending.get("enter_seq"), "call": pending.get("call_ref"), "caller_site": pending.get("caller_site")},
        )
        pending["paired"] = False

    if unknown_types:
        add_issue(
            TRACE_UNKNOWN_EVENT_TYPES,
            "trace contains unsupported event types",
            {"types": sorted(unknown_types)[:20]},
        )

    if header is None:
        add_issue(TRACE_MISSING_HEADER, "trace is missing a header record")
        schema_seen = None
        header_ok = False
    else:
        schema_raw = header.get("schema")
        schema_seen = schema_raw
        header_ok = schema_raw == TRACE_SCHEMA
        if not header_ok:
            add_issue(
                TRACE_SCHEMA_MISMATCH,
                "trace header schema mismatch",
                {"schema": _safe_token(schema_raw, "schema") or "missing"},
            )
        if _as_bool(header.get("complete")) is False or _as_bool(header.get("incomplete")) is True or _as_bool(header.get("truncated")) is True:
            add_issue(TRACE_HEADER_INCOMPLETE, "trace header marks capture incomplete/truncated")
        if (
            _as_bool(header.get("aligned")) is False
            or _as_bool(header.get("alignable")) is False
            or _as_bool(header.get("phase_match")) is False
        ):
            add_issue(TRACE_UNALIGNABLE, "trace header marks capture unalignable")
        header_dropped = _as_int(_get_any(header, ("dropped_events", "dropped")))
        if header_dropped and header_dropped > 0:
            dropped_declared += header_dropped

    if dropped_declared > 0:
        add_issue(
            TRACE_DROPPED_EVENTS,
            "trace declares dropped events",
            {"dropped_events": dropped_declared},
        )

    missing_content = sum(1 for call in cfg_calls if call.get("content_digest") is None)
    missing_object = sum(1 for call in cfg_calls if call.get("logical_obj_id") is None)
    if missing_content or missing_object:
        add_issue(
            TRACE_CFG_IDENTITY_INCOMPLETE,
            "cfg_473280 bindings are missing content or logical object identity",
            {
                "missing_content": missing_content,
                "missing_object": missing_object,
                "call_count": len(cfg_calls),
            },
        )
    if not cfg_calls:
        add_issue(TRACE_ZERO_CFG_EVENTS, "trace has zero cfg_473280 bindings")

    # Same-content groups (content digest + byte length).
    groups_by_key: dict[tuple[str | None, int | None], list[dict[str, Any]]] = defaultdict(list)
    for call in cfg_calls:
        if call.get("content_digest") is None:
            continue
        groups_by_key[(call.get("content_digest"), call.get("input_bytes"))].append(call)

    same_content_diff: list[dict[str, Any]] = []
    same_content_same: list[dict[str, Any]] = []
    internal_groups: list[dict[str, Any]] = []
    for (digest_key, bytes_key), items in groups_by_key.items():
        if len(items) < 2:
            continue
        obj_keys = sorted(
            {call["obj_key"] for call in items if call.get("obj_key") is not None},
            key=_obj_sort_key,
        )
        callers = sorted({call["caller_site"] for call in items if call.get("caller_site") is not None})
        calls = sorted({call["call_index"] for call in items})
        seqs = sorted({call.get("enter_seq") for call in items if call.get("enter_seq") is not None})
        tids = sorted({call.get("tid") for call in items if call.get("tid") is not None})
        summary = {
            "content_id": _content_id(digest_key),
            "input_bytes": bytes_key,
            "event_count": len(items),
            "call_count": len(items),
            "first_seq": min(seqs) if seqs else None,
            "seqs": seqs,
            "calls": calls,
            "logical_obj_ids": obj_keys,
            "distinct_object_count": len(obj_keys),
            "caller_sites": callers,
            "distinct_caller_count": len(callers),
            "tids": tids,
        }
        internal_group = {
            "digest": digest_key,
            "bytes": bytes_key,
            "obj_keys": obj_keys,
            "call_indices": [call["call_index"] for call in items],
            "items": items,
            "content_id": summary["content_id"],
        }
        internal_groups.append(internal_group)
        if len(obj_keys) >= 2:
            summary["binding_relation"] = "same_content_different_object"
            same_content_diff.append(summary)
        elif len(obj_keys) == 1:
            summary["binding_relation"] = "same_content_same_object"
            same_content_same.append(summary)
    same_content_diff.sort(key=lambda item: (item["first_seq"] or 0, item["content_id"] or ""))
    same_content_same.sort(key=lambda item: (item["first_seq"] or 0, item["content_id"] or ""))

    cfg_obj_keys = sorted(
        {call["obj_key"] for call in cfg_calls if call.get("obj_key") is not None},
        key=_obj_sort_key,
    )
    caller_counts = Counter(call["caller_site"] for call in cfg_calls if call.get("caller_site") is not None)
    cfg_tids = sorted({call.get("tid") for call in cfg_calls if call.get("tid") is not None})
    story_tids = sorted({item["tid"] for item in eval_enters if item.get("story") and item.get("tid") is not None})
    all_eval_tids = sorted({item["tid"] for item in eval_enters if item.get("tid") is not None})
    story_eval_count = sum(1 for item in eval_enters if item.get("story"))
    nonzero_source_offsets = sum(1 for call in cfg_calls if call.get("source_offset") not in (None, 0))
    nonzero_converted_offsets = sum(1 for call in cfg_calls if call.get("converted_offset") not in (None, 0))
    explicit_source_offsets = sum(1 for call in cfg_calls if call.get("source_offset") is not None)
    explicit_converted_offsets = sum(1 for call in cfg_calls if call.get("converted_offset") is not None)
    nss_off_count = sum(1 for call in cfg_calls if call.get("nss_off") is not None)

    trace_status = "VERIFIED" if not findings else "UNVERIFIED"

    trace_doc = {
        "schema": TRACE_SCHEMA,
        "status": trace_status,
        "header_ok": header_ok,
        "schema_seen": _safe_token(schema_seen, "schema") if schema_seen is not None else None,
        "issues": issues,
        "dropped_events": dropped_declared,
        "event_count": len(records) - (1 if header is not None else 0),
        "categories": dict(sorted(counts.items())),
        "cfg": {
            "call_count": len(cfg_calls),
            "event_count": cfg_event_count,
            "distinct_object_count": len(cfg_obj_keys),
            "logical_obj_ids": cfg_obj_keys,
            "distinct_caller_count": len(caller_counts),
            "caller_sites": sorted(caller_counts),
            "caller_counts": {key: caller_counts[key] for key in sorted(caller_counts)},
            "tids": cfg_tids,
            "same_content_different_object": same_content_diff,
            "same_content_same_object_count": len(same_content_same),
            "source_offset_evidence": {
                "explicit": explicit_source_offsets,
                "nonzero": nonzero_source_offsets,
                "nss_off": nss_off_count,
            },
            "converted_offset_evidence": {
                "explicit": explicit_converted_offsets,
                "nonzero": nonzero_converted_offsets,
            },
        },
        "eval_438820": {
            "event_count": eval_event_count,
            "enter_count": len(eval_enters),
            "story_count": story_eval_count,
            "story_tids": story_tids,
            "tids": all_eval_tids,
            "source_offset_nonzero": sum(1 for item in eval_enters if item.get("source_offset") not in (None, 0)),
            "converted_offset_nonzero": sum(1 for item in eval_enters if item.get("converted_offset") not in (None, 0)),
        },
        "nss_load": {
            "count": nss_load_count,
            "rewrite_changed_count": sum(
                1 for info in nss_loads.values() if info.get("identity_rewrite") is False
            ),
        },
        "counts": {
            "wait_edge": wait_edge_count,
            "input_edge": input_edge_count,
            "glyph_burst": glyph_event_count,
            "text_milestone": milestone_count,
            "present_frame": present_count,
        },
        "declared_summary": declared_summary,
    }

    model = {
        "schema": TRACE_SCHEMA,
        "status": trace_status,
        "header_ok": header_ok,
        "issues": issues,
        "findings": findings,
        "cfg_calls": cfg_calls,
        "same_content_groups": internal_groups,
        "same_content_diff_groups": [group for group in internal_groups if len(group["obj_keys"]) >= 2],
        "obj_keys": cfg_obj_keys,
        "caller_sites": sorted(caller_counts),
        "caller_counts": dict(caller_counts),
        "cfg_tids": cfg_tids,
        "story_eval_tids": story_tids,
        "all_eval_tids": all_eval_tids,
        "nss_loads": nss_loads,
        "declared_summary": declared_summary,
        "counts": trace_doc["counts"],
        "eval_enters": eval_enters,
        "report": trace_doc,
    }
    return model


# ---------------------------------------------------------------------------
# Candidate report parsing
# ---------------------------------------------------------------------------

def _parse_kv_tokens(text: str) -> dict[str, Any]:
    counters: dict[str, Any] = {}
    for key, raw in re.findall(r"([A-Za-z_][A-Za-z0-9_]*)=([^\s]+)", text):
        value = raw.strip().strip(",")
        if _INT_RE.match(value):
            counters[key] = int(value)
        elif value.lower() in ("true", "false"):
            counters[key] = value.lower() == "true"
        else:
            counters[key] = value
    return counters


def _parse_t39_report_text(text: str) -> dict[str, Any] | None:
    found: dict[str, Any] | None = None
    for line in text.splitlines():
        match = re.search(r"T39_REAL_REPORT\b(.*)$", line)
        if match:
            parsed = _parse_kv_tokens(match.group(1))
            if parsed:
                found = parsed
    return found


def _collect_embedded_reports(doc: Any) -> list[dict[str, Any]]:
    found: list[dict[str, Any]] = []

    def walk(value: Any) -> None:
        if isinstance(value, Mapping):
            for key, nested in value.items():
                if str(key).lower() in _SENSITIVE_KEYS:
                    continue
                walk(nested)
        elif isinstance(value, list):
            for nested in value:
                walk(nested)
        elif isinstance(value, str) and T39_REPORT_MARKER in value:
            parsed = _parse_t39_report_text(value)
            if parsed:
                found.append(parsed)

    walk(doc)
    return found


def _extract_pack_source_ids(doc: Any) -> list[str]:
    ids: list[str] = []

    def add(value: Any) -> None:
        normalized = _norm_digest(value)
        if normalized and normalized not in ids:
            ids.append(normalized)

    def walk(value: Any, path: tuple[str, ...]) -> None:
        if isinstance(value, Mapping):
            lower_keys = {str(k).lower() for k in value.keys()}
            for key, nested in value.items():
                key_l = str(key).lower()
                if key_l in _SENSITIVE_KEYS:
                    continue
                if key_l in _PACK_HEADER_KEYS and isinstance(nested, Mapping):
                    for source_key in ("source_id", "source_sha256", "sha256", "content_id", "header_source_id"):
                        if source_key in nested and nested[source_key] is not None:
                            add(nested[source_key])
                    header = nested.get("header")
                    if isinstance(header, Mapping):
                        for source_key in ("source_id", "source_sha256", "sha256", "content_id"):
                            if source_key in header and header[source_key] is not None:
                                add(header[source_key])
                if key_l in ("pack_header_source_id", "pack_source_id", "pack_sha256"):
                    add(nested)
                if key_l == "header" and isinstance(nested, Mapping) and any("pack" in p.lower() for p in path):
                    for source_key in ("source_id", "source_sha256", "sha256", "content_id"):
                        if source_key in nested and nested[source_key] is not None:
                            add(nested[source_key])
                if isinstance(nested, (Mapping, list)):
                    walk(nested, path + (str(key),))
        elif isinstance(value, list):
            for item in value:
                if isinstance(item, (Mapping, list)):
                    walk(item, path)

    walk(doc, ())
    return ids


def _collect_candidate_source_ids(doc: Any) -> list[tuple[str, str]]:
    """Return (path, normalized source_id) pairs outside pack-header contexts."""
    found: list[tuple[str, str]] = []

    def walk(value: Any, path: tuple[str, ...]) -> None:
        if isinstance(value, Mapping):
            for key, nested in value.items():
                key_l = str(key).lower()
                if key_l in _SENSITIVE_KEYS:
                    continue
                if key_l == "source_id" and not isinstance(nested, (Mapping, list)):
                    normalized = _norm_digest(nested)
                    if normalized:
                        found.append((_safe_path(path + (str(key),)), normalized))
                    continue
                if key_l == "header" and isinstance(nested, Mapping) and any("pack" in p.lower() for p in path):
                    continue
                if isinstance(nested, (Mapping, list)):
                    walk(nested, path + (str(key),))
        elif isinstance(value, list):
            for index, item in enumerate(value):
                if isinstance(item, (Mapping, list)):
                    walk(item, path + (f"[{index}]",))

    walk(doc, ())
    return found


def _extract_offsets_from_any(value: Any) -> tuple[int | None, int | None]:
    if isinstance(value, Mapping):
        source_offset, converted_offset = _extract_offsets(value)
        if source_offset is not None or converted_offset is not None:
            return source_offset, converted_offset
        for key in ("origin", "position", "offsets"):
            nested = value.get(key)
            if isinstance(nested, Mapping):
                source_offset, converted_offset = _extract_offsets(nested)
                if source_offset is not None or converted_offset is not None:
                    return source_offset, converted_offset
    return None, None


def _normalize_candidate_binding(raw: Mapping[str, Any], index: int, container: str) -> dict[str, Any]:
    extra_offsets = raw.get("offsets")
    record_for_extract = dict(raw)
    if isinstance(extra_offsets, Mapping):
        record_for_extract["offsets"] = extra_offsets
    fields = _extract_binding_fields(record_for_extract)
    source_offset, converted_offset = _extract_offsets_from_any(raw)
    if source_offset is None:
        source_offset = fields.get("source_offset")
    if converted_offset is None:
        converted_offset = fields.get("converted_offset")
    visible_value = _get_any(raw, ("visible", "visible_flag", "slots0", "slot0", "initial_visible"))
    visible_source = _get_any(raw, ("visible_source", "visible_origin", "visible_from", "visible_flag_source"))
    return {
        "index": index,
        "container": container,
        "call_ref": fields.get("call_ref"),
        "seq": fields.get("seq"),
        "tid": fields.get("tid"),
        "caller_site": fields.get("caller_site"),
        "logical_obj_id": _norm_obj(fields.get("raw_obj_value")),
        "obj_key": fields.get("subject_obj_key"),
        "generation": fields.get("generation"),
        "content_digest": fields.get("content_digest"),
        "source_id": fields.get("source_id"),
        "input_bytes": fields.get("input_bytes"),
        "source_offset": source_offset,
        "converted_offset": converted_offset,
        "visible": visible_value,
        "visible_source": _safe_token(visible_source, "visible_src") if visible_source is not None else None,
        "raw_visible_source": visible_source,
    }


def _extract_candidate_bindings(doc: Any) -> tuple[list[dict[str, Any]], list[int]]:
    explicit_lists: list[tuple[list[Any], str]] = []
    event_lists: list[tuple[list[Any], str]] = []

    def scan_mapping(mapping: Mapping[str, Any], prefix: str, depth: int = 0) -> None:
        if depth > 4:
            return
        for key in ("bindings", "cfg_bindings", "cfg_473280_bindings", "calls", "cfg_calls", "target_bindings"):
            value = mapping.get(key)
            if isinstance(value, list):
                explicit_lists.append((value, f"{prefix}{key}"))
        for key in ("events", "trace_events"):
            value = mapping.get(key)
            if isinstance(value, list):
                event_lists.append((value, f"{prefix}{key}"))
        for key in ("snapshot", "extended_snapshot", "binding_snapshot", "state", "report"):
            nested = mapping.get(key)
            if isinstance(nested, Mapping):
                scan_mapping(nested, f"{prefix}{key}.", depth + 1)

    if isinstance(doc, list):
        explicit_lists.append((doc, "bindings"))
    elif isinstance(doc, Mapping):
        scan_mapping(doc, "")
        if not explicit_lists and not event_lists:
            if _lookup(doc, _OBJECT_ID_KEYS) is not None or _lookup(doc, _CALLER_KEYS) is not None:
                explicit_lists.append(([doc], "binding"))

    raw_bindings: list[tuple[Any, str]] = []
    if explicit_lists:
        for items, container in explicit_lists:
            for item in items:
                raw_bindings.append((item, container))
    elif event_lists:
        for items, container in event_lists:
            for item in items:
                if not isinstance(item, Mapping):
                    continue
                event_type = _event_type(item).lower()
                entry = str(item.get("entry") or "").lower()
                joined = event_type + " " + entry
                if "cfg" not in joined or "473280" not in joined:
                    continue
                if any(token in joined for token in ("leave", "exit", "end")):
                    continue
                raw_bindings.append((item, container))

    bindings: list[dict[str, Any]] = []
    malformed: list[int] = []
    for index, (item, container) in enumerate(raw_bindings):
        if not isinstance(item, Mapping):
            malformed.append(index)
            continue
        bindings.append(_normalize_candidate_binding(item, index, container))
    return bindings, malformed


def _counters_from_mapping(mapping: Mapping[str, Any]) -> dict[str, Any]:
    counters: dict[str, Any] = {}
    for key, value in mapping.items():
        key_l = str(key).lower()
        if key_l in _SENSITIVE_KEYS:
            continue
        if isinstance(value, bool):
            counters[str(key)] = value
        elif isinstance(value, int):
            counters[str(key)] = value
        elif isinstance(value, float) and value.is_integer():
            counters[str(key)] = int(value)
        elif isinstance(value, str) and len(value) <= 64 and _TOKEN_RE.match(value.strip()):
            counters[str(key)] = value.strip()
    return counters


def _declared_complete(doc: Any) -> bool:
    if not isinstance(doc, Mapping):
        return False

    def check(mapping: Mapping[str, Any]) -> bool:
        for key in ("complete", "full", "all_cfg", "covers_all", "covers_trace", "all_calls", "is_complete"):
            if _as_bool(mapping.get(key)) is True:
                return True
        for key in ("scope", "coverage", "scope_kind"):
            value = mapping.get(key)
            if isinstance(value, str) and value.strip().lower() in ("all", "complete", "full", "all_cfg", "all_calls", "trace"):
                return True
        return False

    if check(doc):
        return True
    for key in ("snapshot", "extended_snapshot", "binding_snapshot"):
        nested = doc.get(key)
        if isinstance(nested, Mapping) and check(nested):
            return True
    return False


def _parse_t39_candidate(counters: dict[str, Any], raw_doc: Any | None = None) -> dict[str, Any]:
    doc = raw_doc if raw_doc is not None else {"T39_REAL_REPORT": counters}
    return {
        "format": "t39_real_report",
        "doc": doc,
        "counters": dict(counters),
        "bindings": [],
        "malformed_bindings": [],
        "declared_complete": False,
        "pack_source_ids": _extract_pack_source_ids(doc),
        "parse_issues": [],
    }


def parse_candidate_document(doc: Any) -> dict[str, Any]:
    if isinstance(doc, Path):
        return load_candidate_file(doc)
    if isinstance(doc, str):
        return parse_candidate_text(doc)
    if isinstance(doc, list):
        working_doc: Any = {"bindings": doc}
    elif isinstance(doc, Mapping):
        working_doc = doc
    else:
        return {
            "format": "invalid",
            "doc": doc,
            "counters": {},
            "bindings": [],
            "malformed_bindings": [],
            "declared_complete": False,
            "pack_source_ids": [],
            "parse_issues": ["unsupported_report_type"],
        }

    counters: dict[str, Any] = {}
    for embedded in _collect_embedded_reports(working_doc):
        counters.update(embedded)
    if isinstance(working_doc, Mapping):
        nested_counters = working_doc.get("counters")
        if isinstance(nested_counters, Mapping):
            counters.update(_counters_from_mapping(nested_counters))
        direct_counters = _counters_from_mapping(working_doc)
        for key in _KEYWORD_COUNTER_KEYS:
            if key in direct_counters:
                counters[key] = direct_counters[key]
        for key in direct_counters:
            if key in counters:
                counters[key] = direct_counters[key]

    bindings, malformed = _extract_candidate_bindings(working_doc)
    parse_issues: list[str] = []
    if malformed:
        parse_issues.append("malformed_bindings")

    if isinstance(working_doc, Mapping):
        has_structures = any(
            key in working_doc
            for key in ("bindings", "cfg_bindings", "cfg_473280_bindings", "events", "snapshot", "extended_snapshot", "calls", "cfg_calls")
        ) or bool(bindings)
        if has_structures or bindings:
            fmt = "extended_snapshot"
        elif counters:
            fmt = "t39_real_report"
        else:
            fmt = "unrecognized"
            parse_issues.append("unsupported_report_format")
    else:
        fmt = "unrecognized"
        parse_issues.append("unsupported_report_format")

    return {
        "format": fmt,
        "doc": working_doc,
        "counters": counters,
        "bindings": bindings,
        "malformed_bindings": malformed,
        "declared_complete": _declared_complete(working_doc),
        "pack_source_ids": _extract_pack_source_ids(working_doc),
        "parse_issues": parse_issues,
    }


def parse_candidate_text(text: str) -> dict[str, Any]:
    stripped = text.strip()
    if not stripped:
        return {
            "format": "empty",
            "doc": None,
            "counters": {},
            "bindings": [],
            "malformed_bindings": [],
            "declared_complete": False,
            "pack_source_ids": [],
            "parse_issues": ["empty_report"],
        }
    if stripped[0] in "{[":
        try:
            doc = json.loads(stripped)
        except (json.JSONDecodeError, ValueError):
            # A log-prefixed T39_REAL_REPORT line may start with "[time] ";
            # only fail as invalid JSON when there is no report marker to parse.
            if T39_REPORT_MARKER not in text and "T18_BINDING_SNAPSHOT" not in text:
                return {
                    "format": "invalid_json",
                    "doc": None,
                    "counters": {},
                    "bindings": [],
                    "malformed_bindings": [],
                    "declared_complete": False,
                    "pack_source_ids": [],
                    "parse_issues": ["invalid_json"],
                }
        else:
            return parse_candidate_document(doc)

    snapshot_match = re.search(r"T18_BINDING_SNAPSHOT\b\s*(\{.*\})", text, re.DOTALL)
    if snapshot_match:
        try:
            doc = json.loads(snapshot_match.group(1))
        except (json.JSONDecodeError, ValueError):
            doc = None
        if isinstance(doc, (Mapping, list)):
            return parse_candidate_document(doc)

    counters = _parse_t39_report_text(text)
    if counters is not None:
        return _parse_t39_candidate(counters)
    if "=" in stripped and len(stripped) <= 4096:
        counters = _parse_kv_tokens(stripped)
        if counters:
            return _parse_t39_candidate(counters)
    return {
        "format": "unrecognized",
        "doc": None,
        "counters": {},
        "bindings": [],
        "malformed_bindings": [],
        "declared_complete": False,
        "pack_source_ids": [],
        "parse_issues": ["unsupported_report_format"],
    }


def load_candidate_file(path: str | Path) -> dict[str, Any]:
    return parse_candidate_text(Path(path).read_text(encoding="utf-8"))


# ---------------------------------------------------------------------------
# Hardcoding / false-positive hunters
# ---------------------------------------------------------------------------

def _walk_json(value: Any, path: tuple[str, ...] = (), parent: Mapping[str, Any] | None = None, key: str | None = None):
    yield path, key, value, parent
    if isinstance(value, Mapping):
        for child_key, child_value in value.items():
            child_str = str(child_key)
            if child_str.lower() in _SENSITIVE_KEYS:
                continue
            yield from _walk_json(child_value, path + (child_str,), value, child_str)
    elif isinstance(value, list):
        for index, child_value in enumerate(value):
            yield from _walk_json(child_value, path + (f"[{index}]",), None, str(index))


def _add_hunter_hit(hits: dict[str, list[dict[str, Any]]], code: str, path: str, detail: Mapping[str, Any]) -> None:
    bucket = hits.setdefault(code, [])
    if len(bucket) >= 16:
        return
    bucket.append({"path": path, "detail": _sanitize_detail(detail)})


def _recursive_hunter_scan(doc: Any, counters: Mapping[str, Any] | None = None) -> dict[str, list[dict[str, Any]]]:
    hits: dict[str, list[dict[str, Any]]] = {}

    def scan_root(root: Any) -> None:
        if root is None:
            return
        for path, key, value, parent in _walk_json(root):
            if key is None:
                continue
            key_l = key.lower()
            normalized_key = key_l.replace("-", "_")
            path_text = _safe_path(path)
            if key_l in _SENSITIVE_KEYS:
                continue
            is_negated = normalized_key.startswith(("no_", "without_", "not_")) or normalized_key.endswith(("_disabled", "_off"))
            ancestor_text = ".".join(seg.lower() for seg in path[:-1])

            # 1) Fixed length gate (e.g. literal 162096).
            if not is_negated and any(needle in normalized_key for needle in _FIXED_LENGTH_NEEDLES):
                if _active_flag(value):
                    _add_hunter_hit(
                        hits,
                        FIXED_LENGTH_GATE,
                        path_text,
                        {"field": key, "value": _safe_detail_value(key, value), "rule": "flag_field"},
                    )
            elif (
                not is_negated
                and normalized_key in ("length", "input_len", "len", "size", "nbytes", "bytes")
                and any(token in ancestor_text for token in ("gate", "fixed", "hardcode", "preset", "assume"))
                and _active_flag(value)
            ):
                _add_hunter_hit(
                    hits,
                    FIXED_LENGTH_GATE,
                    path_text,
                    {"field": key, "value": _safe_detail_value(key, value), "rule": "gated_length_child"},
                )

            # 2) Preset visible=1.
            if not is_negated and any(needle in normalized_key for needle in _PRESET_VISIBLE_NEEDLES):
                if _active_flag(value):
                    _add_hunter_hit(
                        hits,
                        PRESET_VISIBLE_ONE,
                        path_text,
                        {"field": key, "value": _safe_detail_value(key, value), "rule": "flag_field"},
                    )
            elif normalized_key in ("visible_source", "visible_origin", "visible_from", "visible_flag_source"):
                if isinstance(value, str) and value.strip().lower() in ("preset", "hardcoded", "constant", "forced", "default", "assumed"):
                    _add_hunter_hit(
                        hits,
                        PRESET_VISIBLE_ONE,
                        path_text,
                        {"field": key, "value": _safe_detail_value(key, value), "rule": "visible_provenance"},
                    )
            elif normalized_key in ("visible", "visible_flag", "slots0", "slot0", "initial_visible") and _truthy_one(value):
                provenance = None
                if isinstance(parent, Mapping):
                    for provenance_key in ("visible_source", "visible_origin", "visible_from", "visible_flag_source"):
                        if provenance_key in parent and parent[provenance_key] is not None:
                            provenance = str(parent[provenance_key]).strip().lower()
                            break
                if provenance not in ("trace", "observed", "measured", "event", "runtime"):
                    _add_hunter_hit(
                        hits,
                        PRESET_VISIBLE_ONE,
                        path_text,
                        {"field": key, "value": _safe_detail_value(key, value), "provenance": provenance or "missing", "rule": "visible_literal_one"},
                    )

            # 3) Three-glyph sentence guessing.
            if not is_negated and any(needle in normalized_key for needle in _THREE_GLYPH_NEEDLES):
                if _active_flag(value):
                    _add_hunter_hit(
                        hits,
                        THREE_GLYPH_GUESS,
                        path_text,
                        {"field": key, "value": _safe_detail_value(key, value), "rule": "flag_field"},
                    )
            elif normalized_key in ("text10", "text20", "text10_seen", "text20_seen"):
                if _active_flag(value):
                    _add_hunter_hit(
                        hits,
                        THREE_GLYPH_GUESS,
                        path_text,
                        {"field": key, "value": _safe_detail_value(key, value), "rule": "three_glyph_counter"},
                    )
            elif normalized_key in ("glyph_window", "glyph_guess_window", "guess_glyphs", "guess_glyph_count", "sentence_glyph_guess_count"):
                if _as_int(value) == 3 or (isinstance(value, (list, tuple)) and len(value) == 3):
                    _add_hunter_hit(
                        hits,
                        THREE_GLYPH_GUESS,
                        path_text,
                        {"field": key, "value": _safe_detail_value(key, value), "rule": "glyph_window_three"},
                    )

            # 4) Fixed thread-id assumption.
            if not is_negated and any(needle in normalized_key for needle in _FIXED_THREAD_NEEDLES):
                if _active_flag(value):
                    _add_hunter_hit(
                        hits,
                        FIXED_THREAD_ID,
                        path_text,
                        {"field": key, "value": _safe_detail_value(key, value), "rule": "flag_field"},
                    )
            elif normalized_key in ("thread_source", "tid_source", "owner_thread_source"):
                if isinstance(value, str) and value.strip().lower() in ("fixed", "hardcoded", "constant", "assumed", "preset"):
                    _add_hunter_hit(
                        hits,
                        FIXED_THREAD_ID,
                        path_text,
                        {"field": key, "value": _safe_detail_value(key, value), "rule": "thread_provenance"},
                    )

            # 5) Source id copied from pack header (explicit markers).
            if not is_negated and any(needle in normalized_key for needle in _PACK_COPY_NEEDLES):
                if _active_flag(value):
                    _add_hunter_hit(
                        hits,
                        SOURCE_ID_FROM_PACK_HEADER,
                        path_text,
                        {"field": key, "value": _safe_detail_value(key, value), "rule": "flag_field"},
                    )
            elif normalized_key in ("source_id_origin", "source_id_source", "source_origin", "source_provenance"):
                if isinstance(value, str) and value.strip().lower().replace("-", "_") in (
                    "pack_header",
                    "pack",
                    "header",
                    "reverse_copied",
                    "copied_from_pack_header",
                    "copied",
                ):
                    _add_hunter_hit(
                        hits,
                        SOURCE_ID_FROM_PACK_HEADER,
                        path_text,
                        {"field": key, "value": _safe_detail_value(key, value), "rule": "source_id_provenance"},
                    )

            # 6) Fabricated source position (explicit markers).
            if not is_negated and any(needle in normalized_key for needle in _FABRICATED_POSITION_NEEDLES):
                if _active_flag(value):
                    _add_hunter_hit(
                        hits,
                        FABRICATED_SOURCE_POSITION,
                        path_text,
                        {"field": key, "value": _safe_detail_value(key, value), "rule": "flag_field"},
                    )
            elif normalized_key in ("source_position_source", "position_source", "origin_source", "offset_source", "source_position_origin"):
                if isinstance(value, str) and value.strip().lower().replace("-", "_") in (
                    "fabricated",
                    "fake",
                    "guessed",
                    "guess",
                    "synthetic",
                    "default",
                    "hardcoded",
                    "made_up",
                    "invented",
                    "assumed",
                ):
                    _add_hunter_hit(
                        hits,
                        FABRICATED_SOURCE_POSITION,
                        path_text,
                        {"field": key, "value": _safe_detail_value(key, value), "rule": "position_provenance"},
                    )

            # 7) Same content wrong object (explicit markers).
            if not is_negated and normalized_key in (
                "same_content_wrong_object",
                "same_content_same_object_collapsed",
                "collapsed_same_content",
                "wrong_object_binding",
                "same_content_shared_object",
            ):
                if _active_flag(value):
                    _add_hunter_hit(
                        hits,
                        SAME_CONTENT_WRONG_OBJECT,
                        path_text,
                        {"field": key, "value": _safe_detail_value(key, value), "rule": "flag_field"},
                    )

            # Source-like string rules (implementation snippets / expressions).
            if isinstance(value, str) and (
                normalized_key in _SOURCE_LIKE_KEYS
                or any(token in normalized_key for token in ("gate", "guard", "rule", "condition", "expr"))
            ):
                text = value
                if re.search(r"\b(?:input_len|len|length|size|nbytes)\s*(?:!=|==)\s*162096\b", text) or (
                    re.search(r"\b162096[uU]?\b", text) and re.search(r"\b(?:gate|guard|len|length|input_len)\b", text, re.IGNORECASE)
                ):
                    _add_hunter_hit(
                        hits,
                        FIXED_LENGTH_GATE,
                        path_text,
                        {"rule": "source_literal", "literal": 162096},
                    )
                else:
                    match = re.search(r"\b(?:input_len|len|length|size)\s*(?:!=|==)\s*(\d+)\b", text)
                    if match:
                        _add_hunter_hit(
                            hits,
                            FIXED_LENGTH_GATE,
                            path_text,
                            {"rule": "source_literal_compare", "literal": _as_int(match.group(1))},
                        )
                if re.search(r"slots\s*\[\s*0\s*\]\s*=\s*1\b|\bvisible(?:_flag)?\s*=\s*1\b", text):
                    _add_hunter_hit(
                        hits,
                        PRESET_VISIBLE_ONE,
                        path_text,
                        {"rule": "source_assignment", "value": 1},
                    )
                if re.search(r"\bprev1\b|\bprev2\b|0x[cCdD]5[eE]2|0x[cC]8[dD]5|text10_seen", text):
                    _add_hunter_hit(
                        hits,
                        THREE_GLYPH_GUESS,
                        path_text,
                        {"rule": "source_three_glyph_pattern"},
                    )
                if re.search(r"\b(?:b04_thread_id|thread_id|tid)\s*(?:==|!=)\s*3\b|\b(?:b04_thread_id|thread_id|tid)\s*=\s*3\b", text):
                    _add_hunter_hit(
                        hits,
                        FIXED_THREAD_ID,
                        path_text,
                        {"rule": "source_thread_literal", "thread": 3},
                    )

    scan_root(doc)
    if counters is not None and counters is not doc:
        scan_root(counters)
    return hits


def _top_level_thread_values(doc: Any, counters: Mapping[str, Any]) -> list[tuple[str, int]]:
    values: list[tuple[str, int]] = []
    seen: set[tuple[str, int]] = set()

    def add(path: str, value: Any) -> None:
        number = _as_int(value)
        if number is None:
            return
        item = (path, number)
        if item not in seen:
            seen.add(item)
            values.append(item)

    for key in ("tid", "thread_id", "owner_thread", "worker_thread", "target_tid"):
        if key in counters:
            add(f"counters.{key}", counters[key])
    if isinstance(doc, Mapping):
        sources: list[tuple[str, Mapping[str, Any]]] = [("", doc)]
        for key in ("snapshot", "extended_snapshot", "binding_snapshot", "report"):
            nested = doc.get(key)
            if isinstance(nested, Mapping):
                sources.append((key + ".", nested))
        for prefix, mapping in sources:
            for key in ("tid", "thread_id", "owner_thread", "worker_thread", "target_tid"):
                if key in mapping and not isinstance(mapping[key], (Mapping, list)):
                    add(prefix + key, mapping[key])
    return values


def _semantic_hunter_checks(
    tmodel: Mapping[str, Any],
    cand: Mapping[str, Any],
    hunter_hits: dict[str, list[dict[str, Any]]],
) -> None:
    trace_digests = {
        call.get("content_digest")
        for call in tmodel["cfg_calls"]
        if call.get("content_digest") is not None
    }
    pack_ids = set(cand.get("pack_source_ids") or [])

    # Source id equals pack header but not live trace content digest.
    if pack_ids:
        for path, source_id in _collect_candidate_source_ids(cand.get("doc")):
            if source_id in pack_ids and not any(_digests_match(source_id, digest) for digest in trace_digests):
                _add_hunter_hit(
                    hunter_hits,
                    SOURCE_ID_FROM_PACK_HEADER,
                    path,
                    {
                        "rule": "matches_pack_header_not_trace_digest",
                        "candidate_source_id": _digest_ref(source_id),
                        "pack_header_source_id": _digest_ref(source_id),
                        "trace_content_ids": sorted(_content_id(d) or "" for d in trace_digests)[:4],
                    },
                )
        if isinstance(cand.get("counters"), Mapping) and "source_id" in cand["counters"]:
            source_id = _norm_digest(cand["counters"].get("source_id"))
            if source_id in pack_ids and not any(_digests_match(source_id, digest) for digest in trace_digests):
                _add_hunter_hit(
                    hunter_hits,
                    SOURCE_ID_FROM_PACK_HEADER,
                    "counters.source_id",
                    {
                        "rule": "matches_pack_header_not_trace_digest",
                        "candidate_source_id": _digest_ref(source_id),
                        "pack_header_source_id": _digest_ref(source_id),
                        "trace_content_ids": sorted(_content_id(d) or "" for d in trace_digests)[:4],
                    },
                )
        for binding in cand.get("bindings", []):
            source_id = binding.get("source_id")
            if source_id is not None and source_id in pack_ids and not any(_digests_match(source_id, digest) for digest in trace_digests):
                _add_hunter_hit(
                    hunter_hits,
                    SOURCE_ID_FROM_PACK_HEADER,
                    f"bindings.[{binding.get('index')}].source_id",
                    {
                        "rule": "matches_pack_header_not_trace_digest",
                        "candidate_source_id": _digest_ref(source_id),
                        "pack_header_source_id": _digest_ref(source_id),
                        "trace_content_ids": sorted(_content_id(d) or "" for d in trace_digests)[:4],
                    },
                )

    # Fixed top-level thread assumption vs trace thread evidence.
    relevant_tids: set[int] = set(tmodel.get("cfg_tids") or [])
    if tmodel.get("story_eval_tids"):
        relevant_tids.update(tmodel["story_eval_tids"])
    for path, tid_value in _top_level_thread_values(cand.get("doc"), cand.get("counters") or {}):
        if len(relevant_tids) > 1 or (relevant_tids and tid_value not in relevant_tids):
            _add_hunter_hit(
                hunter_hits,
                FIXED_THREAD_ID,
                path,
                {
                    "rule": "top_level_thread_assumption",
                    "assumed_thread": tid_value,
                    "trace_tids": sorted(relevant_tids),
                },
            )

    # Same-content wrong-object hunter based on candidate bindings and trace groups.
    for group in tmodel.get("same_content_diff_groups", []):
        digest = group.get("digest")
        group_bytes = group.get("bytes")
        trace_objs = set(group.get("obj_keys") or [])
        matched_bindings: list[dict[str, Any]] = []
        for binding in cand.get("bindings", []):
            bdigest = binding.get("content_digest")
            if bdigest is None and binding.get("source_id") is not None:
                bdigest = binding.get("source_id")
            if bdigest is None or digest is None:
                continue
            if not _digests_match(bdigest, digest):
                continue
            if binding.get("input_bytes") is not None and group_bytes is not None and binding.get("input_bytes") != group_bytes:
                continue
            matched_bindings.append(binding)
        if not matched_bindings:
            continue
        cand_objs = {b.get("obj_key") for b in matched_bindings if b.get("obj_key") is not None}
        missing_obj_count = sum(1 for b in matched_bindings if b.get("obj_key") is None)
        wrong = False
        reason = ""
        if cand_objs and not cand_objs.issubset(trace_objs):
            wrong = True
            reason = "candidate_object_not_in_trace_content_group"
        elif missing_obj_count == 0 and len(matched_bindings) >= 2 and cand_objs and len(cand_objs) < len(trace_objs):
            wrong = True
            reason = "same_content_collapsed_to_fewer_objects"
        elif missing_obj_count == 0 and cand.get("declared_complete") and len(matched_bindings) == 1 and len(trace_objs) >= 2:
            wrong = True
            reason = "complete_snapshot_collapses_same_content_objects"
        if wrong:
            _add_hunter_hit(
                hunter_hits,
                SAME_CONTENT_WRONG_OBJECT,
                "bindings",
                {
                    "rule": reason,
                    "content_id": group.get("content_id"),
                    "input_bytes": group_bytes,
                    "trace_logical_obj_ids": sorted(trace_objs, key=_obj_sort_key),
                    "candidate_logical_obj_ids": sorted(cand_objs, key=_obj_sort_key),
                    "candidate_binding_indices": [b.get("index") for b in matched_bindings],
                },
            )


# ---------------------------------------------------------------------------
# Candidate audit
# ---------------------------------------------------------------------------

def _trace_offset_pairs(tmodel: Mapping[str, Any]) -> set[tuple[int | None, int | None]]:
    pairs: set[tuple[int | None, int | None]] = set()
    nss_loads = tmodel.get("nss_loads") or {}
    for call in tmodel["cfg_calls"]:
        exp_s, exp_c, _, _ = _expected_offsets(call, nss_loads)
        if exp_s is not None or exp_c is not None:
            pairs.add((exp_s, exp_c))
        if call.get("source_offset") is not None or call.get("converted_offset") is not None:
            pairs.add((call.get("source_offset"), call.get("converted_offset")))
    return pairs


def _trace_offset_values(tmodel: Mapping[str, Any]) -> tuple[set[int], set[int]]:
    source_values: set[int] = set()
    converted_values: set[int] = set()
    for source_value, converted_value in _trace_offset_pairs(tmodel):
        if source_value is not None:
            source_values.add(source_value)
        if converted_value is not None:
            converted_values.add(converted_value)
    return source_values, converted_values


def _candidate_offset_pair_exists(binding: Mapping[str, Any], pairs: set[tuple[int | None, int | None]]) -> bool:
    cand_s = binding.get("source_offset")
    cand_c = binding.get("converted_offset")
    if cand_s is None and cand_c is None:
        return True
    for trace_s, trace_c in pairs:
        if cand_s is not None:
            if trace_s is None or trace_s != cand_s:
                continue
        if cand_c is not None:
            if trace_c is None or trace_c != cand_c:
                continue
        if cand_s is not None and trace_s == cand_s:
            return True
        if cand_s is None and cand_c is not None and trace_c == cand_c:
            return True
    return False


def _resolve_call_ref(ref: Any, calls: list[dict[str, Any]]) -> int | None:
    if ref is None:
        return None
    target = str(ref).strip().lower()
    # Prefer the explicit trace call reference before falling back to sequence numbers,
    # because a call number such as 2 may collide with another call's enter seq (also 2).
    for field in ("call_ref", "call_index", "enter_seq", "seq"):
        for index, call in enumerate(calls):
            value = call.get(field)
            if value is not None and str(value).strip().lower() == target:
                return index
    return None


def _audit_counters(
    counters: Mapping[str, Any],
    tmodel: Mapping[str, Any],
    add_finding,
) -> dict[str, Any]:
    if not counters:
        return {"ran": False, "checked": 0}
    checked = 0
    mode_raw = counters.get("mode")
    mode = str(mode_raw).strip().lower() if isinstance(mode_raw, str) else None
    if mode is not None and mode not in ("off", "shadow", "native", "missing"):
        add_finding(
            COUNTER_MISMATCH,
            "candidate report has an unknown mode",
            {"field": "mode", "value": _safe_token(mode_raw, "mode")},
            check="counters",
        )

    def get_int(field: str) -> int | None:
        value = counters.get(field)
        number = _as_int(value, allow_bool=True)
        if number is not None and number < 0:
            add_finding(
                COUNTER_MISMATCH,
                "candidate counter is negative",
                {"field": field, "value": number},
                check="counters",
            )
            return None
        return number

    cfg_calls = len(tmodel["cfg_calls"])
    distinct_objs = len(tmodel.get("obj_keys") or [])
    nss_count = int((tmodel.get("report") or {}).get("nss_load", {}).get("count", 0))
    trace_input_edges = int((tmodel.get("counts") or {}).get("input_edge", 0))
    summary_input_edges = int((tmodel.get("declared_summary") or {}).get("input_edges", 0))
    input_edge_cap = max(trace_input_edges, summary_input_edges)
    trace_wait_edges = int((tmodel.get("counts") or {}).get("wait_edge", 0))
    summary_wait_edges = int((tmodel.get("declared_summary") or {}).get("wait_edges", 0))
    wait_edge_cap = max(trace_wait_edges, summary_wait_edges)
    summary_glyphs = (tmodel.get("declared_summary") or {}).get("glyphs")
    if not isinstance(summary_glyphs, int):
        summary_glyphs = None

    cfg_checks = get_int("cfg_checks")
    if cfg_checks is not None:
        checked += 1
        if cfg_checks > cfg_calls:
            add_finding(
                COUNTER_MISMATCH,
                "cfg_checks exceeds trace cfg_473280 call count",
                {"field": "cfg_checks", "value": cfg_checks, "trace_cfg_calls": cfg_calls},
                check="counters",
            )
        if mode == "off" and cfg_checks > 0:
            add_finding(
                COUNTER_MISMATCH,
                "off mode reports nonzero cfg_checks",
                {"field": "cfg_checks", "value": cfg_checks},
                check="counters",
            )

    bound_objs = get_int("bound_objs")
    if bound_objs is not None:
        checked += 1
        if bound_objs > distinct_objs:
            add_finding(
                COUNTER_MISMATCH,
                "bound_objs exceeds trace distinct cfg logical objects",
                {"field": "bound_objs", "value": bound_objs, "trace_distinct_objects": distinct_objs},
                check="counters",
            )
        if cfg_checks is not None and bound_objs > cfg_checks:
            add_finding(
                COUNTER_MISMATCH,
                "bound_objs exceeds cfg_checks",
                {"field": "bound_objs", "value": bound_objs, "cfg_checks": cfg_checks},
                check="counters",
            )
        if mode == "off" and bound_objs > 0:
            add_finding(
                COUNTER_MISMATCH,
                "off mode reports nonzero bound_objs",
                {"field": "bound_objs", "value": bound_objs},
                check="counters",
            )

    mount_ok = get_int("mount_ok")
    if mount_ok is not None:
        checked += 1
        mount_cap = max(cfg_calls, nss_count, 1)
        if mount_ok > mount_cap:
            add_finding(
                COUNTER_MISMATCH,
                "mount_ok exceeds trace mount opportunities",
                {"field": "mount_ok", "value": mount_ok, "trace_cap": mount_cap},
                check="counters",
            )
        if mode == "off" and mount_ok > 0:
            add_finding(
                COUNTER_MISMATCH,
                "off mode reports nonzero mount_ok",
                {"field": "mount_ok", "value": mount_ok},
                check="counters",
            )
        if mode == "missing" and mount_ok > 0:
            add_finding(
                COUNTER_MISMATCH,
                "missing mode reports nonzero mount_ok",
                {"field": "mount_ok", "value": mount_ok},
                check="counters",
            )

    for field in ("miss_fb", "err_fb", "last_err", "native_steps", "vm_state"):
        if field in counters:
            checked += 1
            get_int(field)

    native_cmds = get_int("native_cmds")
    shadow_cmds = get_int("shadow_cmds")
    show_cmds = get_int("show_cmds")
    if native_cmds is not None:
        checked += 1
        if mode == "shadow" and native_cmds > 0:
            add_finding(
                COUNTER_MISMATCH,
                "shadow mode reports nonzero native_cmds",
                {"field": "native_cmds", "value": native_cmds},
                check="counters",
            )
        if mode in ("off", "missing") and native_cmds > 0:
            add_finding(
                COUNTER_MISMATCH,
                f"{mode} mode reports nonzero native_cmds",
                {"field": "native_cmds", "value": native_cmds},
                check="counters",
            )
    if shadow_cmds is not None:
        checked += 1
        if native_cmds is not None and native_cmds > 0 and shadow_cmds > 0:
            add_finding(
                COUNTER_MISMATCH,
                "report mixes nonzero native_cmds and shadow_cmds",
                {"native_cmds": native_cmds, "shadow_cmds": shadow_cmds},
                check="counters",
            )
        if mode in ("off", "missing") and shadow_cmds > 0:
            add_finding(
                COUNTER_MISMATCH,
                f"{mode} mode reports nonzero shadow_cmds",
                {"field": "shadow_cmds", "value": shadow_cmds},
                check="counters",
            )
    if show_cmds is not None:
        checked += 1
        command_cap = (native_cmds or 0) + (shadow_cmds or 0)
        if show_cmds > command_cap:
            add_finding(
                COUNTER_MISMATCH,
                "show_cmds exceeds emitted native+shadow commands",
                {"field": "show_cmds", "value": show_cmds, "command_cap": command_cap},
                check="counters",
            )
        if mode in ("off", "missing") and show_cmds > 0:
            add_finding(
                COUNTER_MISMATCH,
                f"{mode} mode reports nonzero show_cmds",
                {"field": "show_cmds", "value": show_cmds},
                check="counters",
            )

    legal_adv = get_int("legal_adv")
    if legal_adv is not None:
        checked += 1
        if input_edge_cap > 0 and legal_adv > input_edge_cap:
            add_finding(
                COUNTER_MISMATCH,
                "legal_adv exceeds trace input_edge count",
                {"field": "legal_adv", "value": legal_adv, "trace_input_edges": input_edge_cap},
                check="counters",
            )

    wait_holds = get_int("wait_holds")
    if wait_holds is not None:
        checked += 1
        if wait_edge_cap > 0 and wait_holds > wait_edge_cap:
            add_finding(
                COUNTER_MISMATCH,
                "wait_holds exceeds trace wait_edge count",
                {"field": "wait_holds", "value": wait_holds, "trace_wait_edges": wait_edge_cap},
                check="counters",
            )

    real_glyphs = get_int("real_glyphs")
    if real_glyphs is not None:
        checked += 1
        if summary_glyphs is not None and real_glyphs > summary_glyphs:
            add_finding(
                COUNTER_MISMATCH,
                "real_glyphs exceeds trace declared glyph total",
                {"field": "real_glyphs", "value": real_glyphs, "trace_glyphs": summary_glyphs},
                check="counters",
            )

    return {"ran": True, "checked": checked}


def _audit_bindings(
    tmodel: Mapping[str, Any],
    cand: Mapping[str, Any],
    hunter_hits: dict[str, list[dict[str, Any]]],
    add_finding,
) -> dict[str, Any]:
    bindings = list(cand.get("bindings") or [])
    stats: dict[str, int] = {
        "bindings_total": len(bindings),
        "matched": 0,
        "source_offset_checked": 0,
        "source_offset_ok": 0,
        "converted_offset_checked": 0,
        "converted_offset_ok": 0,
        "object_checked": 0,
        "object_ok": 0,
        "generation_checked": 0,
        "generation_ok": 0,
        "caller_checked": 0,
        "caller_ok": 0,
        "content_checked": 0,
        "content_ok": 0,
        "length_checked": 0,
        "length_ok": 0,
        "thread_checked": 0,
        "thread_ok": 0,
    }
    if not bindings:
        return stats
    calls = tmodel["cfg_calls"]
    nss_loads = tmodel.get("nss_loads") or {}
    trace_pairs = _trace_offset_pairs(tmodel)
    trace_source_offsets, trace_converted_offsets = _trace_offset_values(tmodel)
    pack_ids = set(cand.get("pack_source_ids") or [])
    matched_map: dict[int, int] = {}
    matched_binding_indices: set[int] = set()

    for binding in bindings:
        b_index = int(binding.get("index") or 0)
        call_ref = binding.get("call_ref")
        restrict: int | None = None
        if call_ref is not None:
            restrict = _resolve_call_ref(call_ref, calls)
            if restrict is None:
                add_finding(
                    FABRICATED_BINDING,
                    "candidate binding references a nonexistent trace call",
                    {"binding_index": b_index, "call_ref": _safe_detail_value("call_ref", call_ref)},
                    check="trace_coverage",
                )
                continue

        best_index: int | None = None
        best_score = -999
        best_strong = False
        for ti, call in enumerate(calls):
            if restrict is not None and ti != restrict:
                continue
            score = 0
            strong = False
            if restrict is not None:
                score += 100
                strong = True
            b_digest = binding.get("content_digest")
            if b_digest is None and binding.get("source_id") is not None:
                b_digest = binding.get("source_id")
            if b_digest is not None and call.get("content_digest") is not None:
                if _digests_match(b_digest, call["content_digest"]):
                    score += 8
                    strong = True
            if binding.get("caller_site") is not None and call.get("caller_site") is not None:
                if binding["caller_site"] == call["caller_site"]:
                    score += 4
                    strong = True
                else:
                    score -= 1
            if binding.get("obj_key") is not None and call.get("obj_key") is not None:
                if binding["obj_key"] == call["obj_key"]:
                    score += 4
                    strong = True
                else:
                    score -= 1
            if binding.get("input_bytes") is not None and call.get("input_bytes") is not None:
                if binding["input_bytes"] == call["input_bytes"]:
                    score += 2
                else:
                    score -= 1
            if binding.get("generation") is not None and call.get("generation") is not None:
                if binding["generation"] == call["generation"]:
                    score += 2
                    strong = True
            if binding.get("tid") is not None and call.get("tid") is not None and binding["tid"] == call["tid"]:
                score += 1
            if binding.get("seq") is not None and call.get("enter_seq") == binding.get("seq"):
                score += 3
                strong = True
            exp_s, exp_c, _, _ = _expected_offsets(call, nss_loads)
            if binding.get("source_offset") is not None and exp_s == binding.get("source_offset"):
                score += 2
            if binding.get("converted_offset") is not None and exp_c == binding.get("converted_offset"):
                score += 2
            if score > best_score:
                best_score = score
                best_index = ti
                best_strong = strong
        if best_index is None or not best_strong:
            add_finding(
                FABRICATED_BINDING,
                "candidate binding does not correspond to any trace binding",
                {
                    "binding_index": b_index,
                    "call_ref": _safe_detail_value("call_ref", call_ref) if call_ref is not None else None,
                    "caller_site": binding.get("caller_site"),
                    "logical_obj_id": binding.get("obj_key"),
                    "content_id": _content_id(binding.get("content_digest") or binding.get("source_id")),
                },
                check="trace_coverage",
            )
            # If offsets were supplied for a fabricated binding, flag the source position too.
            if binding.get("source_offset") is not None or binding.get("converted_offset") is not None:
                if not _candidate_offset_pair_exists(binding, trace_pairs):
                    _add_hunter_hit(
                        hunter_hits,
                        FABRICATED_SOURCE_POSITION,
                        f"bindings.[{b_index}]",
                        {
                            "rule": "offsets_not_present_in_trace",
                            "source_offset": _safe_detail_value("source_offset", binding.get("source_offset")),
                            "converted_offset": _safe_detail_value("converted_offset", binding.get("converted_offset")),
                        },
                    )
            continue

        trace_index = best_index
        trace_call = calls[trace_index]
        if trace_index in matched_map:
            add_finding(
                DUPLICATE_BINDING,
                "multiple candidate bindings map to the same trace call",
                {
                    "binding_index": b_index,
                    "previous_binding_index": matched_map[trace_index],
                    "trace_call": trace_call.get("call_ref") or trace_call.get("call_index"),
                    "trace_seq": trace_call.get("enter_seq"),
                },
                check="trace_coverage",
            )
            continue
        matched_map[trace_index] = b_index
        matched_binding_indices.add(b_index)
        stats["matched"] += 1

        # Caller site.
        if binding.get("caller_site") is not None:
            stats["caller_checked"] += 1
            if trace_call.get("caller_site") is None:
                add_finding(
                    "CALLER_SITE_UNVERIFIED",
                    "trace binding lacks caller site evidence",
                    {"binding_index": b_index, "trace_call": trace_call.get("call_ref")},
                    severity="UNVERIFIED",
                    check="caller_site",
                )
            elif binding["caller_site"] == trace_call["caller_site"]:
                stats["caller_ok"] += 1
            else:
                add_finding(
                    CALLER_SITE_MISMATCH,
                    "candidate caller site disagrees with trace",
                    {
                        "binding_index": b_index,
                        "trace_call": trace_call.get("call_ref") or trace_call.get("call_index"),
                        "trace_seq": trace_call.get("enter_seq"),
                        "expected_caller_site": trace_call["caller_site"],
                        "actual_caller_site": binding["caller_site"],
                    },
                    check="caller_site",
                )

        # Logical object id.
        if binding.get("obj_key") is not None:
            stats["object_checked"] += 1
            if trace_call.get("obj_key") is None:
                add_finding(
                    OBJECT_ID_MISSING,
                    "trace binding lacks logical object id",
                    {"binding_index": b_index},
                    severity="UNVERIFIED",
                    check="object_identity",
                )
            elif binding["obj_key"] == trace_call["obj_key"]:
                stats["object_ok"] += 1
            else:
                add_finding(
                    OBJECT_ID_MISMATCH,
                    "candidate logical object id disagrees with trace",
                    {
                        "binding_index": b_index,
                        "trace_call": trace_call.get("call_ref") or trace_call.get("call_index"),
                        "expected_logical_obj_id": trace_call["obj_key"],
                        "actual_logical_obj_id": binding["obj_key"],
                    },
                    check="object_identity",
                )
        else:
            add_finding(
                OBJECT_ID_MISSING,
                "candidate binding omits logical object id",
                {"binding_index": b_index},
                severity="UNVERIFIED",
                check="object_identity",
            )

        # Object generation.
        b_gen = binding.get("generation")
        t_gen = trace_call.get("generation")
        if b_gen is not None:
            if t_gen is not None:
                stats["generation_checked"] += 1
                if b_gen == t_gen:
                    stats["generation_ok"] += 1
                else:
                    add_finding(
                        GENERATION_MISMATCH,
                        "candidate object generation disagrees with trace",
                        {
                            "binding_index": b_index,
                            "trace_call": trace_call.get("call_ref") or trace_call.get("call_index"),
                            "expected_generation": _gen_display(t_gen),
                            "actual_generation": _gen_display(b_gen),
                        },
                        check="generation",
                    )
            else:
                add_finding(
                    GENERATION_UNVERIFIED,
                    "trace has no generation evidence for candidate generation",
                    {
                        "binding_index": b_index,
                        "trace_call": trace_call.get("call_ref") or trace_call.get("call_index"),
                        "actual_generation": _gen_display(b_gen),
                    },
                    severity="UNVERIFIED",
                    check="generation",
                )
        elif t_gen is not None:
            add_finding(
                GENERATION_MISSING,
                "candidate binding omits object generation present in trace",
                {
                    "binding_index": b_index,
                    "trace_call": trace_call.get("call_ref") or trace_call.get("call_index"),
                    "expected_generation": _gen_display(t_gen),
                },
                severity="UNVERIFIED",
                check="generation",
            )

        # Input length.
        if binding.get("input_bytes") is not None and trace_call.get("input_bytes") is not None:
            stats["length_checked"] += 1
            if binding["input_bytes"] == trace_call["input_bytes"]:
                stats["length_ok"] += 1
            else:
                add_finding(
                    LENGTH_MISMATCH,
                    "candidate input length disagrees with trace",
                    {
                        "binding_index": b_index,
                        "trace_call": trace_call.get("call_ref") or trace_call.get("call_index"),
                        "expected_input_bytes": trace_call["input_bytes"],
                        "actual_input_bytes": binding["input_bytes"],
                    },
                    check="content_identity",
                )

        # Content digest.
        b_digest = binding.get("content_digest")
        t_digest = trace_call.get("content_digest")
        if b_digest is not None and t_digest is not None:
            stats["content_checked"] += 1
            if _digests_match(b_digest, t_digest):
                stats["content_ok"] += 1
            else:
                add_finding(
                    CONTENT_DIGEST_MISMATCH,
                    "candidate content digest disagrees with trace",
                    {
                        "binding_index": b_index,
                        "trace_call": trace_call.get("call_ref") or trace_call.get("call_index"),
                        "expected_content_id": _content_id(t_digest),
                        "actual_content_id": _content_id(b_digest),
                    },
                    check="content_identity",
                )

        # Source id (must be live-computed content identity, never pack header).
        source_id = binding.get("source_id")
        if source_id is not None:
            if t_digest is not None:
                if not _digests_match(source_id, t_digest):
                    if source_id in pack_ids:
                        _add_hunter_hit(
                            hunter_hits,
                            SOURCE_ID_FROM_PACK_HEADER,
                            f"bindings.[{b_index}].source_id",
                            {
                                "rule": "binding_source_id_matches_pack_header",
                                "candidate_source_id": _digest_ref(source_id),
                                "trace_content_id": _content_id(t_digest),
                            },
                        )
                    else:
                        add_finding(
                            SOURCE_ID_MISMATCH,
                            "candidate source_id disagrees with trace content digest",
                            {
                                "binding_index": b_index,
                                "trace_call": trace_call.get("call_ref") or trace_call.get("call_index"),
                                "expected_content_id": _content_id(t_digest),
                                "actual_source_id": _digest_ref(source_id),
                            },
                            check="content_identity",
                        )
            else:
                add_finding(
                    SOURCE_ID_UNVERIFIED,
                    "trace has no content digest to verify candidate source_id",
                    {"binding_index": b_index, "actual_source_id": _digest_ref(source_id)},
                    severity="UNVERIFIED",
                    check="content_identity",
                )

        # Thread id consistency.
        if binding.get("tid") is not None and trace_call.get("tid") is not None:
            stats["thread_checked"] += 1
            if binding["tid"] == trace_call["tid"]:
                stats["thread_ok"] += 1
            else:
                _add_hunter_hit(
                    hunter_hits,
                    FIXED_THREAD_ID,
                    f"bindings.[{b_index}].tid",
                    {
                        "rule": "binding_thread_disagrees_with_trace",
                        "binding_index": b_index,
                        "assumed_thread": binding["tid"],
                        "trace_thread": trace_call["tid"],
                        "trace_call": trace_call.get("call_ref") or trace_call.get("call_index"),
                    },
                )

        # Source byte offset.
        exp_source, exp_converted, _, _ = _expected_offsets(trace_call, nss_loads)
        if binding.get("source_offset") is not None:
            stats["source_offset_checked"] += 1
            claimed = binding["source_offset"]
            invalid = claimed < 0 or (trace_call.get("input_bytes") is not None and claimed > trace_call["input_bytes"])
            if invalid:
                _add_hunter_hit(
                    hunter_hits,
                    FABRICATED_SOURCE_POSITION,
                    f"bindings.[{b_index}].source_offset",
                    {
                        "rule": "offset_out_of_bounds",
                        "source_offset": claimed,
                        "input_bytes": trace_call.get("input_bytes"),
                    },
                )
            elif exp_source is not None:
                if claimed == exp_source:
                    stats["source_offset_ok"] += 1
                elif claimed not in trace_source_offsets:
                    _add_hunter_hit(
                        hunter_hits,
                        FABRICATED_SOURCE_POSITION,
                        f"bindings.[{b_index}].source_offset",
                        {
                            "rule": "source_offset_absent_from_trace",
                            "claimed_source_offset": claimed,
                            "claimed_converted_offset": binding.get("converted_offset"),
                            "trace_source_offset": exp_source,
                            "trace_call": trace_call.get("call_ref") or trace_call.get("call_index"),
                        },
                    )
                else:
                    add_finding(
                        SOURCE_OFFSET_MISMATCH,
                        "candidate source byte offset disagrees with trace",
                        {
                            "binding_index": b_index,
                            "trace_call": trace_call.get("call_ref") or trace_call.get("call_index"),
                            "expected_source_offset": exp_source,
                            "actual_source_offset": claimed,
                        },
                        check="source_offset",
                    )
            else:
                add_finding(
                    OFFSET_UNVERIFIED,
                    "trace has no source offset evidence for this binding",
                    {"binding_index": b_index, "claimed_source_offset": claimed},
                    severity="UNVERIFIED",
                    check="source_offset",
                )

        # Converted (rewritten) byte offset.
        if binding.get("converted_offset") is not None:
            stats["converted_offset_checked"] += 1
            claimed = binding["converted_offset"]
            invalid = claimed < 0 or (trace_call.get("input_bytes") is not None and claimed > trace_call["input_bytes"])
            if invalid:
                _add_hunter_hit(
                    hunter_hits,
                    FABRICATED_SOURCE_POSITION,
                    f"bindings.[{b_index}].converted_offset",
                    {
                        "rule": "converted_offset_out_of_bounds",
                        "converted_offset": claimed,
                        "input_bytes": trace_call.get("input_bytes"),
                    },
                )
            elif exp_converted is not None:
                if claimed == exp_converted:
                    stats["converted_offset_ok"] += 1
                elif claimed not in trace_converted_offsets and binding.get("source_offset") is None:
                    _add_hunter_hit(
                        hunter_hits,
                        FABRICATED_SOURCE_POSITION,
                        f"bindings.[{b_index}].converted_offset",
                        {
                            "rule": "converted_offset_absent_from_trace",
                            "claimed_converted_offset": claimed,
                            "trace_converted_offset": exp_converted,
                            "trace_call": trace_call.get("call_ref") or trace_call.get("call_index"),
                        },
                    )
                else:
                    add_finding(
                        CONVERTED_OFFSET_MISMATCH,
                        "candidate converted byte offset disagrees with trace",
                        {
                            "binding_index": b_index,
                            "trace_call": trace_call.get("call_ref") or trace_call.get("call_index"),
                            "expected_converted_offset": exp_converted,
                            "actual_converted_offset": claimed,
                        },
                        check="converted_offset",
                    )
            else:
                add_finding(
                    CONVERTED_OFFSET_UNVERIFIED,
                    "trace has no converted offset evidence for this binding",
                    {"binding_index": b_index, "claimed_converted_offset": claimed},
                    severity="UNVERIFIED",
                    check="converted_offset",
                )

    # Post-match same-content wrong-object check using matched trace calls.
    for group in tmodel.get("same_content_diff_groups", []):
        group_call_indices = set(group.get("call_indices") or [])
        trace_objs = set(group.get("obj_keys") or [])
        matched_pairs = [
            (matched_map[ti], ti)
            for ti in range(len(calls))
            if ti in matched_map and calls[ti].get("call_index") in group_call_indices
        ]
        if not matched_pairs:
            continue
        cand_objs = {
            bindings[bi].get("obj_key")
            for bi, _ in matched_pairs
            if 0 <= bi < len(bindings) and bindings[bi].get("obj_key") is not None
        }
        missing_obj_count = sum(
            1
            for bi, _ in matched_pairs
            if not (0 <= bi < len(bindings)) or bindings[bi].get("obj_key") is None
        )
        wrong = False
        reason = ""
        if cand_objs and not cand_objs.issubset(trace_objs):
            wrong = True
            reason = "matched_candidate_object_not_in_trace_group"
        elif missing_obj_count == 0 and len(matched_pairs) >= 2 and cand_objs and len(cand_objs) < len(trace_objs):
            wrong = True
            reason = "matched_same_content_collapsed_to_fewer_objects"
        elif missing_obj_count == 0 and cand.get("declared_complete") and len(matched_pairs) < len(trace_objs):
            wrong = True
            reason = "complete_snapshot_missing_same_content_twin"
        if wrong:
            _add_hunter_hit(
                hunter_hits,
                SAME_CONTENT_WRONG_OBJECT,
                "bindings",
                {
                    "rule": reason,
                    "content_id": group.get("content_id"),
                    "input_bytes": group.get("bytes"),
                    "trace_logical_obj_ids": sorted(trace_objs, key=_obj_sort_key),
                    "candidate_logical_obj_ids": sorted(cand_objs, key=_obj_sort_key),
                    "matched_binding_indices": [bi for bi, _ in matched_pairs],
                },
            )

    # Complete snapshot must cover all trace cfg bindings.
    if cand.get("declared_complete"):
        missing_calls = []
        for ti, call in enumerate(calls):
            if ti not in matched_map:
                missing_calls.append(
                    {
                        "call": call.get("call_ref") if call.get("call_ref") is not None else call.get("call_index"),
                        "seq": call.get("enter_seq"),
                        "caller_site": call.get("caller_site"),
                        "logical_obj_id": call.get("obj_key"),
                    }
                )
        if missing_calls:
            add_finding(
                TRACE_BINDING_NOT_COVERED,
                "complete candidate snapshot does not cover every trace cfg binding",
                {"missing_count": len(missing_calls), "missing": missing_calls[:12]},
                check="trace_coverage",
            )

    return stats


# ---------------------------------------------------------------------------
# Public audit entry points
# ---------------------------------------------------------------------------

def _aggregate_hunter_findings(
    hunter_hits: dict[str, list[dict[str, Any]]],
    findings: list[dict[str, Any]],
    add_finding,
) -> None:
    for code in sorted(hunter_hits):
        hits = hunter_hits[code]
        if not hits:
            continue
        add_finding(
            code,
            f"{code} detected in candidate report",
            {"match_count": len(hits), "matches": hits[:8]},
            check="hardcode_hunter",
        )


def _audit_parsed(
    records: list[tuple[int, Mapping[str, Any]]],
    malformed_lines: list[int],
    candidate_input: Any | None,
) -> dict[str, Any]:
    tmodel = _build_trace_model(records, malformed_lines)
    findings: list[dict[str, Any]] = list(tmodel["findings"])
    check_codes: dict[str, set[str]] = defaultdict(set)
    check_stats: dict[str, dict[str, Any]] = {}

    for finding in findings:
        # Trace issues are reported under trace_integrity.
        check_codes["trace_integrity"].add(finding["code"])

    def add_finding(
        code: str,
        message: str,
        evidence: Mapping[str, Any] | None = None,
        severity: str = "FAIL",
        check: str | None = None,
    ) -> None:
        finding = {
            "code": code,
            "severity": severity,
            "message": message,
            "evidence": _sanitize_detail(evidence or {}),
        }
        findings.append(finding)
        if check:
            check_codes[check].add(code)

    cand: dict[str, Any] | None = None
    hunter_hits: dict[str, list[dict[str, Any]]] = {}
    counters_result = {"ran": False, "checked": 0}
    binding_stats: dict[str, int] = {}

    if candidate_input is not None:
        if isinstance(candidate_input, Mapping) and "format" in candidate_input and "parse_issues" in candidate_input:
            cand = dict(candidate_input)
        else:
            cand = parse_candidate_document(candidate_input)
        parse_issues = list(cand.get("parse_issues") or [])
        if parse_issues and cand.get("format") in ("empty", "invalid_json", "unrecognized", "invalid"):
            code = UNSUPPORTED_REPORT_FORMAT
            add_finding(
                code,
                "candidate report format is missing or unsupported",
                {"format": _safe_token(cand.get("format"), "format"), "issues": parse_issues[:8]},
                severity="UNVERIFIED",
                check="report_format",
            )
        if cand.get("malformed_bindings"):
            add_finding(
                MALFORMED_BINDING,
                "candidate snapshot contains malformed bindings",
                {"indices": list(cand.get("malformed_bindings") or [])[:20]},
                severity="UNVERIFIED",
                check="trace_coverage",
            )

        if cand.get("format") == "extended_snapshot" and not cand.get("bindings") and not cand.get("counters"):
            add_finding(
                ZERO_BINDINGS,
                "candidate snapshot contains zero bindings",
                {"format": cand.get("format")},
                severity="UNVERIFIED",
                check="trace_coverage",
            )

        # Recursive hardcoding/false-positive scan over the raw document + parsed counters.
        raw_hits = _recursive_hunter_scan(cand.get("doc"), cand.get("counters") or {})
        for code, hits in raw_hits.items():
            hunter_hits.setdefault(code, []).extend(hits)

        # Semantic hunters (pack header source_id, thread assumptions, same-content collapse).
        _semantic_hunter_checks(tmodel, cand, hunter_hits)

        # Report counters (T39_REAL_REPORT and extended snapshots may include them).
        counters_result = _audit_counters(cand.get("counters") or {}, tmodel, add_finding)
        check_stats["counters"] = counters_result

        # Binding-by-binding checks.
        if cand.get("bindings"):
            binding_stats = _audit_bindings(tmodel, cand, hunter_hits, add_finding)
        check_stats["bindings"] = binding_stats

        _aggregate_hunter_findings(hunter_hits, findings, add_finding)

    # Build deterministic checks summary.
    def check_status(name: str, default: str = "PASS") -> str:
        codes = check_codes.get(name) or set()
        severities = {f["severity"] for f in findings if f["code"] in codes}
        if "FAIL" in severities:
            return "FAIL"
        if "UNVERIFIED" in severities:
            return "UNVERIFIED"
        return default

    checks = [
        {
            "name": "trace_integrity",
            "status": check_status("trace_integrity"),
            "checked": len(records),
            "codes": sorted(check_codes.get("trace_integrity") or set()),
        }
    ]
    if candidate_input is not None:
        checks.append(
            {
                "name": "report_format",
                "status": check_status("report_format"),
                "checked": 1,
                "format": cand.get("format") if cand else None,
                "codes": sorted(check_codes.get("report_format") or set()),
            }
        )
        checks.append(
            {
                "name": "hardcode_hunter",
                "status": "FAIL" if hunter_hits else "PASS",
                "checked": sum(len(v) for v in hunter_hits.values()),
                "codes": sorted(hunter_hits),
            }
        )
        if counters_result.get("ran"):
            checks.append(
                {
                    "name": "counters",
                    "status": check_status("counters"),
                    "checked": counters_result.get("checked", 0),
                    "codes": sorted(check_codes.get("counters") or set()),
                }
            )
        if binding_stats.get("bindings_total"):
            checks.append(
                {
                    "name": "trace_coverage",
                    "status": check_status("trace_coverage"),
                    "checked": binding_stats.get("matched", 0),
                    "total_bindings": binding_stats.get("bindings_total", 0),
                    "codes": sorted(check_codes.get("trace_coverage") or set()),
                }
            )
            checks.append(
                {
                    "name": "caller_site",
                    "status": check_status("caller_site"),
                    "checked": binding_stats.get("caller_checked", 0),
                    "ok": binding_stats.get("caller_ok", 0),
                    "codes": sorted(check_codes.get("caller_site") or set()),
                }
            )
            checks.append(
                {
                    "name": "object_identity",
                    "status": check_status("object_identity"),
                    "checked": binding_stats.get("object_checked", 0),
                    "ok": binding_stats.get("object_ok", 0),
                    "codes": sorted(check_codes.get("object_identity") or set()),
                }
            )
            checks.append(
                {
                    "name": "generation",
                    "status": check_status("generation"),
                    "checked": binding_stats.get("generation_checked", 0),
                    "ok": binding_stats.get("generation_ok", 0),
                    "codes": sorted(check_codes.get("generation") or set()),
                }
            )
            checks.append(
                {
                    "name": "source_offset",
                    "status": check_status("source_offset"),
                    "checked": binding_stats.get("source_offset_checked", 0),
                    "ok": binding_stats.get("source_offset_ok", 0),
                    "codes": sorted(check_codes.get("source_offset") or set()),
                }
            )
            checks.append(
                {
                    "name": "converted_offset",
                    "status": check_status("converted_offset"),
                    "checked": binding_stats.get("converted_offset_checked", 0),
                    "ok": binding_stats.get("converted_offset_ok", 0),
                    "codes": sorted(check_codes.get("converted_offset") or set()),
                }
            )
            checks.append(
                {
                    "name": "content_identity",
                    "status": check_status("content_identity"),
                    "checked": binding_stats.get("content_checked", 0),
                    "ok": binding_stats.get("content_ok", 0),
                    "length_checked": binding_stats.get("length_checked", 0),
                    "length_ok": binding_stats.get("length_ok", 0),
                    "codes": sorted(check_codes.get("content_identity") or set()),
                }
            )

    # Overall status.
    fail_codes = sorted({f["code"] for f in findings if f["severity"] == "FAIL"})
    unverified_codes = sorted({f["code"] for f in findings if f["severity"] == "UNVERIFIED"})
    all_codes = sorted(set(fail_codes) | set(unverified_codes))
    if tmodel["status"] != "VERIFIED":
        # A broken/incomplete trace cannot prove a candidate: keep the audit
        # fail-closed as UNVERIFIED even if candidate checks also failed.
        status = "UNVERIFIED"
        reason = (tmodel["issues"] or ["trace_unverified"])[0]
    elif fail_codes:
        status = "FAIL"
        reason = fail_codes[0]
    elif unverified_codes:
        status = "UNVERIFIED"
        reason = unverified_codes[0]
    else:
        status = "VERIFIED"
        reason = "binding_audit_verified"

    safe_candidate: dict[str, Any] | None = None
    if cand is not None:
        safe_bindings = []
        for binding in cand.get("bindings") or []:
            safe_bindings.append(
                {
                    "index": binding.get("index"),
                    "container": _safe_token(binding.get("container"), "container") or None,
                    "call_ref": _safe_detail_value("call_ref", binding.get("call_ref")) if binding.get("call_ref") is not None else None,
                    "seq": binding.get("seq"),
                    "tid": binding.get("tid"),
                    "caller_site": binding.get("caller_site"),
                    "logical_obj_id": binding.get("obj_key"),
                    "generation": _gen_display(binding.get("generation")) if binding.get("generation") is not None else None,
                    "input_bytes": binding.get("input_bytes"),
                    "source_offset": binding.get("source_offset"),
                    "converted_offset": binding.get("converted_offset"),
                    "content_id": _content_id(binding.get("content_digest")),
                    "source_id_ref": _digest_ref(binding.get("source_id")),
                }
            )
        safe_counters = {}
        for key, value in (cand.get("counters") or {}).items():
            safe_key = _safe_token(key, "counter")
            if not safe_key:
                continue
            safe_counters[safe_key] = _safe_detail_value(str(key), value)
        safe_candidate = {
            "format": cand.get("format"),
            "declared_complete": bool(cand.get("declared_complete")),
            "binding_count": len(cand.get("bindings") or []),
            "malformed_binding_count": len(cand.get("malformed_bindings") or []),
            "counters": safe_counters,
            "bindings": safe_bindings,
            "parse_issues": list(cand.get("parse_issues") or []),
        }

    hardcode_hunter = {
        "status": "FAIL" if hunter_hits else "CLEAN",
        "violation_count": sum(len(v) for v in hunter_hits.values()),
        "failure_codes": sorted(hunter_hits),
        "violations": [
            {
                "code": code,
                "match_count": len(hunter_hits[code]),
                "evidence": hunter_hits[code][:8],
            }
            for code in sorted(hunter_hits)
        ],
    }

    # De-duplicate repeated findings per code while keeping first few evidence entries.
    compacted: list[dict[str, Any]] = []
    seen_counts: Counter[str] = Counter()
    for finding in findings:
        code = finding["code"]
        seen_counts[code] += 1
        if seen_counts[code] <= 12:
            compacted.append(finding)
    if any(count > 12 for count in seen_counts.values()):
        compacted.append(
            {
                "code": "FINDINGS_TRUNCATED",
                "severity": "INFO",
                "message": "some repeated findings were truncated",
                "evidence": {"codes": sorted(code for code, count in seen_counts.items() if count > 12)},
            }
        )

    return {
        "schema": AUDIT_SCHEMA,
        "status": status,
        "ok": status == "VERIFIED",
        "reason": reason,
        "failure_codes": all_codes,
        "fail_codes": fail_codes,
        "unverified_codes": unverified_codes,
        "findings": compacted[:160],
        "checks": checks,
        "hardcode_hunter": hardcode_hunter,
        "trace": tmodel["report"],
        "candidate": safe_candidate,
        "redaction": {
            "policy": REDACTION_POLICY,
            "raw_text_included": False,
            "paths_omitted": True,
            "pixels_omitted": True,
            "output_whitelist_only": True,
        },
    }


def _parse_jsonl_records(text: str) -> tuple[list[tuple[int, Mapping[str, Any]]], list[int]]:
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
        if not isinstance(value, Mapping):
            malformed_lines.append(line_no)
            continue
        records.append((line_no, value))
    return records, malformed_lines


def audit_jsonl_text(trace_text: str, candidate: Any | None = None) -> dict[str, Any]:
    records, malformed_lines = _parse_jsonl_records(trace_text)
    return _audit_parsed(records, malformed_lines, candidate)


def audit_records(records: Iterable[Any], candidate: Any | None = None) -> dict[str, Any]:
    parsed: list[tuple[int, Mapping[str, Any]]] = []
    malformed_lines: list[int] = []
    for index, item in enumerate(records, 1):
        if isinstance(item, tuple) and len(item) == 2 and isinstance(item[1], Mapping):
            parsed.append((int(item[0]), item[1]))
        elif isinstance(item, Mapping):
            parsed.append((index, item))
        else:
            malformed_lines.append(index)
    return _audit_parsed(parsed, malformed_lines, candidate)


def audit_jsonl_file(trace_path: str | Path, candidate: Any | None = None) -> dict[str, Any]:
    text = Path(trace_path).read_text(encoding="utf-8")
    return audit_jsonl_text(text, candidate)


def audit_files(trace_path: str | Path, report_path: str | Path) -> dict[str, Any]:
    candidate = load_candidate_file(report_path)
    return audit_jsonl_file(trace_path, candidate)


def audit_report_file(trace_path: str | Path, report_path: str | Path) -> dict[str, Any]:
    return audit_files(trace_path, report_path)


def audit_binding_trace(trace_path_or_text: Any, candidate: Any | None = None) -> dict[str, Any]:
    """Convenience entry: accepts a path, JSONL text, or record list."""
    if isinstance(trace_path_or_text, (str, Path)):
        path = Path(trace_path_or_text)
        if isinstance(trace_path_or_text, str) and "\n" in trace_path_or_text:
            return audit_jsonl_text(trace_path_or_text, candidate)
        if path.exists():
            return audit_jsonl_file(path, candidate)
        if isinstance(trace_path_or_text, str):
            return audit_jsonl_text(trace_path_or_text, candidate)
    return audit_records(trace_path_or_text, candidate)


def audit_real_trace_file(
    trace_path: str | Path = REAL_TRACE_STORY2,
    candidate: Any | None = None,
) -> dict[str, Any]:
    """Read-only audit of the real desensitized story trace (or another trace)."""
    return audit_jsonl_file(trace_path, candidate)


# Convenient aliases.
audit_capture = audit_records
audit_trace = audit_jsonl_text
audit_trace_file = audit_jsonl_file
audit_binding_report = audit_files
load_candidate_report = load_candidate_file
parse_candidate_report = parse_candidate_text


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(
        description="Audit t18-ref-capture-v1 trace vs T39_REAL_REPORT / extended snapshot (redacted output)."
    )
    ap.add_argument("trace_pos", nargs="?", help="trace JSONL path")
    ap.add_argument("-t", "--trace", "-i", "--input", dest="trace_path", help="trace JSONL path")
    ap.add_argument("-r", "--report", "--candidate", dest="report_path", help="candidate report (text or JSON)")
    ap.add_argument("-o", "--out", help="write redacted JSON audit report to this path")
    ap.add_argument("--real-trace", action="store_true", help=f"use the real trace {REAL_TRACE_STORY2}")
    ap.add_argument(
        "--allow-unverified",
        action="store_true",
        help="return exit 0 even when audit is UNVERIFIED/FAIL",
    )
    args = ap.parse_args(argv)

    trace_path = args.trace_path or args.trace_pos or (REAL_TRACE_STORY2 if args.real_trace else None)
    if not trace_path:
        ap.error("trace JSONL path is required (or pass --real-trace)")
    try:
        candidate = load_candidate_file(args.report_path) if args.report_path else None
    except OSError as exc:
        print(f"t18_binding_audit: {exc}", file=sys.stderr)
        return 2
    try:
        report = audit_jsonl_file(trace_path, candidate)
    except OSError as exc:
        print(f"t18_binding_audit: {exc}", file=sys.stderr)
        return 2

    rendered = json.dumps(report, indent=2, sort_keys=True, ensure_ascii=False) + "\n"
    if args.out:
        try:
            out_path = Path(args.out)
            out_path.parent.mkdir(parents=True, exist_ok=True)
            out_path.write_text(rendered, encoding="utf-8")
        except OSError as exc:
            print(f"t18_binding_audit: {exc}", file=sys.stderr)
            return 2
    else:
        sys.stdout.write(rendered)
    if args.allow_unverified:
        return 0
    return 0 if report["ok"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
