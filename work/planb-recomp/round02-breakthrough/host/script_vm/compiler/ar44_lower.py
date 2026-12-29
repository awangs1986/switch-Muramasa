#!/usr/bin/env python3
"""AR44 offline typed IR lowering for real NSS bodies.

The lowerer consumes exactly two existing offline schemas:

* ``ar44_structure.index_unit`` for byte-exact declarations, statements,
  labels, PRE blocks, rejections and scope spans.
* ``ar44_link.link_units`` for exact-byte symbol candidates and call link
  state.

It does not parse expressions into executable plans, execute scripts, bind
symbols, rewrite source, or inspect any external asset.  Every emitted node
keeps the original-byte offsets and the structural parent relationships from
the index.  Definitions (chapter/scene/function/method/cut blocks) are never
flattened: each declaration owns its own body, while a parent body contains a
relocatable ``declaration_ref`` node at the declaration's source position.

Byte payloads (names, tags, argument slices and expression slices) are exposed
as lowercase hexadecimal strings.  The private result is JSON-safe; the summary
contains only fixed category names and numeric counts.  No raw source text is
decoded into the result.
"""

from __future__ import annotations

import bisect
import copy
import hashlib
import re
from typing import Any, Optional

try:  # direct script/test import (the existing compiler modules are flat modules)
    import ar44_link
    import ar44_structure
except ImportError:  # pragma: no cover - package-style import fallback
    from . import ar44_link  # type: ignore
    from . import ar44_structure  # type: ignore

FORMAT = "planb-ar44-lower-v1"
SUMMARY_FORMAT = "planb-ar44-lower-summary-v1"
STRUCTURE_FORMAT = "planb-ar44-structure-v1"
LINK_FORMAT = "planb-ar44-link-v1"

BLOCK_DECL_KINDS = frozenset({"chapter", "scene", "function", "method", "cut"})
VARIABLE_DECL_KINDS = frozenset({"var", "slot", "let", "declare", "const"})
SCRIPT_DECL_KINDS = frozenset({"function", "method"})
CONTROL_KINDS = frozenset(
    {"if", "else", "while", "for", "switch", "case", "default", "do"}
)
SUPPORTED_CONTROL_KINDS = frozenset({"if", "else", "while"})
CONDITION_KINDS = frozenset({"if", "while", "for", "switch", "case", "default"})
SUPPORTED_ASSIGNMENT_OPS = frozenset(
    {"=", "+=", "-=", "*=", "/=", "++", "--"}
)
SUPPORTED_SIMPLE_KINDS = frozenset({"return", "break", "continue", "goto"})
LINK_STATE_KEYS = getattr(
    ar44_link,
    "LINK_STATE_KEYS",
    (
        "dynamic",
        "missing_name",
        "candidate_script_unique_same_unit",
        "candidate_script_unique_cross_unit",
        "candidate_script_ambiguous",
        "candidate_engine_heuristic_only",
        "unresolved_no_candidate",
    ),
)
LINK_UNIQUE_SCRIPT_STATES = frozenset(
    {
        "candidate_script_unique_same_unit",
        "candidate_script_unique_cross_unit",
    }
)

_WS = frozenset((0x20, 0x09, 0x0B, 0x0C, 0x0A, 0x0D))
_NUMBER_RE = re.compile(
    rb"(?:0[xX][0-9A-Fa-f]+|[0-9]+(?:\.[0-9]+)?(?:[eE][+-]?[0-9]+)?)\Z"
)

__all__ = ["FORMAT", "SUMMARY_FORMAT", "lower_unit"]


def _sha256(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _line_starts(raw: bytes) -> list[int]:
    starts = [0]
    i = 0
    n = len(raw)
    while i < n:
        b = raw[i]
        if b == 0x0D:
            if i + 1 < n and raw[i + 1] == 0x0A:
                i += 2
            else:
                i += 1
            starts.append(i)
        elif b == 0x0A:
            i += 1
            starts.append(i)
        else:
            i += 1
    return starts


def _loc(line_starts: list[int], offset: int) -> tuple[int, int]:
    idx = bisect.bisect_right(line_starts, offset) - 1
    if idx < 0:
        idx = 0
    return idx + 1, offset - line_starts[idx] + 1


def _opt_int(value: Any) -> Optional[int]:
    if isinstance(value, bool) or not isinstance(value, int):
        return None
    return value


def _uniq_reasons(values: list[str]) -> list[str]:
    out: list[str] = []
    seen: set[str] = set()
    for value in values:
        if not isinstance(value, str) or not value:
            continue
        if value in seen:
            continue
        seen.add(value)
        out.append(value)
    return out


def _unit_length(raw: bytes, index: int, encoding: int) -> int:
    if index < 0 or index >= len(raw):
        return 0
    b = raw[index]
    if b < 0x80:
        return 1
    if encoding == 932 and 0xA1 <= b <= 0xDF:
        return 1
    if index + 1 >= len(raw):
        return 0
    trail = raw[index + 1]
    if encoding == 936:
        if (
            0x81 <= b <= 0xFE
            and 0x40 <= trail <= 0xFE
            and trail != 0x7F
        ):
            try:
                raw[index : index + 2].decode("gbk")
            except UnicodeDecodeError:
                return 0
            return 2
        return 0
    if (0x81 <= b <= 0x9F) or (0xE0 <= b <= 0xFC):
        if (0x40 <= trail <= 0x7E) or (0x80 <= trail <= 0xFC):
            try:
                raw[index : index + 2].decode("cp932")
            except UnicodeDecodeError:
                return 0
            return 2
    return 0


def _skip_line_comment(raw: bytes, start: int, end: int) -> int:
    i = start
    while i < end and raw[i] not in (0x0A, 0x0D):
        i += 1
    return i


def _skip_block_comment(
    raw: bytes, start: int, end: int, encoding: int
) -> tuple[int, bool]:
    i = start + 2
    depth = 1
    while i < end:
        b = raw[i]
        if b >= 0x80:
            ln = _unit_length(raw, i, encoding)
            i += ln if ln > 0 else 1
            continue
        if b == 0x2F and i + 1 < end and raw[i + 1] == 0x2A:
            depth += 1
            i += 2
            continue
        if b == 0x2A and i + 1 < end and raw[i + 1] == 0x2F:
            depth -= 1
            i += 2
            if depth == 0:
                return i, True
            continue
        i += 1
    return end, False


def _skip_string(
    raw: bytes, start: int, end: int, encoding: int
) -> tuple[int, bool]:
    quote = raw[start]
    i = start + 1
    while i < end:
        b = raw[i]
        if b in (0x0A, 0x0D):
            return i, False
        if b == 0x00:
            i += 1
            continue
        if b >= 0x80:
            ln = _unit_length(raw, i, encoding)
            i += ln if ln > 0 else 1
            continue
        if b == 0x5C:
            esc = i
            i += 1
            if i >= end:
                return esc + 1, False
            if raw[i] in (0x0A, 0x0D):
                return i, False
            if raw[i] >= 0x80:
                ln = _unit_length(raw, i, encoding)
                i += ln if ln > 0 else 1
            else:
                i += 1
            continue
        if b == quote:
            return i + 1, True
        i += 1
    return end, False


# ---------------------------------------------------------------------------
# Byte-exact region scanner (quotes, comments, multibyte and nesting aware)


def _scan_region(
    raw: bytes,
    start: Optional[int],
    end: Optional[int],
    encoding: int,
    split_top_commas: bool,
) -> dict[str, Any]:
    n = len(raw)
    if start is None:
        start = 0
    if end is None:
        end = start
    start = max(0, min(int(start), n))
    end = max(start, min(int(end), n))

    slots: list[dict[str, Any]] = []
    saw_comma = False
    slot_start = start
    sf: Optional[int] = None
    sl: Optional[int] = None
    smp = smb = smc = 0
    sunmatched = False
    sunstr = False
    suncom = False

    first: Optional[int] = None
    last: Optional[int] = None
    maxp = maxb = maxc = 0
    dp = db = dc = 0
    unmatched_close = False
    unterm_str = False
    unterm_com = False

    def append_slot(slot_end: int) -> None:
        slots.append(
            {
                "slot_start": slot_start,
                "slot_end": slot_end,
                "first": sf,
                "last": sl,
                "max_paren": smp,
                "max_bracket": smb,
                "max_brace": smc,
                "balanced": bool(
                    dp == 0 and db == 0 and dc == 0 and not sunmatched
                ),
                "unterminated_string": sunstr,
                "unterminated_comment": suncom,
            }
        )

    i = start
    while i < end:
        b = raw[i]
        if b in _WS:
            i += 1
            continue
        if b == 0x2F and i + 1 < end and raw[i + 1] == 0x2F:
            i = _skip_line_comment(raw, i, end)
            continue
        if b == 0x2F and i + 1 < end and raw[i + 1] == 0x2A:
            j, closed = _skip_block_comment(raw, i, end, encoding)
            if not closed:
                unterm_com = True
                suncom = True
            i = j
            continue
        if b in (0x22, 0x27):
            tok_start = i
            j, closed = _skip_string(raw, i, end, encoding)
            if not closed:
                unterm_str = True
                sunstr = True
            if first is None:
                first = tok_start
            if sf is None:
                sf = tok_start
            last = j
            sl = j
            i = j
            continue
        if b >= 0x80:
            ln = _unit_length(raw, i, encoding)
            if ln <= 0:
                ln = 1
            tok_start = i
            j = min(end, i + ln)
            if first is None:
                first = tok_start
            if sf is None:
                sf = tok_start
            last = j
            sl = j
            i = j
            continue
        if b == 0x28:  # '('
            dp += 1
            if dp > maxp:
                maxp = dp
            if dp > smp:
                smp = dp
            if first is None:
                first = i
            if sf is None:
                sf = i
            i += 1
            last = i
            sl = i
            continue
        if b == 0x29:  # ')'
            if dp > 0:
                dp -= 1
            else:
                unmatched_close = True
                sunmatched = True
            if first is None:
                first = i
            if sf is None:
                sf = i
            i += 1
            last = i
            sl = i
            continue
        if b == 0x5B:  # '['
            db += 1
            if db > maxb:
                maxb = db
            if db > smb:
                smb = db
            if first is None:
                first = i
            if sf is None:
                sf = i
            i += 1
            last = i
            sl = i
            continue
        if b == 0x5D:  # ']'
            if db > 0:
                db -= 1
            else:
                unmatched_close = True
                sunmatched = True
            if first is None:
                first = i
            if sf is None:
                sf = i
            i += 1
            last = i
            sl = i
            continue
        if b == 0x7B:  # '{'
            dc += 1
            if dc > maxc:
                maxc = dc
            if dc > smc:
                smc = dc
            if first is None:
                first = i
            if sf is None:
                sf = i
            i += 1
            last = i
            sl = i
            continue
        if b == 0x7D:  # '}'
            if dc > 0:
                dc -= 1
            else:
                unmatched_close = True
                sunmatched = True
            if first is None:
                first = i
            if sf is None:
                sf = i
            i += 1
            last = i
            sl = i
            continue
        if (
            b == 0x2C
            and split_top_commas
            and dp == 0
            and db == 0
            and dc == 0
        ):
            append_slot(i)
            i += 1
            slot_start = i
            sf = None
            sl = None
            smp = smb = smc = 0
            sunmatched = False
            sunstr = False
            suncom = False
            saw_comma = True
            continue
        # Any other significant byte (operators, names, numbers, ...).
        if first is None:
            first = i
        if sf is None:
            sf = i
        i += 1
        last = i
        sl = i

    if split_top_commas:
        if saw_comma or sf is not None:
            append_slot(end)
    else:
        slots = None

    balanced = bool(dp == 0 and db == 0 and dc == 0 and not unmatched_close)
    return {
        "first": first,
        "last": last,
        "max_paren": maxp,
        "max_bracket": maxb,
        "max_brace": maxc,
        "balanced": balanced,
        "unterminated_string": unterm_str,
        "unterminated_comment": unterm_com,
        "slots": slots if split_top_commas else None,
    }


def _scan_name(raw: bytes, start: int, end: int, encoding: int) -> int:
    i = start
    while i < end:
        b = raw[i]
        if b >= 0x80:
            ln = _unit_length(raw, i, encoding)
            if ln <= 0:
                break
            i += ln
            continue
        if (
            0x41 <= b <= 0x5A
            or 0x61 <= b <= 0x7A
            or 0x30 <= b <= 0x39
            or b == 0x5F
        ):
            i += 1
            continue
        break
    return i


def _classify_expr(
    raw: bytes, first: int, last: int, encoding: int
) -> str:
    if raw[first] in (0x22, 0x27):
        end, closed = _skip_string(raw, first, last, encoding)
        if end == last and closed:
            return "string"
    chunk = raw[first:last]
    if _NUMBER_RE.fullmatch(chunk):
        return "number"
    b = raw[first]
    if b in (0x24, 0x23):  # $ or #
        j = _scan_name(raw, first + 1, last, encoding)
        if j == last and j > first + 1:
            return "variable"
    if b == 0x40:  # @
        j = _scan_name(raw, first + 1, last, encoding)
        if j == last and j > first + 1:
            return "label_ref"
    if (
        0x41 <= b <= 0x5A
        or 0x61 <= b <= 0x7A
        or b == 0x5F
        or b >= 0x80
    ):
        j = _scan_name(raw, first, last, encoding)
        if j == last and j > first:
            if chunk in (b"true", b"false", b"null", b"NULL"):
                return "literal"
            return "identifier"
    return "expression"


def _expr_fields(
    raw: bytes,
    first: Optional[int],
    last: Optional[int],
    scan: dict[str, Any],
    encoding: int,
    line_starts: list[int],
) -> dict[str, Any]:
    if first is None or last is None or last <= first:
        return {
            "present": False,
            "missing": True,
            "src_start": None,
            "src_end": None,
            "expr_start": None,
            "expr_end": None,
            "byte_length": 0,
            "line": None,
            "column": None,
            "expr_hex": None,
            "raw_hex": None,
            "slice_sha256": None,
            "expr_sha256": None,
            "syntax": "missing",
            "nested": False,
            "has_nested_syntax": False,
            "nesting": {"paren": 0, "bracket": 0, "brace": 0},
            "balanced": bool(scan.get("balanced", True)),
            "unterminated_string": bool(
                scan.get("unterminated_string", False)
            ),
            "unterminated_comment": bool(
                scan.get("unterminated_comment", False)
            ),
            "for_expr_compile": {
                "present": False,
                "src_start": None,
                "src_end": None,
                "byte_length": 0,
                "slice_sha256": None,
                "syntax": "missing",
                "balanced": bool(scan.get("balanced", True)),
                "slice_complete": False,
            },
        }

    length = last - first
    maxp = int(scan.get("max_paren", 0))
    maxb = int(scan.get("max_bracket", 0))
    maxc = int(scan.get("max_brace", 0))
    nested = bool(maxp > 0 or maxb > 0 or maxc > 0)
    balanced = bool(scan.get("balanced", True))
    unterm_str = bool(scan.get("unterminated_string", False))
    unterm_com = bool(scan.get("unterminated_comment", False))
    syntax = _classify_expr(raw, first, last, encoding)
    if nested and syntax == "expression":
        syntax = "nested_expression"
    line, column = _loc(line_starts, first)
    digest = _sha256(raw[first:last])
    fields = {
        "present": True,
        "missing": False,
        "src_start": first,
        "src_end": last,
        "expr_start": first,
        "expr_end": last,
        "byte_length": length,
        "line": line,
        "column": column,
        "expr_hex": raw[first:last].hex(),
        "raw_hex": raw[first:last].hex(),
        "slice_sha256": digest,
        "expr_sha256": digest,
        "syntax": syntax,
        "nested": nested,
        "has_nested_syntax": nested,
        "nesting": {"paren": maxp, "bracket": maxb, "brace": maxc},
        "balanced": balanced,
        "unterminated_string": unterm_str,
        "unterminated_comment": unterm_com,
        "for_expr_compile": {
            "present": True,
            "src_start": first,
            "src_end": last,
            "byte_length": length,
            "slice_sha256": digest,
            "syntax": syntax,
            "balanced": balanced,
            "slice_complete": bool(
                balanced and not unterm_str and not unterm_com
            ),
        },
    }
    return fields


def _make_expr_descriptor(
    raw: bytes,
    start: Optional[int],
    end: Optional[int],
    encoding: int,
    line_starts: list[int],
) -> dict[str, Any]:
    scan = _scan_region(raw, start, end, encoding, False)
    fields = _expr_fields(
        raw, scan["first"], scan["last"], scan, encoding, line_starts
    )
    fields["slot_start"] = start
    fields["slot_end"] = end
    return fields


def _find_call_lparen(
    raw: bytes, start: int, end: int, encoding: int
) -> Optional[int]:
    i = start
    while i < end:
        b = raw[i]
        if b in _WS:
            i += 1
            continue
        if b == 0x2F and i + 1 < end and raw[i + 1] == 0x2F:
            i = _skip_line_comment(raw, i, end)
            continue
        if b == 0x2F and i + 1 < end and raw[i + 1] == 0x2A:
            i, _ = _skip_block_comment(raw, i, end, encoding)
            continue
        if b in (0x22, 0x27):
            i, _ = _skip_string(raw, i, end, encoding)
            continue
        if b >= 0x80:
            ln = _unit_length(raw, i, encoding)
            i += ln if ln > 0 else 1
            continue
        if b == 0x28:
            return i
        i += 1
    return None


def _find_matching_paren(
    raw: bytes, open_pos: int, limit: int, encoding: int
) -> Optional[int]:
    depth = 1
    i = open_pos + 1
    while i < limit:
        b = raw[i]
        if b in _WS:
            i += 1
            continue
        if b == 0x2F and i + 1 < limit and raw[i + 1] == 0x2F:
            i = _skip_line_comment(raw, i, limit)
            continue
        if b == 0x2F and i + 1 < limit and raw[i + 1] == 0x2A:
            i, _ = _skip_block_comment(raw, i, limit, encoding)
            continue
        if b in (0x22, 0x27):
            i, _ = _skip_string(raw, i, limit, encoding)
            continue
        if b >= 0x80:
            ln = _unit_length(raw, i, encoding)
            i += ln if ln > 0 else 1
            continue
        if b == 0x28:
            depth += 1
            i += 1
            continue
        if b == 0x29:
            depth -= 1
            if depth == 0:
                return i
            i += 1
            continue
        i += 1
    return None


def _find_assignment_operator(
    raw: bytes, start: int, end: int, encoding: int
) -> Optional[tuple[int, int]]:
    i = start
    dp = db = dc = 0
    while i < end:
        b = raw[i]
        if b in _WS:
            i += 1
            continue
        if b == 0x2F and i + 1 < end and raw[i + 1] == 0x2F:
            i = _skip_line_comment(raw, i, end)
            continue
        if b == 0x2F and i + 1 < end and raw[i + 1] == 0x2A:
            i, _ = _skip_block_comment(raw, i, end, encoding)
            continue
        if b in (0x22, 0x27):
            i, _ = _skip_string(raw, i, end, encoding)
            continue
        if b >= 0x80:
            ln = _unit_length(raw, i, encoding)
            i += ln if ln > 0 else 1
            continue
        if b == 0x28:
            dp += 1
            i += 1
            continue
        if b == 0x29:
            if dp > 0:
                dp -= 1
            i += 1
            continue
        if b == 0x5B:
            db += 1
            i += 1
            continue
        if b == 0x5D:
            if db > 0:
                db -= 1
            i += 1
            continue
        if b == 0x7B:
            dc += 1
            i += 1
            continue
        if b == 0x7D:
            if dc > 0:
                dc -= 1
            i += 1
            continue
        if dp == 0 and db == 0 and dc == 0:
            three = raw[i : i + 3]
            if three in (b"<<=", b">>="):
                return i, i + 3
            two = raw[i : i + 2]
            if two in (
                b"+=",
                b"-=",
                b"*=",
                b"/=",
                b"%=",
                b"&=",
                b"|=",
                b"^=",
                b"++",
                b"--",
            ):
                return i, i + 2
            if two in (
                b"==",
                b"!=",
                b"<=",
                b">=",
                b"&&",
                b"||",
                b"->",
                b"::",
                b"..",
                b"<<",
                b">>",
            ):
                i += 2
                continue
            if b == 0x3D:  # '='
                return i, i + 1
        i += 1
    return None


def _lower_call_args(
    stmt: dict[str, Any],
    raw: bytes,
    encoding: int,
    line_starts: list[int],
) -> tuple[list[dict[str, Any]], dict[str, Any]]:
    start = _opt_int(stmt.get("src_start"))
    end = _opt_int(stmt.get("src_end"))
    if start is None or end is None or start < 0 or end > len(raw) or end < start:
        return [], {
            "lparen_start": None,
            "lparen_end": None,
            "rparen_start": None,
            "rparen_end": None,
            "content_start": None,
            "content_end": None,
            "argument_list_closed": False,
            "arg_slot_count": 0,
            "missing_argument_count": 0,
            "nested_argument_count": 0,
            "reasons": ["invalid_call_span"],
        }

    lp = _find_call_lparen(raw, start, end, encoding)
    if lp is None:
        return [], {
            "lparen_start": None,
            "lparen_end": None,
            "rparen_start": None,
            "rparen_end": None,
            "content_start": None,
            "content_end": None,
            "argument_list_closed": False,
            "arg_slot_count": 0,
            "missing_argument_count": 0,
            "nested_argument_count": 0,
            "reasons": ["missing_argument_list"],
        }

    rp = _find_matching_paren(raw, lp, end, encoding)
    content_start = lp + 1
    content_end = rp if rp is not None else end
    scan = _scan_region(raw, content_start, content_end, encoding, True)
    split_slots = scan.get("slots") or []

    args: list[dict[str, Any]] = []
    missing_count = 0
    nested_count = 0
    unbalanced = False
    for index, slot in enumerate(split_slots):
        slot_start = slot["slot_start"]
        slot_end = slot["slot_end"]
        descriptor = _make_expr_descriptor(
            raw, slot_start, slot_end, encoding, line_starts
        )
        arg = dict(descriptor)
        arg.update(
            {
                "index": index,
                "arg_index": index,
                "slot_index": index,
                "arg_hex": descriptor.get("expr_hex"),
                "raw_hex": descriptor.get("expr_hex"),
                "slot_start": slot_start,
                "slot_end": slot_end,
                "slot_byte_length": slot_end - slot_start,
                "slot_hex": raw[slot_start:slot_end].hex(),
                "slot_sha256": _sha256(raw[slot_start:slot_end]),
            }
        )
        if not arg["present"]:
            missing_count += 1
        if arg["nested"]:
            nested_count += 1
        if (
            not arg["balanced"]
            or arg["unterminated_string"]
            or arg["unterminated_comment"]
        ):
            unbalanced = True
        args.append(arg)

    reasons: list[str] = []
    if rp is None:
        reasons.append("unclosed_argument_list")
    else:
        trailing = _scan_region(raw, rp + 1, end, encoding, False)
        if trailing["first"] is not None:
            reasons.append("trailing_tokens_after_call")
    if scan.get("unterminated_string"):
        reasons.append("unterminated_string")
    if scan.get("unterminated_comment"):
        reasons.append("unterminated_comment")
    if unbalanced:
        reasons.append("malformed_argument_syntax")
    if missing_count:
        reasons.append("missing_call_argument")
    declared_count = _opt_int(stmt.get("arg_count"))
    if declared_count is not None and declared_count != len(args):
        reasons.append("arg_count_mismatch")

    meta = {
        "lparen_start": lp,
        "lparen_end": lp + 1,
        "rparen_start": rp,
        "rparen_end": (rp + 1) if rp is not None else None,
        "content_start": content_start,
        "content_end": content_end,
        "argument_list_closed": rp is not None,
        "arg_slot_count": len(args),
        "missing_argument_count": missing_count,
        "nested_argument_count": nested_count,
        "reasons": _uniq_reasons(reasons),
    }
    return args, meta


def _lower_condition(
    stmt: dict[str, Any],
    raw: bytes,
    encoding: int,
    line_starts: list[int],
) -> dict[str, Any]:
    kind = stmt.get("kind") if isinstance(stmt.get("kind"), str) else "unknown"
    has_if = bool(stmt.get("has_if", False))
    cstart = _opt_int(stmt.get("condition_start"))
    cend = _opt_int(stmt.get("condition_end"))

    base: dict[str, Any] = {
        "kind": "condition",
        "statement_kind": kind,
        "present": False,
        "missing": True,
        "condition_start": cstart,
        "condition_end": cend,
        "paren_start": None,
        "paren_end": None,
        "grouped": False,
        "src_start": None,
        "src_end": None,
        "expr_start": None,
        "expr_end": None,
        "byte_length": 0,
        "line": None,
        "column": None,
        "expr_hex": None,
        "raw_hex": None,
        "slice_sha256": None,
        "expr_sha256": None,
        "syntax": "missing",
        "nested": False,
        "has_nested_syntax": False,
        "nesting": {"paren": 0, "bracket": 0, "brace": 0},
        "balanced": True,
        "unterminated_string": False,
        "unterminated_comment": False,
        "for_expr_compile": {
            "present": False,
            "src_start": None,
            "src_end": None,
            "byte_length": 0,
            "slice_sha256": None,
            "syntax": "missing",
            "balanced": True,
            "slice_complete": False,
        },
    }
    if (
        cstart is None
        or cend is None
        or cstart < 0
        or cend > len(raw)
        or cend <= cstart
    ):
        return base

    scan = _scan_region(raw, cstart, cend, encoding, False)
    ts, te = scan["first"], scan["last"]
    if ts is None or te is None or te <= ts:
        base["balanced"] = bool(scan.get("balanced", True))
        base["unterminated_string"] = bool(
            scan.get("unterminated_string", False)
        )
        base["unterminated_comment"] = bool(
            scan.get("unterminated_comment", False)
        )
        return base

    inner_scan = scan
    inner_first, inner_last = ts, te
    grouped = False
    group_kinds = ("if", "while", "for", "switch")
    if (
        kind in group_kinds or (kind == "else" and has_if)
    ) and raw[ts] == 0x28:
        close = _find_matching_paren(raw, ts, te, encoding)
        if close is not None and close == te - 1:
            grouped = True
            inner_scan = _scan_region(raw, ts + 1, close, encoding, False)
            inner_first = inner_scan["first"]
            inner_last = inner_scan["last"]
            if inner_first is None or inner_last is None:
                base.update(
                    {
                        "paren_start": ts,
                        "paren_end": te,
                        "grouped": True,
                        "balanced": bool(inner_scan.get("balanced", True)),
                        "unterminated_string": bool(
                            inner_scan.get("unterminated_string", False)
                        ),
                        "unterminated_comment": bool(
                            inner_scan.get("unterminated_comment", False)
                        ),
                    }
                )
                return base

    fields = _expr_fields(
        raw, inner_first, inner_last, inner_scan, encoding, line_starts
    )
    base.update(fields)
    base["kind"] = "condition"
    base["statement_kind"] = kind
    base["condition_start"] = cstart
    base["condition_end"] = cend
    base["paren_start"] = ts if grouped else None
    base["paren_end"] = te if grouped else None
    base["grouped"] = grouped
    return base


def _lower_assignment_parts(
    stmt: dict[str, Any],
    raw: bytes,
    encoding: int,
    line_starts: list[int],
) -> tuple[dict[str, Any], list[str]]:
    reasons: list[str] = []
    start = _opt_int(stmt.get("src_start"))
    end = _opt_int(stmt.get("src_end"))
    if start is None or end is None or start < 0 or end > len(raw) or end < start:
        return {
            "operator_start": None,
            "operator_end": None,
            "operator_actual": None,
            "operator_hex": None,
            "target_start": None,
            "target_end": None,
            "lhs_start": None,
            "lhs_end": None,
            "rhs": _make_expr_descriptor(raw, 0, 0, encoding, line_starts),
            "rhs_start": None,
            "rhs_end": None,
            "rhs_byte_length": 0,
            "rhs_hex": None,
            "rhs_sha256": None,
            "reasons": ["invalid_assignment_span"],
        }, ["invalid_assignment_span"]

    op = _find_assignment_operator(raw, start, end, encoding)
    op_start: Optional[int] = None
    op_end: Optional[int] = None
    if op is None:
        reasons.append("assignment_operator_not_found")
    else:
        op_start, op_end = op

    target_hex = stmt.get("target_hex")
    target_start: Optional[int] = None
    target_end: Optional[int] = None
    if isinstance(target_hex, str) and target_hex:
        try:
            target_bytes = bytes.fromhex(target_hex)
        except ValueError:
            reasons.append("invalid_target_hex")
        else:
            length = len(target_bytes)
            if length > 0 and start + length <= end:
                target_start = start
                target_end = start + length
                if raw[target_start:target_end] != target_bytes:
                    reasons.append("assignment_target_mismatch")
    else:
        reasons.append("missing_assignment_target")

    op_declared = stmt.get("operator")
    op_declared = op_declared if isinstance(op_declared, str) else None
    op_actual: Optional[str] = None
    if op_start is not None and op_end is not None:
        op_actual = raw[op_start:op_end].decode("ascii", "replace")
    if op_declared is None and op_actual is not None:
        op_declared = op_actual
    if (
        op_declared is not None
        and op_actual is not None
        and op_declared != op_actual
    ):
        reasons.append("assignment_operator_mismatch")
    if op_declared not in SUPPORTED_ASSIGNMENT_OPS:
        reasons.append("unsupported_assignment_operator")

    lhs_start: Optional[int] = None
    lhs_end: Optional[int] = None
    if op_start is not None:
        lhs_scan = _scan_region(raw, start, op_start, encoding, False)
        lhs_start = lhs_scan["first"]
        lhs_end = lhs_scan["last"]
        if target_end is not None and op_start > target_end:
            extra = _scan_region(raw, target_end, op_start, encoding, False)
            if extra["first"] is not None:
                reasons.append("complex_assignment_target")

    rhs_start_pos = op_end if op_end is not None else end
    rhs = _make_expr_descriptor(
        raw, rhs_start_pos, end, encoding, line_starts
    )
    if op_declared in ("++", "--"):
        if rhs["present"]:
            reasons.append("unexpected_assignment_rhs")
    else:
        if not rhs["present"]:
            reasons.append("missing_assignment_rhs")
        elif (
            not rhs["balanced"]
            or rhs["unterminated_string"]
            or rhs["unterminated_comment"]
        ):
            reasons.append("malformed_assignment_rhs")

    op_hex = (
        raw[op_start:op_end].hex()
        if op_start is not None and op_end is not None
        else None
    )
    fields = {
        "operator_start": op_start,
        "operator_end": op_end,
        "operator_actual": op_actual,
        "operator_hex": op_hex,
        "target_start": target_start,
        "target_end": target_end,
        "lhs_start": lhs_start,
        "lhs_end": lhs_end,
        "rhs": rhs,
        "rhs_start": rhs.get("src_start"),
        "rhs_end": rhs.get("src_end"),
        "rhs_byte_length": rhs.get("byte_length", 0),
        "rhs_hex": rhs.get("expr_hex"),
        "rhs_sha256": rhs.get("slice_sha256"),
        "reasons": _uniq_reasons(reasons),
    }
    return fields, _uniq_reasons(reasons)


def _lower_initializer_parts(
    decl: dict[str, Any],
    raw: bytes,
    encoding: int,
    line_starts: list[int],
) -> tuple[dict[str, Any], list[str]]:
    reasons: list[str] = []
    hs = _opt_int(decl.get("header_start"))
    he = _opt_int(decl.get("header_end"))
    has_init = bool(decl.get("has_initializer", False))
    if hs is None or he is None or hs < 0 or he > len(raw) or he < hs:
        missing = _make_expr_descriptor(raw, 0, 0, encoding, line_starts)
        return {
            "has_initializer": has_init,
            "initializer_operator": decl.get("operator"),
            "initializer_operator_start": None,
            "initializer_operator_end": None,
            "initializer_operator_hex": None,
            "initializer": missing,
            "initializer_start": None,
            "initializer_end": None,
            "initializer_hex": None,
            "initializer_sha256": None,
        }, ["invalid_declaration_header"]

    op = _find_assignment_operator(raw, hs, he, encoding)
    op_start: Optional[int] = None
    op_end: Optional[int] = None
    if op is not None:
        op_start, op_end = op
    op_declared = decl.get("operator")
    op_declared = op_declared if isinstance(op_declared, str) else None
    op_actual: Optional[str] = None
    if op_start is not None and op_end is not None:
        op_actual = raw[op_start:op_end].decode("ascii", "replace")
    if op_declared is None and op_actual is not None:
        op_declared = op_actual
    if (
        op_declared is not None
        and op_actual is not None
        and op_declared != op_actual
    ):
        reasons.append("initializer_operator_mismatch")

    if not has_init:
        reasons.append("missing_initializer")
        rhs = _make_expr_descriptor(raw, he, he, encoding, line_starts)
    else:
        if op_start is None or op_end is None:
            reasons.append("initializer_operator_not_found")
            rhs = _make_expr_descriptor(raw, he, he, encoding, line_starts)
        else:
            rhs = _make_expr_descriptor(
                raw, op_end, he, encoding, line_starts
            )
        if op_declared != "=":
            reasons.append("unsupported_declaration_operator")
        if not rhs["present"]:
            reasons.append("missing_initializer_rhs")
        elif (
            not rhs["balanced"]
            or rhs["unterminated_string"]
            or rhs["unterminated_comment"]
        ):
            reasons.append("malformed_initializer_rhs")

    fields = {
        "has_initializer": has_init,
        "initializer_operator": op_declared,
        "initializer_operator_start": op_start,
        "initializer_operator_end": op_end,
        "initializer_operator_hex": (
            raw[op_start:op_end].hex()
            if op_start is not None and op_end is not None
            else None
        ),
        "initializer": rhs,
        "initializer_start": rhs.get("src_start"),
        "initializer_end": rhs.get("src_end"),
        "initializer_hex": rhs.get("expr_hex"),
        "initializer_sha256": rhs.get("slice_sha256"),
    }
    return fields, _uniq_reasons(reasons)


def _keyword_operand(
    stmt: dict[str, Any],
    raw: bytes,
    encoding: int,
    line_starts: list[int],
) -> dict[str, Any]:
    start = _opt_int(stmt.get("src_start"))
    end = _opt_int(stmt.get("src_end"))
    if start is None or end is None or start < 0 or end > len(raw) or end < start:
        return _make_expr_descriptor(raw, 0, 0, encoding, line_starts)
    kind = stmt.get("kind")
    kw = (
        kind.encode("ascii", "ignore")
        if isinstance(kind, str)
        else b""
    )
    if kw and raw[start : start + len(kw)] == kw:
        pos = start + len(kw)
    else:
        i = start
        while i < end:
            b = raw[i]
            if b >= 0x80:
                ln = _unit_length(raw, i, encoding)
                i += ln if ln > 0 else 1
            elif 0x41 <= b <= 0x5A or 0x61 <= b <= 0x7A or b == 0x5F:
                i += 1
            else:
                break
        pos = i if i > start else start
    return _make_expr_descriptor(raw, pos, end, encoding, line_starts)


def _candidate_ref(candidate: dict[str, Any]) -> dict[str, Any]:
    keys = (
        "candidate_kind",
        "proven",
        "source_evidence",
        "definition_id",
        "unit_ordinal",
        "unit_source_sha256",
        "declaration_index",
        "declaration_order",
        "scope_id",
        "scope_relation",
        "kind",
        "name_hex",
        "name_sha256",
        "param_count",
        "arity_match",
        "definition_status",
        "closed",
        "has_body",
        "duplicate_name_count",
        "duplicate_name",
    )
    return {key: candidate.get(key) for key in keys}


def lower_unit(ordinal: int, raw: bytes, encoding: int) -> dict[str, Any]:
    """Lower one real-NSS byte unit into relocatable typed IR per declaration.

    ``ordinal`` is the caller's unit identity, ``raw`` is the original CP936 or
    CP932 byte unit, and ``encoding`` is 936 or 932.  The returned dictionary is
    JSON-safe.  Unsupported constructs are explicitly flagged, unresolved calls
    are kept separate from linked candidates, and no execution/binding readiness
    is claimed.
    """
    if isinstance(ordinal, bool) or not isinstance(ordinal, int):
        raise TypeError("unit ordinal must be an integer")
    if not isinstance(raw, (bytes, bytearray, memoryview)):
        raise TypeError("raw must be bytes-like")
    raw = bytes(raw)

    indexed = ar44_structure.index_unit(raw, encoding)
    link_result, link_summary = ar44_link.link_units([(ordinal, indexed)])
    line_starts = _line_starts(raw)

    def _span_fields(rec: dict[str, Any]) -> tuple[int, int]:
        start = _opt_int(rec.get("src_start"))
        end = _opt_int(rec.get("src_end"))
        n = len(raw)
        if start is None:
            start = 0
        if end is None:
            end = start
        start = max(0, min(start, n))
        end = max(start, min(end, n))
        return start, end

    def _entity_sort_key(
        rec: dict[str, Any], etype: str, key: tuple[str, int]
    ) -> tuple[int, int, int, int]:
        order = _opt_int(rec.get("order"))
        if order is None:
            order = 1 << 60
        start = _opt_int(rec.get("src_start"))
        if start is None:
            start = 0
        type_rank = {"decl": 0, "stmt": 1, "pre": 2, "label": 3}.get(etype, 4)
        return (order, start, type_rank, key[1])

    declarations_index = indexed.get("declarations", [])
    statements_index = indexed.get("statements", [])
    pre_index = indexed.get("pre_blocks", [])
    labels_index = indexed.get("labels", [])

    decl_by_index: dict[int, dict[str, Any]] = {}
    stmt_by_index: dict[int, dict[str, Any]] = {}
    for pos, decl in enumerate(declarations_index):
        if not isinstance(decl, dict):
            continue
        idx = _opt_int(decl.get("index"))
        if idx is None:
            idx = pos
        decl_by_index[idx] = decl
    for pos, stmt in enumerate(statements_index):
        if not isinstance(stmt, dict):
            continue
        idx = _opt_int(stmt.get("index"))
        if idx is None:
            idx = pos
        stmt_by_index[idx] = stmt

    entities: list[tuple[tuple[str, int], str, dict[str, Any]]] = []
    for idx, decl in decl_by_index.items():
        entities.append((("decl", idx), "decl", decl))
    for idx, stmt in stmt_by_index.items():
        entities.append((("stmt", idx), "stmt", stmt))
    for pos, pre in enumerate(pre_index):
        if not isinstance(pre, dict):
            continue
        idx = _opt_int(pre.get("index"))
        if idx is None:
            idx = pos
        entities.append((("pre", idx), "pre", pre))
    for pos, label in enumerate(labels_index):
        if not isinstance(label, dict):
            continue
        entities.append((("label", pos), "label", label))

    ordered_entities = sorted(
        entities, key=lambda item: _entity_sort_key(item[2], item[1], item[0])
    )
    node_ids: dict[tuple[str, int], int] = {
        key: node_id
        for node_id, (key, _etype, _rec) in enumerate(ordered_entities)
    }

    def _normalize_parents(
        key: tuple[str, int], etype: str, rec: dict[str, Any]
    ) -> tuple[Optional[int], Optional[int], list[str]]:
        pd = _opt_int(rec.get("parent_decl"))
        ps = _opt_int(rec.get("parent_statement"))
        issues: list[str] = []
        if pd is not None and pd not in decl_by_index:
            pd = None
            issues.append("parent_decl_missing")
        if ps is not None and ps not in stmt_by_index:
            ps = None
            issues.append("parent_statement_missing")
        if etype == "stmt":
            own_idx = _opt_int(rec.get("index"))
            if ps is not None and ps == own_idx:
                ps = None
                issues.append("parent_statement_cycle")
            elif ps is not None:
                seen = set()
                if own_idx is not None:
                    seen.add(own_idx)
                cur: Optional[int] = ps
                while cur is not None:
                    if cur in seen:
                        ps = None
                        issues.append("parent_statement_cycle")
                        break
                    seen.add(cur)
                    parent_stmt = stmt_by_index.get(cur)
                    if parent_stmt is None:
                        ps = None
                        issues.append("parent_statement_missing")
                        break
                    cur = _opt_int(parent_stmt.get("parent_statement"))
        if etype == "decl" and pd is not None:
            own_idx = _opt_int(rec.get("index"))
            seen = set()
            if own_idx is not None:
                seen.add(own_idx)
            cur_pd: Optional[int] = pd
            while cur_pd is not None:
                if cur_pd in seen:
                    pd = None
                    issues.append("parent_decl_cycle")
                    break
                seen.add(cur_pd)
                parent_decl = decl_by_index.get(cur_pd)
                if parent_decl is None:
                    pd = None
                    issues.append("parent_decl_missing")
                    break
                cur_pd = _opt_int(parent_decl.get("parent_decl"))
        return pd, ps, issues

    norm_map: dict[tuple[str, int], tuple[Optional[int], Optional[int], list[str]]] = {}
    for key, etype, rec in entities:
        norm_map[key] = _normalize_parents(key, etype, rec)

    stmt_parent_decl: dict[int, Optional[int]] = {}
    for idx in stmt_by_index:
        stmt_parent_decl[idx] = norm_map[("stmt", idx)][0]

    def _group_key(key: tuple[str, int]) -> tuple[Optional[int], Optional[int]]:
        pd, ps, _ = norm_map[key]
        if ps is not None and ps in stmt_parent_decl:
            return (stmt_parent_decl[ps], ps)
        return (pd, None)

    groups: dict[
        tuple[Optional[int], Optional[int]],
        list[tuple[tuple[int, int, int, int], tuple[str, int]]],
    ] = {}
    for key, etype, rec in ordered_entities:
        gkey = _group_key(key)
        groups.setdefault(gkey, []).append(
            (_entity_sort_key(rec, etype, key), key)
        )
    for items in groups.values():
        items.sort(key=lambda item: item[0])

    link_by_stmt: dict[int, dict[str, Any]] = {}
    for call in link_result.get("calls", []):
        stmt_idx = _opt_int(call.get("statement_index"))
        if stmt_idx is not None:
            link_by_stmt[stmt_idx] = call

    built_nodes: dict[tuple[str, int], dict[str, Any]] = {}
    visiting_keys: set[tuple[str, int]] = set()
    decl_records: dict[int, dict[str, Any]] = {}
    building_decls: set[int] = set()

    def _common_for(
        key: tuple[str, int], rec: dict[str, Any]
    ) -> dict[str, Any]:
        pd, ps, issues = norm_map[key]
        start, end = _span_fields(rec)
        line = _opt_int(rec.get("line"))
        column = _opt_int(rec.get("column"))
        if line is None or column is None:
            line, column = _loc(line_starts, start)
        node = {
            "node_id": node_ids[key],
            "unit_ordinal": ordinal,
            "index": _opt_int(rec.get("index")),
            "order": rec.get("order"),
            "src_start": start,
            "src_end": end,
            "byte_length": end - start,
            "line": line,
            "column": column,
            "scope_id": rec.get("scope_id"),
            "scope_kind": rec.get("scope_kind"),
            "scope_depth": rec.get("scope_depth"),
            "parent_decl": pd,
            "parent_statement": ps,
            "source_status": rec.get("status"),
            "slice_sha256": _sha256(raw[start:end]),
        }
        if issues:
            node["hierarchy_issues"] = list(issues)
        return node

    def _finish_node(
        node: dict[str, Any],
        reasons: list[str],
        children: Optional[list[dict[str, Any]]] = None,
        container: bool = False,
        self_complete: bool = True,
    ) -> dict[str, Any]:
        all_reasons = _uniq_reasons(reasons)
        if children is not None:
            node["body"] = children
            if children and not container:
                all_reasons = _uniq_reasons(
                    all_reasons + ["unexpected_children"]
                )
            if container and any(
                not child.get("supported", False) for child in children
            ):
                all_reasons = _uniq_reasons(
                    all_reasons + ["body_contains_unsupported_nodes"]
                )
        supported = not all_reasons
        node["supported"] = supported
        node["unsupported"] = not supported
        node["unsupported_reasons"] = all_reasons
        complete = bool(
            supported
            and self_complete
            and all(
                child.get("lowering_complete", False)
                for child in (children or [])
            )
        )
        node["lowering_complete"] = complete
        node["ready"] = False
        node["lower_status"] = "lowered" if supported else "unsupported"
        return node

    def _base_reasons(
        rec: dict[str, Any], issues: list[str]
    ) -> list[str]:
        reasons: list[str] = list(issues)
        status = rec.get("status")
        if status == "rejected":
            reasons.append("statement_rejected")
            if isinstance(rec.get("reason"), str):
                reasons.append(rec["reason"])
        elif status == "unknown":
            if isinstance(rec.get("reason"), str):
                reasons.append(rec["reason"])
            else:
                reasons.append("statement_unknown")
        return _uniq_reasons(reasons)

    def _lower_call_node(
        key: tuple[str, int], stmt: dict[str, Any]
    ) -> dict[str, Any]:
        node = _common_for(key, stmt)
        node.update(
            {
                "node_kind": "call",
                "kind": "call",
                "ir_kind": "call",
                "source_kind": "call",
                "statement_index": _opt_int(stmt.get("index")),
                "callee_hex": stmt.get("callee_hex"),
                "callee_sha256": stmt.get("callee_sha256"),
                "arg_count": stmt.get("arg_count"),
                "resolution": stmt.get("resolution"),
                "source_resolution": stmt.get("resolution"),
                "source_callee_kind": stmt.get("callee_kind"),
                "source_reason": stmt.get("reason"),
                "is_dynamic_source": bool(stmt.get("is_dynamic", False)),
            }
        )
        for field in (
            "header_start",
            "header_end",
            "terminator_end",
        ):
            if field in stmt:
                node[field] = stmt[field]

        args, meta = _lower_call_args(stmt, raw, encoding, line_starts)
        node["args"] = args
        node["argument_count"] = len(args)
        node.update(meta)
        node["arg_slot_count"] = len(args)
        node["missing_argument_count"] = meta.get(
            "missing_argument_count", 0
        )
        node["nested_argument_count"] = meta.get(
            "nested_argument_count", 0
        )
        reasons = _base_reasons(stmt, norm_map[key][2])
        reasons.extend(meta.get("reasons", []))
        if not isinstance(stmt.get("callee_hex"), str) or not stmt.get(
            "callee_hex"
        ):
            reasons.append("missing_callee")

        lc = link_by_stmt.get(node.get("statement_index"))
        if lc is not None:
            node["link_state"] = lc.get("link_state")
            node["source_resolution"] = lc.get("source_resolution")
            node["source_callee_kind"] = lc.get("source_callee_kind")
            node["source_unresolved"] = bool(lc.get("source_unresolved"))
            node["source_engine_heuristic"] = bool(
                lc.get("source_engine_heuristic")
            )
            node["source_statement_status"] = lc.get(
                "source_statement_status"
            )
            node["requires_review"] = bool(lc.get("requires_review"))
            node["binding_status"] = lc.get("binding_status", "not_bound")
            node["link_candidate_count"] = lc.get("candidate_count")
            node["script_candidate_count"] = lc.get(
                "script_candidate_count"
            )
            node["heuristic_candidate_count"] = lc.get(
                "heuristic_candidate_count"
            )
            node["same_unit_candidate_count"] = lc.get(
                "same_unit_candidate_count"
            )
            node["cross_unit_candidate_count"] = lc.get(
                "cross_unit_candidate_count"
            )
            node["ambiguous"] = bool(lc.get("ambiguous"))
            node["engine_heuristic_candidate"] = bool(
                lc.get("engine_heuristic_candidate")
            )
            node["engine_heuristic_superseded"] = bool(
                lc.get("engine_heuristic_superseded")
            )
            node["engine_heuristic_collision"] = bool(
                lc.get("engine_heuristic_collision")
            )
            node["candidates"] = copy.deepcopy(lc.get("candidates", []))
            node["arity"] = copy.deepcopy(lc.get("arity"))
            node["call_id"] = _opt_int(lc.get("call_id")) or 0
            link_is_dynamic = bool(lc.get("is_dynamic"))
            missing_name = bool(lc.get("missing_name"))
            link_state = lc.get("link_state")
            script_count = _opt_int(lc.get("script_candidate_count")) or 0
            dynamic_reason = lc.get("dynamic_reason")
            source_reason = stmt.get("reason")
            source_resolution = lc.get("source_resolution")
        else:
            node["link_state"] = "unresolved_no_candidate"
            node["source_resolution"] = stmt.get("resolution")
            node["source_callee_kind"] = stmt.get("callee_kind")
            node["source_unresolved"] = True
            node["source_engine_heuristic"] = False
            node["source_statement_status"] = stmt.get("status")
            node["requires_review"] = True
            node["binding_status"] = "not_bound"
            node["link_candidate_count"] = 0
            node["script_candidate_count"] = 0
            node["heuristic_candidate_count"] = 0
            node["same_unit_candidate_count"] = 0
            node["cross_unit_candidate_count"] = 0
            node["ambiguous"] = False
            node["engine_heuristic_candidate"] = False
            node["engine_heuristic_superseded"] = False
            node["engine_heuristic_collision"] = False
            node["candidates"] = []
            node["arity"] = None
            node["call_id"] = 0
            link_is_dynamic = bool(stmt.get("is_dynamic", False))
            missing_name = not bool(stmt.get("callee_hex"))
            link_state = "unresolved_no_candidate"
            script_count = 0
            dynamic_reason = stmt.get("reason")
            source_reason = stmt.get("reason")
            source_resolution = stmt.get("resolution")

        is_dynamic = bool(
            stmt.get("is_dynamic", False) or link_is_dynamic
        )
        node["dynamic"] = is_dynamic
        node["dynamic_reason"] = (
            dynamic_reason if isinstance(dynamic_reason, str) else None
        )
        node["missing_name"] = missing_name
        if is_dynamic:
            reason = node["dynamic_reason"] or (
                source_reason if isinstance(source_reason, str) else None
            )
            reasons.append(reason or "dynamic_call_target")

        linked_def: Optional[dict[str, Any]] = None
        linked = bool(
            not is_dynamic
            and not missing_name
            and script_count == 1
            and link_state in LINK_UNIQUE_SCRIPT_STATES
            and lc is not None
        )
        if linked:
            for candidate in node["candidates"]:
                if not isinstance(candidate, dict):
                    continue
                if (
                    candidate.get("candidate_kind") == "script_definition"
                    and candidate.get("proven") is True
                ):
                    linked_def = _candidate_ref(candidate)
                    break
            if linked_def is None:
                linked = False
        engine_external = bool(
            not linked
            and not is_dynamic
            and not missing_name
            and lc is not None
            and link_state == "candidate_engine_heuristic_only"
        )
        unresolved = bool(not linked and not engine_external)
        node["linked"] = linked
        node["engine_external"] = engine_external
        node["unresolved"] = unresolved
        node["linked_definition"] = linked_def
        if linked:
            link_class = "linked"
        elif engine_external:
            link_class = "engine_external"
        else:
            link_class = "unresolved"
        node["link_class"] = link_class

        unresolved_reason: Optional[str] = None
        if unresolved:
            if missing_name:
                unresolved_reason = "missing_call_name"
            elif is_dynamic:
                unresolved_reason = (
                    node["dynamic_reason"]
                    or (source_reason if isinstance(source_reason, str) else None)
                    or "dynamic_call_target"
                )
            elif lc is None:
                unresolved_reason = "link_record_missing"
            elif lc.get("ambiguous"):
                unresolved_reason = "candidate_script_ambiguous"
            elif (
                source_resolution == "unresolved"
                and isinstance(source_reason, str)
                and source_reason
            ):
                unresolved_reason = source_reason
            elif isinstance(link_state, str) and link_state:
                unresolved_reason = link_state
            else:
                unresolved_reason = "unresolved"
        node["unresolved_reason"] = unresolved_reason
        node["reason"] = unresolved_reason

        if isinstance(source_resolution, str):
            node["source_resolution"] = source_resolution
        return _finish_node(
            node,
            reasons,
            children=None,
            container=False,
            self_complete=not unresolved,
        )

    def _lower_assignment_node(
        key: tuple[str, int], stmt: dict[str, Any]
    ) -> dict[str, Any]:
        node = _common_for(key, stmt)
        node.update(
            {
                "node_kind": "assignment",
                "kind": "assignment",
                "ir_kind": "assignment",
                "source_kind": "assignment",
                "statement_index": _opt_int(stmt.get("index")),
                "target_hex": stmt.get("target_hex"),
                "operator": stmt.get("operator"),
                "rhs_kind": stmt.get("rhs_kind"),
                "has_initializer": stmt.get("has_initializer"),
            }
        )
        for field in (
            "header_start",
            "header_end",
            "terminator_end",
        ):
            if field in stmt:
                node[field] = stmt[field]
        parts, part_reasons = _lower_assignment_parts(
            stmt, raw, encoding, line_starts
        )
        node.update(parts)
        reasons = _base_reasons(stmt, norm_map[key][2]) + list(part_reasons)
        return _finish_node(node, reasons)

    def _lower_control_node(
        key: tuple[str, int], stmt: dict[str, Any]
    ) -> dict[str, Any]:
        kind = stmt.get("kind")
        kind = kind if isinstance(kind, str) else "unknown"
        node = _common_for(key, stmt)
        condition = _lower_condition(stmt, raw, encoding, line_starts)
        has_if = bool(stmt.get("has_if", False))
        is_condition_control = bool(
            kind in CONDITION_KINDS
            or (kind == "else" and has_if)
            or condition.get("present")
        )
        ir_kind = "condition" if is_condition_control else "else"
        node.update(
            {
                "node_kind": "control",
                "kind": kind,
                "ir_kind": ir_kind,
                "source_kind": kind,
                "statement_index": _opt_int(stmt.get("index")),
                "condition": condition,
                "condition_present": bool(condition.get("present")),
                "has_if": has_if,
            }
        )
        for field in (
            "header_start",
            "header_end",
            "condition_start",
            "condition_end",
            "has_block",
            "closed",
            "colon",
            "terminator_end",
            "lbrace_start",
            "lbrace_end",
            "rbrace_start",
            "rbrace_end",
            "body_start",
            "body_end",
            "body_scope_id",
        ):
            if field in stmt:
                node[field] = stmt[field]
        reasons = _base_reasons(stmt, norm_map[key][2])
        if kind not in SUPPORTED_CONTROL_KINDS:
            reasons.append("unsupported_control_kind")
        requires_condition = bool(
            kind in ("if", "while", "switch")
            or (kind == "else" and has_if)
        )
        if requires_condition and not condition.get("present"):
            reasons.append("missing_condition")
        if (
            condition.get("present")
            and (
                not condition.get("balanced")
                or condition.get("unterminated_string")
                or condition.get("unterminated_comment")
            )
        ):
            reasons.append("malformed_condition")
        if stmt.get("has_block") and not stmt.get("closed"):
            reasons.append("unclosed_block")
        children = build_group(norm_map[key][0], _opt_int(stmt.get("index")))
        return _finish_node(
            node, reasons, children=children, container=True
        )

    def _lower_block_node(
        key: tuple[str, int], stmt: dict[str, Any]
    ) -> dict[str, Any]:
        node = _common_for(key, stmt)
        node.update(
            {
                "node_kind": "block",
                "kind": "block",
                "ir_kind": "block",
                "source_kind": "block",
                "statement_index": _opt_int(stmt.get("index")),
            }
        )
        for field in (
            "header_start",
            "header_end",
            "has_block",
            "closed",
            "lbrace_start",
            "lbrace_end",
            "rbrace_start",
            "rbrace_end",
            "body_start",
            "body_end",
            "body_scope_id",
            "terminator_end",
        ):
            if field in stmt:
                node[field] = stmt[field]
        reasons = _base_reasons(stmt, norm_map[key][2])
        if not stmt.get("closed", False):
            reasons.append("unclosed_block")
        children = build_group(norm_map[key][0], _opt_int(stmt.get("index")))
        return _finish_node(
            node, reasons, children=children, container=True
        )

    def _lower_marker_node(
        key: tuple[str, int], stmt: dict[str, Any]
    ) -> dict[str, Any]:
        node = _common_for(key, stmt)
        node.update(
            {
                "node_kind": "marker",
                "kind": "marker",
                "ir_kind": "marker",
                "source_kind": "marker",
                "statement_index": _opt_int(stmt.get("index")),
                "marker_kind": stmt.get("marker_kind"),
                "tag_hex": stmt.get("tag_hex"),
                "tag_sha256": stmt.get("tag_sha256"),
            }
        )
        if "terminator_end" in stmt:
            node["terminator_end"] = stmt["terminator_end"]
        reasons = _base_reasons(stmt, norm_map[key][2])
        return _finish_node(node, reasons)

    def _lower_simple_node(
        key: tuple[str, int], stmt: dict[str, Any]
    ) -> dict[str, Any]:
        kind = stmt.get("kind")
        kind = kind if isinstance(kind, str) else "unknown"
        node = _common_for(key, stmt)
        operand = _keyword_operand(stmt, raw, encoding, line_starts)
        node.update(
            {
                "node_kind": "statement",
                "kind": kind,
                "ir_kind": kind,
                "source_kind": kind,
                "statement_index": _opt_int(stmt.get("index")),
                "operand": operand,
                "operand_present": bool(operand.get("present")),
            }
        )
        for field in (
            "target_hex",
            "terminator_end",
        ):
            if field in stmt:
                node[field] = stmt[field]
        reasons = _base_reasons(stmt, norm_map[key][2])
        if kind not in SUPPORTED_SIMPLE_KINDS:
            reasons.append("unsupported_statement_kind")
        if kind == "goto":
            if not isinstance(stmt.get("target_hex"), str) or not stmt.get(
                "target_hex"
            ):
                reasons.append("missing_goto_target")
        if kind == "return":
            if operand.get("present") and (
                not operand.get("balanced")
                or operand.get("unterminated_string")
                or operand.get("unterminated_comment")
            ):
                reasons.append("malformed_return_operand")
        elif kind in ("break", "continue"):
            if operand.get("present"):
                reasons.append("unexpected_statement_operand")
        return _finish_node(node, reasons)

    def _lower_unknown_node(
        key: tuple[str, int], stmt: dict[str, Any]
    ) -> dict[str, Any]:
        kind = stmt.get("kind")
        kind = kind if isinstance(kind, str) else "unknown"
        node = _common_for(key, stmt)
        node.update(
            {
                "node_kind": "statement",
                "kind": kind,
                "ir_kind": kind,
                "source_kind": kind,
                "statement_index": _opt_int(stmt.get("index")),
                "source_reason": stmt.get("reason"),
            }
        )
        if "terminator_end" in stmt:
            node["terminator_end"] = stmt["terminator_end"]
        reasons = _base_reasons(stmt, norm_map[key][2])
        if kind == "directive":
            reasons.append("preprocessor_directive")
        elif kind == "unknown":
            reasons.append("unsupported_statement")
        else:
            reasons.append("unsupported_statement_kind")
        return _finish_node(node, reasons)

    def build_stmt(idx: int) -> dict[str, Any]:
        key = ("stmt", idx)
        if key in built_nodes:
            return built_nodes[key]
        stmt = stmt_by_index.get(idx)
        if stmt is None:
            return {
                "node_id": node_ids.get(key, -1),
                "unit_ordinal": ordinal,
                "node_kind": "missing",
                "kind": "missing",
                "supported": False,
                "unsupported": True,
                "lowering_complete": False,
                "unsupported_reasons": ["statement_record_missing"],
            }
        if key in visiting_keys:
            stub = _common_for(key, stmt)
            stub.update(
                {
                    "node_kind": "statement",
                    "kind": stmt.get("kind"),
                    "ir_kind": stmt.get("kind"),
                    "source_kind": stmt.get("kind"),
                    "statement_index": idx,
                }
            )
            return _finish_node(stub, ["hierarchy_cycle"], self_complete=False)
        visiting_keys.add(key)
        kind = stmt.get("kind")
        kind = kind if isinstance(kind, str) else "unknown"
        if kind == "call":
            node = _lower_call_node(key, stmt)
        elif kind == "assignment":
            node = _lower_assignment_node(key, stmt)
        elif kind in CONTROL_KINDS:
            node = _lower_control_node(key, stmt)
        elif kind == "block":
            node = _lower_block_node(key, stmt)
        elif kind == "marker":
            node = _lower_marker_node(key, stmt)
        elif kind in (
            "return",
            "break",
            "continue",
            "goto",
            "throw",
            "yield",
        ):
            node = _lower_simple_node(key, stmt)
        else:
            node = _lower_unknown_node(key, stmt)

        # Non-container statements normally have no child scope.  Attach any
        # indexed children defensively and let _finish_node flag them, except
        # for block/control nodes which already built their bodies.
        if kind not in CONTROL_KINDS and kind != "block":
            extra_children = build_group(
                norm_map[key][0], _opt_int(stmt.get("index"))
            )
            if extra_children:
                node["body"] = extra_children
                node["supported"] = False
                node["unsupported"] = True
                node["unsupported_reasons"] = _uniq_reasons(
                    list(node.get("unsupported_reasons", []))
                    + ["unexpected_children"]
                )
                node["lowering_complete"] = False
                node["lower_status"] = "unsupported"
        built_nodes[key] = node
        visiting_keys.discard(key)
        return node

    def _declaration_base_reasons(
        idx: int, decl: dict[str, Any]
    ) -> tuple[list[str], dict[str, Any]]:
        key = ("decl", idx)
        reasons = list(norm_map[key][2])
        kind = decl.get("kind")
        kind = kind if isinstance(kind, str) else "unknown"
        name_hex = decl.get("name_hex")
        if not isinstance(name_hex, str) or not name_hex:
            reasons.append("missing_declaration_name")
        if decl.get("status") == "rejected":
            reasons.append("declaration_rejected")
        extra: dict[str, Any] = {}
        if kind in BLOCK_DECL_KINDS:
            if not bool(decl.get("has_body", False)):
                reasons.append("missing_declaration_body")
            if not bool(decl.get("closed", False)):
                reasons.append("unclosed_declaration_body")
        elif kind in VARIABLE_DECL_KINDS:
            init_fields, init_reasons = _lower_initializer_parts(
                decl, raw, encoding, line_starts
            )
            extra.update(init_fields)
            reasons.extend(init_reasons)
        else:
            reasons.append("unsupported_declaration_kind")
        return _uniq_reasons(reasons), extra

    def build_decl(idx: int) -> dict[str, Any]:
        if idx in decl_records:
            return decl_records[idx]
        key = ("decl", idx)
        decl = decl_by_index.get(idx)
        if decl is None:
            return {
                "declaration_index": idx,
                "unit_ordinal": ordinal,
                "kind": "missing",
                "supported": False,
                "unsupported": True,
                "lowering_complete": False,
                "unsupported_reasons": ["declaration_record_missing"],
                "body": [],
            }
        if idx in building_decls:
            return {
                "declaration_index": idx,
                "unit_ordinal": ordinal,
                "kind": decl.get("kind"),
                "supported": False,
                "unsupported": True,
                "lowering_complete": False,
                "unsupported_reasons": ["declaration_cycle"],
                "body": [],
            }
        building_decls.add(idx)
        base_reasons, extra = _declaration_base_reasons(idx, decl)
        body = build_group(idx, None)
        reasons = list(base_reasons)
        if any(not node.get("supported", False) for node in body):
            reasons.append("body_contains_unsupported_nodes")
        reasons = _uniq_reasons(reasons)
        supported = not reasons
        complete = bool(
            supported
            and all(node.get("lowering_complete", False) for node in body)
        )
        common = _common_for(key, decl)
        ref_node_id = common.pop("node_id")
        common["ref_node_id"] = ref_node_id

        params: list[dict[str, Any]] = []
        raw_params = decl.get("params")
        if isinstance(raw_params, (list, tuple)):
            for param_pos, param in enumerate(raw_params):
                if not isinstance(param, dict):
                    continue
                copied = copy.deepcopy(param)
                copied["param_index"] = param_pos
                if (
                    "name_sha256" not in copied
                    and isinstance(copied.get("name_hex"), str)
                ):
                    try:
                        copied["name_sha256"] = _sha256(
                            bytes.fromhex(copied["name_hex"])
                        )
                    except ValueError:
                        copied["name_sha256"] = None
                params.append(copied)

        kind = decl.get("kind")
        kind = kind if isinstance(kind, str) else "unknown"
        record = dict(common)
        record.update(
            {
                "declaration_index": idx,
                "declaration_order": decl.get("order"),
                "kind": kind,
                "ir_kind": (
                    "definition"
                    if kind in BLOCK_DECL_KINDS
                    else ("variable_declaration" if kind in VARIABLE_DECL_KINDS else "declaration")
                ),
                "source_kind": kind,
                "name_hex": decl.get("name_hex"),
                "name_start": decl.get("name_start"),
                "name_end": decl.get("name_end"),
                "name_sha256": decl.get("name_sha256"),
                "name_missing": not (
                    isinstance(decl.get("name_hex"), str)
                    and bool(decl.get("name_hex"))
                ),
                "header_start": decl.get("header_start"),
                "header_end": decl.get("header_end"),
                "open_start": decl.get("open_start"),
                "open_end": decl.get("open_end"),
                "close_start": decl.get("close_start"),
                "close_end": decl.get("close_end"),
                "body_start": decl.get("body_start"),
                "body_end": decl.get("body_end"),
                "body_scope_id": decl.get("body_scope_id"),
                "closed": bool(decl.get("closed", False)),
                "has_body": bool(decl.get("has_body", False)),
                "status": decl.get("status"),
                "source_status": decl.get("status"),
                "params": params,
                "param_count": (
                    _opt_int(decl.get("param_count"))
                    if _opt_int(decl.get("param_count")) is not None
                    else len(params)
                ),
                "body": body,
                "ir": body,
                "child_declarations": [
                    node["declaration_index"]
                    for node in body
                    if node.get("node_kind") == "declaration_ref"
                    and isinstance(node.get("declaration_index"), int)
                ],
                "supported": supported,
                "unsupported": not supported,
                "unsupported_reasons": reasons,
                "lowering_complete": complete,
                "ready": False,
                "lower_status": "lowered" if supported else "unsupported",
            }
        )
        record.update(extra)
        decl_records[idx] = record
        building_decls.discard(idx)
        return record

    def build_decl_ref(idx: int) -> dict[str, Any]:
        key = ("decl", idx)
        if key in built_nodes:
            return built_nodes[key]
        decl = decl_by_index.get(idx)
        if decl is None:
            return {
                "node_id": node_ids.get(key, -1),
                "unit_ordinal": ordinal,
                "node_kind": "declaration_ref",
                "kind": "declaration_ref",
                "supported": False,
                "unsupported": True,
                "lowering_complete": False,
                "unsupported_reasons": ["declaration_record_missing"],
            }
        target = build_decl(idx) if idx not in building_decls else None
        node = _common_for(key, decl)
        kind = decl.get("kind")
        kind = kind if isinstance(kind, str) else "unknown"
        node.update(
            {
                "node_kind": "declaration_ref",
                "kind": "declaration_ref",
                "ir_kind": "declaration_ref",
                "declaration_kind": kind,
                "declaration_index": idx,
                "declaration_order": decl.get("order"),
                "name_hex": decl.get("name_hex"),
                "name_sha256": decl.get("name_sha256"),
                "name_missing": not (
                    isinstance(decl.get("name_hex"), str)
                    and bool(decl.get("name_hex"))
                ),
                "param_count": decl.get("param_count"),
                "closed": bool(decl.get("closed", False)),
                "has_body": bool(decl.get("has_body", False)),
                "source_status": decl.get("status"),
            }
        )
        reasons = list(norm_map[key][2])
        target_complete = False
        if target is None:
            reasons.append("declaration_cycle")
        else:
            target_complete = bool(target.get("lowering_complete", False))
            if not target.get("supported", False):
                target_reasons = list(target.get("unsupported_reasons", []))
                if not target_reasons:
                    target_reasons = ["declaration_unsupported"]
                reasons.extend(target_reasons)
        node["ref_target_supported"] = bool(
            target is not None and target.get("supported", False)
        )
        result = _finish_node(
            node, reasons, children=None, container=False, self_complete=target_complete
        )
        built_nodes[key] = result
        return result

    def _make_pre_node(idx: int) -> dict[str, Any]:
        key = ("pre", idx)
        pre = pre_index[idx] if 0 <= idx < len(pre_index) else {}
        node = _common_for(key, pre)
        closed = bool(pre.get("closed", False))
        tags = pre.get("text_tags")
        tag_list = copy.deepcopy(tags) if isinstance(tags, list) else []
        attrs = pre.get("attributes")
        attr_list = copy.deepcopy(attrs) if isinstance(attrs, list) else []
        node.update(
            {
                "node_kind": "pre",
                "kind": "pre",
                "ir_kind": "pre",
                "source_kind": "pre",
                "pre_index": pre.get("index", idx),
                "closed": closed,
                "open_start": pre.get("open_start"),
                "open_end": pre.get("open_end"),
                "body_start": pre.get("body_start"),
                "body_end": pre.get("body_end"),
                "close_start": pre.get("close_start"),
                "close_end": pre.get("close_end"),
                "header_sha256": pre.get("header_sha256"),
                "body_sha256": pre.get("body_sha256"),
                "body_byte_length": pre.get("body_byte_length"),
                "attributes": attr_list,
                "attribute_count": pre.get("attribute_count", len(attr_list)),
                "text_tags": tag_list,
                "text_tag_count": len(tag_list),
            }
        )
        reasons = list(norm_map[key][2])
        if not closed:
            reasons.append("unterminated_pre")
        return _finish_node(node, reasons)

    def build_pre(idx: int) -> dict[str, Any]:
        key = ("pre", idx)
        if key in built_nodes:
            return built_nodes[key]
        node = _make_pre_node(idx)
        built_nodes[key] = node
        return node

    def _make_label_node(pos: int) -> dict[str, Any]:
        key = ("label", pos)
        label = labels_index[pos] if 0 <= pos < len(labels_index) else {}
        node = _common_for(key, label)
        node.update(
            {
                "node_kind": "label",
                "kind": "label",
                "ir_kind": "label",
                "source_kind": "label",
                "index": pos,
                "label_index": pos,
                "label_kind": label.get("kind"),
                "name_start": label.get("name_start"),
                "name_end": label.get("name_end"),
                "name_hex": label.get("name_hex"),
                "name_sha256": label.get("name_sha256"),
                "colon_start": label.get("colon_start"),
                "colon_end": label.get("colon_end"),
                "has_colon": bool(label.get("has_colon", False)),
            }
        )
        reasons = list(norm_map[key][2])
        if not isinstance(label.get("name_hex"), str) or not label.get(
            "name_hex"
        ):
            reasons.append("missing_label_name")
        return _finish_node(node, reasons)

    def build_label(pos: int) -> dict[str, Any]:
        key = ("label", pos)
        if key in built_nodes:
            return built_nodes[key]
        node = _make_label_node(pos)
        built_nodes[key] = node
        return node

    def build_group(
        pd: Optional[int], ps: Optional[int]
    ) -> list[dict[str, Any]]:
        gkey = (pd, ps)
        out: list[dict[str, Any]] = []
        for _sort_key, key in groups.get(gkey, []):
            etype = key[0]
            idx = key[1]
            if key in built_nodes:
                node = built_nodes[key]
            elif etype == "stmt":
                node = build_stmt(idx)
            elif etype == "decl":
                node = build_decl_ref(idx)
            elif etype == "pre":
                node = build_pre(idx)
            elif etype == "label":
                node = build_label(idx)
            else:
                continue
            if node is not None:
                out.append(node)
        return out

    root_body = build_group(None, None)
    for decl_idx in sorted(decl_by_index):
        build_decl(decl_idx)

    # Defensive fallback for malformed hierarchy keys: never drop an entity.
    for key, etype, rec in ordered_entities:
        if key in built_nodes:
            continue
        if etype == "stmt":
            node = build_stmt(key[1])
        elif etype == "decl":
            node = build_decl_ref(key[1])
        elif etype == "pre":
            node = build_pre(key[1])
        elif etype == "label":
            node = build_label(key[1])
        else:
            continue
        if node is not None:
            node["hierarchy_issues"] = _uniq_reasons(
                list(node.get("hierarchy_issues", []))
                + ["orphan_attached_root"]
            )
            root_body.append(node)

    def _node_sort_key(node: dict[str, Any]) -> tuple[int, int]:
        order = _opt_int(node.get("order"))
        if order is None:
            order = 1 << 60
        return (order, _opt_int(node.get("node_id")) or 0)

    root_body.sort(key=_node_sort_key)
    declarations = [decl_records[i] for i in sorted(decl_records)]
    for declaration in declarations:
        body = declaration.get("body")
        if isinstance(body, list):
            body.sort(key=_node_sort_key)

    all_nodes = sorted(built_nodes.values(), key=_node_sort_key)
    calls = [n for n in all_nodes if n.get("node_kind") == "call"]
    assignments = [n for n in all_nodes if n.get("node_kind") == "assignment"]
    pre_nodes = [n for n in all_nodes if n.get("node_kind") == "pre"]
    label_nodes = [n for n in all_nodes if n.get("node_kind") == "label"]

    conditions: list[dict[str, Any]] = []
    for node in all_nodes:
        if node.get("kind") not in CONTROL_KINDS:
            continue
        condition = node.get("condition")
        if not isinstance(condition, dict):
            continue
        kind = node.get("kind")
        include = bool(
            condition.get("present")
            or kind in CONDITION_KINDS
            or (kind == "else" and node.get("has_if"))
        )
        if not include:
            continue
        entry = copy.deepcopy(condition)
        entry.update(
            {
                "unit_ordinal": ordinal,
                "node_id": node.get("node_id"),
                "statement_index": node.get("statement_index"),
                "statement_kind": kind,
                "parent_decl": node.get("parent_decl"),
                "parent_statement": node.get("parent_statement"),
                "src_start": condition.get("src_start"),
                "src_end": condition.get("src_end"),
                "line": condition.get("line"),
                "column": condition.get("column"),
                "supported": bool(node.get("supported", False)),
            }
        )
        conditions.append(entry)

    # Calls in conditions are metadata on the expression. Never insert
    # them as statements: doing so would destroy short-circuit evaluation.
    defs = {}
    for definition in link_result["definitions"]:
        defs.setdefault(definition.get("name_hex"), []).append(definition)
    for cond in conditions:
        start, end = cond.get("src_start"), cond.get("src_end")
        if start is None or end is None or end <= start:
            continue
        fragment = raw[start:end]
        toks, _, _, errors = ar44_structure._scan(
            fragment, encoding, ar44_structure._line_starts(fragment))
        if errors:
            continue
        stack = []
        for i, token in enumerate(toks):
            if token.kind == "LPAREN":
                stack.append(i)
            elif token.kind == "RPAREN" and stack:
                j = stack.pop()
                if not j or toks[j-1].kind != "IDENT":
                    continue
                name = toks[j-1]
                lo, hi = start + name.start, start + token.end
                key = raw[lo:start+name.end]
                possible = defs.get(key.hex(), [])
                line, col = _loc(line_starts,lo)
                info = dict(node_id=cond["node_id"], statement_index=cond["statement_index"],
                            src_start=lo,src_end=hi,byte_length=hi-lo,line=line,column=col,
                            callee_hex=key.hex(),callee_sha256=_sha256(key),
                            call_id=len(calls),nested_condition=True,requires_review=True,
                            binding_status="not_bound",source_resolution="condition",
                            parent_decl=cond.get("parent_decl"))
                args, meta = _lower_call_args(info,raw,encoding,line_starts)
                local = len(possible)==1 and possible[0].get("param_count")==len(args)
                info.update(meta)
                info.update(args=args,argument_count=len(args),linked=local,
                            linked_definition=possible[0] if local else None,
                            ambiguous=len(possible)>1,unresolved=not local,
                            engine_external=False,link_class="linked" if local else "unresolved")
                calls.append(info)
                cond.setdefault("nested_call_ids",[]).append(info["call_id"])

    linked_entries: list[dict[str, Any]] = []
    unresolved_entries: list[dict[str, Any]] = []
    for call in calls:
        if call.get("linked"):
            linked_entries.append(
                {
                    "unit_ordinal": ordinal,
                    "call_id": call.get("call_id"),
                    "node_id": call.get("node_id"),
                    "statement_index": call.get("statement_index"),
                    "src_start": call.get("src_start"),
                    "src_end": call.get("src_end"),
                    "byte_length": call.get("byte_length"),
                    "line": call.get("line"),
                    "column": call.get("column"),
                    "callee_hex": call.get("callee_hex"),
                    "callee_sha256": call.get("callee_sha256"),
                    "source_resolution": call.get("source_resolution"),
                    "source_unresolved": bool(call.get("source_unresolved")),
                    "link_state": call.get("link_state"),
                    "requires_review": bool(call.get("requires_review")),
                    "binding_status": "not_bound",
                    "linked_definition": copy.deepcopy(
                        call.get("linked_definition")
                    ),
                    "definition": copy.deepcopy(
                        call.get("linked_definition")
                    ),
                }
            )
        if call.get("unresolved"):
            unresolved_entries.append(
                {
                    "unit_ordinal": ordinal,
                    "call_id": call.get("call_id"),
                    "node_id": call.get("node_id"),
                    "statement_index": call.get("statement_index"),
                    "spec": "call",
                    "kind": "call",
                    "src_start": call.get("src_start"),
                    "src_end": call.get("src_end"),
                    "byte_length": call.get("byte_length"),
                    "line": call.get("line"),
                    "column": call.get("column"),
                    "reason": call.get("unresolved_reason"),
                    "callee_hex": call.get("callee_hex"),
                    "callee_sha256": call.get("callee_sha256"),
                    "source_resolution": call.get("source_resolution"),
                    "source_reason": call.get("source_reason"),
                    "dynamic": bool(call.get("dynamic")),
                    "dynamic_reason": call.get("dynamic_reason"),
                    "ambiguous": bool(call.get("ambiguous")),
                    "missing_name": bool(call.get("missing_name")),
                    "link_state": call.get("link_state"),
                    "binding_status": "not_bound",
                    "slice_sha256": call.get("slice_sha256"),
                }
            )

    represented_unresolved = {
        _opt_int(entry.get("statement_index")) for entry in unresolved_entries
    }
    for item in indexed.get("unresolved", []):
        if not isinstance(item, dict):
            continue
        stmt_idx = _opt_int(item.get("statement_index"))
        if stmt_idx is not None and stmt_idx in represented_unresolved:
            continue
        copied = copy.deepcopy(item)
        copied["unit_ordinal"] = ordinal
        copied.setdefault("spec", "call")
        copied.setdefault("binding_status", "not_bound")
        unresolved_entries.append(copied)

    unsupported_entries: list[dict[str, Any]] = []
    for node in all_nodes:
        if node.get("supported", True) and not node.get("unsupported", False):
            continue
        unsupported_entries.append(
            {
                "unit_ordinal": ordinal,
                "node_id": node.get("node_id"),
                "node_kind": node.get("node_kind"),
                "kind": node.get("kind"),
                "statement_index": node.get("statement_index"),
                "declaration_index": node.get("declaration_index"),
                "src_start": node.get("src_start"),
                "src_end": node.get("src_end"),
                "byte_length": node.get("byte_length"),
                "line": node.get("line"),
                "column": node.get("column"),
                "reasons": list(node.get("unsupported_reasons", [])),
            }
        )

    unsupported_entries.sort(
        key=lambda entry: (
            _opt_int(entry.get("src_start")) or 0,
            _opt_int(entry.get("src_end")) or 0,
            _opt_int(entry.get("node_id")) or 0,
        )
    )
    unresolved_entries.sort(
        key=lambda entry: (
            _opt_int(entry.get("src_start")) or 0,
            _opt_int(entry.get("src_end")) or 0,
            _opt_int(entry.get("node_id")) or 0,
        )
    )
    linked_entries.sort(
        key=lambda entry: (
            _opt_int(entry.get("src_start")) or 0,
            _opt_int(entry.get("src_end")) or 0,
            _opt_int(entry.get("node_id")) or 0,
        )
    )
    conditions.sort(
        key=lambda entry: (
            _opt_int(entry.get("src_start")) or 0,
            _opt_int(entry.get("src_end")) or 0,
            _opt_int(entry.get("node_id")) or 0,
        )
    )

    rejections = copy.deepcopy(indexed.get("rejections", []))
    unknowns = copy.deepcopy(indexed.get("unknowns", []))

    statements_by_kind: dict[str, int] = {}
    nodes_by_kind: dict[str, int] = {}
    declarations_by_kind: dict[str, int] = {}
    for node in all_nodes:
        node_kind = str(node.get("node_kind", "unknown"))
        nodes_by_kind[node_kind] = nodes_by_kind.get(node_kind, 0) + 1
        if node.get("statement_index") is not None:
            sk = str(node.get("source_kind", node.get("kind", "unknown")))
            statements_by_kind[sk] = statements_by_kind.get(sk, 0) + 1
    for declaration in declarations:
        dk = str(declaration.get("kind", "unknown"))
        declarations_by_kind[dk] = declarations_by_kind.get(dk, 0) + 1

    link_states = {state: 0 for state in LINK_STATE_KEYS}
    for call in calls:
        state = call.get("link_state")
        if isinstance(state, str):
            link_states[state] = link_states.get(state, 0) + 1

    all_args = [arg for call in calls for arg in call.get("args", [])]
    call_args_missing = sum(1 for arg in all_args if not arg.get("present", False))
    call_args_nested = sum(1 for arg in all_args if arg.get("nested", False))
    calls_with_missing = sum(
        1
        for call in calls
        if any(not arg.get("present", False) for arg in call.get("args", []))
    )
    assignments_missing_rhs = sum(
        1
        for node in assignments
        if node.get("operator") not in ("++", "--")
        and (
            not isinstance(node.get("rhs"), dict)
            or not node["rhs"].get("present", False)
        )
    )
    pre_closed = sum(1 for node in pre_nodes if node.get("closed"))
    pre_tags = sum(
        int(node.get("text_tag_count", 0)) for node in pre_nodes
    )
    markers = sum(
        1 for node in all_nodes if node.get("node_kind") == "marker"
    )
    blocks = sum(
        1
        for node in all_nodes
        if node.get("node_kind") == "block"
        or (node.get("source_kind") == "block")
    )
    controls = sum(
        1
        for node in all_nodes
        if node.get("statement_index") is not None
        and node.get("source_kind") in CONTROL_KINDS
    )
    root_complete = all(
        node.get("lowering_complete", False) for node in root_body
    )
    declarations_complete = all(
        declaration.get("lowering_complete", False)
        for declaration in declarations
    )
    lowering_complete = bool(
        root_complete
        and declarations_complete
        and not rejections
        and not unknowns
        and not unsupported_entries
        and not unresolved_entries
    )
    supported_all = bool(
        all(node.get("supported", False) for node in root_body)
        and all(
            declaration.get("supported", False)
            for declaration in declarations
        )
        and not rejections
        and not unknowns
    )
    if rejections:
        status = "rejected"
    elif unsupported_entries or unknowns:
        status = "unsupported"
    elif lowering_complete:
        status = "lowered"
    else:
        status = "partial"

    source_sha256 = indexed.get("source_sha256")
    if not isinstance(source_sha256, str):
        source_sha256 = _sha256(raw)

    summary = {
        "format": SUMMARY_FORMAT,
        "scope": "sanitized_counts_only",
        "execution_claim": "none",
        "full_execution": False,
        "binding_claim": "none",
        "lowering_claim": "typed_ir_only",
        "readiness_claim": "none",
        "ready": False,
        "execution_ready": False,
        "lowering_complete": lowering_complete,
        "status": status,
        "units": 1,
        "ordinal": ordinal,
        "encoding": indexed.get("encoding", encoding),
        "source_bytes": len(raw),
        "source_sha256": source_sha256,
        "declarations": len(declarations),
        "declarations_supported": sum(
            1 for d in declarations if d.get("supported")
        ),
        "declarations_complete": sum(
            1 for d in declarations if d.get("lowering_complete")
        ),
        "declarations_missing_name": sum(
            1 for d in declarations if d.get("name_missing")
        ),
        "declarations_by_kind": declarations_by_kind,
        "block_declarations": sum(
            1 for d in declarations if d.get("kind") in BLOCK_DECL_KINDS
        ),
        "variable_declarations": sum(
            1
            for d in declarations
            if d.get("kind") in VARIABLE_DECL_KINDS
        ),
        "script_declarations": sum(
            1 for d in declarations if d.get("kind") in SCRIPT_DECL_KINDS
        ),
        "nodes": len(all_nodes),
        "nodes_by_kind": nodes_by_kind,
        "root_nodes": len(root_body),
        "statements": sum(1 for n in all_nodes if n.get("statement_index") is not None),
        "statements_by_kind": statements_by_kind,
        "calls": len(calls),
        "calls_linked": len(linked_entries),
        "calls_unresolved": len(unresolved_entries),
        "calls_engine_external": sum(
            1 for call in calls if call.get("engine_external")
        ),
        "calls_dynamic": sum(1 for call in calls if call.get("dynamic")),
        "calls_ambiguous": sum(1 for call in calls if call.get("ambiguous")),
        "calls_missing_name": sum(
            1 for call in calls if call.get("missing_name")
        ),
        "calls_requires_review": sum(
            1 for call in calls if call.get("requires_review")
        ),
        "calls_source_unresolved": sum(
            1 for call in calls if call.get("source_unresolved")
        ),
        "calls_with_missing_arguments": calls_with_missing,
        "call_arguments": len(all_args),
        "call_arguments_missing": call_args_missing,
        "call_arguments_nested": call_args_nested,
        "linked": len(linked_entries),
        "unresolved": len(unresolved_entries),
        "unresolved_diagnostics": len(
            indexed.get("unresolved", [])
        ),
        "unsupported": len(unsupported_entries),
        "unsupported_nodes": len(unsupported_entries),
        "assignments": len(assignments),
        "assignments_missing_rhs": assignments_missing_rhs,
        "conditions": len(conditions),
        "controls": controls,
        "pre_blocks": len(pre_nodes),
        "pre_blocks_closed": pre_closed,
        "pre_text_tags": pre_tags,
        "markers": markers,
        "labels": len(label_nodes),
        "blocks": blocks,
        "nested_blocks": blocks,
        "rejections": len(rejections),
        "unknowns": len(unknowns),
        "link_states": link_states,
        "has_linked_calls": bool(linked_entries),
        "has_unresolved": bool(unresolved_entries),
        "has_unsupported": bool(unsupported_entries),
        "has_rejections": bool(rejections),
        "has_unknowns": bool(unknowns),
        "has_review_items": any(
            call.get("requires_review") for call in calls
        ),
    }

    result = {
        "format": FORMAT,
        "scope": "offline_typed_ir_lowering_only",
        "execution_claim": "none",
        "full_execution": False,
        "binding_claim": "none",
        "lowering_claim": "typed_ir_only",
        "readiness_claim": "none",
        "ready": False,
        "execution_ready": False,
        "lowering_complete": lowering_complete,
        "supported": supported_all,
        "status": status,
        "ordinal": ordinal,
        "encoding": indexed.get("encoding", encoding),
        "source_bytes": len(raw),
        "source_sha256": source_sha256,
        "source_sha": indexed.get("source_sha", source_sha256),
        "root": {
            "scope_id": 0,
            "scope_kind": "root",
            "scope_depth": 0,
            "kind": "root",
            "body": root_body,
            "ir": root_body,
        },
        "root_body": root_body,
        "root_ir": root_body,
        "declarations": declarations,
        "calls": calls,
        "linked": linked_entries,
        "unresolved": unresolved_entries,
        "unsupported": unsupported_entries,
        "conditions": conditions,
        "assignments": assignments,
        "pre_blocks": pre_nodes,
        "labels": label_nodes,
        "rejections": rejections,
        "unknowns": unknowns,
        "link": {
            "format": LINK_FORMAT,
            "binding_claim": "none",
            "match_mode": "exact_bytes",
            "result": link_result,
            "summary": link_summary,
        },
        "structure_summary": copy.deepcopy(indexed.get("summary")),
        "summary": summary,
    }
    return result
