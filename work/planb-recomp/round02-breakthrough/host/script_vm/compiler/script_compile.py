#!/usr/bin/env python3
"""T35 minimal offline script compiler for the SP35 v1 binary contract.

The compiler is deliberately three-stage:

1. front end / lexer: validates the declared/auto-detected encoding, strips
   comments, preserves every byte inside string literals, and emits tokens with
   exact source byte ranges;
2. static structure parser: declarations, labels, control-flow references and
   fail-closed rejection of dynamic/unsupported/ambiguous constructs;
3. SP35 v1 code generation: rows, absolute jump operands, string pool, header
   and package bytes (identity converted-byte mapping for rewrite version 1).

Only the repository's shared ``host/script_vm/pack/script_pack.py`` encoder is
used for the binary layout.  No game data is read or embedded by this module.
"""

from __future__ import annotations

import argparse
import bisect
import hashlib
import json
import os
import sys
from dataclasses import dataclass
from pathlib import Path
from typing import Any, Iterable, Optional

_PACK_DIR = Path(__file__).resolve().parent.parent / "pack"
if str(_PACK_DIR) not in sys.path:
    sys.path.insert(0, str(_PACK_DIR))

from script_pack import encode, read_pack  # noqa: E402  (shared SP35 contract)

COMPILER_ID = "planb-t35-nss-2"
MANIFEST_FORMAT = "planb-t35-manifest-v1"
INVENTORY_FORMAT = "planb-t58-nss-inventory-v1"
REWRITE_VERSION = 1
DEFAULT_ENCODING = 936

OP_READ = 1
OP_JUMP_FALSE = 2
OP_SHOW = 3
OP_WAIT_INPUT = 4
OP_RETURN = 5
OP_NAMES = {
    OP_READ: "SP_READ",
    OP_JUMP_FALSE: "SP_JUMP_FALSE",
    OP_SHOW: "SP_SHOW",
    OP_WAIT_INPUT: "SP_WAIT_INPUT",
    OP_RETURN: "SP_RETURN",
}
CAPS_BY_OP = {
    OP_READ: 1,
    OP_JUMP_FALSE: 1,
    OP_SHOW: 2,
    OP_WAIT_INPUT: 4,
    OP_RETURN: 0,
}
INSTR_KINDS = frozenset({"read", "jump_false", "show", "wait_input", "return"})
ROW_KINDS = frozenset(INSTR_KINDS | {"if"})
DECL_KEYWORDS = frozenset({"var", "slot", "let", "declare"})
BLOCK_KEYWORDS = frozenset({"chapter", "scene", "function", "method"})
TEXT_BUILTINS = frozenset({"SetTextA", "SetTextAH"})
WAIT_BUILTINS = frozenset({"Wait", "WaitKey"})
EFFECT_BUILTINS = frozenset({"CreateTexture", "Move", "Fade"})
STATIC_LITERAL_IDENTS = frozenset({"true", "false", "null"})
DYNAMIC_TOKEN_KINDS = frozenset({"UNKNOWN", "OP"})
BLOCK_HEADER_ALLOWED_KINDS = frozenset(
    {"IDENT", "INT", "STRING", "COMMA", "LPAREN", "RPAREN", "DOT", "COLON"}
)
RESERVED = frozenset(
    {
        "read",
        "jump_false",
        "show",
        "wait_input",
        "return",
        "var",
        "slot",
        "let",
        "declare",
        "label",
        "if",
        "else",
        "while",
        "for",
        "switch",
        "break",
        "continue",
        "goto",
        "chapter",
        "scene",
        "function",
        "method",
        "Wait",
        "WaitKey",
        "SetTextA",
        "SetTextAH",
        "CreateTexture",
        "Move",
        "Fade",
    }
)

ENCODING_ALIASES = {
    "auto": "auto",
    "936": "936",
    "gbk": "936",
    "cp936": "936",
    "932": "932",
    "sjis": "932",
    "shift_jis": "932",
    "shift-jis": "932",
    "cp932": "932",
}


@dataclass
class Token:
    kind: str
    start: int
    end: int
    value: Any = None


@dataclass
class Comment:
    start: int
    end: int
    kind: str  # "line" or "block"


@dataclass
class LexResult:
    tokens: list[Token]
    comments: list[Comment]
    error: Optional[dict[str, Any]] = None


# ---------------------------------------------------------------------------
# Byte locations, encoding validation, and deterministic JSON helpers


def normalize_encoding_arg(value: str) -> str:
    key = value.strip().lower()
    if key not in ENCODING_ALIASES:
        raise argparse.ArgumentTypeError(
            "encoding must be auto, 936/gbk/cp936, or 932/sjis/cp932"
        )
    return ENCODING_ALIASES[key]


def build_line_starts(raw: bytes) -> list[int]:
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


def line_column(line_starts: list[int], offset: int) -> tuple[int, int]:
    index = bisect.bisect_right(line_starts, offset) - 1
    if index < 0:
        index = 0
    line = index + 1
    column = offset - line_starts[index] + 1
    return line, column


def make_rejection(
    raw: bytes,
    line_starts: list[int],
    start: int,
    end: int,
    reason: str,
    detail: str,
) -> dict[str, Any]:
    length = len(raw)
    start = max(0, min(int(start), length))
    end = max(0, min(int(end), length))
    if end < start:
        end = start
    line, column = line_column(line_starts, start)
    return {
        "src_start": start,
        "src_end": end,
        "byte_length": end - start,
        "line": line,
        "column": column,
        "slice_sha256": hashlib.sha256(raw[start:end]).hexdigest(),
        "reason": reason,
        "detail": detail,
    }


def _unit_length(raw: bytes, index: int, encoding: int) -> int:
    """Return the byte length of one valid CP936/CP932 unit, or 0 if invalid."""
    b = raw[index]
    if b < 0x80:
        return 1
    n = len(raw)
    if encoding == 936:
        if 0x81 <= b <= 0xFE:
            if index + 1 >= n:
                return 0
            trail = raw[index + 1]
            if 0x40 <= trail <= 0xFE and trail != 0x7F:
                try:
                    raw[index : index + 2].decode("gbk")
                except UnicodeDecodeError:
                    return 0
                return 2
            return 0
        return 0
    if 0xA1 <= b <= 0xDF:
        # CP932 half-width katakana are single-byte units.
        return 1
    if (0x81 <= b <= 0x9F) or (0xE0 <= b <= 0xFC):
        if index + 1 >= n:
            return 0
        trail = raw[index + 1]
        if (0x40 <= trail <= 0x7E) or (0x80 <= trail <= 0xFC):
            try:
                raw[index : index + 2].decode("cp932")
            except UnicodeDecodeError:
                return 0
            return 2
        return 0
    return 0


def validate_encoding(
    raw: bytes, encoding: int
) -> Optional[dict[str, Any]]:
    i = 0
    n = len(raw)
    while i < n:
        length = _unit_length(raw, i, encoding)
        if length == 0:
            if raw[i] >= 0x80 and i + 1 < n:
                end = i + 2
            else:
                end = i + 1
            return {
                "start": i,
                "end": end,
                "detail": f"invalid byte sequence for encoding {encoding}",
            }
        i += length
    return None


def choose_encoding(
    raw: bytes, requested: str
) -> tuple[int, Optional[dict[str, Any]]]:
    if requested != "auto":
        encoding = int(requested)
        issue = validate_encoding(raw, encoding)
        if issue is not None:
            issue = dict(issue)
            issue["detail"] = (
                f"invalid byte sequence for declared encoding {encoding}"
            )
        return encoding, issue

    issue_936 = validate_encoding(raw, 936)
    if issue_936 is None:
        return 936, None
    issue_932 = validate_encoding(raw, 932)
    if issue_932 is None:
        return 932, None
    # Prefer the contract-default code page for diagnostics when both fail.
    issue_936 = dict(issue_936)
    issue_936["detail"] = (
        "byte sequence is invalid under both auto candidates 936 and 932"
    )
    return 936, issue_936


# ---------------------------------------------------------------------------
# Phase 1: lexer / front end (raw bytes in, tokens + comment spans out)


def _is_ascii_ident_start(b: int) -> bool:
    return 0x41 <= b <= 0x5A or 0x61 <= b <= 0x7A or b == 0x5F


def _is_ascii_ident_char(b: int) -> bool:
    return _is_ascii_ident_start(b) or 0x30 <= b <= 0x39


def lex_source(
    raw: bytes, encoding: int, line_starts: list[int]
) -> LexResult:
    tokens: list[Token] = []
    comments: list[Comment] = []
    n = len(raw)
    i = 0

    def fail(start: int, end: int, reason: str, detail: str) -> LexResult:
        return LexResult(
            tokens=[],
            comments=comments,
            error=make_rejection(
                raw, line_starts, start, end, reason, detail
            ),
        )

    def scan_comment_unit(index: int, where: str) -> tuple[int, Optional[LexResult]]:
        length = _unit_length(raw, index, encoding)
        if length <= 0:
            return 0, fail(
                index,
                min(index + 2, n),
                "invalid_encoding",
                f"invalid byte sequence in {where}",
            )
        return length, None

    while i < n:
        b = raw[i]
        if b in (0x09, 0x0B, 0x0C, 0x20):
            i += 1
            continue
        if b in (0x0A, 0x0D):
            if b == 0x0D and i + 1 < n and raw[i + 1] == 0x0A:
                tokens.append(Token("NEWLINE", i, i + 2))
                i += 2
            else:
                tokens.append(Token("NEWLINE", i, i + 1))
                i += 1
            continue
        if b == 0x00:
            return fail(i, i + 1, "unsupported_character", "NUL byte")
        if b == 0x2F and i + 1 < n:
            next_byte = raw[i + 1]
            if next_byte == 0x2F:
                start = i
                i += 2
                while i < n and raw[i] not in (0x0A, 0x0D):
                    if raw[i] == 0x00:
                        return fail(
                            i, i + 1, "unsupported_character", "NUL byte"
                        )
                    if raw[i] >= 0x80:
                        length, issue = scan_comment_unit(i, "comment")
                        if issue is not None:
                            return issue
                        i += length
                    else:
                        i += 1
                comments.append(Comment(start, i, "line"))
                continue
            if next_byte == 0x2A:
                start = i
                i += 2
                depth = 1
                while depth > 0:
                    if i >= n:
                        return fail(
                            start,
                            n,
                            "unterminated_comment",
                            "block comment is not terminated",
                        )
                    c = raw[i]
                    if c == 0x00:
                        return fail(
                            i, i + 1, "unsupported_character", "NUL byte"
                        )
                    if c >= 0x80:
                        length, issue = scan_comment_unit(i, "comment")
                        if issue is not None:
                            return issue
                        i += length
                        continue
                    if c == 0x2F and i + 1 < n and raw[i + 1] == 0x2A:
                        depth += 1
                        i += 2
                        continue
                    if c == 0x2A and i + 1 < n and raw[i + 1] == 0x2F:
                        depth -= 1
                        i += 2
                        continue
                    if c == 0x0A or c == 0x0D:
                        if (
                            c == 0x0D
                            and i + 1 < n
                            and raw[i + 1] == 0x0A
                        ):
                            tokens.append(Token("NEWLINE", i, i + 2))
                            i += 2
                        else:
                            tokens.append(Token("NEWLINE", i, i + 1))
                            i += 1
                        continue
                    i += 1
                comments.append(Comment(start, i, "block"))
                continue

        # NSS markers are recognised only outside strings/comments.
        if b == 0x3C:  # '<'
            if raw[i : i + 5].lower() == b"<pre>":
                tokens.append(
                    Token("MARKER", i, i + 5, {"marker_kind": "pre"})
                )
                i += 5
                continue
            if raw[i : i + 6].lower() == b"</pre>":
                tokens.append(
                    Token("MARKER", i, i + 6, {"marker_kind": "pre_end"})
                )
                i += 6
                continue
        if b == 0x5B and raw[i + 1 : i + 5].lower() == b"text":  # '[text'
            k = i + 5
            while (
                k < n
                and raw[k] not in (0x5D, 0x0A, 0x0D, 0x00)
            ):
                k += 1
            if k < n and raw[k] == 0x5D and 1 <= k - (i + 5) <= 16:
                body = raw[i + 5 : k]
                if all(
                    0x30 <= c <= 0x39
                    or 0x41 <= c <= 0x5A
                    or 0x61 <= c <= 0x7A
                    or c == 0x5F
                    for c in body
                ):
                    marker_raw = raw[i : k + 1]
                    tokens.append(
                        Token(
                            "MARKER",
                            i,
                            k + 1,
                            {
                                "marker_kind": "text_tag",
                                "tag_sha256": hashlib.sha256(
                                    marker_raw
                                ).hexdigest(),
                            },
                        )
                    )
                    i = k + 1
                    continue

        if b == 0x22:  # string literal: raw bytes, no escapes/interpolation
            start = i
            i += 1
            content_start = i
            closed = False
            while i < n:
                c = raw[i]
                if c == 0x00:
                    return fail(
                        i, i + 1, "unsupported_character", "NUL byte"
                    )
                if c in (0x0A, 0x0D):
                    return fail(
                        start,
                        i,
                        "unterminated_string",
                        "string literal crosses a line break",
                    )
                if c >= 0x80:
                    length = _unit_length(raw, i, encoding)
                    if length <= 0:
                        return fail(
                            i,
                            min(i + 2, n),
                            "invalid_encoding",
                            "invalid byte sequence in string literal",
                        )
                    i += length
                    continue
                if c == 0x22:
                    text = raw[content_start:i]
                    i += 1
                    closed = True
                    break
                i += 1
            if not closed:
                return fail(
                    start,
                    n,
                    "unterminated_string",
                    "string literal reaches end of file",
                )
            tokens.append(Token("STRING", start, i, text))
            continue

        if _is_ascii_ident_start(b):
            start = i
            i += 1
            while i < n and _is_ascii_ident_char(raw[i]):
                i += 1
            tokens.append(
                Token("IDENT", start, i, raw[start:i].decode("ascii"))
            )
            continue

        if 0x30 <= b <= 0x39:
            start = i
            i += 1
            while i < n and 0x30 <= raw[i] <= 0x39:
                i += 1
            tokens.append(
                Token("INT", start, i, int(raw[start:i].decode("ascii")))
            )
            continue

        if b == 0x3A:
            tokens.append(Token("COLON", i, i + 1, ":"))
            i += 1
            continue
        if b == 0x3D:
            if i + 1 < n and raw[i + 1] == 0x3D:
                tokens.append(Token("OP", i, i + 2, "=="))
                i += 2
            else:
                tokens.append(Token("EQ", i, i + 1, "="))
                i += 1
            continue
        if b == 0x3B:
            tokens.append(Token("SEMI", i, i + 1, ";"))
            i += 1
            continue

        single_kind = {
            0x28: ("LPAREN", "("),
            0x29: ("RPAREN", ")"),
            0x7B: ("LBRACE", "{"),
            0x7D: ("RBRACE", "}"),
            0x5B: ("LBRACKET", "["),
            0x5D: ("RBRACKET", "]"),
            0x2C: ("COMMA", ","),
            0x2E: ("DOT", "."),
            0x3F: ("QUESTION", "?"),
        }
        if b in single_kind:
            kind, value = single_kind[b]
            tokens.append(Token(kind, i, i + 1, value))
            i += 1
            continue

        two_char_ops = {
            b"!=": "!=",
            b"<=": "<=",
            b">=": ">=",
            b"&&": "&&",
            b"||": "||",
        }
        if i + 1 < n and raw[i : i + 2] in two_char_ops:
            tokens.append(
                Token("OP", i, i + 2, two_char_ops[raw[i : i + 2]])
            )
            i += 2
            continue
        if b in b"+-*/%!&|^~<>":
            tokens.append(Token("OP", i, i + 1, chr(b)))
            i += 1
            continue

        if b >= 0x80:
            length = _unit_length(raw, i, encoding)
            if length <= 0:
                return fail(
                    i,
                    min(i + 2, n),
                    "invalid_encoding",
                    "invalid byte sequence",
                )
            return fail(
                i,
                i + length,
                "unsupported_character",
                "non-ASCII byte outside string or comment",
            )
        if b < 0x20 or b == 0x7F:
            return fail(
                i,
                i + 1,
                "unsupported_character",
                f"control byte 0x{b:02x}",
            )
        tokens.append(Token("UNKNOWN", i, i + 1, chr(b)))
        i += 1

    return LexResult(tokens=tokens, comments=comments, error=None)


# ---------------------------------------------------------------------------
# Phase 2: static structure parse (tokens -> items, labels, rejections)


def parse_structure(
    raw: bytes,
    encoding: int,
    lex: LexResult,
    line_starts: list[int],
) -> dict[str, Any]:
    tokens = lex.tokens
    n_tokens = len(tokens)
    pos = 0
    items: list[dict[str, Any]] = []
    rejections: list[dict[str, Any]] = []
    seen_labels: dict[str, dict[str, Any]] = {}
    seen_decls: set[str] = set()
    seen_entries: dict[str, dict[str, Any]] = {}

    def add_item_tokens(segment: list[Token], **fields: Any) -> dict[str, Any]:
        item = {
            "index": len(items),
            "src_start": segment[0].start,
            "src_end": segment[-1].end,
            "kind": "unsupported",
            "status": "pending",
            "reason": None,
            "detail": None,
            "is_instruction": False,
            "row": None,
            "opcode": None,
            "operand": None,
            "slot": None,
            "symbol": None,
            "target": None,
            "target_row": None,
            "text": None,
            "block_kind": None,
            "parent_index": None,
            "body_end_index": None,
            "source_form": None,
            "effect_name": None,
            "arg_count": None,
            "argument_kinds": None,
            "marker_kind": None,
            "tag_sha256": None,
            "condition_kind": None,
            "condition_start": None,
            "callee": None,
            "target_entry": None,
            "rhs_kind": None,
            "row_indices": None,
            "jump_row": None,
            "jump_operand": None,
        }
        item.update(fields)
        items.append(item)
        return item

    def reject_item(
        item: dict[str, Any],
        reason: str,
        detail: str,
        start: Optional[int] = None,
        end: Optional[int] = None,
    ) -> None:
        if item["status"] == "rejected":
            return
        item["status"] = "rejected"
        item["reason"] = reason
        item["detail"] = detail
        item["is_instruction"] = False
        rejections.append(
            make_rejection(
                raw,
                line_starts,
                item["src_start"] if start is None else start,
                item["src_end"] if end is None else end,
                reason,
                detail,
            )
        )

    def has_dynamic_marker(segment: Iterable[Token]) -> bool:
        return any(t.kind in DYNAMIC_TOKEN_KINDS for t in segment)

    def skip_separators() -> None:
        nonlocal pos
        while pos < n_tokens and tokens[pos].kind in ("NEWLINE", "SEMI"):
            pos += 1

    def consume_header_tokens() -> tuple[list[Token], Optional[Token], int]:
        """Collect tokens until '{' (same line or next line) or boundary."""
        nonlocal pos
        start = pos
        k = pos
        while k < n_tokens:
            t = tokens[k]
            if t.kind == "LBRACE":
                cleaned = [
                    tok for tok in tokens[start:k] if tok.kind != "NEWLINE"
                ]
                return cleaned + [t], t, k
            if t.kind == "NEWLINE":
                # Support Allman-style opening braces on the following line,
                # but only when the next non-newline token is '{'.
                m = k + 1
                while m < n_tokens and tokens[m].kind == "NEWLINE":
                    m += 1
                if m < n_tokens and tokens[m].kind == "LBRACE":
                    cleaned = [
                        tok
                        for tok in tokens[start:k]
                        if tok.kind != "NEWLINE"
                    ]
                    return cleaned + [tokens[m]], tokens[m], m
                return tokens[start:k], None, k
            if t.kind in ("SEMI", "RBRACE"):
                return tokens[start:k], None, k
            k += 1
        return [
            tok for tok in tokens[start:k] if tok.kind != "NEWLINE"
        ], None, k

    # ----- structured block helpers -------------------------------------

    def parse_block_body(
        depth: int,
        parent_index: Optional[int],
        stop_at_rbrace: bool = True,
    ) -> Optional[dict[str, Any]]:
        nonlocal pos
        while True:
            skip_separators()
            if pos >= n_tokens:
                return None
            tok = tokens[pos]
            if tok.kind == "RBRACE":
                if not stop_at_rbrace:
                    pos += 1
                    item = add_item_tokens(
                        [tok],
                        kind="block_end",
                        parent_index=parent_index,
                    )
                    reject_item(
                        item,
                        "unsupported_syntax",
                        "unexpected closing brace without an open block",
                    )
                    continue
                pos += 1
                item = add_item_tokens(
                    [tok],
                    kind="block_end",
                    parent_index=parent_index,
                )
                item["status"] = "supported"
                return item
            if tok.kind == "LBRACE":
                pos += 1
                item = add_item_tokens(
                    [tok],
                    kind="unsupported",
                    parent_index=parent_index,
                )
                reject_item(
                    item,
                    "unsupported_syntax",
                    "unexpected block opening brace",
                )
                continue
            if tok.kind == "MARKER":
                pos += 1
                marker = tok.value or {}
                item = add_item_tokens(
                    [tok],
                    kind="marker",
                    parent_index=parent_index,
                    marker_kind=marker.get("marker_kind", "unknown"),
                    tag_sha256=marker.get("tag_sha256"),
                )
                item["status"] = "supported"
                continue
            if tok.kind == "IDENT":
                keyword = tok.value
                if keyword in BLOCK_KEYWORDS:
                    parse_block_header(keyword, depth, parent_index)
                    continue
                if keyword == "if":
                    parse_if(depth, parent_index)
                    continue
                if keyword == "while":
                    parse_while(depth, parent_index)
                    continue
                if keyword == "else":
                    parse_else(depth, parent_index)
                    continue

            start_pos = pos
            segment: list[Token] = []
            while pos < n_tokens and tokens[pos].kind not in (
                "NEWLINE",
                "SEMI",
                "RBRACE",
                "LBRACE",
            ):
                segment.append(tokens[pos])
                pos += 1
            if not segment:
                # Defensive progress guarantee for an unexpected boundary.
                if pos == start_pos:
                    pos += 1
                continue
            classify_segment(segment, parent_index)

    def validate_block_header(
        header_tokens: list[Token], keyword: str
    ) -> tuple[Optional[str], Optional[str], Optional[str]]:
        """Return (symbol, reject_reason, reject_detail)."""
        body = header_tokens[1:-1] if header_tokens and header_tokens[-1].kind == "LBRACE" else header_tokens[1:]
        if has_dynamic_marker(body):
            return (
                None,
                "dynamic_expression",
                "block header contains a dynamic expression",
            )
        paren = 0
        for tok in body:
            if tok.kind == "LPAREN":
                paren += 1
                continue
            if tok.kind == "RPAREN":
                paren -= 1
                if paren < 0:
                    return (
                        None,
                        "unsupported_syntax",
                        "unbalanced parentheses in block header",
                    )
                continue
            if paren > 0 and tok.kind in ("COMMA", "IDENT", "INT", "STRING"):
                continue
            if paren > 0 and tok.kind == "DOT":
                continue
            if tok.kind not in BLOCK_HEADER_ALLOWED_KINDS:
                return (
                    None,
                    "unsupported_syntax",
                    "unsupported token in block header",
                )
        if paren != 0:
            return (
                None,
                "unsupported_syntax",
                "unbalanced parentheses in block header",
            )
        symbol = None
        for tok in body:
            if tok.kind == "IDENT" and not (
                symbol is not None
            ):
                if tok.value in RESERVED or tok.value in STATIC_LITERAL_IDENTS:
                    return (
                        tok.value,
                        "invalid_identifier",
                        f"block name '{tok.value}' is reserved",
                    )
                symbol = tok.value
                break
        if keyword in ("function", "method") and symbol is None:
            return (
                None,
                "unsupported_syntax",
                f"{keyword} block requires a name",
            )
        return symbol, None, None

    def parse_block_header(keyword: str, depth: int, parent_index: Optional[int]) -> None:
        nonlocal pos
        if depth > 128:
            start = pos
            pos = n_tokens
            item = add_item_tokens(tokens[start:max(start + 1, n_tokens)])
            reject_item(
                item,
                "unsupported_syntax",
                "block nesting is too deep",
            )
            return
        header_tokens, lbrace, lbrace_index = consume_header_tokens()
        if not header_tokens:
            pos += 1
            return
        if lbrace is None:
            item = add_item_tokens(
                header_tokens,
                kind="block_start",
                block_kind=keyword,
                parent_index=parent_index,
            )
            symbol, reason, detail = validate_block_header(header_tokens, keyword)
            item["symbol"] = symbol
            reject_item(
                item,
                reason or "unsupported_syntax",
                detail or "block header requires '{'",
            )
            pos = lbrace_index
            return
        item = add_item_tokens(
            header_tokens,
            kind="block_start",
            block_kind=keyword,
            parent_index=parent_index,
        )
        symbol, reason, detail = validate_block_header(header_tokens, keyword)
        item["symbol"] = symbol
        if reason is not None:
            reject_item(item, reason, detail or "invalid block header")
        elif keyword in ("function", "method") and symbol is not None:
            if symbol in seen_entries:
                reject_item(
                    item,
                    "duplicate_entry",
                    f"entry '{symbol}' is already defined",
                )
            else:
                seen_entries[symbol] = item
                item["status"] = "supported"
        else:
            item["status"] = "supported"
        pos = lbrace_index + 1
        end_item = parse_block_body(depth + 1, item["index"])
        if end_item is None:
            if item["status"] != "rejected":
                reject_item(
                    item,
                    "unterminated_block",
                    "block opening brace is not closed before end of file",
                )
        else:
            item["body_end_index"] = end_item["index"]
            end_item["parent_index"] = item["index"]
            end_item["block_header_index"] = item["index"]

    def parse_condition(
        header_tokens: list[Token]
    ) -> tuple[Optional[Token], Optional[str], Optional[str]]:
        # Header shape: keyword '(' IDENT ')' '{'
        if (
            len(header_tokens) >= 5
            and header_tokens[1].kind == "LPAREN"
            and header_tokens[-2].kind == "RPAREN"
            and header_tokens[-1].kind == "LBRACE"
        ):
            cond = header_tokens[2:-2]
            if (
                len(cond) == 1
                and cond[0].kind == "IDENT"
            ):
                name = cond[0].value
                if name in RESERVED or name in STATIC_LITERAL_IDENTS or name.startswith("__"):
                    return (
                        None,
                        "invalid_identifier",
                        f"condition identifier '{name}' is reserved",
                    )
                return cond[0], None, None
        if has_dynamic_marker(header_tokens[1:]):
            return (
                None,
                "dynamic_condition",
                "condition must be one static variable identifier",
            )
        return (
            None,
            "dynamic_condition",
            "condition must be one static variable identifier",
        )

    def parse_if(depth: int, parent_index: Optional[int]) -> None:
        nonlocal pos
        header_tokens, lbrace, lbrace_index = consume_header_tokens()
        if not header_tokens:
            pos += 1
            return
        item = add_item_tokens(
            header_tokens,
            kind="if",
            parent_index=parent_index,
        )
        cond, reason, detail = parse_condition(header_tokens)
        if cond is not None:
            item["symbol"] = cond.value
            item["condition_start"] = cond.start
            item["condition_kind"] = "static_slot"
            item["status"] = "supported"
        else:
            item["condition_kind"] = "dynamic"
            item["condition_start"] = header_tokens[0].start
            reject_item(item, reason or "dynamic_condition", detail or "dynamic condition")
        if lbrace is None:
            if item["status"] != "rejected":
                reject_item(
                    item,
                    "unsupported_syntax",
                    "if header requires a braced block",
                )
            pos = lbrace_index
            return
        pos = lbrace_index + 1
        end_item = parse_block_body(depth + 1, item["index"])
        if end_item is None:
            if item["status"] != "rejected":
                reject_item(
                    item,
                    "unterminated_block",
                    "if block is not closed before end of file",
                )
        else:
            item["body_end_index"] = end_item["index"]
            end_item["parent_index"] = item["index"]
            end_item["block_header_index"] = item["index"]
        skip_separators()
        if (
            pos < n_tokens
            and tokens[pos].kind == "IDENT"
            and tokens[pos].value == "else"
        ):
            parse_else(depth, item["index"])

    def parse_while(depth: int, parent_index: Optional[int]) -> None:
        nonlocal pos
        header_tokens, lbrace, lbrace_index = consume_header_tokens()
        if not header_tokens:
            pos += 1
            return
        item = add_item_tokens(
            header_tokens,
            kind="while",
            parent_index=parent_index,
        )
        cond, reason, detail = parse_condition(header_tokens)
        if cond is not None:
            item["symbol"] = cond.value
            item["condition_start"] = cond.start
            item["condition_kind"] = "static_slot"
            reject_item(
                item,
                "unsupported_control_flow",
                "SP35 v1 has no backward unconditional branch; "
                "while loops stay on the reference path",
            )
        else:
            item["condition_kind"] = "dynamic"
            item["condition_start"] = header_tokens[0].start
            reject_item(item, reason or "dynamic_condition", detail or "dynamic condition")
        if lbrace is None:
            pos = lbrace_index
            return
        pos = lbrace_index + 1
        end_item = parse_block_body(depth + 1, item["index"])
        if end_item is None:
            if item["status"] != "rejected":
                reject_item(
                    item,
                    "unterminated_block",
                    "while block is not closed before end of file",
                )
        else:
            item["body_end_index"] = end_item["index"]
            end_item["parent_index"] = item["index"]
            end_item["block_header_index"] = item["index"]

    def parse_else(depth: int, parent_index: Optional[int]) -> None:
        nonlocal pos
        header_tokens, lbrace, lbrace_index = consume_header_tokens()
        if not header_tokens:
            pos += 1
            return
        item = add_item_tokens(
            header_tokens,
            kind="else",
            parent_index=parent_index,
            condition_kind="else_branch",
        )
        reject_item(
            item,
            "unsupported_control_flow",
            "SP35 v1 has no unconditional jump; else branches stay on "
            "the reference path",
        )
        if lbrace is None:
            pos = lbrace_index
            return
        pos = lbrace_index + 1
        end_item = parse_block_body(depth + 1, item["index"])
        if end_item is not None:
            item["body_end_index"] = end_item["index"]
            end_item["parent_index"] = item["index"]
            end_item["block_header_index"] = item["index"]

    # ----- flat statement classification --------------------------------

    def split_call_args(arg_tokens: list[Token]) -> Optional[list[list[Token]]]:
        if not arg_tokens:
            return []
        result: list[list[Token]] = []
        current: list[Token] = []
        depth = 0
        for tok in arg_tokens:
            if tok.kind == "LPAREN":
                depth += 1
                current.append(tok)
                continue
            if tok.kind == "RPAREN":
                depth -= 1
                if depth < 0:
                    return None
                current.append(tok)
                continue
            if tok.kind == "COMMA" and depth == 0:
                if not current:
                    return None
                result.append(current)
                current = []
                continue
            current.append(tok)
        if depth != 0 or not current:
            return None
        result.append(current)
        return result

    def classify_static_arg(arg: list[Token]) -> Optional[str]:
        if len(arg) == 1:
            tok = arg[0]
            if tok.kind == "STRING":
                return "string"
            if tok.kind == "INT":
                return "int"
            if tok.kind == "IDENT" and tok.value in STATIC_LITERAL_IDENTS:
                return "literal"
            return None
        if (
            len(arg) == 2
            and arg[0].kind == "OP"
            and arg[0].value in ("+", "-")
            and arg[1].kind == "INT"
        ):
            return "int"
        return None

    def classify_call(segment: list[Token], item: dict[str, Any]) -> None:
        callee = segment[0].value
        open_index = 1
        if open_index >= len(segment) or segment[open_index].kind != "LPAREN":
            reject_item(
                item,
                "dynamic_call",
                "call target must be one static function identifier",
            )
            return
        depth = 0
        close_index: Optional[int] = None
        for k in range(open_index, len(segment)):
            kind = segment[k].kind
            if kind == "LPAREN":
                depth += 1
            elif kind == "RPAREN":
                depth -= 1
                if depth == 0:
                    close_index = k
                    break
            elif kind in ("LBRACE", "RBRACE", "LBRACKET", "RBRACKET"):
                reject_item(
                    item,
                    "dynamic_expression",
                    "call arguments contain unsupported grouping",
                )
                return
        if close_index is None:
            reject_item(
                item,
                "unsupported_syntax",
                "call parentheses are not balanced",
            )
            return
        if close_index != len(segment) - 1:
            trailing = segment[close_index + 1 :]
            if any(
                tok.kind in ("DOT", "LPAREN", "LBRACKET")
                for tok in trailing
            ):
                reject_item(
                    item,
                    "dynamic_call",
                    "call target must be one static function identifier",
                )
            else:
                reject_item(
                    item,
                    "ambiguous_syntax",
                    "unexpected tokens after call expression",
                )
            return
        known_builtin = (
            callee in TEXT_BUILTINS
            or callee in WAIT_BUILTINS
            or callee in EFFECT_BUILTINS
            or callee.startswith("TypeBegin")
        )
        if callee in RESERVED and not known_builtin:
            reject_item(
                item,
                "invalid_identifier",
                f"callee '{callee}' is reserved",
            )
            return
        nested = any(
            tok.kind == "LPAREN" for tok in segment[open_index + 1 : close_index]
        )
        if nested:
            reject_item(
                item,
                "dynamic_expression",
                "nested calls in arguments are not static",
            )
            return
        arg_tokens = segment[open_index + 1 : close_index]
        args = split_call_args(arg_tokens)
        if args is None:
            reject_item(
                item,
                "unsupported_syntax",
                "malformed call argument list",
            )
            return
        arg_kinds: list[Optional[str]] = [classify_static_arg(arg) for arg in args]
        if any(kind is None for kind in arg_kinds):
            reject_item(
                item,
                "dynamic_expression",
                "call arguments must be static literals",
            )
            return
        kinds_clean = [kind for kind in arg_kinds if kind is not None]
        item["source_form"] = callee
        item["arg_count"] = len(args)
        item["argument_kinds"] = kinds_clean

        if callee in TEXT_BUILTINS:
            if len(args) != 1:
                reject_item(
                    item,
                    "unsupported_syntax",
                    f"{callee} requires exactly one quoted string literal",
                )
                return
            arg = args[0]
            if len(arg) != 1 or arg[0].kind != "STRING":
                reject_item(
                    item,
                    "dynamic_expression",
                    f"{callee} requires a literal quoted string",
                )
                return
            item["kind"] = "show"
            item["text"] = arg[0].value
            item["status"] = "supported"
            return
        if callee in WAIT_BUILTINS:
            item["kind"] = "wait_input"
            item["status"] = "supported"
            return
        if callee in EFFECT_BUILTINS or callee.startswith("TypeBegin"):
            item["kind"] = "effect"
            if callee.startswith("TypeBegin"):
                item["effect_name"] = "TypeBegin"
            else:
                item["effect_name"] = callee
            item["status"] = "supported"
            return
        item["kind"] = "call"
        item["callee"] = callee
        item["status"] = "supported"  # resolved after all entries are known

    def classify_segment(segment: list[Token], parent_index: Optional[int]) -> None:
        first = segment[0]
        keyword = first.value if first.kind == "IDENT" else None

        # Label shorthand ``name:`` (must not shadow a statement keyword).
        if (
            keyword is not None
            and keyword not in RESERVED
            and len(segment) == 2
            and segment[1].kind == "COLON"
        ):
            name = keyword
            item = add_item_tokens(
                segment, kind="label", symbol=name, parent_index=parent_index
            )
            if name in seen_labels:
                reject_item(
                    item,
                    "duplicate_label",
                    f"label '{name}' is already defined",
                )
            else:
                seen_labels[name] = item
                item["status"] = "supported"
            return

        if keyword == "label":
            item = add_item_tokens(
                segment, kind="label", parent_index=parent_index
            )
            if len(segment) == 2 and segment[1].kind == "IDENT":
                name = segment[1].value
            elif (
                len(segment) == 3
                and segment[1].kind == "IDENT"
                and segment[2].kind == "COLON"
            ):
                name = segment[1].value
            else:
                reject_item(
                    item,
                    "unsupported_syntax",
                    "label definition requires an identifier",
                )
                return
            if name in RESERVED or name.startswith("__"):
                item["symbol"] = name
                reject_item(
                    item,
                    "invalid_identifier",
                    f"label name '{name}' is reserved",
                )
                return
            item["symbol"] = name
            if name in seen_labels:
                reject_item(
                    item,
                    "duplicate_label",
                    f"label '{name}' is already defined",
                )
            else:
                item["status"] = "supported"
                seen_labels[name] = item
            return

        if keyword in DECL_KEYWORDS:
            item = add_item_tokens(
                segment,
                kind="declaration",
                parent_index=parent_index,
                source_form=keyword,
            )
            if (
                len(segment) == 4
                and segment[1].kind == "IDENT"
                and segment[2].kind == "EQ"
                and segment[3].kind == "INT"
            ):
                name = segment[1].value
                slot = segment[3].value
                item["symbol"] = name
                item["slot"] = slot
                if name in RESERVED or name.startswith("__"):
                    reject_item(
                        item,
                        "invalid_identifier",
                        f"declaration name '{name}' is reserved",
                    )
                elif not 0 <= slot <= 255:
                    reject_item(
                        item,
                        "slot_out_of_range",
                        f"slot {slot} is outside 0..255",
                    )
                elif name in seen_decls:
                    reject_item(
                        item,
                        "duplicate_declaration",
                        f"slot name '{name}' is already declared",
                    )
                else:
                    seen_decls.add(name)
                    item["status"] = "supported"
            else:
                if len(segment) == 1:
                    reject_item(
                        item,
                        "missing_operand",
                        "declaration requires a name and slot",
                    )
                elif (
                    len(segment) >= 2
                    and segment[1].kind == "IDENT"
                    and len(segment) >= 3
                    and segment[2].kind != "EQ"
                ):
                    reject_item(
                        item,
                        "unsupported_syntax",
                        "declaration requires 'name = constant_slot'",
                    )
                else:
                    if len(segment) >= 2 and segment[1].kind == "IDENT":
                        item["symbol"] = segment[1].value
                    if has_dynamic_marker(segment) or (
                        len(segment) >= 4
                        and segment[3].kind == "IDENT"
                    ):
                        reject_item(
                            item,
                            "dynamic_expression",
                            "declaration slot must be a constant integer",
                        )
                    elif len(segment) > 4:
                        reject_item(
                            item,
                            "ambiguous_syntax",
                            "declaration accepts exactly one constant slot",
                        )
                    else:
                        reject_item(
                            item,
                            "unsupported_syntax",
                            "declaration requires 'name = constant_slot'",
                        )
            return

        if keyword == "read":
            item = add_item_tokens(
                segment,
                kind="read",
                is_instruction=True,
                parent_index=parent_index,
                source_form="read",
            )
            if len(segment) == 1:
                reject_item(item, "missing_operand", "read requires a slot")
            elif len(segment) == 2 and segment[1].kind == "INT":
                slot = segment[1].value
                item["slot"] = slot
                if 0 <= slot <= 255:
                    item["status"] = "supported"
                else:
                    reject_item(
                        item,
                        "slot_out_of_range",
                        f"slot {slot} is outside 0..255",
                    )
            elif len(segment) == 2 and segment[1].kind == "IDENT":
                item["symbol"] = segment[1].value
                item["status"] = "supported"  # resolved after declarations
            elif has_dynamic_marker(segment):
                reject_item(
                    item,
                    "dynamic_expression",
                    "read operand must be a constant slot or declared name",
                )
            elif len(segment) > 2:
                reject_item(
                    item,
                    "ambiguous_syntax",
                    "read accepts exactly one slot operand",
                )
            else:
                reject_item(
                    item,
                    "unsupported_syntax",
                    "read requires a single slot operand",
                )
            return

        if keyword == "jump_false":
            item = add_item_tokens(
                segment,
                kind="jump_false",
                is_instruction=True,
                parent_index=parent_index,
                source_form="jump_false",
            )
            if len(segment) == 1:
                reject_item(
                    item, "missing_operand", "jump_false requires a label"
                )
            elif len(segment) == 2 and segment[1].kind == "IDENT":
                label_name = segment[1].value
                item["target"] = label_name
                if label_name in RESERVED:
                    reject_item(
                        item,
                        "invalid_label_reference",
                        f"reserved word '{label_name}' is not a label",
                    )
                else:
                    item["status"] = "supported"  # resolved after labels
            elif len(segment) == 2 and segment[1].kind in ("INT", "STRING"):
                reject_item(
                    item,
                    "invalid_label_reference",
                    "jump_false requires a label identifier",
                )
            else:
                reject_item(
                    item,
                    "dynamic_condition",
                    "jump_false requires a static label, not an expression",
                )
            return

        if keyword == "show":
            item = add_item_tokens(
                segment,
                kind="show",
                is_instruction=True,
                parent_index=parent_index,
                source_form="show",
            )
            if len(segment) == 1:
                reject_item(
                    item, "missing_operand", "show requires a quoted string"
                )
            elif len(segment) == 2 and segment[1].kind == "STRING":
                item["text"] = segment[1].value
                item["status"] = "supported"
            elif (
                has_dynamic_marker(segment)
                or (len(segment) == 2 and segment[1].kind == "IDENT")
            ):
                reject_item(
                    item,
                    "dynamic_expression",
                    "show requires a literal quoted string; interpolation or "
                    "concatenation is not supported",
                )
            elif len(segment) > 2:
                reject_item(
                    item,
                    "ambiguous_syntax",
                    "show accepts exactly one quoted string literal",
                )
            else:
                reject_item(
                    item,
                    "unsupported_syntax",
                    "show requires a quoted string literal",
                )
            return

        if keyword in ("wait_input", "return"):
            item = add_item_tokens(
                segment,
                kind=keyword,
                is_instruction=True,
                parent_index=parent_index,
                source_form=keyword,
            )
            if len(segment) == 1:
                item["status"] = "supported"
            else:
                reject_item(
                    item,
                    "unsupported_syntax",
                    f"{keyword} takes no operands",
                )
            return

        # Assignment ``name = static_literal``.
        if (
            keyword is not None
            and len(segment) >= 2
            and segment[1].kind == "EQ"
        ):
            item = add_item_tokens(
                segment,
                kind="assignment",
                parent_index=parent_index,
                source_form="assignment",
                symbol=keyword,
            )
            if keyword in RESERVED or keyword.startswith("__"):
                reject_item(
                    item,
                    "invalid_identifier",
                    f"assignment target '{keyword}' is reserved",
                )
                return
            rhs = segment[2:]
            if not rhs:
                reject_item(
                    item,
                    "missing_operand",
                    "assignment requires a static value",
                )
                return
            rhs_kind = None
            if len(rhs) == 1 and rhs[0].kind in ("INT", "STRING"):
                rhs_kind = "int" if rhs[0].kind == "INT" else "string"
            elif (
                len(rhs) == 1
                and rhs[0].kind == "IDENT"
                and rhs[0].value in STATIC_LITERAL_IDENTS
            ):
                rhs_kind = "literal"
            elif (
                len(rhs) == 2
                and rhs[0].kind == "OP"
                and rhs[0].value in ("+", "-")
                and rhs[1].kind == "INT"
            ):
                rhs_kind = "int"
            if rhs_kind is None:
                reject_item(
                    item,
                    "dynamic_expression",
                    "assignment value must be one static literal",
                )
                return
            item["rhs_kind"] = rhs_kind
            item["status"] = "supported"
            return

        # Static/known function call or dynamic member call.
        if keyword is not None and len(segment) >= 2:
            if segment[1].kind == "LPAREN":
                item = add_item_tokens(
                    segment,
                    kind="call",
                    parent_index=parent_index,
                )
                classify_call(segment, item)
                return
            if segment[1].kind in ("DOT", "LBRACKET"):
                item = add_item_tokens(
                    segment,
                    kind="dynamic_call",
                    parent_index=parent_index,
                )
                reject_item(
                    item,
                    "dynamic_call",
                    "call target must be one static function identifier",
                )
                return

        # Anything else is explicitly rejected, never skipped.
        item = add_item_tokens(segment, kind="unsupported", parent_index=parent_index)
        if keyword is not None:
            detail = f"unsupported statement '{keyword}'"
        else:
            detail = "statement must start with an identifier keyword"
        reject_item(item, "unsupported_syntax", detail)

    # Parse the token stream as a sequence of top-level items/blocks.
    parse_block_body(0, None, stop_at_rbrace=False)

    # Resolve symbolic slots: explicit declarations first, then deterministic
    # first-appearance allocation for NSS assignments/conditions.
    decl_map: dict[str, int] = {}
    used_slots: set[int] = set()
    for item in items:
        if (
            item["kind"] == "declaration"
            and item["status"] == "supported"
            and item.get("symbol") is not None
            and item.get("slot") is not None
        ):
            decl_map[item["symbol"]] = item["slot"]
            used_slots.add(item["slot"])

    implicit_map: dict[str, int] = {}

    def resolve_slot_name(name: str) -> Optional[int]:
        if name in decl_map:
            return decl_map[name]
        if name in implicit_map:
            return implicit_map[name]
        for candidate in range(256):
            if candidate not in used_slots:
                used_slots.add(candidate)
                implicit_map[name] = candidate
                return candidate
        return None

    for item in items:
        if (
            item["kind"] in ("if", "while", "assignment")
            and item["status"] == "supported"
            and item.get("symbol") is not None
        ):
            slot = resolve_slot_name(item["symbol"])
            if slot is None:
                reject_item(
                    item,
                    "slot_out_of_range",
                    "no free boolean slot remains in 0..255",
                )
            else:
                item["slot"] = slot

    all_slots = dict(decl_map)
    all_slots.update(implicit_map)
    for item in items:
        if (
            item["kind"] == "read"
            and item["status"] == "supported"
            and item.get("slot") is None
            and item.get("symbol") is not None
        ):
            name = item["symbol"]
            if name in all_slots:
                item["slot"] = all_slots[name]
            else:
                reject_item(
                    item,
                    "undefined_slot",
                    f"slot name '{name}' is not declared",
                )

    # Resolve static user function/method calls against block entries.
    entry_names: dict[str, dict[str, Any]] = {}
    for item in items:
        if (
            item["kind"] == "block_start"
            and item.get("block_kind") in ("function", "method")
            and item["status"] == "supported"
            and item.get("symbol") is not None
        ):
            entry_names[item["symbol"]] = item
    for item in items:
        if item["kind"] == "call" and item["status"] == "supported":
            target = entry_names.get(item["callee"])
            if target is None:
                reject_item(
                    item,
                    "unsupported_syntax",
                    f"call to undefined function '{item['callee']}'",
                )
            else:
                item["target_entry"] = item["callee"]

    # Build the deterministic row plan (supports multi-row if headers).
    row_op_for_kind = {
        "read": OP_READ,
        "jump_false": OP_JUMP_FALSE,
        "show": OP_SHOW,
        "wait_input": OP_WAIT_INPUT,
        "return": OP_RETURN,
    }
    row_plan: list[dict[str, Any]] = []
    for item in items:
        if item["status"] != "supported":
            continue
        kind = item["kind"]
        if kind in row_op_for_kind:
            row_index = len(row_plan)
            item["row_indices"] = [row_index]
            operand: Optional[int] = 0
            if kind == "read":
                operand = item["slot"]
            elif kind == "jump_false":
                operand = None
            row_plan.append(
                {
                    "item": item,
                    "part": "only",
                    "opcode": row_op_for_kind[kind],
                    "operand": operand,
                    "source_offset": item["src_start"],
                }
            )
            item["row"] = row_index
            item["opcode"] = row_op_for_kind[kind]
            item["operand"] = operand
        elif kind == "if":
            first_row = len(row_plan)
            cond_start = item.get("condition_start")
            source_offset = (
                int(cond_start)
                if cond_start is not None
                else item["src_start"]
            )
            row_plan.append(
                {
                    "item": item,
                    "part": "condition",
                    "opcode": OP_READ,
                    "operand": item["slot"],
                    "source_offset": source_offset,
                }
            )
            row_plan.append(
                {
                    "item": item,
                    "part": "branch",
                    "opcode": OP_JUMP_FALSE,
                    "operand": None,
                    "source_offset": item["src_start"],
                }
            )
            item["row_indices"] = [first_row, first_row + 1]
            item["row"] = first_row
            item["opcode"] = OP_READ
            item["operand"] = item["slot"]
            item["jump_row"] = first_row + 1

    # Resolve label targets to the next emitted row.
    labels_by_name: dict[str, dict[str, Any]] = {}
    for item in items:
        if item["kind"] == "label" and item["status"] == "supported":
            labels_by_name[item["symbol"]] = item
    for item in items:
        if item["kind"] != "label" or item["status"] != "supported":
            continue
        target_row = None
        for row_index, row_entry in enumerate(row_plan):
            if row_entry["item"]["index"] > item["index"]:
                target_row = row_index
                break
        if target_row is None:
            reject_item(
                item,
                "label_out_of_range",
                "label has no following instruction",
            )
        else:
            item["target_row"] = target_row

    # Resolve jump_false targets.
    for item in items:
        if item["kind"] != "jump_false" or item["status"] != "supported":
            continue
        label = labels_by_name.get(item["target"])
        if (
            label is None
            or label["status"] != "supported"
            or label.get("target_row") is None
        ):
            reject_item(
                item,
                "undefined_label",
                f"label '{item['target']}' is not declared or has no target",
            )
        else:
            target_row = label["target_row"]
            item["target_row"] = target_row
            item["operand"] = target_row * 16
            if item.get("row") is not None:
                row_plan[item["row"]]["operand"] = item["operand"]

    # Resolve simple if (no else) forward branches.
    for item in items:
        if item["kind"] != "if" or item["status"] != "supported":
            continue
        target_row = None
        body_end = item.get("body_end_index")
        if body_end is not None:
            for row_index, row_entry in enumerate(row_plan):
                if row_entry["item"]["index"] > body_end:
                    target_row = row_index
                    break
        if target_row is None:
            reject_item(
                item,
                "unsupported_control_flow",
                "if block has no following instruction to branch to",
            )
        else:
            item["target_row"] = target_row
            item["jump_operand"] = target_row * 16
            if item.get("jump_row") is not None:
                row_plan[item["jump_row"]]["operand"] = item["jump_operand"]

    # Validate final instruction is a return.
    force_whole_rejection = False
    if not rejections:
        if not row_plan:
            rejections.append(
                make_rejection(
                    raw,
                    line_starts,
                    0,
                    len(raw),
                    "missing_return",
                    "script has no instruction ending in return",
                )
            )
            force_whole_rejection = len(raw) > 0
        else:
            last_row = row_plan[-1]
            if last_row["opcode"] != OP_RETURN:
                reject_item(
                    last_row["item"],
                    "missing_return",
                    "last instruction must be return",
                )

    # Deduplicate and canonically order rejection table.
    seen_rej: set[tuple[Any, ...]] = set()
    ordered_rejections: list[dict[str, Any]] = []
    for rej in sorted(
        rejections,
        key=lambda r: (
            r["src_start"],
            r["src_end"],
            r["reason"],
            r["detail"],
        ),
    ):
        key = (
            rej["src_start"],
            rej["src_end"],
            rej["reason"],
            rej["detail"],
        )
        if key not in seen_rej:
            seen_rej.add(key)
            ordered_rejections.append(rej)
    rejections = ordered_rejections
    accepted = not rejections

    # Final statuses and tables.
    statements: list[dict[str, Any]] = []
    labels: list[dict[str, Any]] = []
    declarations: list[dict[str, Any]] = []
    entries: list[dict[str, Any]] = []
    for item in items:
        if accepted:
            if item["kind"] in ROW_KINDS:
                status = "compiled"
            elif item["kind"] in ("label", "block_start", "call"):
                status = "resolved"
            else:
                status = "static"
            reason = None
            detail = None
        else:
            if item["status"] == "rejected":
                status = "rejected"
                reason = item["reason"]
                detail = item["detail"]
            else:
                status = "blocked"
                reason = "script_rejected"
                detail = "another construct in this script was rejected"
        item["final_status"] = status
        item["final_reason"] = reason
        item["final_detail"] = detail

        if item["kind"] == "declaration":
            declarations.append(
                {
                    "name": item.get("symbol"),
                    "slot": item.get("slot"),
                    "src_start": item["src_start"],
                    "src_end": item["src_end"],
                    "status": status,
                    "reason": reason,
                    "detail": detail,
                }
            )
        elif item["kind"] == "label":
            labels.append(
                {
                    "name": item.get("symbol"),
                    "src_start": item["src_start"],
                    "src_end": item["src_end"],
                    "status": status,
                    "target_row": (
                        item.get("target_row") if accepted else None
                    ),
                    "target_source_offset": None,  # filled on acceptance
                    "reason": reason,
                    "detail": detail,
                }
            )
        elif item["kind"] == "block_start":
            entries.append(
                {
                    "kind": "block_start",
                    "block_kind": item.get("block_kind"),
                    "name": item.get("symbol"),
                    "src_start": item["src_start"],
                    "src_end": item["src_end"],
                    "parent_index": item.get("parent_index"),
                    "body_end_index": (
                        item.get("body_end_index") if accepted else None
                    ),
                    "status": status,
                    "reason": reason,
                    "detail": detail,
                }
            )

        statement = {
            "index": item["index"],
            "kind": item["kind"],
            "src_start": item["src_start"],
            "src_end": item["src_end"],
            "status": status,
            "row": (
                item["row"]
                if accepted and item["kind"] in ROW_KINDS
                else None
            ),
            "opcode": None,
            "opcode_name": None,
            "operand": None,
            "slot": item.get("slot"),
            "symbol": item.get("symbol"),
            "target": item.get("target"),
            "target_row": (
                item.get("target_row")
                if accepted and item["kind"] in ("jump_false", "if")
                else None
            ),
            "text_bytes": (
                len(item["text"])
                if item["kind"] == "show" and item.get("text") is not None
                else None
            ),
            "reason": reason,
            "detail": detail,
            "source_form": item.get("source_form"),
            "block_kind": item.get("block_kind"),
            "parent_index": item.get("parent_index"),
            "body_end_index": (
                item.get("body_end_index") if accepted else None
            ),
            "effect_name": item.get("effect_name"),
            "arg_count": item.get("arg_count"),
            "argument_kinds": item.get("argument_kinds"),
            "marker_kind": item.get("marker_kind"),
            "tag_sha256": item.get("tag_sha256"),
            "condition_kind": item.get("condition_kind"),
            "condition_start": item.get("condition_start"),
            "callee": item.get("callee"),
            "target_entry": item.get("target_entry"),
            "rhs_kind": item.get("rhs_kind"),
            "rows": item.get("row_indices") if accepted else None,
            "jump_row": item.get("jump_row") if accepted else None,
            "jump_operand": item.get("jump_operand") if accepted else None,
        }
        statements.append(statement)

    # Coverage partition (every byte [0,len) has exactly one entry).
    coverage: list[dict[str, Any]] = []
    if len(raw) > 0:
        if force_whole_rejection:
            rej = rejections[0]
            coverage.append(
                {
                    "src_start": 0,
                    "src_end": len(raw),
                    "kind": "source",
                    "status": "rejected",
                    "reason": rej["reason"],
                    "detail": rej["detail"],
                    "line": 1,
                    "column": 1,
                }
            )
        else:
            coverage_entries: list[dict[str, Any]] = []
            for item in items:
                status = item["final_status"]
                reason = item["final_reason"]
                detail = item["final_detail"]
                if item["kind"] == "declaration":
                    cov_kind = "declaration"
                elif item["kind"] == "label":
                    cov_kind = "label"
                elif item["kind"] == "block_start":
                    cov_kind = "block_start"
                elif item["kind"] == "block_end":
                    cov_kind = "block_end"
                elif item["kind"] == "marker":
                    cov_kind = "marker"
                else:
                    cov_kind = "statement"
                entry: dict[str, Any] = {
                    "src_start": item["src_start"],
                    "src_end": item["src_end"],
                    "kind": cov_kind,
                    "status": status,
                    "reason": reason,
                    "detail": detail,
                }
                if item["kind"] not in (
                    "declaration",
                    "label",
                    "block_start",
                    "block_end",
                ):
                    entry["statement_kind"] = item["kind"]
                if item["kind"] == "declaration":
                    entry["symbol"] = item.get("symbol")
                    entry["slot"] = item.get("slot")
                elif item["kind"] == "label":
                    entry["symbol"] = item.get("symbol")
                    entry["target_row"] = (
                        item.get("target_row") if accepted else None
                    )
                elif item["kind"] == "block_start":
                    entry["block_kind"] = item.get("block_kind")
                    entry["symbol"] = item.get("symbol")
                    entry["parent_index"] = item.get("parent_index")
                elif item["kind"] == "marker":
                    entry["marker_kind"] = item.get("marker_kind")
                    entry["tag_sha256"] = item.get("tag_sha256")
                elif item["kind"] == "assignment":
                    entry["slot"] = item.get("slot")
                    entry["rhs_kind"] = item.get("rhs_kind")
                elif item["kind"] == "effect":
                    entry["effect_name"] = item.get("effect_name")
                    entry["arg_count"] = item.get("arg_count")
                elif item["kind"] == "call":
                    entry["callee"] = item.get("callee")
                    entry["target_entry"] = item.get("target_entry")
                elif item["kind"] in ROW_KINDS:
                    entry["slot"] = item.get("slot")
                    if item["kind"] == "jump_false":
                        entry["target"] = item.get("target")
                        entry["target_row"] = (
                            item.get("target_row") if accepted else None
                        )
                    elif item["kind"] == "show":
                        entry["text_bytes"] = (
                            len(item["text"])
                            if item.get("text") is not None
                            else None
                        )
                    elif item["kind"] == "if":
                        entry["target_row"] = (
                            item.get("target_row") if accepted else None
                        )
                        entry["condition_start"] = item.get(
                            "condition_start"
                        )
                    if accepted and item.get("row") is not None:
                        entry["row"] = item["row"]
                        entry["opcode"] = item.get("opcode")
                        entry["opcode_name"] = (
                            OP_NAMES[item["opcode"]]
                            if item.get("opcode") is not None
                            else None
                        )
                        entry["operand"] = item.get("operand")
                        if item["kind"] == "if":
                            entry["jump_row"] = item.get("jump_row")
                            entry["jump_opcode"] = "SP_JUMP_FALSE"
                            entry["jump_operand"] = item.get("jump_operand")
                coverage_entries.append(entry)

            # Comments wholly outside parsed constructs are explicit ignored
            # entries.  Comments inside a statement span are already part of
            # that statement's byte interval.
            for comment in lex.comments:
                contained = False
                overlaps = False
                for item in items:
                    if (
                        item["src_start"] <= comment.start
                        and comment.end <= item["src_end"]
                    ):
                        contained = True
                        break
                    if not (
                        comment.end <= item["src_start"]
                        or comment.start >= item["src_end"]
                    ):
                        overlaps = True
                        break
                if contained or overlaps:
                    continue
                coverage_entries.append(
                    {
                        "src_start": comment.start,
                        "src_end": comment.end,
                        "kind": "comment",
                        "status": "ignored",
                        "reason": None,
                        "detail": comment.kind,
                        "comment_kind": comment.kind,
                    }
                )

            coverage_entries.sort(
                key=lambda e: (e["src_start"], e["src_end"])
            )
            cursor = 0
            for entry in coverage_entries:
                if entry["src_start"] < cursor:
                    # Should be impossible after lexer/parser rules.
                    continue
                if entry["src_start"] > cursor:
                    coverage.append(
                        {
                            "src_start": cursor,
                            "src_end": entry["src_start"],
                            "kind": "trivia",
                            "status": "ignored",
                            "reason": None,
                            "detail": None,
                        }
                    )
                coverage.append(entry)
                cursor = entry["src_end"]
            if cursor < len(raw):
                coverage.append(
                    {
                        "src_start": cursor,
                        "src_end": len(raw),
                        "kind": "trivia",
                        "status": "ignored",
                        "reason": None,
                        "detail": None,
                    }
                )

    return {
        "encoding": encoding,
        "accepted": accepted,
        "items": items,
        "labels": labels,
        "declarations": declarations,
        "entries": entries,
        "statements": statements,
        "coverage": coverage,
        "rejections": rejections,
        "candidates": [
            row["item"] for row in row_plan
        ],
        "row_plan": row_plan,
        "labels_by_name": labels_by_name,
    }


# ---------------------------------------------------------------------------
# Phase 3: SP35 v1 instruction generation


def emit_sp35(
    raw: bytes, encoding: int, parse: dict[str, Any]
) -> tuple[bytes, list[tuple[int, int, int, int]], bytes, list[dict[str, Any]]]:
    row_plan: list[dict[str, Any]] = parse["row_plan"]
    strings = bytearray()
    rows: list[tuple[int, int, int, int]] = []

    for row_index, row_entry in enumerate(row_plan):
        opcode = row_entry["opcode"]
        item = row_entry["item"]
        if opcode == OP_READ:
            operand = row_entry["operand"]
        elif opcode == OP_JUMP_FALSE:
            operand = row_entry["operand"]
            if operand is None:
                raise RuntimeError("unresolved jump has no target row")
        elif opcode == OP_SHOW:
            operand = len(strings)
            text = item["text"]
            assert isinstance(text, (bytes, bytearray))
            strings.extend(text)
            strings.append(0)
            row_entry["operand"] = operand
            if row_entry["part"] == "condition":
                item["operand"] = operand
        elif opcode == OP_WAIT_INPUT:
            operand = 0
        elif opcode == OP_RETURN:
            operand = 0
        else:
            raise RuntimeError(f"unexpected row opcode {opcode}")

        row_entry["final_operand"] = operand
        source_offset = row_entry["source_offset"]
        converted_offset = source_offset  # rewrite version 1 = identity
        rows.append(
            (opcode, operand, source_offset, converted_offset)
        )

    if not rows or rows[-1][0] != OP_RETURN:
        raise RuntimeError("internal invariant: missing final SP_RETURN")

    strings_bytes = bytes(strings)
    blob = encode(
        raw,
        raw,
        rows,
        strings_bytes,
        encoding=encoding,
        rewrite=REWRITE_VERSION,
    )
    caps = 0
    for opcode, _operand, _src, _dst in rows:
        caps |= CAPS_BY_OP[opcode]
    head, decoded_rows, decoded_strings = read_pack(
        blob,
        hashlib.sha256(raw).digest(),
        caps,
        encoding=encoding,
        rewrite=REWRITE_VERSION,
    )
    if (
        head != (len(rows), caps, len(raw), len(raw))
        or list(decoded_rows) != rows
        or decoded_strings != strings_bytes
    ):
        raise RuntimeError("internal invariant: SP35 read-back mismatch")

    # Fill final statement/coverage opcode metadata for accepted package.
    for item in parse["items"]:
        if item["kind"] in ROW_KINDS and item.get("opcode") is not None:
            statement = parse["statements"][item["index"]]
            statement["opcode"] = item["opcode"]
            statement["opcode_name"] = OP_NAMES[item["opcode"]]
            statement["operand"] = item["operand"]
            statement["row"] = item["row"]
            statement["rows"] = item.get("row_indices")
            if item["kind"] == "if":
                statement["jump_row"] = item.get("jump_row")
                statement["jump_operand"] = item.get("jump_operand")
        if item["kind"] == "label" and item.get("target_row") is not None:
            target_row = item["target_row"]
            if 0 <= target_row < len(row_plan):
                target_item = row_plan[target_row]["item"]
                for label in parse["labels"]:
                    if (
                        label["src_start"] == item["src_start"]
                        and label["src_end"] == item["src_end"]
                    ):
                        label["target_source_offset"] = target_item["src_start"]

    # Update coverage entries with final row/opcode/operand values.
    for entry in parse["coverage"]:
        if entry.get("kind") == "statement" and entry.get("status") == "compiled":
            match = None
            for item in parse["items"]:
                if (
                    item["src_start"] == entry["src_start"]
                    and item["src_end"] == entry["src_end"]
                    and item["kind"] == entry.get("statement_kind")
                ):
                    match = item
                    break
            if match is not None and match.get("opcode") is not None:
                entry["row"] = match["row"]
                entry["opcode"] = match["opcode"]
                entry["opcode_name"] = OP_NAMES[match["opcode"]]
                entry["operand"] = match["operand"]
                if match["kind"] == "jump_false":
                    entry["target_row"] = match.get("target_row")
                elif match["kind"] == "if":
                    entry["target_row"] = match.get("target_row")
                    entry["jump_row"] = match.get("jump_row")
                    entry["jump_operand"] = match.get("jump_operand")
        elif entry.get("kind") == "label" and entry.get("status") == "resolved":
            for label in parse["labels"]:
                if (
                    label["src_start"] == entry["src_start"]
                    and label["src_end"] == entry["src_end"]
                ):
                    entry["target_row"] = label["target_row"]
                    break

    rows_dicts = [
        {
            "row": index,
            "opcode": opcode,
            "opcode_name": OP_NAMES[opcode],
            "operand": operand,
            "source_offset": source_offset,
            "converted_offset": converted_offset,
        }
        for index, (opcode, operand, source_offset, converted_offset) in enumerate(rows)
    ]
    return blob, rows, strings_bytes, rows_dicts


# ---------------------------------------------------------------------------
# Per-script driver and manifest production


def compile_script(
    relative_path: str,
    raw: bytes,
    requested_encoding: str = "auto",
) -> dict[str, Any]:
    line_starts = build_line_starts(raw)
    source_sha = hashlib.sha256(raw).hexdigest()

    def rejected_result(
        encoding: int,
        rejections: list[dict[str, Any]],
        parse: Optional[dict[str, Any]] = None,
        coverage: Optional[list[dict[str, Any]]] = None,
    ) -> dict[str, Any]:
        structure = {
            "source_bytes": len(raw),
            "encoding": encoding,
            "rewrite_version": REWRITE_VERSION,
            "status": "rejected",
            "capabilities": 0,
            "instruction_count": 0,
            "string_bytes": 0,
            "labels": parse["labels"] if parse else [],
            "declarations": parse["declarations"] if parse else [],
            "entries": parse["entries"] if parse else [],
            "statements": parse["statements"] if parse else [],
            "rows": [],
        }
        if coverage is None:
            coverage = []
            if len(raw) > 0 and rejections:
                first = rejections[0]
                error_start = max(0, min(first["src_start"], len(raw)))
                error_end = max(error_start, min(first["src_end"], len(raw)))
                block_reason = (
                    "invalid_encoding"
                    if first["reason"] == "invalid_encoding"
                    else "lexical_error"
                )
                if error_start > 0:
                    coverage.append(
                        {
                            "src_start": 0,
                            "src_end": error_start,
                            "kind": "source",
                            "status": "blocked",
                            "reason": block_reason,
                            "detail": "not analyzed because of an earlier lexical/encoding error",
                        }
                    )
                if error_end > error_start:
                    coverage.append(
                        {
                            "src_start": error_start,
                            "src_end": error_end,
                            "kind": "source",
                            "status": "rejected",
                            "reason": first["reason"],
                            "detail": first["detail"],
                            "line": first["line"],
                            "column": first["column"],
                        }
                    )
                if error_end < len(raw):
                    coverage.append(
                        {
                            "src_start": error_end,
                            "src_end": len(raw),
                            "kind": "source",
                            "status": "blocked",
                            "reason": block_reason,
                            "detail": "not analyzed because of an earlier lexical/encoding error",
                        }
                    )
                if not coverage:
                    coverage.append(
                        {
                            "src_start": 0,
                            "src_end": len(raw),
                            "kind": "source",
                            "status": "rejected",
                            "reason": first["reason"],
                            "detail": first["detail"],
                            "line": first["line"],
                            "column": first["column"],
                        }
                    )
        return {
            "path": relative_path,
            "entry": {
                "path": relative_path,
                "source_sha256": source_sha,
                "source_bytes": len(raw),
                "encoding": encoding,
                "rewrite_version": REWRITE_VERSION,
                "status": "rejected",
                "package": None,
                "package_sha256": None,
                "package_bytes": 0,
                "capabilities": 0,
                "instruction_count": 0,
                "string_bytes": 0,
                "rejection_count": len(rejections),
            },
            "structure": structure,
            "coverage": coverage,
            "rejections": rejections,
            "sha256": {
                "source": source_sha,
                "package": None,
                "package_bytes": 0,
            },
            "blob": None,
        }

    encoding, encoding_issue = choose_encoding(raw, requested_encoding)
    if encoding_issue is not None:
        rej = make_rejection(
            raw,
            line_starts,
            encoding_issue["start"],
            encoding_issue["end"],
            "invalid_encoding",
            encoding_issue["detail"],
        )
        return rejected_result(encoding, [rej])

    lex = lex_source(raw, encoding, line_starts)
    if lex.error is not None:
        return rejected_result(encoding, [lex.error])

    parse = parse_structure(raw, encoding, lex, line_starts)
    if not parse["accepted"]:
        return rejected_result(
            encoding,
            parse["rejections"],
            parse=parse,
            coverage=parse["coverage"],
        )

    # Emit phase 3 and fill tables.
    blob, rows, strings, rows_dicts = emit_sp35(raw, encoding, parse)
    caps = 0
    for opcode, _operand, _src, _dst in rows:
        caps |= CAPS_BY_OP[opcode]

    # Build final statements table with opcode metadata from items.
    statements: list[dict[str, Any]] = []
    for item in parse["items"]:
        statement = parse["statements"][item["index"]]
        if item["kind"] in ROW_KINDS and item.get("opcode") is not None:
            statement["opcode"] = item["opcode"]
            statement["opcode_name"] = OP_NAMES[item["opcode"]]
            statement["operand"] = item["operand"]
            statement["row"] = item["row"]
        statements.append(statement)

    structure = {
        "source_bytes": len(raw),
        "encoding": encoding,
        "rewrite_version": REWRITE_VERSION,
        "status": "compiled",
        "capabilities": caps,
        "instruction_count": len(rows),
        "string_bytes": len(strings),
        "labels": parse["labels"],
        "declarations": parse["declarations"],
        "entries": parse["entries"],
        "statements": statements,
        "rows": rows_dicts,
    }
    # Coverage was updated in place by emit_sp35 for compiled rows.
    package_rel = relative_path + ".sp35"
    package_sha = hashlib.sha256(blob).hexdigest()
    return {
        "path": relative_path,
        "entry": {
            "path": relative_path,
            "source_sha256": source_sha,
            "source_bytes": len(raw),
            "encoding": encoding,
            "rewrite_version": REWRITE_VERSION,
            "status": "compiled",
            "package": package_rel,
            "package_sha256": package_sha,
            "package_bytes": len(blob),
            "capabilities": caps,
            "instruction_count": len(rows),
            "string_bytes": len(strings),
            "rejection_count": 0,
        },
        "structure": structure,
        "coverage": parse["coverage"],
        "rejections": [],
        "sha256": {
            "source": source_sha,
            "package": package_sha,
            "package_bytes": len(blob),
        },
        "blob": blob,
    }


# ---------------------------------------------------------------------------
# Directory enumeration, output writing, CLI


def enumerate_source_files(source_dir: Path, order: str) -> list[str]:
    """Enumerate files in the requested order, then canonicalise the result."""
    found: list[str] = []
    for root, dirs, files in os.walk(source_dir):
        # The switch intentionally changes raw enumeration order; the final
        # canonical sort below must make all outputs independent of it.
        if order == "normal":
            dirs.sort()
            files.sort()
        else:
            dirs.sort(reverse=True)
            files.sort(reverse=True)
        for name in files:
            full = Path(root) / name
            if full.is_file():
                found.append(
                    full.relative_to(source_dir).as_posix()
                )
    if order == "reverse":
        found.reverse()
    # Canonical UTF-8 byte ordering of POSIX relative paths.
    return sorted(set(found), key=lambda value: value.encode("utf-8"))


def _json_bytes(value: Any) -> bytes:
    return (
        json.dumps(
            value,
            ensure_ascii=True,
            sort_keys=True,
            indent=2,
        )
        + "\n"
    ).encode("ascii")


def _write_json(path: Path, value: Any) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(_json_bytes(value))


def compile_directory(
    source_dir: Path,
    out_dir: Path,
    manifest_path: Path,
    order: str = "normal",
    requested_encoding: str = "auto",
) -> dict[str, Any]:
    source_dir = Path(source_dir)
    out_dir = Path(out_dir)
    manifest_path = Path(manifest_path)
    if not source_dir.is_dir():
        raise FileNotFoundError(f"source directory not found: {source_dir}")
    out_dir.mkdir(parents=True, exist_ok=True)
    manifest_path.parent.mkdir(parents=True, exist_ok=True)

    files = enumerate_source_files(source_dir, order)
    scripts_entries: list[dict[str, Any]] = []
    structure: dict[str, Any] = {}
    coverage: dict[str, Any] = {}
    rejections: dict[str, Any] = {}
    sha256_table: dict[str, Any] = {}

    for rel in files:
        raw = (source_dir / Path(*rel.split("/"))).read_bytes()
        result = compile_script(rel, raw, requested_encoding)
        blob = result["blob"]
        package_rel = result["entry"]["package"]
        if blob is not None:
            assert package_rel is not None
            destination = out_dir / Path(*package_rel.split("/"))
            destination.parent.mkdir(parents=True, exist_ok=True)
            destination.write_bytes(blob)
        else:
            stale = out_dir / Path(*(rel + ".sp35").split("/"))
            if stale.exists() and stale.is_file():
                stale.unlink()
        scripts_entries.append(result["entry"])
        structure[rel] = result["structure"]
        coverage[rel] = result["coverage"]
        rejections[rel] = result["rejections"]
        sha256_table[rel] = result["sha256"]

    compiled_count = sum(
        1 for item in scripts_entries if item["status"] == "compiled"
    )
    rejected_count = sum(
        1 for item in scripts_entries if item["status"] == "rejected"
    )
    manifest = {
        "manifest_format": MANIFEST_FORMAT,
        "compiler": COMPILER_ID,
        "contract": "SP35-v1",
        "rewrite_version": REWRITE_VERSION,
        "default_encoding": DEFAULT_ENCODING,
        "output_tables": {
            "structure": "structure.json",
            "coverage": "coverage.json",
            "rejections": "rejections.json",
            "sha256": "sha256.json",
        },
        "counts": {
            "sources": len(scripts_entries),
            "compiled": compiled_count,
            "rejected": rejected_count,
        },
        "scripts": scripts_entries,
        "structure": structure,
        "coverage": coverage,
        "rejections": rejections,
        "sha256": sha256_table,
    }

    _write_json(manifest_path, manifest)
    _write_json(out_dir / "structure.json", structure)
    _write_json(out_dir / "coverage.json", coverage)
    _write_json(out_dir / "rejections.json", rejections)
    _write_json(out_dir / "sha256.json", sha256_table)
    return manifest


# ---------------------------------------------------------------------------
# Ticket 42: redacted static inventory report

SAFE_BLOCK_KINDS = frozenset({"chapter", "scene", "function", "method"})
SAFE_MARKER_KINDS = frozenset({"pre", "pre_end", "text_tag"})
SAFE_EFFECT_NAMES = frozenset({"TypeBegin", "CreateTexture", "Move", "Fade"})
SAFE_SOURCE_FORMS = frozenset(
    {
        "show",
        "SetTextA",
        "SetTextAH",
        "wait_input",
        "Wait",
        "WaitKey",
        "read",
        "jump_false",
        "return",
        "var",
        "slot",
        "let",
        "declare",
        "assignment",
    }
)
SAFE_COVERAGE_KINDS = frozenset(
    {
        "read",
        "jump_false",
        "show",
        "wait_input",
        "return",
        "if",
        "while",
        "else",
        "assignment",
        "effect",
        "marker",
        "call",
        "dynamic_call",
        "unsupported",
        "block_start",
        "block_end",
        "declaration",
        "label",
        "comment",
        "trivia",
        "source",
    }
)


def _inventory_construct(item: dict[str, Any]) -> str:
    kind = item.get("kind")
    if kind == "block_start":
        block_kind = item.get("block_kind")
        if block_kind in SAFE_BLOCK_KINDS:
            return f"{block_kind}_block"
        return "block"
    if kind == "show":
        form = item.get("source_form")
        if form in ("SetTextA", "SetTextAH"):
            return form
        return "show"
    if kind == "wait_input":
        form = item.get("source_form")
        if form in ("Wait", "WaitKey"):
            return form
        return "wait_input"
    if kind == "effect":
        effect = item.get("effect_name")
        if effect in SAFE_EFFECT_NAMES:
            return f"effect_{effect}"
        return "effect_unknown"
    if kind == "call":
        return "function_call"
    if kind == "dynamic_call":
        return "dynamic_call"
    if kind in (
        "read",
        "jump_false",
        "return",
        "if",
        "while",
        "else",
        "assignment",
        "marker",
        "label",
        "declaration",
        "block_end",
    ):
        return kind
    if kind == "unsupported":
        return "unknown"
    return "other"


def _inventory_entry_id(
    rel: str, kind: str, symbol: Optional[str], src_start: int, src_end: int
) -> str:
    payload = (
        f"{rel}\0{kind}\0{symbol or ''}\0{src_start}\0{src_end}"
    ).encode("utf-8")
    return hashlib.sha256(payload).hexdigest()[:24]


def _inventory_location(
    line_starts: list[int], offset: int
) -> tuple[int, int]:
    return line_column(line_starts, offset)


def _safe_coverage_entry(entry: dict[str, Any]) -> dict[str, Any]:
    result: dict[str, Any] = {
        "src_start": entry["src_start"],
        "src_end": entry["src_end"],
        "kind": entry["kind"],
        "status": entry["status"],
        "reason": entry.get("reason"),
    }
    statement_kind = entry.get("statement_kind")
    if statement_kind in SAFE_COVERAGE_KINDS:
        result["statement_kind"] = statement_kind
    block_kind = entry.get("block_kind")
    if block_kind in SAFE_BLOCK_KINDS:
        result["block_kind"] = block_kind
    marker_kind = entry.get("marker_kind")
    if marker_kind in SAFE_MARKER_KINDS:
        result["marker_kind"] = marker_kind
    effect_name = entry.get("effect_name")
    if effect_name in SAFE_EFFECT_NAMES:
        result["effect_name"] = effect_name
    source_form = entry.get("source_form")
    if source_form in SAFE_SOURCE_FORMS:
        result["source_form"] = source_form
    for key in ("row", "opcode", "operand", "jump_row", "jump_operand", "target_row"):
        value = entry.get(key)
        if isinstance(value, int) and not isinstance(value, bool):
            result[key] = value
    opcode_name = entry.get("opcode_name")
    if opcode_name in OP_NAMES.values():
        result["opcode_name"] = opcode_name
    return result


def _inventory_script(
    rel: str, raw: bytes, result: dict[str, Any]
) -> dict[str, Any]:
    line_starts = build_line_starts(raw)
    structure = result["structure"]
    all_rejections = result["rejections"]
    script_status = result["entry"]["status"]
    coverage_state = (
        "compiled" if script_status == "compiled" else "reference_fallback"
    )

    safe_rejections: list[dict[str, Any]] = []
    for rej in all_rejections:
        safe_rejections.append(
            {
                "src_start": rej["src_start"],
                "src_end": rej["src_end"],
                "byte_length": rej["byte_length"],
                "line": rej["line"],
                "column": rej["column"],
                "reason": rej["reason"],
                "slice_sha256": rej["slice_sha256"],
            }
        )

    entries: list[dict[str, Any]] = []
    branches: list[dict[str, Any]] = []
    loops: list[dict[str, Any]] = []
    markers: list[dict[str, Any]] = []
    constructs: dict[str, dict[str, int]] = {}
    statement_status = {
        "compiled": 0,
        "static": 0,
        "resolved": 0,
        "rejected": 0,
        "blocked": 0,
    }

    for item in structure.get("statements", []):
        kind = item.get("kind")
        line, column = _inventory_location(line_starts, item["src_start"])
        status = item.get("status")
        if kind == "block_start":
            block_kind = item.get("block_kind")
            if block_kind not in SAFE_BLOCK_KINDS:
                block_kind = "block"
            symbol = item.get("symbol")
            entries.append(
                {
                    "kind": block_kind,
                    "implicit": False,
                    "entry_id": _inventory_entry_id(
                        rel,
                        str(block_kind),
                        symbol,
                        item["src_start"],
                        item["src_end"],
                    ),
                    "symbol_sha256": (
                        hashlib.sha256(symbol.encode("utf-8")).hexdigest()
                        if symbol
                        else None
                    ),
                    "src_start": item["src_start"],
                    "src_end": item["src_end"],
                    "line": line,
                    "column": column,
                    "status": coverage_state,
                    "reason": item.get("reason"),
                }
            )

        construct = _inventory_construct(item)
        counts = constructs.setdefault(
            construct,
            {
                "total": 0,
                "compiled": 0,
                "static": 0,
                "resolved": 0,
                "rejected": 0,
                "blocked": 0,
            },
        )
        counts["total"] += 1
        if status in statement_status:
            counts[status] += 1
            if kind != "block_end":
                statement_status[status] += 1
        elif status is not None:
            statement_status.setdefault(status, 0)
            statement_status[status] += 1
            counts.setdefault(status, 0)
            counts[status] += 1

        if kind in ("if", "else"):
            branches.append(
                {
                    "kind": kind,
                    "src_start": item["src_start"],
                    "src_end": item["src_end"],
                    "line": line,
                    "column": column,
                    "condition_kind": item.get("condition_kind"),
                    "status": coverage_state,
                    "reason": item.get("reason"),
                }
            )
        elif kind == "while":
            loops.append(
                {
                    "kind": "while",
                    "src_start": item["src_start"],
                    "src_end": item["src_end"],
                    "line": line,
                    "column": column,
                    "condition_kind": item.get("condition_kind"),
                    "status": coverage_state,
                    "reason": item.get("reason"),
                }
            )
        elif kind == "marker":
            marker_kind = item.get("marker_kind")
            if marker_kind not in SAFE_MARKER_KINDS:
                marker_kind = "unknown"
            markers.append(
                {
                    "marker_kind": marker_kind,
                    "src_start": item["src_start"],
                    "src_end": item["src_end"],
                    "line": line,
                    "column": column,
                    "status": coverage_state,
                    "reason": item.get("reason"),
                }
            )

    if not entries:
        entries.append(
            {
                "kind": "script",
                "implicit": True,
                "entry_id": _inventory_entry_id(
                    rel, "script", None, 0, len(raw)
                ),
                "symbol_sha256": None,
                "src_start": 0,
                "src_end": len(raw),
                "line": 1,
                "column": 1,
                "status": coverage_state,
                "reason": None,
            }
        )

    dynamic_segments = [
        rej
        for rej in safe_rejections
        if str(rej.get("reason", "")).startswith("dynamic_")
    ]
    dynamic_calls = [
        rej
        for rej in safe_rejections
        if rej.get("reason") == "dynamic_call"
    ]
    unknown_statements = [
        rej
        for rej in safe_rejections
        if rej.get("reason") == "unsupported_syntax"
    ]

    safe_coverage = [
        _safe_coverage_entry(entry)
        for entry in result["coverage"]
    ]
    bytes_by_status = {
        "total": len(raw),
        "compiled": 0,
        "static": 0,
        "resolved": 0,
        "ignored": 0,
        "rejected": 0,
        "blocked": 0,
    }
    covered_total = 0
    for entry in safe_coverage:
        length = entry["src_end"] - entry["src_start"]
        covered_total += length
        status = entry["status"]
        if status in bytes_by_status:
            bytes_by_status[status] += length
        else:
            bytes_by_status[status] = length
    bytes_by_status["coverage_total"] = covered_total

    supported_statements = (
        statement_status.get("compiled", 0)
        + statement_status.get("static", 0)
        + statement_status.get("resolved", 0)
    )
    failed_statements = (
        statement_status.get("rejected", 0)
        + statement_status.get("blocked", 0)
    )
    statistics = {
        "entries": len(entries),
        "branches": len(branches),
        "loops": len(loops),
        "markers": len(markers),
        "dynamic_calls": len(dynamic_calls),
        "dynamic_segments": len(dynamic_segments),
        "unknown_statements": len(unknown_statements),
        "rejections": len(safe_rejections),
        "supported_statements": supported_statements,
        "failed_statements": failed_statements,
        "statement_status": statement_status,
        "constructs": constructs,
        "bytes_by_status": bytes_by_status,
    }
    return {
        "path": rel,
        "source_sha256": result["entry"]["source_sha256"],
        "source_bytes": len(raw),
        "encoding": result["entry"]["encoding"],
        "status": script_status,
        "coverage_state": coverage_state,
        "package": result["entry"].get("package"),
        "entries": entries,
        "branches": branches,
        "loops": loops,
        "markers": markers,
        "dynamic_calls": dynamic_calls,
        "dynamic_segments": dynamic_segments,
        "unknown_statements": unknown_statements,
        "rejections": safe_rejections,
        "statistics": statistics,
        "coverage": safe_coverage,
    }


def build_inventory(
    source_dir: Path,
    order: str = "normal",
    requested_encoding: str = "auto",
) -> dict[str, Any]:
    """Build the ticket 42 static inventory without emitting source text."""
    source_dir = Path(source_dir)
    if not source_dir.is_dir():
        raise FileNotFoundError(f"source directory not found: {source_dir}")
    files = enumerate_source_files(source_dir, order)
    scripts: list[dict[str, Any]] = []
    for rel in files:
        raw = (source_dir / Path(*rel.split("/"))).read_bytes()
        result = compile_script(rel, raw, requested_encoding)
        scripts.append(_inventory_script(rel, raw, result))

    totals_constructs: dict[str, dict[str, int]] = {}
    totals_bytes = {
        "total": 0,
        "compiled": 0,
        "static": 0,
        "resolved": 0,
        "ignored": 0,
        "rejected": 0,
        "blocked": 0,
        "coverage_total": 0,
    }
    sum_keys = (
        "entries",
        "branches",
        "loops",
        "markers",
        "dynamic_calls",
        "dynamic_segments",
        "unknown_statements",
        "rejections",
        "supported_statements",
        "failed_statements",
    )
    totals: dict[str, Any] = {
        "scripts": len(scripts),
        "compiled": sum(1 for item in scripts if item["status"] == "compiled"),
        "rejected": sum(1 for item in scripts if item["status"] == "rejected"),
    }
    for key in sum_keys:
        totals[key] = sum(item["statistics"][key] for item in scripts)
    total_status = {
        "compiled": 0,
        "static": 0,
        "resolved": 0,
        "rejected": 0,
        "blocked": 0,
    }
    for script in scripts:
        for key, value in script["statistics"]["statement_status"].items():
            total_status[key] = total_status.get(key, 0) + value
        for key, value in script["statistics"]["bytes_by_status"].items():
            totals_bytes[key] = totals_bytes.get(key, 0) + value
        for construct, counts in script["statistics"]["constructs"].items():
            target = totals_constructs.setdefault(
                construct,
                {
                    "total": 0,
                    "compiled": 0,
                    "static": 0,
                    "resolved": 0,
                    "rejected": 0,
                    "blocked": 0,
                },
            )
            for key, value in counts.items():
                target[key] = target.get(key, 0) + value
    totals["statement_status"] = total_status
    totals["constructs"] = totals_constructs
    totals["bytes_by_status"] = totals_bytes

    return {
        "inventory_format": INVENTORY_FORMAT,
        "compiler": COMPILER_ID,
        "scope": {
            "basis": "provided_source_files_only",
            "unprovided_inputs": "not_extrapolated",
            "runtime_layers": "not_measured_in_static_inventory",
        },
        "totals": totals,
        "scripts": scripts,
    }


def build_arg_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description=(
            "Compile NSS/minimal scripts to deterministic SP35 v1 packages "
            "and redacted coverage tables."
        )
    )
    parser.add_argument("--source", required=True, help="source directory")
    parser.add_argument("--out", required=True, help="output directory")
    parser.add_argument("--manifest", required=True, help="manifest JSON path")
    parser.add_argument(
        "--inventory",
        default=None,
        help="optional ticket 42 redacted inventory report JSON path",
    )
    parser.add_argument(
        "--order",
        choices=("normal", "reverse"),
        default="normal",
        help="raw directory enumeration order (canonical output is identical)",
    )
    parser.add_argument(
        "--encoding",
        type=normalize_encoding_arg,
        default="auto",
        help="auto (default), 936/gbk, or 932/sjis",
    )
    return parser


def main(argv: Optional[list[str]] = None) -> int:
    args = build_arg_parser().parse_args(argv)
    manifest = compile_directory(
        Path(args.source),
        Path(args.out),
        Path(args.manifest),
        order=args.order,
        requested_encoding=args.encoding,
    )
    if args.inventory:
        report = build_inventory(
            Path(args.source),
            order=args.order,
            requested_encoding=args.encoding,
        )
        _write_json(Path(args.inventory), report)
    counts = manifest["counts"]
    print(
        "SP35 compile complete: "
        f"sources={counts['sources']} "
        f"compiled={counts['compiled']} "
        f"rejected={counts['rejected']}"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
