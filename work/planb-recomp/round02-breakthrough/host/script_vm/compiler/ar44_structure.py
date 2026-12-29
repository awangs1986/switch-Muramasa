#!/usr/bin/env python3
"""AR44 offline byte-level structural indexer for real NSS units.

The indexer is deliberately *not* an execution engine and does not lower NSS
to an executable package.  It scans CP936/CP932 bytes, keeps every source
offset in original-byte coordinates, and reports what can be recognised
structurally: chapter/scene/function/method/cut declarations, variables,
statements, labels, opaque PRE blocks, markers, unknown spans and explicit
rejections.

No raw source text is returned.  Declaration/label/callee names are available
as hexadecimal bytes in the private index; the summary contains only fixed
category names and numeric counts.
"""

from __future__ import annotations

import bisect
import hashlib
from typing import Any, Optional

FORMAT = "planb-ar44-structure-v1"

BLOCK_KEYWORDS = frozenset({b"chapter", b"scene", b"function", b"method", b"cut"})
DECL_KEYWORDS = frozenset({b"var", b"slot", b"let", b"declare", b"const"})
CONTROL_KEYWORDS = frozenset(
    {b"if", b"else", b"while", b"for", b"switch", b"case", b"default", b"do"}
)
SIMPLE_KEYWORDS = frozenset(
    {b"return", b"break", b"continue", b"goto", b"throw", b"yield"}
)
DIRECTIVE_WORDS = frozenset(
    {
        b"#include",
        b"#import",
        b"#define",
        b"#if",
        b"#ifdef",
        b"#ifndef",
        b"#else",
        b"#endif",
        b"#pragma",
    }
)

ASSIGN_OPS = frozenset(
    {
        b"=",
        b"+=",
        b"-=",
        b"*=",
        b"/=",
        b"%=",
        b"&=",
        b"|=",
        b"^=",
        b"<<=",
        b">>=",
    }
)
MUTATE_OPS = frozenset(set(ASSIGN_OPS) | {b"++", b"--"})
TWO_CHAR_OPS = frozenset(
    {
        b"==",
        b"!=",
        b"<=",
        b">=",
        b"&&",
        b"||",
        b"++",
        b"--",
        b"+=",
        b"-=",
        b"*=",
        b"/=",
        b"%=",
        b"&=",
        b"|=",
        b"^=",
        b"<<",
        b">>",
        b"->",
        b"::",
        b"..",
    }
)
THREE_CHAR_OPS = frozenset({b"<<=", b">>="})

ENGINE_EXACT = frozenset(
    {
        b"SetTextA",
        b"SetTextAH",
        b"SetTextEXC",
        b"SetTextEXR",
        b"SetTextEXL",
        b"SetTextEXCH",
        b"SetTextEXhyperR",
        b"SetTextEXH",
        b"SetTextEXCColor",
        b"Wait",
        b"WaitKey",
        b"WaitText",
        b"CreateTexture",
        b"CreateTextureEX",
        b"CreateTextureSP",
        b"CreateColor",
        b"Move",
        b"BezierMove",
        b"Fade",
        b"Rotate",
        b"SetFont",
        b"LoadText",
        b"Delete",
        b"Request",
        b"SetAlias",
        b"SetBackdrop",
        b"Save",
        b"Load",
        b"ExistSave",
        b"SetShortcut",
        b"TypeBegin",
        b"SetFwC",
        b"SetFwL",
        b"SetFwR",
        b"SetFwH",
        b"SetNwC",
        b"SetNwL",
        b"SetNwR",
        b"SetNwH",
        b"Fw",
        b"FwC",
        b"FwL",
        b"FwR",
        b"FwH",
        b"Nw",
        b"NwC",
        b"NwL",
        b"NwR",
        b"NwH",
        b"Strstr",
        b"Count",
        b"VariableValue",
    }
)
ENGINE_PREFIXES = (
    b"TypeBegin",
    b"SetText",
    b"Wait",
    b"SetFw",
    b"SetNw",
)


def _sha256(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _hex(data: bytes) -> str:
    return data.hex()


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


def _span_fields(
    raw: bytes, line_starts: list[int], start: int, end: int
) -> dict[str, Any]:
    n = len(raw)
    start = max(0, min(int(start), n))
    end = max(0, min(int(end), n))
    if end < start:
        end = start
    line, column = _loc(line_starts, start)
    return {
        "src_start": start,
        "src_end": end,
        "byte_length": end - start,
        "line": line,
        "column": column,
    }


def _set_span_end(raw: bytes, rec: dict[str, Any], end: int) -> None:
    n = len(raw)
    end = max(int(rec.get("src_start", 0)), min(int(end), n))
    rec["src_end"] = end
    rec["byte_length"] = end - int(rec.get("src_start", 0))


def _assume_valid(raw: bytes, encoding: int) -> bool:
    codec = "gbk" if encoding == 936 else "cp932"
    try:
        raw.decode(codec)
    except UnicodeDecodeError:
        return False
    return True


def _unit_length(
    raw: bytes, index: int, encoding: int, assume_valid: bool = False
) -> int:
    """Length of one valid CP936/CP932 unit, or 0 when invalid."""
    b = raw[index]
    if b < 0x80:
        return 1
    n = len(raw)
    if encoding == 932 and 0xA1 <= b <= 0xDF:
        return 1
    if index + 1 >= n:
        return 0
    trail = raw[index + 1]
    if encoding == 936:
        if 0x81 <= b <= 0xFE and 0x40 <= trail <= 0xFE and trail != 0x7F:
            if assume_valid:
                return 2
            try:
                raw[index : index + 2].decode("gbk")
            except UnicodeDecodeError:
                return 0
            return 2
        return 0
    if (0x81 <= b <= 0x9F) or (0xE0 <= b <= 0xFC):
        if (0x40 <= trail <= 0x7E) or (0x80 <= trail <= 0xFC):
            if assume_valid:
                return 2
            try:
                raw[index : index + 2].decode("cp932")
            except UnicodeDecodeError:
                return 0
            return 2
    return 0


def _invalid_end(raw: bytes, index: int) -> int:
    n = len(raw)
    b = raw[index]
    if b >= 0x80 and index + 1 < n and raw[index + 1] not in (0x0A, 0x0D):
        return index + 2
    return index + 1


def _is_ascii_name_start(b: int) -> bool:
    return 0x41 <= b <= 0x5A or 0x61 <= b <= 0x7A or b == 0x5F


def _is_ascii_name_char(b: int) -> bool:
    return _is_ascii_name_start(b) or 0x30 <= b <= 0x39


def _is_hex_digit(b: int) -> bool:
    return 0x30 <= b <= 0x39 or 0x41 <= b <= 0x46 or 0x61 <= b <= 0x66


def _scan_name_run(
    raw: bytes, index: int, limit: int, encoding: int, assume_valid: bool
) -> int:
    i = index
    while i < limit:
        b = raw[i]
        if b >= 0x80:
            ln = _unit_length(raw, i, encoding, assume_valid)
            if ln == 0:
                break
            i += ln
            continue
        if _is_ascii_name_char(b):
            i += 1
            continue
        break
    return i


def _match_text_marker(raw: bytes, index: int, limit: int) -> Optional[int]:
    if index + 5 > limit or raw[index] != 0x5B:
        return None
    if raw[index + 1 : index + 5].lower() != b"text":
        return None
    j = index + 5
    body_start = j
    while j < limit and j - body_start < 16:
        b = raw[j]
        if _is_ascii_name_char(b):
            j += 1
            continue
        break
    if j > body_start and j < limit and raw[j] == 0x5D:
        return j + 1
    return None


def _match_pre_open(raw: bytes, index: int, limit: int) -> Optional[int]:
    if index + 4 >= limit:
        return None
    if raw[index : index + 4].lower() != b"<pre":
        return None
    if raw[index + 4] not in (0x20, 0x09, 0x3E):
        return None
    search_end = min(limit, index + 4 + 512)
    gt = raw.find(b">", index + 4, search_end)
    if gt < 0:
        return None
    tag = raw[index : gt + 1]
    if b"\x00" in tag or b"\n" in tag or b"\r" in tag:
        return None
    return gt + 1


def _find_pre_close(raw: bytes, start: int, limit: int) -> Optional[tuple[int, int]]:
    pos = start
    while True:
        p = raw.find(b"</", pos, limit)
        if p < 0 or p + 5 > limit:
            return None
        if raw[p : p + 5].lower() == b"</pre":
            k = p + 5
            while k < limit and raw[k] in (0x20, 0x09):
                k += 1
            if k < limit and raw[k] == 0x3E:
                return p, k + 1
        pos = p + 2


def _parse_pre_attributes(
    raw: bytes,
    start: int,
    end: int,
    encoding: int,
    assume_valid: bool,
) -> list[dict[str, Any]]:
    attrs: list[dict[str, Any]] = []
    i = start
    while i < end:
        b = raw[i]
        if b in (0x20, 0x09, 0x0A, 0x0D):
            i += 1
            continue
        if b == 0x40:
            j = i + 1
            k = j
            if j < end:
                if raw[j] >= 0x80:
                    ln = _unit_length(raw, j, encoding, assume_valid)
                    if ln:
                        k = _scan_name_run(raw, j, end, encoding, assume_valid)
                elif _is_ascii_name_char(raw[j]):
                    k = _scan_name_run(raw, j, end, encoding, assume_valid)
            if k > j:
                attrs.append(
                    {
                        "kind": "at_identifier",
                        "name_hex": _hex(raw[j:k]),
                        "raw_hex": _hex(raw[i:k]),
                        "src_start": i,
                        "src_end": k,
                    }
                )
                i = k
                continue
        j = i
        while j < end and raw[j] not in (0x20, 0x09, 0x0A, 0x0D):
            j += 1
        attrs.append(
            {
                "kind": "token",
                "token_hex": _hex(raw[i:j]),
                "src_start": i,
                "src_end": j,
            }
        )
        i = j
    return attrs


class _Tok:
    __slots__ = ("kind", "start", "end", "data")

    def __init__(
        self, kind: str, start: int, end: int, data: Any = None
    ) -> None:
        self.kind = kind
        self.start = start
        self.end = end
        self.data = data


def _scan(
    raw: bytes, encoding: int, line_starts: list[int]
) -> tuple[
    list[_Tok],
    list[dict[str, Any]],
    list[dict[str, Any]],
    list[dict[str, Any]],
]:
    n = len(raw)
    tokens: list[_Tok] = []
    comments: list[dict[str, Any]] = []
    pre_blocks: list[dict[str, Any]] = []
    rejections: list[dict[str, Any]] = []
    assume_valid = _assume_valid(raw, encoding)

    def reject(start: int, end: int, reason: str) -> None:
        rec = _span_fields(raw, line_starts, start, end)
        rec["reason"] = reason
        rec["slice_sha256"] = _sha256(raw[rec["src_start"] : rec["src_end"]])
        rejections.append(rec)

    def add_comment(kind: str, start: int, end: int, closed: bool = True) -> None:
        rec = _span_fields(raw, line_starts, start, end)
        rec["kind"] = kind
        rec["closed"] = closed
        comments.append(rec)

    i = 0
    at_line_start = True
    while i < n:
        b = raw[i]
        if b in (0x20, 0x09, 0x0B, 0x0C):
            i += 1
            continue
        if b in (0x0A, 0x0D):
            start = i
            if b == 0x0D and i + 1 < n and raw[i + 1] == 0x0A:
                i += 2
            else:
                i += 1
            tokens.append(_Tok("NEWLINE", start, i))
            at_line_start = True
            continue
        if at_line_start and b == 0x2E:  # legacy dot-comment line
            start = i
            i += 1
            while i < n and raw[i] not in (0x0A, 0x0D):
                c = raw[i]
                if c == 0x00:
                    reject(i, i + 1, "nul_byte")
                    i += 1
                    continue
                if c >= 0x80:
                    ln = _unit_length(raw, i, encoding, assume_valid)
                    if ln == 0:
                        end = _invalid_end(raw, i)
                        reject(i, end, "invalid_encoding")
                        i = end
                    else:
                        i += ln
                    continue
                i += 1
            add_comment("dot", start, i)
            continue
        if b == 0x00:
            reject(i, i + 1, "nul_byte")
            tokens.append(_Tok("UNKNOWN", i, i + 1))
            i += 1
            at_line_start = False
            continue
        if b == 0x2F and i + 1 < n and raw[i + 1] == 0x2F:
            start = i
            i += 2
            while i < n and raw[i] not in (0x0A, 0x0D):
                c = raw[i]
                if c == 0x00:
                    reject(i, i + 1, "nul_byte")
                    i += 1
                    continue
                if c >= 0x80:
                    ln = _unit_length(raw, i, encoding, assume_valid)
                    if ln == 0:
                        end = _invalid_end(raw, i)
                        reject(i, end, "invalid_encoding")
                        i = end
                    else:
                        i += ln
                    continue
                i += 1
            add_comment("line", start, i)
            continue
        if b == 0x2F and i + 1 < n and raw[i + 1] == 0x2A:
            start = i
            i += 2
            depth = 1
            closed = False
            while i < n:
                c = raw[i]
                if c == 0x00:
                    reject(i, i + 1, "nul_byte")
                    i += 1
                    continue
                if c >= 0x80:
                    ln = _unit_length(raw, i, encoding, assume_valid)
                    if ln == 0:
                        end = _invalid_end(raw, i)
                        reject(i, end, "invalid_encoding")
                        i = end
                    else:
                        i += ln
                    continue
                if c == 0x2F and i + 1 < n and raw[i + 1] == 0x2A:
                    depth += 1
                    i += 2
                    continue
                if c == 0x2A and i + 1 < n and raw[i + 1] == 0x2F:
                    depth -= 1
                    i += 2
                    if depth == 0:
                        closed = True
                        break
                    continue
                if c in (0x0A, 0x0D):
                    ns = i
                    if c == 0x0D and i + 1 < n and raw[i + 1] == 0x0A:
                        i += 2
                    else:
                        i += 1
                    tokens.append(_Tok("NEWLINE", ns, i))
                    at_line_start = True
                    continue
                i += 1
            if not closed:
                reject(start, n, "unterminated_comment")
            add_comment("block", start, i, closed)
            at_line_start = False
            continue
        if b >= 0x80:
            ln = _unit_length(raw, i, encoding, assume_valid)
            if ln == 0:
                end = _invalid_end(raw, i)
                reject(i, end, "invalid_encoding")
                tokens.append(_Tok("UNKNOWN", i, end))
                i = end
                at_line_start = False
                continue
        if b == 0x3C:
            open_end = _match_pre_open(raw, i, n)
            if open_end is not None:
                open_start = i
                close = _find_pre_close(raw, open_end, n)
                if close is not None:
                    close_start, close_end = close
                    body_end = close_start
                    closed = True
                else:
                    close_start = close_end = None
                    body_end = n
                    closed = False
                    reject(open_start, open_end, "unterminated_pre")
                attrs = _parse_pre_attributes(
                    raw, open_start + 4, open_end - 1, encoding, assume_valid
                )
                text_tags: list[dict[str, Any]] = []
                j = open_end
                while j < body_end:
                    c = raw[j]
                    if c >= 0x80:
                        ln = _unit_length(raw, j, encoding, assume_valid)
                        if ln == 0:
                            end = _invalid_end(raw, j)
                            reject(j, end, "invalid_encoding")
                            j = end
                        else:
                            j += ln
                        continue
                    if c == 0x5B:
                        m = _match_text_marker(raw, j, body_end)
                        if m is not None:
                            tag_raw = raw[j:m]
                            rec = _span_fields(raw, line_starts, j, m)
                            rec["tag_hex"] = _hex(tag_raw)
                            rec["tag_sha256"] = _sha256(tag_raw)
                            text_tags.append(rec)
                            j = m
                            continue
                    j += 1
                pre: dict[str, Any] = {
                    "index": len(pre_blocks),
                    "kind": "pre",
                    "src_start": open_start,
                    "src_end": close_end if closed and close_end is not None else n,
                    "open_start": open_start,
                    "open_end": open_end,
                    "body_start": open_end,
                    "body_end": body_end,
                    "close_start": close_start,
                    "close_end": close_end,
                    "closed": closed,
                    "header_sha256": _sha256(raw[open_start:open_end]),
                    "body_sha256": _sha256(raw[open_end:body_end]),
                    "body_byte_length": body_end - open_end,
                    "attributes": attrs,
                    "attribute_count": len(attrs),
                    "text_tags": text_tags,
                    "parent_decl": None,
                    "parent_statement": None,
                    "scope_id": None,
                    "scope_kind": None,
                    "scope_depth": None,
                }
                # Fill common precise span fields without dropping extra keys.
                common = _span_fields(
                    raw,
                    line_starts,
                    pre["src_start"],
                    pre["src_end"],
                )
                pre["byte_length"] = common["byte_length"]
                pre["line"] = common["line"]
                pre["column"] = common["column"]
                pre_blocks.append(pre)
                tokens.append(
                    _Tok("PRE_BLOCK", open_start, pre["src_end"], pre["index"])
                )
                i = pre["src_end"]
                at_line_start = False
                continue
        if b == 0x22:
            start = i
            i += 1
            closed_string = False
            while i < n:
                c = raw[i]
                if c == 0x00:
                    reject(i, i + 1, "nul_byte")
                    i += 1
                    continue
                if c in (0x0A, 0x0D):
                    break
                if c >= 0x80:
                    ln = _unit_length(raw, i, encoding, assume_valid)
                    if ln == 0:
                        end = _invalid_end(raw, i)
                        reject(i, end, "invalid_encoding")
                        i = end
                    else:
                        i += ln
                    continue
                if c == 0x5C:
                    if i + 1 < n and raw[i + 1] not in (0x0A, 0x0D):
                        nb = raw[i + 1]
                        if nb >= 0x80:
                            ln = _unit_length(
                                raw, i + 1, encoding, assume_valid
                            )
                            if ln == 0:
                                end = _invalid_end(raw, i + 1)
                                reject(i + 1, end, "invalid_encoding")
                                i = end
                            else:
                                i += 1 + ln
                        else:
                            i += 2
                    else:
                        i += 1
                    continue
                if c == 0x22:
                    i += 1
                    closed_string = True
                    break
                i += 1
            if closed_string:
                tokens.append(_Tok("STRING", start, i))
            else:
                end = i if i > start else min(n, start + 1)
                reject(start, end, "unterminated_string")
                tokens.append(_Tok("BAD_STRING", start, end))
            at_line_start = False
            continue
        if b == 0x5B:
            m = _match_text_marker(raw, i, n)
            if m is not None:
                tokens.append(_Tok("MARKER", i, m, raw[i:m]))
                i = m
                at_line_start = False
                continue
        if b in (0x24, 0x23):  # $ or #
            start = i
            i += 1
            name_start = i
            if i < n and (
                (raw[i] < 0x80 and _is_ascii_name_char(raw[i]))
                or raw[i] >= 0x80
            ):
                i = _scan_name_run(raw, i, n, encoding, assume_valid)
            if i == name_start:
                tokens.append(_Tok("UNKNOWN", start, i))
            else:
                tokens.append(_Tok("VAR", start, i, raw[start:i]))
            at_line_start = False
            continue
        if b == 0x40:  # @name
            start = i
            i += 1
            name_start = i
            if i < n and (
                (raw[i] < 0x80 and _is_ascii_name_char(raw[i]))
                or raw[i] >= 0x80
            ):
                i = _scan_name_run(raw, i, n, encoding, assume_valid)
            if i > name_start:
                tokens.append(_Tok("AT_NAME", start, i, raw[start:i]))
            else:
                tokens.append(_Tok("AT", start, i, b"@"))
            at_line_start = False
            continue
        if b >= 0x80 or _is_ascii_name_start(b):
            start = i
            i = _scan_name_run(raw, i, n, encoding, assume_valid)
            tokens.append(_Tok("IDENT", start, i, raw[start:i]))
            at_line_start = False
            continue
        if 0x30 <= b <= 0x39:
            start = i
            i += 1
            if b == 0x30 and i < n and raw[i] in (0x78, 0x58):
                i += 1
                while i < n and _is_hex_digit(raw[i]):
                    i += 1
            else:
                while i < n and 0x30 <= raw[i] <= 0x39:
                    i += 1
                if (
                    i + 1 < n
                    and raw[i] == 0x2E
                    and 0x30 <= raw[i + 1] <= 0x39
                ):
                    i += 1
                    while i < n and 0x30 <= raw[i] <= 0x39:
                        i += 1
                if i < n and raw[i] in (0x65, 0x45):
                    j = i + 1
                    if j < n and raw[j] in (0x2B, 0x2D):
                        j += 1
                    if j < n and 0x30 <= raw[j] <= 0x39:
                        i = j + 1
                        while i < n and 0x30 <= raw[i] <= 0x39:
                            i += 1
            tokens.append(_Tok("NUMBER", start, i))
            at_line_start = False
            continue
        three = raw[i : i + 3]
        if three in THREE_CHAR_OPS:
            tokens.append(_Tok("OP", i, i + 3, three))
            i += 3
            at_line_start = False
            continue
        two = raw[i : i + 2]
        if two in TWO_CHAR_OPS:
            tokens.append(_Tok("OP", i, i + 2, two))
            i += 2
            at_line_start = False
            continue
        single = {
            0x28: "LPAREN",
            0x29: "RPAREN",
            0x7B: "LBRACE",
            0x7D: "RBRACE",
            0x5B: "LBRACKET",
            0x5D: "RBRACKET",
            0x3B: "SEMI",
            0x2C: "COMMA",
            0x3A: "COLON",
            0x2E: "DOT",
        }
        if b in single:
            tokens.append(_Tok(single[b], i, i + 1))
            i += 1
            at_line_start = False
            continue
        if b in b"=+-*/%!&|^~<>?":
            tokens.append(_Tok("OP", i, i + 1, raw[i : i + 1]))
            i += 1
            at_line_start = False
            continue
        if b < 0x20 or b == 0x7F:
            reject(i, i + 1, "unsupported_control")
            tokens.append(_Tok("UNKNOWN", i, i + 1))
            i += 1
            at_line_start = False
            continue
        tokens.append(_Tok("UNKNOWN", i, i + 1))
        i += 1
        at_line_start = False

    tokens.append(_Tok("EOF", n, n))
    return tokens, comments, pre_blocks, rejections


class _Scope:
    __slots__ = (
        "sid",
        "kind",
        "depth",
        "parent_decl",
        "parent_statement",
        "anchor_start",
        "rbrace_start",
        "rbrace_end",
    )

    def __init__(
        self,
        sid: int,
        kind: str,
        depth: int,
        parent_decl: Optional[int],
        parent_statement: Optional[int],
        anchor_start: int,
    ) -> None:
        self.sid = sid
        self.kind = kind
        self.depth = depth
        self.parent_decl = parent_decl
        self.parent_statement = parent_statement
        self.anchor_start = anchor_start
        self.rbrace_start: Optional[int] = None
        self.rbrace_end: Optional[int] = None


def _is_engine_name(name: bytes) -> bool:
    if name in ENGINE_EXACT:
        return True
    for prefix in ENGINE_PREFIXES:
        if name.startswith(prefix):
            return True
    return False


class _Parser:
    def __init__(
        self,
        raw: bytes,
        encoding: int,
        line_starts: list[int],
        tokens: list[_Tok],
        comments: list[dict[str, Any]],
        pre_blocks: list[dict[str, Any]],
        lex_rejections: list[dict[str, Any]],
    ) -> None:
        self.raw = raw
        self.encoding = encoding
        self.line_starts = line_starts
        self.tokens = tokens
        self.comments = comments
        self.pre_blocks = pre_blocks
        self.pos = 0
        self.declarations: list[dict[str, Any]] = []
        self.statements: list[dict[str, Any]] = []
        self.labels: list[dict[str, Any]] = []
        self.unknowns: list[dict[str, Any]] = []
        self.rejections: list[dict[str, Any]] = list(lex_rejections)
        self.unresolved: list[dict[str, Any]] = []
        self.markers: list[dict[str, Any]] = []
        self.pending_calls: list[tuple[dict[str, Any], bytes]] = []
        self._order = 0
        self._sid = 1

    # ------------------------------------------------------------------
    # Small helpers

    def _tok(self, offset: int = 0) -> _Tok:
        idx = self.pos + offset
        if idx >= len(self.tokens):
            return self.tokens[-1]
        if idx < 0:
            return self.tokens[0]
        return self.tokens[idx]

    def _advance(self) -> _Tok:
        tok = self._tok()
        if tok.kind != "EOF":
            self.pos += 1
        return tok

    def _skip_newlines(self) -> None:
        while self._tok().kind == "NEWLINE":
            self._advance()

    def _next_order(self) -> int:
        value = self._order
        self._order += 1
        return value

    def _next_sid(self) -> int:
        value = self._sid
        self._sid += 1
        return value

    def _reject(self, start: int, end: int, reason: str) -> None:
        rec = _span_fields(self.raw, self.line_starts, start, end)
        rec["reason"] = reason
        rec["slice_sha256"] = _sha256(
            self.raw[rec["src_start"] : rec["src_end"]]
        )
        self.rejections.append(rec)

    def _add_unknown(
        self,
        start: int,
        end: int,
        kind: str,
        reason: str,
        **extra: Any,
    ) -> dict[str, Any]:
        rec = _span_fields(self.raw, self.line_starts, start, end)
        rec["kind"] = kind
        rec["reason"] = reason
        rec["slice_sha256"] = _sha256(
            self.raw[rec["src_start"] : rec["src_end"]]
        )
        rec.update(extra)
        self.unknowns.append(rec)
        return rec

    def _common(
        self, start: int, end: int, scope: _Scope
    ) -> dict[str, Any]:
        rec = _span_fields(self.raw, self.line_starts, start, end)
        rec["scope_id"] = scope.sid
        rec["scope_kind"] = scope.kind
        rec["scope_depth"] = scope.depth
        rec["parent_decl"] = scope.parent_decl
        rec["parent_statement"] = scope.parent_statement
        return rec

    def _child_scope(
        self,
        parent: _Scope,
        kind: str,
        parent_decl: Optional[int],
        parent_statement: Optional[int],
        anchor_start: int,
    ) -> _Scope:
        return _Scope(
            self._next_sid(),
            kind,
            parent.depth + 1,
            parent_decl,
            parent_statement,
            anchor_start,
        )

    def _stmt(
        self,
        start: int,
        end: int,
        scope: _Scope,
        kind: str,
        extra: Optional[dict[str, Any]] = None,
    ) -> dict[str, Any]:
        rec = self._common(start, end, scope)
        rec["index"] = len(self.statements)
        rec["order"] = self._next_order()
        rec["kind"] = kind
        rec["status"] = "ok"
        if extra:
            rec.update(extra)
        return rec

    def _append_stmt(self, stmt: dict[str, Any]) -> dict[str, Any]:
        self.statements.append(stmt)
        return stmt

    def _decl(
        self,
        start: int,
        end: int,
        scope: _Scope,
        kind: str,
        extras: Optional[dict[str, Any]] = None,
    ) -> dict[str, Any]:
        rec = self._common(start, end, scope)
        rec["index"] = len(self.declarations)
        rec["order"] = self._next_order()
        rec["kind"] = kind
        rec["status"] = "ok"
        if extras:
            rec.update(extras)
        return rec

    def _label(
        self,
        start: int,
        end: int,
        scope: _Scope,
        kind: str,
        name_start: int,
        name_end: int,
        colon_start: Optional[int],
        colon_end: Optional[int],
    ) -> dict[str, Any]:
        rec = self._common(start, end, scope)
        rec["index"] = len(self.labels)
        rec["order"] = self._next_order()
        rec["kind"] = kind
        rec["name_start"] = name_start
        rec["name_end"] = name_end
        name_raw = self.raw[name_start:name_end]
        rec["name_hex"] = _hex(name_raw)
        rec["name_sha256"] = _sha256(name_raw)
        rec["colon_start"] = colon_start
        rec["colon_end"] = colon_end
        rec["has_colon"] = colon_start is not None
        return rec

    # ------------------------------------------------------------------
    # Scope / item parsing

    def parse(self) -> None:
        root = _Scope(0, "root", 0, None, None, 0)
        self._parse_scope(root, stop_on_rbrace=False)
        self._finish()

    def _parse_scope(self, scope: _Scope, stop_on_rbrace: bool) -> bool:
        while True:
            while self._tok().kind in ("NEWLINE", "SEMI"):
                self._advance()
            tok = self._tok()
            if tok.kind == "EOF":
                return not stop_on_rbrace
            if tok.kind == "RBRACE":
                if stop_on_rbrace:
                    self._advance()
                    scope.rbrace_start = tok.start
                    scope.rbrace_end = tok.end
                    return True
                self._advance()
                self._reject(tok.start, tok.end, "unmatched_closing_brace")
                stmt = self._stmt(
                    tok.start,
                    tok.end,
                    scope,
                    "unknown",
                    {"reason": "unmatched_closing_brace", "status": "rejected"},
                )
                self._append_stmt(stmt)
                self._add_unknown(
                    tok.start,
                    tok.end,
                    "unknown",
                    "unmatched_closing_brace",
                    statement_index=stmt["index"],
                )
                continue
            before = self.pos
            self._parse_item(scope)
            if self.pos == before:
                # Defensive progress guarantee; never drop an unparsed token.
                tok = self._advance()
                self._reject(tok.start, tok.end, "unsupported_statement")
                stmt = self._stmt(
                    tok.start,
                    tok.end,
                    scope,
                    "unknown",
                    {"reason": "unsupported_statement", "status": "unknown"},
                )
                self._append_stmt(stmt)
                self._add_unknown(
                    tok.start,
                    tok.end,
                    "unknown",
                    "unsupported_statement",
                    statement_index=stmt["index"],
                )

    def _parse_item(self, scope: _Scope) -> int:
        tok = self._tok()
        if tok.kind == "PRE_BLOCK":
            return self._parse_pre(scope)
        if tok.kind == "MARKER":
            return self._parse_marker(scope)
        if tok.kind == "LBRACE":
            return self._parse_anonymous_block(scope)
        if tok.kind == "IDENT":
            word = tok.data
            if word in BLOCK_KEYWORDS:
                return self._parse_decl_block(scope)
            if word in CONTROL_KEYWORDS:
                return self._parse_control(scope)
            if word == b"label":
                return self._parse_label_keyword(scope)
            if word in DECL_KEYWORDS:
                return self._parse_var_decl(scope)
        if tok.kind in ("IDENT", "VAR", "AT_NAME"):
            if self._tok(1).kind == "COLON":
                return self._parse_label_shorthand(scope)
        return self._parse_simple(scope)

    # ------------------------------------------------------------------
    # PRE and markers

    def _parse_pre(self, scope: _Scope) -> int:
        tok = self._advance()
        pre = self.pre_blocks[tok.data]
        common = self._common(pre["src_start"], pre["src_end"], scope)
        pre["order"] = self._next_order()
        pre["line"] = common["line"]
        pre["column"] = common["column"]
        pre["parent_decl"] = common["parent_decl"]
        pre["parent_statement"] = common["parent_statement"]
        pre["scope_id"] = common["scope_id"]
        pre["scope_kind"] = common["scope_kind"]
        pre["scope_depth"] = common["scope_depth"]
        return pre["src_end"]

    def _parse_marker(self, scope: _Scope) -> int:
        tok = self._advance()
        raw_tag = bytes(tok.data)
        stmt = self._stmt(
            tok.start,
            tok.end,
            scope,
            "marker",
            {
                "marker_kind": "text_tag",
                "tag_hex": _hex(raw_tag),
                "tag_sha256": _sha256(raw_tag),
            },
        )
        self._append_stmt(stmt)
        m = self._common(tok.start, tok.end, scope)
        m["kind"] = "text_tag"
        m["container"] = "statement"
        m["statement_index"] = stmt["index"]
        m["tag_hex"] = stmt["tag_hex"]
        m["tag_sha256"] = stmt["tag_sha256"]
        self.markers.append(m)
        return tok.end

    # ------------------------------------------------------------------
    # Declarations and blocks

    def _parse_anonymous_block(self, scope: _Scope) -> int:
        lbrace = self._advance()
        stmt = self._stmt(
            lbrace.start,
            lbrace.end,
            scope,
            "block",
            {
                "header_start": lbrace.start,
                "header_end": lbrace.end,
                "lbrace_start": lbrace.start,
                "lbrace_end": lbrace.end,
                "rbrace_start": None,
                "rbrace_end": None,
                "body_start": lbrace.end,
                "body_end": None,
                "has_block": True,
                "closed": False,
            },
        )
        self._append_stmt(stmt)
        child = self._child_scope(
            scope, "block", scope.parent_decl, stmt["index"], lbrace.start
        )
        stmt["body_scope_id"] = child.sid
        closed = self._parse_scope(child, stop_on_rbrace=True)
        if closed and child.rbrace_start is not None:
            stmt["rbrace_start"] = child.rbrace_start
            stmt["rbrace_end"] = child.rbrace_end
            stmt["body_end"] = child.rbrace_start
            _set_span_end(self.raw, stmt, child.rbrace_end or lbrace.end)
            stmt["closed"] = True
        else:
            stmt["body_end"] = len(self.raw)
            _set_span_end(self.raw, stmt, len(self.raw))
            stmt["closed"] = False
            stmt["status"] = "rejected"
            self._reject(lbrace.start, lbrace.end, "unterminated_block")
        return int(stmt["src_end"])

    def _parse_decl_block(self, scope: _Scope) -> int:
        kw = self._advance()
        kind = bytes(kw.data).decode("ascii")
        header: list[_Tok] = []
        lbrace: Optional[_Tok] = None
        dep_p = dep_b = dep_c = 0
        while True:
            tok = self._tok()
            if tok.kind == "EOF":
                break
            if dep_p == 0 and dep_b == 0 and dep_c == 0:
                if tok.kind == "LBRACE":
                    lbrace = tok
                    break
                if tok.kind == "NEWLINE":
                    j = self.pos
                    while self.tokens[j].kind == "NEWLINE":
                        j += 1
                    if self.tokens[j].kind == "LBRACE":
                        self.pos = j
                        lbrace = self.tokens[j]
                    break
                if tok.kind in ("SEMI", "RBRACE"):
                    break
            t = self._advance()
            header.append(t)
            if t.kind == "LPAREN":
                dep_p += 1
            elif t.kind == "RPAREN":
                dep_p = max(0, dep_p - 1)
            elif t.kind == "LBRACKET":
                dep_b += 1
            elif t.kind == "RBRACKET":
                dep_b = max(0, dep_b - 1)
            elif t.kind == "LBRACE":
                dep_c += 1
            elif t.kind == "RBRACE":
                dep_c = max(0, dep_c - 1)

        header_end = header[-1].end if header else kw.end
        for t in header:
            if t.kind == "UNKNOWN":
                self._add_unknown(
                    t.start, t.end, "unknown_token", "unknown_token"
                )

        name_tok: Optional[_Tok] = None
        name_idx = -1
        name_start: Optional[int] = None
        name_end: Optional[int] = None
        name_raw: Optional[bytes] = None
        for idx, tok in enumerate(header):
            if tok.kind in ("IDENT", "VAR", "AT_NAME", "NUMBER", "STRING"):
                name_tok = tok
                name_idx = idx
                if tok.kind == "STRING":
                    name_start = tok.start + 1
                    name_end = max(tok.start + 1, tok.end - 1)
                else:
                    name_start = tok.start
                    name_end = tok.end
                name_raw = self.raw[name_start:name_end]
                break
        if (
            kind == "scene"
            and name_tok is not None
            and name_idx >= 0
            and name_tok.kind != "STRING"
        ):
            j = name_idx + 1
            while (
                j + 1 < len(header)
                and header[j].kind == "DOT"
                and header[j + 1].kind in ("IDENT", "VAR", "NUMBER", "AT_NAME")
            ):
                name_end = header[j + 1].end
                name_raw = self.raw[name_start:name_end]  # type: ignore[index]
                j += 2

        params: list[dict[str, Any]] = []
        if kind in ("function", "method"):
            lparen_idx = -1
            for idx in range(max(0, name_idx + 1), len(header)):
                if header[idx].kind == "LPAREN":
                    lparen_idx = idx
                    break
            if lparen_idx >= 0:
                depth = 0
                rparen_idx = -1
                for idx in range(lparen_idx, len(header)):
                    t = header[idx]
                    if t.kind == "LPAREN":
                        depth += 1
                    elif t.kind == "RPAREN":
                        depth -= 1
                        if depth == 0:
                            rparen_idx = idx
                            break
                if rparen_idx < 0:
                    self._reject(
                        header[lparen_idx].start,
                        header[-1].end,
                        "unclosed_parenthesis",
                    )
                    rparen_idx = len(header)
                inner = header[lparen_idx + 1 : rparen_idx]
                segments: list[list[_Tok]] = []
                seg: list[_Tok] = []
                dep_p = dep_b = dep_c = 0
                for t in inner:
                    if t.kind == "NEWLINE":
                        continue
                    if t.kind == "LPAREN":
                        dep_p += 1
                    elif t.kind == "RPAREN":
                        dep_p = max(0, dep_p - 1)
                    elif t.kind == "LBRACKET":
                        dep_b += 1
                    elif t.kind == "RBRACKET":
                        dep_b = max(0, dep_b - 1)
                    elif t.kind == "LBRACE":
                        dep_c += 1
                    elif t.kind == "RBRACE":
                        dep_c = max(0, dep_c - 1)
                    if (
                        t.kind == "COMMA"
                        and dep_p == 0
                        and dep_b == 0
                        and dep_c == 0
                    ):
                        segments.append(seg)
                        seg = []
                        continue
                    seg.append(t)
                segments.append(seg)
                for part in segments:
                    if not part:
                        continue
                    ptok = next(
                        (
                            t
                            for t in part
                            if t.kind in ("IDENT", "VAR", "AT_NAME")
                        ),
                        None,
                    )
                    if ptok is None:
                        continue
                    praw = self.raw[ptok.start : ptok.end]
                    params.append(
                        {
                            "name_hex": _hex(praw),
                            "name_start": ptok.start,
                            "name_end": ptok.end,
                            "src_start": part[0].start,
                            "src_end": part[-1].end,
                        }
                    )

        decl = self._decl(
            kw.start,
            header_end,
            scope,
            kind,
            {
                "name_hex": _hex(name_raw) if name_raw is not None else None,
                "name_start": name_start,
                "name_end": name_end,
                "name_sha256": (
                    _sha256(name_raw) if name_raw is not None else None
                ),
                "header_start": kw.start,
                "header_end": header_end,
                "open_start": None,
                "open_end": None,
                "close_start": None,
                "close_end": None,
                "body_start": None,
                "body_end": None,
                "closed": False,
                "has_body": lbrace is not None,
                "body_scope_id": None,
                "params": params,
                "param_count": len(params),
            },
        )
        if name_raw is None:
            self._reject(
                kw.start,
                header_end if header_end > kw.end else kw.end,
                "missing_declaration_name",
            )
            decl["status"] = "rejected"
        self.declarations.append(decl)

        if lbrace is None:
            decl["has_body"] = False
            decl["status"] = "rejected"
            self._reject(kw.start, header_end, "missing_block")
            return header_end

        self._advance()  # consume lbrace
        decl["open_start"] = lbrace.start
        decl["open_end"] = lbrace.end
        decl["body_start"] = lbrace.end
        child = self._child_scope(
            scope,
            kind,
            decl["index"],
            None,
            kw.start,
        )
        decl["body_scope_id"] = child.sid
        closed = self._parse_scope(child, stop_on_rbrace=True)
        if closed and child.rbrace_start is not None:
            decl["close_start"] = child.rbrace_start
            decl["close_end"] = child.rbrace_end
            decl["body_end"] = child.rbrace_start
            _set_span_end(self.raw, decl, child.rbrace_end or lbrace.end)
            decl["closed"] = True
            if decl["status"] != "rejected":
                decl["status"] = "ok"
        else:
            decl["body_end"] = len(self.raw)
            _set_span_end(self.raw, decl, len(self.raw))
            decl["closed"] = False
            decl["status"] = "rejected"
            self._reject(kw.start, lbrace.end, "unterminated_block")
        return int(decl["src_end"])

    def _parse_var_decl(self, scope: _Scope) -> int:
        seg, semi_tok, flags = self._collect_simple()
        if not seg:
            tok = self._tok()
            self._reject(tok.start, tok.end, "missing_declaration")
            self._advance()
            return tok.end
        first_tok = seg[0]
        kw_bytes = first_tok.data if first_tok.kind == "IDENT" else b"var"
        kind = bytes(kw_bytes).decode("ascii", "replace")
        if kind not in {b.decode("ascii") for b in DECL_KEYWORDS}:
            kind = "var"
        end = seg[-1].end
        if flags.get("rejected"):
            end = max(end, seg[-1].start + 1)

        segments: list[list[_Tok]] = []
        part: list[_Tok] = []
        dep_p = dep_b = dep_c = 0
        for t in seg:
            if t.kind == "NEWLINE":
                continue
            if t.kind == "LPAREN":
                dep_p += 1
            elif t.kind == "RPAREN":
                dep_p = max(0, dep_p - 1)
            elif t.kind == "LBRACKET":
                dep_b += 1
            elif t.kind == "RBRACKET":
                dep_b = max(0, dep_b - 1)
            elif t.kind == "LBRACE":
                dep_c += 1
            elif t.kind == "RBRACE":
                dep_c = max(0, dep_c - 1)
            if t.kind == "COMMA" and dep_p == 0 and dep_b == 0 and dep_c == 0:
                segments.append(part)
                part = []
                continue
            part.append(t)
        segments.append(part)

        for seg_idx, part in enumerate(segments):
            if not part:
                continue
            start_i = 0
            if seg_idx == 0 and part and part[0].kind == "IDENT" and part[0].data in DECL_KEYWORDS:
                start_i = 1
            op_idx_full = self._find_top_op(part[start_i:], ASSIGN_OPS)
            name_limit = (
                start_i + op_idx_full
                if op_idx_full is not None
                else len(part)
            )
            ntok = next(
                (
                    t
                    for t in part[start_i:name_limit]
                    if t.kind in ("IDENT", "VAR", "AT_NAME", "NUMBER", "STRING")
                ),
                None,
            )
            seg_start = part[0].start
            seg_end = part[-1].end
            if ntok is None:
                self._reject(seg_start, seg_end, "missing_declaration_name")
                self._add_unknown(
                    seg_start, seg_end, "declaration", "missing_declaration_name"
                )
                continue
            if ntok.kind == "STRING":
                ns = ntok.start + 1
                ne = max(ntok.start + 1, ntok.end - 1)
            else:
                ns = ntok.start
                ne = ntok.end
            name_raw = self.raw[ns:ne]
            op_idx = op_idx_full
            extras: dict[str, Any] = {
                "name_hex": _hex(name_raw),
                "name_start": ns,
                "name_end": ne,
                "name_sha256": _sha256(name_raw),
                "header_start": seg_start,
                "header_end": seg_end,
                "has_initializer": op_idx is not None,
                "operator": (
                    bytes(part[start_i + op_idx].data).decode("ascii", "replace")
                    if op_idx is not None
                    else None
                ),
                "status": "rejected" if flags.get("rejected") else "ok",
            }
            decl = self._decl(seg_start, seg_end, scope, kind, extras)
            self.declarations.append(decl)
        for t in seg:
            if t.kind == "UNKNOWN":
                self._add_unknown(
                    t.start, t.end, "unknown_token", "unknown_token"
                )
        del semi_tok
        return end

    # ------------------------------------------------------------------
    # Labels

    def _parse_label_keyword(self, scope: _Scope) -> int:
        kw = self._advance()
        name_tok = self._tok()
        if name_tok.kind not in ("IDENT", "VAR", "AT_NAME", "NUMBER"):
            self._reject(kw.start, kw.end, "missing_label_name")
            stmt = self._stmt(
                kw.start,
                kw.end,
                scope,
                "unknown",
                {"reason": "missing_label_name", "status": "rejected"},
            )
            self._append_stmt(stmt)
            self._add_unknown(
                kw.start,
                kw.end,
                "unknown",
                "missing_label_name",
                statement_index=stmt["index"],
            )
            return kw.end
        self._advance()
        colon_start = colon_end = None
        if self._tok().kind == "COLON":
            colon = self._advance()
            colon_start, colon_end = colon.start, colon.end
        end = colon_end if colon_end is not None else name_tok.end
        label = self._label(
            kw.start,
            end,
            scope,
            "keyword",
            name_tok.start,
            name_tok.end,
            colon_start,
            colon_end,
        )
        self.labels.append(label)
        return end

    def _parse_label_shorthand(self, scope: _Scope) -> int:
        name_tok = self._advance()
        colon = self._advance()
        if name_tok.kind == "AT_NAME":
            kind = "choice"
        elif name_tok.kind == "VAR":
            kind = "sigil"
        else:
            kind = "plain"
        label = self._label(
            name_tok.start,
            colon.end,
            scope,
            kind,
            name_tok.start,
            name_tok.end,
            colon.start,
            colon.end,
        )
        self.labels.append(label)
        return colon.end

    # ------------------------------------------------------------------
    # Control flow

    def _parse_control(self, scope: _Scope) -> int:
        kw = self._advance()
        kind = bytes(kw.data).decode("ascii")
        header: list[_Tok] = [kw]
        last = kw
        saw_semi: Optional[_Tok] = None
        saw_colon: Optional[_Tok] = None
        has_if = False
        bad_header = False

        if kind == "else":
            j = self.pos
            while j < len(self.tokens) and self.tokens[j].kind == "NEWLINE":
                j += 1
            if (
                j < len(self.tokens)
                and self.tokens[j].kind == "IDENT"
                and self.tokens[j].data == b"if"
            ):
                while self.pos < j:
                    self._advance()
                if_tok = self._advance()
                header.append(if_tok)
                last = if_tok
                has_if = True

        paren_stack: list[int] = []
        bracket_stack: list[int] = []
        brace_stack: list[int] = []
        stop_on_colon = kind in ("case", "default")
        while True:
            tok = self._tok()
            if tok.kind == "EOF":
                break
            if tok.kind == "RBRACE" and not brace_stack:
                break
            if not paren_stack and not bracket_stack and not brace_stack:
                if tok.kind == "LBRACE":
                    break
                if tok.kind == "RBRACE":
                    break
                if tok.kind == "SEMI":
                    saw_semi = self._advance()
                    break
                if tok.kind == "NEWLINE":
                    j = self.pos
                    while self.tokens[j].kind == "NEWLINE":
                        j += 1
                    if self.tokens[j].kind == "LBRACE":
                        self.pos = j
                    break
                if stop_on_colon and tok.kind == "COLON":
                    saw_colon = self._advance()
                    header.append(saw_colon)
                    last = saw_colon
                    break
            t = self._advance()
            header.append(t)
            last = t
            if t.kind == "LPAREN":
                paren_stack.append(t.start)
            elif t.kind == "RPAREN":
                if paren_stack:
                    paren_stack.pop()
                else:
                    bad_header = True
                    self._reject(t.start, t.end, "unmatched_closing_paren")
            elif t.kind == "LBRACKET":
                bracket_stack.append(t.start)
            elif t.kind == "RBRACKET":
                if bracket_stack:
                    bracket_stack.pop()
                else:
                    bad_header = True
                    self._reject(t.start, t.end, "unmatched_closing_bracket")
            elif t.kind == "LBRACE":
                brace_stack.append(t.start)
            elif t.kind == "RBRACE":
                if brace_stack:
                    brace_stack.pop()
                else:
                    bad_header = True
                    self._reject(t.start, t.end, "unmatched_closing_brace")
        if paren_stack:
            bad_header = True
            self._reject(
                paren_stack[0], last.end, "unclosed_parenthesis"
            )
        if bracket_stack:
            bad_header = True
            self._reject(
                bracket_stack[0], last.end, "unclosed_bracket"
            )
        if brace_stack:
            bad_header = True
            self._reject(brace_stack[0], last.end, "unclosed_expression_brace")

        header_end = last.end if last is not kw else kw.end
        for t in header:
            if t.kind == "UNKNOWN":
                self._add_unknown(
                    t.start, t.end, "unknown_token", "unknown_token"
                )
        if kind in ("if", "while", "switch"):
            cond_tokens = [
                t for t in header[1:] if t.kind != "NEWLINE"
            ]
            if not cond_tokens:
                bad_header = True
                self._reject(kw.start, kw.end, "missing_condition")
        if kind in ("case", "default") and saw_colon is None and self._tok().kind != "LBRACE":
            # A case/default without ':' or a block is structurally incomplete.
            if len([t for t in header[1:] if t.kind != "NEWLINE"]) == 0:
                bad_header = True
                self._reject(kw.start, kw.end, "missing_case_label")

        cond_tokens = [t for t in header[1:] if t.kind != "NEWLINE"]
        if kind == "else" and has_if:
            # The first two header tokens are 'else' and the absorbed 'if'.
            cond_tokens = [
                t for t in header[2:] if t.kind != "NEWLINE"
            ]
        if kind in ("case", "default") and saw_colon is not None:
            if cond_tokens and cond_tokens[-1].kind == "COLON":
                cond_tokens = cond_tokens[:-1]
        cond_start = cond_tokens[0].start if cond_tokens else None
        cond_end = cond_tokens[-1].end if cond_tokens else None

        extra_common: dict[str, Any] = {
            "header_start": kw.start,
            "header_end": header_end,
            "condition_start": cond_start,
            "condition_end": cond_end,
            "has_block": False,
            "closed": True,
            "has_if": has_if,
            "colon": saw_colon is not None,
            "terminator_end": saw_semi.end if saw_semi is not None else None,
            "lbrace_start": None,
            "lbrace_end": None,
            "rbrace_start": None,
            "rbrace_end": None,
            "body_start": None,
            "body_end": None,
            "body_scope_id": None,
        }
        if bad_header:
            extra_common["status"] = "rejected"

        if self._tok().kind == "LBRACE":
            lbrace = self._advance()
            stmt = self._stmt(
                kw.start, lbrace.end, scope, kind, extra_common
            )
            stmt["has_block"] = True
            stmt["closed"] = False
            stmt["lbrace_start"] = lbrace.start
            stmt["lbrace_end"] = lbrace.end
            stmt["body_start"] = lbrace.end
            self._append_stmt(stmt)
            child = self._child_scope(
                scope, kind, scope.parent_decl, stmt["index"], kw.start
            )
            stmt["body_scope_id"] = child.sid
            closed = self._parse_scope(child, stop_on_rbrace=True)
            if closed and child.rbrace_start is not None:
                stmt["rbrace_start"] = child.rbrace_start
                stmt["rbrace_end"] = child.rbrace_end
                stmt["body_end"] = child.rbrace_start
                _set_span_end(self.raw, stmt, child.rbrace_end or lbrace.end)
                stmt["closed"] = True
            else:
                stmt["body_end"] = len(self.raw)
                _set_span_end(self.raw, stmt, len(self.raw))
                stmt["closed"] = False
                if stmt["status"] != "rejected":
                    stmt["status"] = "rejected"
                self._reject(kw.start, lbrace.end, "unterminated_block")
            return int(stmt["src_end"])

        if saw_colon is not None:
            stmt = self._stmt(
                kw.start,
                saw_colon.end,
                scope,
                kind,
                extra_common,
            )
            self._append_stmt(stmt)
            return saw_colon.end

        if saw_semi is not None:
            stmt = self._stmt(kw.start, header_end, scope, kind, extra_common)
            self._append_stmt(stmt)
            return saw_semi.end

        # Braceless single-statement body support.
        j = self.pos
        while j < len(self.tokens) and self.tokens[j].kind == "NEWLINE":
            j += 1
        nxt = self.tokens[j] if j < len(self.tokens) else self.tokens[-1]
        is_case_marker = kind in ("case", "default") and saw_colon is not None
        if (
            not bad_header
            and not is_case_marker
            and nxt.kind not in ("EOF", "RBRACE", "SEMI")
            and not (
                nxt.kind == "IDENT"
                and nxt.data in (b"else", b"case", b"default")
            )
        ):
            while self.pos < j:
                self._advance()
            body_start = self._tok().start
            stmt = self._stmt(
                kw.start, header_end, scope, kind, extra_common
            )
            self._append_stmt(stmt)
            child = self._child_scope(
                scope, kind, scope.parent_decl, stmt["index"], body_start
            )
            stmt["body_scope_id"] = child.sid
            stmt["body_start"] = body_start
            end = self._parse_item(child)
            stmt["body_end"] = end
            _set_span_end(self.raw, stmt, end)
            return end

        stmt = self._stmt(kw.start, header_end, scope, kind, extra_common)
        self._append_stmt(stmt)
        return header_end

    # ------------------------------------------------------------------
    # Simple statements and expressions

    def _collect_simple(
        self,
    ) -> tuple[list[_Tok], Optional[_Tok], dict[str, bool]]:
        seg: list[_Tok] = []
        paren_stack: list[int] = []
        bracket_stack: list[int] = []
        brace_stack: list[int] = []
        saw_assign = False
        bad_string_seen = False
        flags = {"rejected": False}
        semi_tok: Optional[_Tok] = None
        while True:
            tok = self._tok()
            if tok.kind == "EOF":
                break
            if tok.kind == "NEWLINE" and bad_string_seen:
                break
            if tok.kind == "RBRACE" and not brace_stack:
                break
            if not paren_stack and not bracket_stack and not brace_stack:
                if tok.kind in ("NEWLINE", "RBRACE"):
                    break
                if tok.kind == "SEMI":
                    semi_tok = self._advance()
                    break
                if tok.kind == "LBRACE" and not saw_assign:
                    break
            t = self._advance()
            seg.append(t)
            if t.kind == "BAD_STRING":
                bad_string_seen = True
            if t.kind == "LPAREN":
                paren_stack.append(t.start)
            elif t.kind == "RPAREN":
                if paren_stack:
                    paren_stack.pop()
                else:
                    flags["rejected"] = True
                    self._reject(t.start, t.end, "unmatched_closing_paren")
            elif t.kind == "LBRACKET":
                bracket_stack.append(t.start)
            elif t.kind == "RBRACKET":
                if bracket_stack:
                    bracket_stack.pop()
                else:
                    flags["rejected"] = True
                    self._reject(t.start, t.end, "unmatched_closing_bracket")
            elif t.kind == "LBRACE":
                brace_stack.append(t.start)
            elif t.kind == "RBRACE":
                if brace_stack:
                    brace_stack.pop()
                else:
                    flags["rejected"] = True
                    self._reject(t.start, t.end, "unmatched_closing_brace")
            elif t.kind == "OP" and t.data in ASSIGN_OPS:
                saw_assign = True
        while seg and seg[-1].kind == "NEWLINE":
            seg.pop()
        end = seg[-1].end if seg else (semi_tok.start if semi_tok else self._tok().start)
        for open_pos, reason in (
            (paren_stack, "unclosed_parenthesis"),
            (bracket_stack, "unclosed_bracket"),
            (brace_stack, "unclosed_expression_brace"),
        ):
            if open_pos:
                flags["rejected"] = True
                self._reject(open_pos[0], end, reason)
        return seg, semi_tok, flags

    @staticmethod
    def _find_top_op(seg: list[_Tok], ops: frozenset[bytes]) -> Optional[int]:
        dep_p = dep_b = dep_c = 0
        for idx, t in enumerate(seg):
            if t.kind == "NEWLINE":
                continue
            if t.kind == "RPAREN":
                dep_p = max(0, dep_p - 1)
                continue
            if t.kind == "RBRACKET":
                dep_b = max(0, dep_b - 1)
                continue
            if t.kind == "RBRACE":
                dep_c = max(0, dep_c - 1)
                continue
            if t.kind == "LPAREN":
                dep_p += 1
                continue
            if t.kind == "LBRACKET":
                dep_b += 1
                continue
            if t.kind == "LBRACE":
                dep_c += 1
                continue
            if (
                dep_p == 0
                and dep_b == 0
                and dep_c == 0
                and t.kind == "OP"
                and t.data in ops
            ):
                return idx
        return None

    @staticmethod
    def _next_non_newline(seg: list[_Tok], start: int) -> int:
        i = start
        while i < len(seg) and seg[i].kind == "NEWLINE":
            i += 1
        return i

    def _arg_count(self, seg: list[_Tok], lparen_idx: int) -> int:
        depth = 0
        count = 0
        has_value = False
        for t in seg[lparen_idx + 1 :]:
            if t.kind == "NEWLINE":
                continue
            if t.kind in ("LPAREN", "LBRACKET", "LBRACE"):
                depth += 1
                has_value = True
                continue
            if t.kind in ("RPAREN", "RBRACKET", "RBRACE"):
                if t.kind == "RPAREN" and depth == 0:
                    break
                depth = max(0, depth - 1)
                continue
            if depth == 0 and t.kind == "COMMA":
                count += 1
                continue
            has_value = True
        if has_value or count:
            count += 1
        return count

    def _rhs_kind(self, seg: list[_Tok], start: int) -> str:
        rest = [t for t in seg[start:] if t.kind != "NEWLINE"]
        if not rest:
            return "missing"
        if len(rest) == 1:
            t = rest[0]
            if t.kind == "STRING":
                return "string"
            if t.kind == "NUMBER":
                return "number"
            if t.kind == "VAR":
                return "variable"
            if t.kind == "IDENT":
                if t.data in (b"true", b"false", b"null", b"NULL"):
                    return "literal"
                return "identifier"
        return "expression"

    def _parse_simple(self, scope: _Scope) -> int:
        seg, semi, flags = self._collect_simple()
        if not seg:
            tok = self._tok()
            if tok.kind == "EOF":
                return tok.start
            self._reject(tok.start, tok.end, "empty_statement")
            stmt = self._stmt(
                tok.start,
                tok.end,
                scope,
                "unknown",
                {"reason": "empty_statement", "status": "unknown"},
            )
            self._append_stmt(stmt)
            self._add_unknown(
                tok.start,
                tok.end,
                "unknown",
                "empty_statement",
                statement_index=stmt["index"],
            )
            return tok.end

        first_idx = self._next_non_newline(seg, 0)
        first = seg[first_idx] if first_idx < len(seg) else seg[0]
        end = seg[-1].end
        assign_idx = self._find_top_op(seg, MUTATE_OPS)
        has_unknown_tok = any(t.kind == "UNKNOWN" for t in seg)
        has_bad_string = any(t.kind == "BAD_STRING" for t in seg)
        base_status = "ok"
        reason: Optional[str] = None
        if flags.get("rejected") or has_bad_string:
            base_status = "rejected"
        elif has_unknown_tok:
            base_status = "unknown"

        kind = "unknown"
        extra: dict[str, Any] = {}
        pending: Optional[bytes] = None
        unresolved_dynamic: Optional[str] = None
        directive = False

        if first.kind == "IDENT" and first.data in SIMPLE_KEYWORDS:
            kind = bytes(first.data).decode("ascii")
            if kind == "goto":
                nxt_idx = self._next_non_newline(seg, first_idx + 1)
                if nxt_idx < len(seg):
                    target = seg[nxt_idx]
                    extra["target_hex"] = _hex(
                        self.raw[target.start : target.end]
                    )
        elif first.kind == "VAR" and bytes(first.data).lower() in DIRECTIVE_WORDS:
            kind = "directive"
            directive = True
            base_status = "unknown"
            reason = "preprocessor_directive"
        elif assign_idx is not None and assign_idx > first_idx:
            kind = "assignment"
            target = first
            extra["target_hex"] = _hex(
                self.raw[target.start : target.end]
            )
            op_tok = seg[assign_idx]
            extra["operator"] = bytes(op_tok.data).decode("ascii", "replace")
            extra["rhs_kind"] = self._rhs_kind(seg, assign_idx + 1)
            extra["has_initializer"] = extra["rhs_kind"] != "missing"
        else:
            second_idx = self._next_non_newline(seg, first_idx + 1)
            second = seg[second_idx] if second_idx < len(seg) else None
            lparen_idx = -1
            for idx in range(first_idx + 1, len(seg)):
                if seg[idx].kind == "LPAREN":
                    lparen_idx = idx
                    break
            if first.kind == "IDENT" and second is not None and second.kind == "LPAREN":
                kind = "call"
                callee = self.raw[first.start : first.end]
                extra["callee_hex"] = _hex(callee)
                extra["callee_sha256"] = _sha256(callee)
                extra["arg_count"] = self._arg_count(seg, second_idx)
                extra["resolution"] = "pending"
                extra["callee_kind"] = "pending"
                extra["is_dynamic"] = False
                pending = callee
            elif first.kind in ("VAR", "AT_NAME") and second is not None and second.kind == "LPAREN":
                kind = "call"
                callee = self.raw[first.start : first.end]
                extra["callee_hex"] = _hex(callee)
                extra["callee_sha256"] = _sha256(callee)
                extra["arg_count"] = self._arg_count(seg, second_idx)
                extra["resolution"] = "unresolved"
                extra["callee_kind"] = "unresolved"
                extra["reason"] = "dynamic_call_target"
                extra["is_dynamic"] = True
                unresolved_dynamic = "dynamic_call_target"
            elif (
                first.kind in ("IDENT", "VAR", "AT_NAME")
                and second is not None
                and second.kind in ("DOT", "LBRACKET")
                and lparen_idx >= 0
            ):
                kind = "call"
                callee = self.raw[first.start : first.end]
                extra["callee_hex"] = _hex(callee)
                extra["callee_sha256"] = _sha256(callee)
                extra["arg_count"] = self._arg_count(seg, lparen_idx)
                extra["resolution"] = "unresolved"
                extra["callee_kind"] = "unresolved"
                extra["reason"] = "member_or_index_call"
                extra["is_dynamic"] = True
                unresolved_dynamic = "member_or_index_call"
            else:
                kind = "unknown"
                reason = "unsupported_statement"
                base_status = "unknown"

        if has_unknown_tok and kind != "unknown":
            base_status = "unknown"
            reason = reason or "unknown_token"
        if kind == "unknown":
            base_status = "unknown" if not has_bad_string and not flags.get("rejected") else "rejected"
        if kind == "directive":
            extra.setdefault("reason", "preprocessor_directive")
        if reason is not None:
            extra.setdefault("reason", reason)
        extra["status"] = base_status
        stmt = self._stmt(first.start, end, scope, kind, extra)
        if semi is not None:
            stmt["terminator_end"] = semi.end
        self._append_stmt(stmt)

        if pending is not None:
            self.pending_calls.append((stmt, pending))
        if unresolved_dynamic is not None:
            self._record_unresolved(stmt, unresolved_dynamic)
        if kind in ("unknown", "directive"):
            self._add_unknown(
                first.start,
                end,
                kind,
                reason or "unsupported_statement",
                statement_index=stmt["index"],
            )
        else:
            for t in seg:
                if t.kind == "UNKNOWN":
                    self._add_unknown(
                        t.start,
                        t.end,
                        "unknown_token",
                        "unknown_token",
                        statement_index=stmt["index"],
                    )
        return end

    # ------------------------------------------------------------------
    # Finalization

    def _record_unresolved(
        self, stmt: dict[str, Any], reason: str
    ) -> None:
        rec = {
            "src_start": stmt["src_start"],
            "src_end": stmt["src_end"],
            "byte_length": stmt["byte_length"],
            "line": stmt["line"],
            "column": stmt["column"],
            "kind": "call",
            "reason": reason,
            "callee_hex": stmt.get("callee_hex"),
            "statement_index": stmt["index"],
        }
        rec["slice_sha256"] = _sha256(
            self.raw[rec["src_start"] : rec["src_end"]]
        )
        self.unresolved.append(rec)
        self._add_unknown(
            rec["src_start"],
            rec["src_end"],
            "unresolved_call",
            reason,
            statement_index=stmt["index"],
        )

    def _finish(self) -> None:
        # Add line/column and marker metadata to everything that was built
        # during scanning.
        for pre in self.pre_blocks:
            if "line" not in pre:
                common = _span_fields(
                    self.raw, self.line_starts, pre["src_start"], pre["src_end"]
                )
                pre["line"] = common["line"]
                pre["column"] = common["column"]
                pre["byte_length"] = common["byte_length"]
            if pre.get("scope_id") is None:
                pre["parent_decl"] = None
                pre["parent_statement"] = None
                pre["scope_id"] = 0
                pre["scope_kind"] = "root"
                pre["scope_depth"] = 0
            for tag in pre.get("text_tags", []):
                m = {
                    "src_start": tag["src_start"],
                    "src_end": tag["src_end"],
                    "byte_length": tag["byte_length"],
                    "line": tag["line"],
                    "column": tag["column"],
                    "kind": "text_tag",
                    "container": "pre",
                    "pre_index": pre["index"],
                    "tag_hex": tag["tag_hex"],
                    "tag_sha256": tag["tag_sha256"],
                }
                self.markers.append(m)

        # Resolve calls after all function declarations are known.
        script_names: set[bytes] = set()
        for decl in self.declarations:
            if (
                decl.get("kind") in ("function", "method")
                and decl.get("name_start") is not None
                and decl.get("name_end") is not None
            ):
                script_names.add(
                    self.raw[decl["name_start"] : decl["name_end"]]
                )
        for stmt, callee in self.pending_calls:
            if callee in script_names:
                stmt["resolution"] = "script_function"
                stmt["callee_kind"] = "script_function"
            elif _is_engine_name(callee):
                stmt["resolution"] = "engine"
                stmt["callee_kind"] = "engine"
            else:
                stmt["resolution"] = "unresolved"
                stmt["callee_kind"] = "unresolved"
                stmt["reason"] = "undefined_script_function"
                if stmt.get("status") == "ok":
                    stmt["status"] = "unresolved"
                self._record_unresolved(stmt, "undefined_script_function")

        # Stable source order and deduplicated diagnostic spans.
        self.unknowns.sort(
            key=lambda x: (
                x["src_start"],
                x["src_end"],
                x.get("kind", ""),
                x.get("reason", ""),
            )
        )
        self.rejections.sort(
            key=lambda x: (x["src_start"], x["src_end"], x["reason"])
        )
        seen_rej: set[tuple[int, int, str]] = set()
        unique_rej: list[dict[str, Any]] = []
        for rec in self.rejections:
            key = (rec["src_start"], rec["src_end"], rec["reason"])
            if key in seen_rej:
                continue
            seen_rej.add(key)
            unique_rej.append(rec)
        self.rejections = unique_rej
        self.unresolved.sort(
            key=lambda x: (x["src_start"], x["src_end"], x["kind"])
        )
        self.markers.sort(
            key=lambda x: (x["src_start"], x["src_end"], x["kind"])
        )


def _summary(
    raw: bytes,
    declarations: list[dict[str, Any]],
    statements: list[dict[str, Any]],
    labels: list[dict[str, Any]],
    pre_blocks: list[dict[str, Any]],
    markers: list[dict[str, Any]],
    comments: list[dict[str, Any]],
    unknowns: list[dict[str, Any]],
    rejections: list[dict[str, Any]],
    unresolved: list[dict[str, Any]],
    source_sha256: str,
) -> dict[str, Any]:
    decl_by_kind: dict[str, int] = {}
    for d in declarations:
        key = str(d.get("kind", "unknown"))
        decl_by_kind[key] = decl_by_kind.get(key, 0) + 1
    stmt_by_kind: dict[str, int] = {}
    for s in statements:
        key = str(s.get("kind", "unknown"))
        stmt_by_kind[key] = stmt_by_kind.get(key, 0) + 1
    label_by_kind: dict[str, int] = {}
    for l in labels:
        key = str(l.get("kind", "unknown"))
        label_by_kind[key] = label_by_kind.get(key, 0) + 1
    comment_by_kind: dict[str, int] = {}
    for c in comments:
        key = str(c.get("kind", "unknown"))
        comment_by_kind[key] = comment_by_kind.get(key, 0) + 1

    calls = [s for s in statements if s.get("kind") == "call"]
    calls_script = sum(
        1 for s in calls if s.get("resolution") == "script_function"
    )
    calls_engine = sum(1 for s in calls if s.get("resolution") == "engine")
    calls_unresolved = sum(
        1 for s in calls if s.get("resolution") == "unresolved"
    )
    pre_text_tags = sum(len(p.get("text_tags", [])) for p in pre_blocks)
    status = "rejected" if rejections else ("unknown" if unknowns else "indexed")
    return {
        "declarations": len(declarations),
        "declarations_by_kind": decl_by_kind,
        "block_declarations": sum(
            count
            for kind, count in decl_by_kind.items()
            if kind in ("chapter", "scene", "function", "method", "cut")
        ),
        "function_declarations": decl_by_kind.get("function", 0)
        + decl_by_kind.get("method", 0),
        "statements": len(statements),
        "statements_by_kind": stmt_by_kind,
        "labels": len(labels),
        "labels_by_kind": label_by_kind,
        "pre_blocks": len(pre_blocks),
        "pre_blocks_closed": sum(1 for p in pre_blocks if p.get("closed")),
        "pre_text_tags": pre_text_tags,
        "markers": len(markers),
        "comments": len(comments),
        "comments_by_kind": comment_by_kind,
        "unknowns": len(unknowns),
        "rejections": len(rejections),
        "unresolved": len(unresolved),
        "calls": len(calls),
        "calls_script_function": calls_script,
        "calls_engine": calls_engine,
        "calls_unresolved": calls_unresolved,
        "assignments": stmt_by_kind.get("assignment", 0),
        "controls": sum(
            stmt_by_kind.get(kind, 0)
            for kind in (
                "if",
                "else",
                "while",
                "for",
                "switch",
                "case",
                "default",
                "do",
            )
        ),
        "has_unknowns": bool(unknowns),
        "has_rejections": bool(rejections),
        "has_unresolved": bool(unresolved),
        "status": status,
        "byte_length": len(raw),
        "source_sha256": source_sha256,
    }


def index_unit(raw: bytes, encoding: int) -> dict[str, Any]:
    """Index one real-NSS byte unit without executing or rewriting it.

    ``encoding`` must be 936 (CP936/GBK) or 932 (CP932/Shift-JIS).  The result
    is JSON-serialisable and contains original-byte spans only.
    """
    if encoding not in (936, 932):
        raise ValueError("encoding must be 936 or 932")
    if not isinstance(raw, (bytes, bytearray, memoryview)):
        raise TypeError("raw must be bytes-like")
    raw = bytes(raw)
    line_starts = _line_starts(raw)
    tokens, comments, pre_blocks, lex_rejections = _scan(
        raw, encoding, line_starts
    )
    parser = _Parser(
        raw,
        encoding,
        line_starts,
        tokens,
        comments,
        pre_blocks,
        lex_rejections,
    )
    parser.parse()

    # Normalize comment records produced by the scanner with byte lengths.
    for c in parser.comments:
        c.setdefault("byte_length", c["src_end"] - c["src_start"])

    source_sha256 = _sha256(raw)
    summary = _summary(
        raw,
        parser.declarations,
        parser.statements,
        parser.labels,
        parser.pre_blocks,
        parser.markers,
        parser.comments,
        parser.unknowns,
        parser.rejections,
        parser.unresolved,
        source_sha256,
    )
    return {
        "format": FORMAT,
        "scope": "structural_index_only",
        "execution_claim": "none",
        "full_execution": False,
        "encoding": encoding,
        "source_bytes": len(raw),
        "source_sha256": source_sha256,
        "source_sha": source_sha256,
        "declarations": parser.declarations,
        "statements": parser.statements,
        "labels": parser.labels,
        "pre_blocks": parser.pre_blocks,
        "unknowns": parser.unknowns,
        "unknown_spans": parser.unknowns,
        "rejections": parser.rejections,
        "rejected_spans": parser.rejections,
        "unresolved": parser.unresolved,
        "markers": parser.markers,
        "comments": parser.comments,
        "summary": summary,
    }


__all__ = ["index_unit", "FORMAT"]
