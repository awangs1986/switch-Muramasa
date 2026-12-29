"""Offline horizontal-text pre-rewrite with bidirectional position mapping.

Python reference mirror of rewrite_map.c / rewrite_map.h for PLANB T42.1.
The conversion rules and map conventions intentionally match
b04_horizontal_rewrite_script() version 1; synthetic self-tests compare this
module with the compiled C fixture.  No game archive or save is read here.
"""
from __future__ import annotations

from dataclasses import dataclass, replace
from enum import IntEnum
import hashlib
from typing import Optional

REWRITE_RULE_VERSION = 1
REWRITE_SHA256_BYTES = 32
REWRITE_DIRECTION_VERTICAL = 0
REWRITE_DIRECTION_HORIZONTAL = 1

REWRITE_RULE_NONE = 0xFFFFFFFF
REWRITE_RULE_STATEMENT_RED = 44
REWRITE_RULE_STATEMENT_DARK = 45

SPAN_COPY = 0
SPAN_TOKEN = 1
SPAN_STATEMENT = 2


class RewriteStatus(IntEnum):
    OK = 0
    ERR_ARGUMENT = 1
    ERR_NOMEM = 2
    ERR_ALREADY_REWRITTEN = 3
    ERR_SOURCE_MISMATCH = 4
    ERR_DIRECTION_MISMATCH = 5
    ERR_RULE_VERSION = 6
    ERR_RULE_MISMATCH = 7
    ERR_DIRECTION_INVALID = 8
    ERR_OFFSET = 9
    ERR_INTERNAL = 10


# C-spelling aliases for call sites and receipts.
REWRITE_OK = RewriteStatus.OK
REWRITE_ERR_ARGUMENT = RewriteStatus.ERR_ARGUMENT
REWRITE_ERR_NOMEM = RewriteStatus.ERR_NOMEM
REWRITE_ERR_ALREADY_REWRITTEN = RewriteStatus.ERR_ALREADY_REWRITTEN
REWRITE_ERR_SOURCE_MISMATCH = RewriteStatus.ERR_SOURCE_MISMATCH
REWRITE_ERR_DIRECTION_MISMATCH = RewriteStatus.ERR_DIRECTION_MISMATCH
REWRITE_ERR_RULE_VERSION = RewriteStatus.ERR_RULE_VERSION
REWRITE_ERR_RULE_MISMATCH = RewriteStatus.ERR_RULE_MISMATCH
REWRITE_ERR_DIRECTION_INVALID = RewriteStatus.ERR_DIRECTION_INVALID
REWRITE_ERR_OFFSET = RewriteStatus.ERR_OFFSET
REWRITE_ERR_INTERNAL = RewriteStatus.ERR_INTERNAL

_STATUS_NAMES = {
    RewriteStatus.OK: "OK",
    RewriteStatus.ERR_ARGUMENT: "ARGUMENT",
    RewriteStatus.ERR_NOMEM: "NOMEM",
    RewriteStatus.ERR_ALREADY_REWRITTEN: "ALREADY_REWRITTEN",
    RewriteStatus.ERR_SOURCE_MISMATCH: "SOURCE_MISMATCH",
    RewriteStatus.ERR_DIRECTION_MISMATCH: "DIRECTION_MISMATCH",
    RewriteStatus.ERR_RULE_VERSION: "RULE_VERSION",
    RewriteStatus.ERR_RULE_MISMATCH: "RULE_MISMATCH",
    RewriteStatus.ERR_DIRECTION_INVALID: "DIRECTION_INVALID",
    RewriteStatus.ERR_OFFSET: "OFFSET",
    RewriteStatus.ERR_INTERNAL: "INTERNAL",
}


def status_name(status: RewriteStatus) -> str:
    return _STATUS_NAMES.get(status, "UNKNOWN")


class RewriteFailure(Exception):
    """Raised by rewrite() on an explicit failure status."""

    def __init__(self, status: RewriteStatus):
        self.status = RewriteStatus(status)
        super().__init__(status_name(self.status))


@dataclass(frozen=True)
class RewriteIdentity:
    source_sha256: bytes
    direction_flag: int
    rewrite_rule_version: int
    rewritten_flag: int


@dataclass(frozen=True)
class Span:
    orig_offset: int
    orig_len: int
    conv_offset: int
    conv_len: int
    kind: int
    rule_id: int


@dataclass
class RewriteResult:
    converted: bytes
    original_size: int
    changes: int
    identity: RewriteIdentity
    spans: tuple[Span, ...]

    @property
    def byte_count(self) -> int:
        return len(self.converted)

    def _find(self, offset: int, by_orig: bool) -> Optional[Span]:
        lo, hi = 0, len(self.spans)
        while lo < hi:
            mid = (lo + hi) // 2
            span = self.spans[mid]
            start = span.orig_offset if by_orig else span.conv_offset
            length = span.orig_len if by_orig else span.conv_len
            if offset < start:
                hi = mid
            elif offset >= start + length:
                lo = mid + 1
            else:
                return span
        return None

    def span_at_orig(self, offset: int) -> Optional[Span]:
        if offset < 0 or offset >= self.original_size:
            return None
        return self._find(offset, True)

    def span_at_conv(self, offset: int) -> Optional[Span]:
        if offset < 0 or offset >= self.byte_count:
            return None
        return self._find(offset, False)

    def orig_to_conv(self, offset: int) -> int:
        if offset < 0 or offset > self.original_size:
            raise ValueError("original offset out of range")
        if offset == self.original_size:
            return self.byte_count
        span = self._find(offset, True)
        if span is None:
            raise ValueError("missing original offset span")
        if span.kind == SPAN_COPY:
            return span.conv_offset + (offset - span.orig_offset)
        return span.conv_offset

    def conv_to_orig(self, offset: int) -> int:
        if offset < 0 or offset > self.byte_count:
            raise ValueError("converted offset out of range")
        if offset == self.byte_count:
            return self.original_size
        span = self._find(offset, False)
        if span is None:
            raise ValueError("missing converted offset span")
        if span.kind == SPAN_COPY:
            return span.orig_offset + (offset - span.conv_offset)
        return span.orig_offset


# Same order and contents as b04_h_map[] in b04_horizontal.c.
TOKEN_RULES: tuple[tuple[bytes, bytes], ...] = (
    (b"TypeBeginCI", b"TypeBeginHI"),
    (b"TypeBeginCO", b"TypeBeginHO"),
    (b"TypeBeginCIO", b"TypeBeginHIO"),
    (b"TypeBeginCIFO", b"TypeBeginHIFO"),
    (b"TypeBeginRI", b"TypeBeginHI"),
    (b"TypeBeginRO", b"TypeBeginHO"),
    (b"TypeBeginRIO", b"TypeBeginHIO"),
    (b"TypeBeginRIFO", b"TypeBeginHIFO"),
    (b"TypeBeginLI", b"TypeBeginHI"),
    (b"TypeBeginLO", b"TypeBeginHO"),
    (b"TypeBeginLIO", b"TypeBeginHIO"),
    (b"TypeBeginLIFO", b"TypeBeginHIFO"),
    (b"TypeBeginTimeCI", b"TypeBeginTimeHI"),
    (b"TypeBeginTimeCO", b"TypeBeginTimeHO"),
    (b"TypeBeginTimeCIO", b"TypeBeginTimeHIO"),
    (b"TypeBeginTimeCIFO", b"TypeBeginTimeHIFO"),
    (b"TypeBeginTimeRI", b"TypeBeginTimeHI"),
    (b"TypeBeginTimeRO", b"TypeBeginTimeHO"),
    (b"TypeBeginTimeRIO", b"TypeBeginTimeHIO"),
    (b"TypeBeginTimeRIFO", b"TypeBeginTimeHIFO"),
    (b"TypeBeginTimeLI", b"TypeBeginTimeHI"),
    (b"TypeBeginTimeLO", b"TypeBeginTimeHO"),
    (b"TypeBeginTimeLIO", b"TypeBeginTimeHIO"),
    (b"TypeBeginTimeLIFO", b"TypeBeginTimeHIFO"),
    (b"SetTextEXC", b"SetTextEXH"),
    (b"SetTextEXR", b"SetTextEXH"),
    (b"SetTextEXL", b"SetTextEXH"),
    (b"SetTextEXCH", b"SetTextEXH"),
    (b"SetTextEXhyperR", b"SetTextEXH"),
    (b"SetTextA", b"SetTextAH"),
    (b"TypeBeginNOHIO", b"TypeBeginHIO"),
    (b"TypeBeginEXIO", b"TypeBeginHIO"),
    (b"SetFwC", b"SetFwH"),
    (b"SetFwL", b"SetFwH"),
    (b"SetFwR", b"SetFwH"),
    (b"SetNwC", b"SetNwH"),
    (b"SetNwL", b"SetNwH"),
    (b"SetNwR", b"SetNwH"),
    (b"FwC", b"FwH"),
    (b"FwL", b"FwH"),
    (b"FwR", b"FwH"),
    (b"NwC", b"NwH"),
    (b"NwL", b"NwH"),
    (b"NwR", b"NwH"),
)

RED_FROM = b'SetTextEXCColor("RED");'
DARK_FROM = b'SetTextEXCColor("#990000");'
TO_H = b"SetTextEXH();"

_ASCII_LOWER = bytes.maketrans(
    b"ABCDEFGHIJKLMNOPQRSTUVWXYZ", b"abcdefghijklmnopqrstuvwxyz"
)


def _path_bytes(guest_path) -> Optional[bytes]:
    if guest_path is None:
        return None
    if isinstance(guest_path, bytes):
        return guest_path
    if isinstance(guest_path, bytearray):
        return bytes(guest_path)
    if isinstance(guest_path, str):
        return guest_path.encode("utf-8", "surrogateescape")
    return bytes(guest_path)


def is_story_script(guest_path) -> bool:
    raw = _path_bytes(guest_path)
    if raw is None:
        return False
    base = raw
    for i, byte in enumerate(raw):
        if byte in (0x2F, 0x5C):
            base = raw[i + 1:]
    if len(base) < 5:
        return False
    lower = base.translate(_ASCII_LOWER)
    return lower[:1] == b"m" and lower[-4:] == b".nss"


def _ident(byte: int) -> bool:
    return (byte == 0x5F or 0x30 <= byte <= 0x39 or
            0x41 <= byte <= 0x5A or 0x61 <= byte <= 0x7A)


def sha256(data: Optional[bytes]) -> bytes:
    return hashlib.sha256(b"" if data is None else bytes(data)).digest()


def rewrite(source: Optional[bytes], guest_path=None, *,
            direction_flag: int = REWRITE_DIRECTION_HORIZONTAL,
            rewrite_rule_version: int = REWRITE_RULE_VERSION,
            input_rewritten_flag: int = 0,
            expected_source_sha256: Optional[bytes] = None) -> RewriteResult:
    """Rewrite original script bytes and produce identity + mapping spans.

    Raises RewriteFailure with the explicit status on invalid arguments,
    already-rewritten input or an expected source hash mismatch.
    """
    if source is None:
        source = b""
    if not isinstance(source, (bytes, bytearray, memoryview)):
        raise RewriteFailure(REWRITE_ERR_ARGUMENT)
    data = bytes(source)
    if direction_flag not in (REWRITE_DIRECTION_VERTICAL,
                              REWRITE_DIRECTION_HORIZONTAL):
        raise RewriteFailure(REWRITE_ERR_DIRECTION_INVALID)
    if rewrite_rule_version != REWRITE_RULE_VERSION:
        raise RewriteFailure(REWRITE_ERR_RULE_VERSION)
    if input_rewritten_flag < 0 or input_rewritten_flag > 1:
        raise RewriteFailure(REWRITE_ERR_ARGUMENT)
    if input_rewritten_flag == 1:
        raise RewriteFailure(REWRITE_ERR_ALREADY_REWRITTEN)

    source_hash = sha256(data)
    if expected_source_sha256 is not None:
        try:
            expected = bytes(expected_source_sha256)
        except TypeError as exc:
            raise RewriteFailure(REWRITE_ERR_ARGUMENT) from exc
        if len(expected) != REWRITE_SHA256_BYTES:
            raise RewriteFailure(REWRITE_ERR_ARGUMENT)
        if expected != source_hash:
            raise RewriteFailure(REWRITE_ERR_SOURCE_MISMATCH)

    out = bytearray()
    spans: list[Span] = []

    def append_span(orig_offset: int, orig_len: int, conv_offset: int,
                    conv_len: int, kind: int, rule_id: int) -> None:
        if orig_len == 0 or conv_len == 0:
            raise RewriteFailure(REWRITE_ERR_INTERNAL)
        if spans:
            last = spans[-1]
            if (kind == SPAN_COPY and last.kind == SPAN_COPY and
                    last.orig_offset + last.orig_len == orig_offset and
                    last.conv_offset + last.conv_len == conv_offset):
                spans[-1] = replace(
                    last,
                    orig_len=last.orig_len + orig_len,
                    conv_len=last.conv_len + conv_len,
                )
                return
        spans.append(Span(orig_offset, orig_len, conv_offset, conv_len,
                          kind, rule_id))

    changes = 0
    do_rewrite = (direction_flag == REWRITE_DIRECTION_HORIZONTAL and
                  is_story_script(guest_path))
    if do_rewrite and data:
        size = len(data)
        src = 0
        while src < size:
            byte = data[src]
            conv = len(out)
            if (byte >= 0x81 and src + 1 < size and
                    data[src + 1] >= 0x40):
                out.extend(data[src:src + 2])
                append_span(src, 2, conv, 2, SPAN_COPY, REWRITE_RULE_NONE)
                src += 2
                continue
            if src == 0 or not _ident(data[src - 1]):
                if data.startswith(RED_FROM, src):
                    out.extend(TO_H)
                    append_span(src, len(RED_FROM), conv, len(TO_H),
                                SPAN_STATEMENT, REWRITE_RULE_STATEMENT_RED)
                    src += len(RED_FROM)
                    changes += 1
                    continue
                if data.startswith(DARK_FROM, src):
                    out.extend(TO_H)
                    append_span(src, len(DARK_FROM), conv, len(TO_H),
                                SPAN_STATEMENT, REWRITE_RULE_STATEMENT_DARK)
                    src += len(DARK_FROM)
                    changes += 1
                    continue
                matched = False
                for rule_id, (frm, to) in enumerate(TOKEN_RULES):
                    n = len(frm)
                    m = len(to)
                    if size - src <= n:
                        continue
                    if not data.startswith(frm, src):
                        continue
                    if data[src + n] != 0x28:  # '('
                        continue
                    out.extend(to)
                    out.append(0x28)
                    append_span(src, n, conv, m, SPAN_TOKEN, rule_id)
                    append_span(src + n, 1, conv + m, 1, SPAN_COPY,
                                REWRITE_RULE_NONE)
                    src += n + 1
                    changes += 1
                    matched = True
                    break
                if matched:
                    continue
            out.append(byte)
            append_span(src, 1, conv, 1, SPAN_COPY, REWRITE_RULE_NONE)
            src += 1
    elif data:
        out.extend(data)
        append_span(0, len(data), 0, len(data), SPAN_COPY, REWRITE_RULE_NONE)

    identity = RewriteIdentity(
        source_sha256=source_hash,
        direction_flag=direction_flag,
        rewrite_rule_version=rewrite_rule_version,
        rewritten_flag=1 if changes else 0,
    )
    return RewriteResult(
        converted=bytes(out),
        original_size=len(data),
        changes=changes,
        identity=identity,
        spans=tuple(spans),
    )


def validate(cached: Optional[RewriteIdentity], source: Optional[bytes],
             direction_flag: int,
             rewrite_rule_version: int = REWRITE_RULE_VERSION) -> RewriteStatus:
    if cached is None:
        return REWRITE_ERR_ARGUMENT
    if direction_flag not in (REWRITE_DIRECTION_VERTICAL,
                              REWRITE_DIRECTION_HORIZONTAL):
        return REWRITE_ERR_DIRECTION_INVALID
    if rewrite_rule_version != REWRITE_RULE_VERSION:
        return REWRITE_ERR_RULE_VERSION
    if cached.rewritten_flag not in (0, 1):
        return REWRITE_ERR_ARGUMENT
    if cached.rewrite_rule_version != rewrite_rule_version:
        return REWRITE_ERR_RULE_MISMATCH
    if cached.direction_flag != direction_flag:
        return REWRITE_ERR_DIRECTION_MISMATCH
    if sha256(source) != bytes(cached.source_sha256):
        return REWRITE_ERR_SOURCE_MISMATCH
    return REWRITE_OK
