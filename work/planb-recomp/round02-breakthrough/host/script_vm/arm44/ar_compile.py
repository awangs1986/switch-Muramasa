"""AR44 bytecode compiler for a small, statically checked script language.

The output is the frozen 64-byte little-endian AR44 container followed by
4x32-bit instructions and a length-prefixed, NUL-free byte pool.  External
calls are preserved as AR_CALL with their original name bytes and argument
order; capability checking belongs to the host before execution.
"""
from __future__ import annotations

import codecs
import hashlib
import struct
from dataclasses import dataclass
from typing import Any

__all__ = ["Reject", "compile_unit"]

# Frozen AR44 opcodes.
(
    HALT, CONST, STRING, LOAD, STORE, DROP, NEG, NOT, BOOL,
    ADD, SUB, MUL, DIV, MOD, EQ, NE, LT, LE, GT, GE,
    JMP, JZ, CALL, FUNC, RET, LOCAL, SETLOCAL, MARK,
) = range(28)

_INT64_MIN = -(1 << 63)
_INT64_MAX = (1 << 63) - 1
_UINT32_MAX = (1 << 32) - 1
_MAX_STACK_ARGS = 32
_MAX_LOCALS = 32
_PARSE_DEPTH = 64
_CODEGEN_DEPTH = 200

_DECL_KW = frozenset(("var", "let", "slot", "declare"))
_RESERVED = frozenset((
    "chapter", "scene", "break", "for", "var", "let", "slot", "declare", "if", "else", "while", "return",
    "function", "func", "label", "jump", "jump_false", "read", "show",
    "wait_input", "true", "false",
))


class Reject(ValueError):
    """Deterministic compile rejection with a raw byte offset and fixed reason."""

    __slots__ = ("offset", "reason")

    def __init__(self, offset: int, reason: str) -> None:
        self.offset = int(offset)
        self.reason = reason
        super().__init__(reason)


@dataclass(frozen=True, slots=True)
class _Token:
    kind: str
    value: Any
    pos: int
    end: int


def _decode_units(raw: bytes, encoding: int) -> dict[int, int]:
    """Validate strict CP936/CP932 and map multibyte starts to their end."""
    codec = "cp936" if encoding == 936 else "cp932"
    try:
        raw.decode(codec, "strict")
    except UnicodeDecodeError as exc:
        raise Reject(exc.start, "encoding") from None

    ends: dict[int, int] = {}
    decoder = codecs.getincrementaldecoder(codec)("strict")
    start = 0
    try:
        for i in range(len(raw)):
            out = decoder.decode(raw[i:i + 1], False)
            if out:
                end = i + 1
                if end - start > 1:
                    ends[start] = end
                start = end
        tail = decoder.decode(b"", True)
    except UnicodeDecodeError:
        raise Reject(start, "encoding") from None
    if tail or start != len(raw):
        raise Reject(start, "encoding")
    return ends


def _is_alpha(b: int) -> bool:
    return 65 <= b <= 90 or 97 <= b <= 122 or b == 95


def _is_digit(b: int) -> bool:
    return 48 <= b <= 57


def _is_id_cont(b: int) -> bool:
    return _is_alpha(b) or _is_digit(b)


def _hex_value(b: int) -> int:
    if 48 <= b <= 57:
        return b - 48
    if 65 <= b <= 70:
        return b - 55
    if 97 <= b <= 102:
        return b - 87
    return -1


def _is_bracket_marker(raw: bytes, i: int) -> bool:
    if i + 10 > len(raw) or raw[i:i + 5] != b"[text" or raw[i + 9] != 0x5D:
        return False
    return all(_hex_value(b) >= 0 for b in raw[i + 5:i + 9])


class _Lexer:
    def __init__(self, raw: bytes, encoding: int) -> None:
        self.raw = raw
        self.n = len(raw)
        self.encoding = encoding
        self.ends = _decode_units(raw, encoding)

    def _unit_end(self, i: int) -> int:
        return self.ends.get(i, i + 1)

    def _string(self, start: int, quote: int) -> tuple[bytes, int]:
        raw = self.raw
        n = self.n
        out = bytearray()
        i = start + 1
        simple = {
            0x5C: 0x5C, 0x22: 0x22, 0x27: 0x27,
            ord("n"): 0x0A, ord("r"): 0x0D, ord("t"): 0x09,
        }
        while i < n:
            b = raw[i]
            if b == 0x00:
                raise Reject(i, "nul_in_string")
            if b in (0x0A, 0x0D):
                raise Reject(start, "unterminated_string")
            if b == quote:
                return bytes(out), i + 1
            if b == 0x5C:
                esc = i
                i += 1
                if i >= n:
                    raise Reject(start, "unterminated_string")
                eb = raw[i]
                if eb == 0x00:
                    raise Reject(i, "nul_in_string")
                if eb in (0x0A, 0x0D):
                    raise Reject(start, "unterminated_string")
                if eb in simple:
                    out.append(simple[eb])
                    i += 1
                    continue
                if eb == ord("x"):
                    if i + 2 >= n:
                        raise Reject(esc, "invalid_escape")
                    hi = _hex_value(raw[i + 1])
                    lo = _hex_value(raw[i + 2])
                    if hi < 0 or lo < 0:
                        raise Reject(esc, "invalid_escape")
                    val = (hi << 4) | lo
                    if val == 0:
                        raise Reject(esc, "nul_in_string")
                    out.append(val)
                    i += 3
                    continue
                raise Reject(esc, "invalid_escape")
            end = self._unit_end(i)
            chunk = raw[i:end]
            if 0 in chunk:
                raise Reject(i, "nul_in_string")
            out.extend(chunk)
            i = end
        raise Reject(start, "unterminated_string")

    def run(self) -> list[_Token]:
        raw = self.raw
        n = self.n
        tokens: list[_Token] = []
        i = 0
        two_ops = {
            b"==": "==", b"!=": "!=", b"<=": "<=", b">=": ">=",
            b"&&": "&&", b"||": "||",
        }
        singles = set(b"+-*/%(){}[],:=!<>")

        while i < n:
            b = raw[i]
            if b in (0x20, 0x09, 0x0B, 0x0C):
                i += 1
                continue
            if b == 0x0A:
                tokens.append(_Token("NEWLINE", None, i, i + 1))
                i += 1
                continue
            if b == 0x0D:
                end = i + 2 if i + 1 < n and raw[i + 1] == 0x0A else i + 1
                tokens.append(_Token("NEWLINE", None, i, end))
                i = end
                continue
            if b == 0x3B:
                tokens.append(_Token(";", None, i, i + 1))
                i += 1
                continue
            if b == 0x2F and i + 1 < n and raw[i + 1] == 0x2F:
                i += 2
                while i < n and raw[i] not in (0x0A, 0x0D):
                    i = self._unit_end(i)
                continue
            if b == 0x2F and i + 1 < n and raw[i + 1] == 0x2A:
                cstart = i
                i += 2
                depth = 1
                while i < n and depth:
                    if raw[i] == 0x2F and i + 1 < n and raw[i + 1] == 0x2A:
                        depth += 1
                        i += 2
                    elif raw[i] == 0x2A and i + 1 < n and raw[i + 1] == 0x2F:
                        depth -= 1
                        i += 2
                    else:
                        i = self._unit_end(i)
                if depth:
                    raise Reject(cstart, "unterminated_comment")
                continue
            if b in (0x22, 0x27):
                value, end = self._string(i, b)
                tokens.append(_Token("STR", value, i, end))
                i = end
                continue
            if b == 0x3C and raw.startswith(b"<PRE>", i):
                tokens.append(_Token("MARKER", b"<PRE>", i, i + 5))
                i += 5
                continue
            if b == 0x5B:
                if not _is_bracket_marker(raw, i):
                    raise Reject(i, "unexpected_character")
                tokens.append(_Token("MARKER", raw[i:i + 10], i, i + 10))
                i += 10
                continue
            if _is_alpha(b):
                j = i + 1
                while j < n and _is_id_cont(raw[j]):
                    j += 1
                tokens.append(_Token("ID", raw[i:j].decode("ascii"), i, j))
                i = j
                continue
            if _is_digit(b):
                j = i + 1
                while j < n and _is_digit(raw[j]):
                    j += 1
                if j < n and (_is_alpha(raw[j]) or raw[j] == 0x2E):
                    raise Reject(i, "malformed_number")
                digits = raw[i:j]
                stripped = digits.lstrip(b"0")
                if len(stripped) > 19:
                    raise Reject(i, "integer_range")
                value = int(stripped or b"0")
                if value > (1 << 63):
                    raise Reject(i, "integer_range")
                tokens.append(_Token("INT", value, i, j))
                i = j
                continue
            if b >= 0x80:
                raise Reject(i, "unexpected_character")
            two = raw[i:i + 2]
            kind = two_ops.get(two)
            if kind is not None:
                tokens.append(_Token(kind, None, i, i + 2))
                i += 2
                continue
            if b in singles:
                tokens.append(_Token(chr(b), None, i, i + 1))
                i += 1
                continue
            raise Reject(i, "unexpected_character")

        tokens.append(_Token("EOF", None, n, n))

        # Newlines nested in parentheses are pure formatting.
        filtered: list[_Token] = []
        depth = 0
        for tok in tokens:
            if tok.kind == "(":
                depth += 1
                filtered.append(tok)
            elif tok.kind == ")":
                if depth > 0:
                    depth -= 1
                filtered.append(tok)
            elif tok.kind == "NEWLINE" and depth > 0:
                continue
            else:
                filtered.append(tok)
        return filtered


# Expression AST.
@dataclass(frozen=True, slots=True)
class Const:
    value: int
    pos: int


@dataclass(frozen=True, slots=True)
class Str:
    value: bytes
    pos: int


@dataclass(frozen=True, slots=True)
class Var:
    name: str
    pos: int


@dataclass(frozen=True, slots=True)
class Un:
    op: str
    operand: object
    pos: int


@dataclass(frozen=True, slots=True)
class Bin:
    op: str
    left: object
    right: object
    pos: int


@dataclass(frozen=True, slots=True)
class Call:
    name: str
    args: tuple[object, ...]
    pos: int


# Statement AST.
@dataclass(frozen=True, slots=True)
class Decl:
    name: str
    value: object
    pos: int


@dataclass(frozen=True, slots=True)
class Assign:
    name: str
    value: object
    pos: int


@dataclass(frozen=True, slots=True)
class ExprStmt:
    expr: object
    pos: int


@dataclass(frozen=True, slots=True)
class IfStmt:
    cond: object
    then_body: tuple[object, ...]
    else_body: tuple[object, ...] | None
    pos: int


@dataclass(frozen=True, slots=True)
class WhileStmt:
    cond: object
    body: tuple[object, ...]
    pos: int


@dataclass(frozen=True, slots=True)
class ReturnStmt:
    value: object | None
    pos: int


@dataclass(frozen=True, slots=True)
class FuncDecl:
    name: str
    name_pos: int
    params: tuple[tuple[str, int], ...]
    body: tuple[object, ...]
    pos: int
    close_pos: int


@dataclass(frozen=True, slots=True)
class MarkerStmt:
    name: bytes
    pos: int


@dataclass(frozen=True, slots=True)
class ReadStmt:
    name: str
    pos: int


@dataclass(frozen=True, slots=True)
class LabelStmt:
    name: str
    pos: int


@dataclass(frozen=True, slots=True)
class JumpStmt:
    label: str
    pos: int


@dataclass(frozen=True, slots=True)
class JumpFalseStmt:
    label: str
    pos: int


@dataclass(frozen=True, slots=True)
class BlockStmt:
    body: tuple[object, ...]
    pos: int


class _Parser:
    def __init__(self, tokens: list[_Token]) -> None:
        self.tokens = tokens
        self.i = 0
        self.expr_depth = 0
        self.block_depth = 0

    def _peek(self, k: int = 0) -> _Token:
        idx = self.i + k
        if idx >= len(self.tokens):
            return self.tokens[-1]
        return self.tokens[idx]

    def _take(self) -> _Token:
        tok = self.tokens[self.i]
        if self.i < len(self.tokens) - 1:
            self.i += 1
        return tok

    def _at_kw(self, word: str) -> bool:
        tok = self._peek()
        return tok.kind == "ID" and tok.value == word

    def _expect(self, kind: str) -> _Token:
        tok = self._peek()
        if tok.kind != kind:
            raise Reject(tok.pos, "unexpected_token")
        return self._take()

    def _skip_seps(self) -> None:
        while self._peek().kind in ("NEWLINE", ";"):
            self._take()

    def _skip_newlines(self) -> None:
        while self._peek().kind == "NEWLINE":
            self._take()

    def _name_token(self) -> _Token:
        tok = self._peek()
        if tok.kind != "ID":
            raise Reject(tok.pos, "unexpected_token")
        if tok.value in _RESERVED:
            raise Reject(tok.pos, "invalid_name")
        return self._take()

    def parse_program(self) -> list[object]:
        out: list[object] = []
        while True:
            self._skip_seps()
            if self._peek().kind == "EOF":
                return out
            out.append(self._parse_statement(True))
            if self._peek().kind not in ("NEWLINE", ";", "EOF"):
                raise Reject(self._peek().pos, "expected_separator")

    def _parse_block(self) -> tuple[tuple[object, ...], int]:
        open_tok = self._expect("{")
        self.block_depth += 1
        if self.block_depth > _PARSE_DEPTH:
            raise Reject(open_tok.pos, "nesting_too_deep")
        try:
            out: list[object] = []
            while True:
                self._skip_seps()
                tok = self._peek()
                if tok.kind == "}":
                    self._take()
                    return tuple(out), tok.pos
                if tok.kind == "EOF":
                    raise Reject(tok.pos, "unexpected_eof")
                out.append(self._parse_statement(False))
                if self.tokens[self.i - 1].kind == "}":
                    continue
                if self._peek().kind not in ("NEWLINE", ";", "}", "EOF"):
                    raise Reject(self._peek().pos, "expected_separator")
        finally:
            self.block_depth -= 1

    def _parse_body(self) -> tuple[object, ...]:
        self._skip_newlines()
        tok = self._peek()
        if tok.kind == "{":
            body, _ = self._parse_block()
            return body
        if tok.kind in ("EOF", "}", ";"):
            raise Reject(tok.pos, "missing_body")
        return (self._parse_statement(False),)

    def _parse_statement(self, top_level: bool) -> object:
        tok = self._peek()
        if tok.kind == "MARKER":
            self._take()
            return MarkerStmt(tok.value, tok.pos)
        if tok.kind == "{":
            body, _ = self._parse_block()
            return BlockStmt(body, tok.pos)
        if tok.kind != "ID":
            raise Reject(tok.pos, "unexpected_token")

        word = tok.value
        if word in _DECL_KW:
            self._take()
            name = self._name_token()
            if self._peek().kind != "=":
                raise Reject(self._peek().pos, "initializer_required")
            self._take()
            return Decl(name.value, self._parse_expr(), name.pos)
        if word == "if":
            return self._parse_if()
        if word == "while":
            return self._parse_while()
        if word == "return":
            self._take()
            nxt = self._peek()
            value = None
            if nxt.kind not in ("NEWLINE", ";", "}", "EOF"):
                value = self._parse_expr()
            return ReturnStmt(value, tok.pos)
        if word in ("function", "func"):
            if not top_level:
                raise Reject(tok.pos, "nested_function")
            return self._parse_function()
        if word == "label":
            self._take()
            name = self._name_token()
            if self._peek().kind == ":":
                self._take()
            return LabelStmt(name.value, tok.pos)
        if word in ("jump", "jump_false"):
            self._take()
            name = self._name_token()
            if word == "jump":
                return JumpStmt(name.value, tok.pos)
            return JumpFalseStmt(name.value, tok.pos)
        if word == "read":
            self._take()
            name = self._name_token()
            return ReadStmt(name.value, name.pos)
        if word == "show":
            self._take()
            arg = self._parse_expr()
            call = Call("show", (arg,), tok.pos)
            return ExprStmt(call, tok.pos)
        if word == "wait_input":
            self._take()
            if self._peek().kind == "(":
                self._take()
                if self._peek().kind != ")":
                    raise Reject(self._peek().pos, "unexpected_token")
                self._take()
            call = Call("wait_input", (), tok.pos)
            return ExprStmt(call, tok.pos)
        if word in _RESERVED:
            raise Reject(tok.pos, "unexpected_token")

        nxt = self._peek(1)
        if nxt.kind == ":":
            name = self._take()
            self._take()
            return LabelStmt(name.value, name.pos)
        if nxt.kind == "=":
            name = self._take()
            self._take()
            return Assign(name.value, self._parse_expr(), name.pos)
        expr = self._parse_expr()
        if not isinstance(expr, Call):
            raise Reject(tok.pos, "unexpected_token")
        return ExprStmt(expr, tok.pos)

    def _parse_if(self) -> IfStmt:
        kw = self._take()
        self._expect("(")
        cond = self._parse_expr()
        self._expect(")")
        then_body = self._parse_body()
        else_body: tuple[object, ...] | None = None
        save = self.i
        self._skip_seps()
        if self._at_kw("else"):
            self._take()
            if self._at_kw("if"):
                else_body = (self._parse_if(),)
            else:
                else_body = self._parse_body()
        else:
            self.i = save
        return IfStmt(cond, then_body, else_body, kw.pos)

    def _parse_while(self) -> WhileStmt:
        kw = self._take()
        self._expect("(")
        cond = self._parse_expr()
        self._expect(")")
        body = self._parse_body()
        return WhileStmt(cond, body, kw.pos)

    def _parse_function(self) -> FuncDecl:
        kw = self._take()
        name = self._name_token()
        self._expect("(")
        params: list[tuple[str, int]] = []
        seen: set[str] = set()
        if self._peek().kind != ")":
            while True:
                param = self._name_token()
                if param.value in seen:
                    raise Reject(param.pos, "duplicate_param")
                seen.add(param.value)
                params.append((param.value, param.pos))
                if len(params) > _MAX_STACK_ARGS:
                    raise Reject(param.pos, "too_many_params")
                if self._peek().kind == ",":
                    self._take()
                    if self._peek().kind == ")":
                        raise Reject(self._peek().pos, "unexpected_token")
                    continue
                break
        self._expect(")")
        self._skip_newlines()
        if self._peek().kind != "{":
            raise Reject(self._peek().pos, "unexpected_token")
        body, close_pos = self._parse_block()
        return FuncDecl(name.value, name.pos, tuple(params), body, kw.pos, close_pos)

    def _parse_expr(self) -> object:
        return self._parse_or()

    def _parse_or(self) -> object:
        left = self._parse_and()
        while self._peek().kind == "||":
            op = self._take()
            left = Bin("||", left, self._parse_and(), op.pos)
        return left

    def _parse_and(self) -> object:
        left = self._parse_equality()
        while self._peek().kind == "&&":
            op = self._take()
            left = Bin("&&", left, self._parse_equality(), op.pos)
        return left

    def _parse_equality(self) -> object:
        left = self._parse_relational()
        while self._peek().kind in ("==", "!="):
            op = self._take()
            left = Bin(op.kind, left, self._parse_relational(), op.pos)
        return left

    def _parse_relational(self) -> object:
        left = self._parse_additive()
        while self._peek().kind in ("<", "<=", ">", ">="):
            op = self._take()
            left = Bin(op.kind, left, self._parse_additive(), op.pos)
        return left

    def _parse_additive(self) -> object:
        left = self._parse_multiplicative()
        while self._peek().kind in ("+", "-"):
            op = self._take()
            left = Bin(op.kind, left, self._parse_multiplicative(), op.pos)
        return left

    def _parse_multiplicative(self) -> object:
        left = self._parse_unary()
        while self._peek().kind in ("*", "/", "%"):
            op = self._take()
            left = Bin(op.kind, left, self._parse_unary(), op.pos)
        return left

    def _parse_unary(self) -> object:
        tok = self._peek()
        self.expr_depth += 1
        if self.expr_depth > _PARSE_DEPTH:
            raise Reject(tok.pos, "nesting_too_deep")
        try:
            if tok.kind == "-":
                op = self._take()
                operand = self._parse_unary()
                if isinstance(operand, Const):
                    value = -operand.value
                    if value < _INT64_MIN or value > _INT64_MAX:
                        raise Reject(op.pos, "integer_range")
                    return Const(value, op.pos)
                return Un("-", operand, op.pos)
            if tok.kind == "!":
                op = self._take()
                return Un("!", self._parse_unary(), op.pos)
            return self._parse_primary()
        finally:
            self.expr_depth -= 1

    def _parse_primary(self) -> object:
        tok = self._peek()
        if tok.kind == "INT":
            self._take()
            return Const(tok.value, tok.pos)
        if tok.kind == "STR":
            self._take()
            return Str(tok.value, tok.pos)
        if tok.kind == "ID":
            if tok.value == "true":
                self._take()
                return Const(1, tok.pos)
            if tok.value == "false":
                self._take()
                return Const(0, tok.pos)
            if tok.value in _RESERVED:
                raise Reject(tok.pos, "unexpected_token")
            name = self._take()
            if self._peek().kind == "(":
                self._take()
                args: list[object] = []
                if self._peek().kind != ")":
                    while True:
                        args.append(self._parse_expr())
                        if len(args) > _MAX_STACK_ARGS:
                            raise Reject(name.pos, "too_many_args")
                        if self._peek().kind == ",":
                            self._take()
                            if self._peek().kind == ")":
                                raise Reject(self._peek().pos, "missing_expression")
                            continue
                        break
                self._expect(")")
                return Call(name.value, tuple(args), name.pos)
            return Var(name.value, name.pos)
        if tok.kind == "(":
            self._take()
            expr = self._parse_expr()
            self._expect(")")
            return expr
        if tok.kind in ("NEWLINE", ";", "}", ")", ",", "]", "EOF"):
            raise Reject(tok.pos, "missing_expression")
        raise Reject(tok.pos, "unexpected_token")


@dataclass(slots=True)
class _Inst:
    op: int
    a: int
    b: int
    src: int


class _Pool:
    def __init__(self) -> None:
        self.data = bytearray()
        self.offsets: dict[bytes, int] = {}

    def add(self, data: bytes, pos: int) -> int:
        if b"\x00" in data:
            raise Reject(pos, "nul_in_string")
        old = self.offsets.get(data)
        if old is not None:
            return old
        if len(data) > _UINT32_MAX:
            raise Reject(pos, "too_large")
        if len(self.data) + 4 + len(data) > _UINT32_MAX:
            raise Reject(pos, "too_large")
        off = len(self.data)
        self.data += struct.pack("<I", len(data))
        self.data += data
        self.offsets[data] = off
        return off


@dataclass(slots=True)
class _Ctx:
    locals: dict[str, int] | None
    labels: dict[str, int]
    label_patches: list[tuple[int, str, int]]


@dataclass(frozen=True, slots=True)
class _FuncSig:
    name: str
    params: tuple[str, ...]
    decl: FuncDecl


class _Compiler:
    def __init__(self, raw_len: int, funcs: dict[str, _FuncSig], pool: _Pool) -> None:
        self.raw_len = raw_len
        self.funcs = funcs
        self.pool = pool
        self.code: list[_Inst] = []
        self.entry: dict[str, int] = {}
        self.func_patches: list[tuple[int, str, int]] = []
        self.expr_depth = 0

    def _emit(self, op: int, a: int = 0, b: int = 0, src: int = 0) -> int:
        idx = len(self.code)
        self.code.append(_Inst(op, a, b, src))
        return idx

    def _patch_jump(self, ctx: _Ctx, idx: int, label: str, src: int) -> None:
        if label in ctx.labels:
            self.code[idx].a = ctx.labels[label]
        else:
            ctx.label_patches.append((idx, label, src))

    def _resolve_labels(self, ctx: _Ctx) -> None:
        for idx, label, src in ctx.label_patches:
            if label not in ctx.labels:
                raise Reject(src, "unknown_label")
            self.code[idx].a = ctx.labels[label]
        ctx.label_patches.clear()

    def _resolve_functions(self) -> None:
        for idx, name, _ in self.func_patches:
            self.code[idx].a = self.entry[name]
        self.func_patches.clear()

    def _scan_decls(self, stmts: tuple[object, ...] | list[object],
                    out: list[tuple[str, int]]) -> None:
        for st in stmts:
            if isinstance(st, Decl):
                out.append((st.name, st.pos))
            elif isinstance(st, IfStmt):
                self._scan_decls(st.then_body, out)
                if st.else_body is not None:
                    self._scan_decls(st.else_body, out)
            elif isinstance(st, WhileStmt):
                self._scan_decls(st.body, out)
            elif isinstance(st, BlockStmt):
                self._scan_decls(st.body, out)

    def compile_seq(self, stmts: tuple[object, ...] | list[object], ctx: _Ctx) -> bool:
        falls = True
        i = 0
        while i < len(stmts):
            st = stmts[i]
            if isinstance(st, LabelStmt):
                if st.name in ctx.labels:
                    raise Reject(st.pos, "duplicate_label")
                ctx.labels[st.name] = len(self.code)
                falls = True
                i += 1
                continue
            if (isinstance(st, ReadStmt) and i + 1 < len(stmts)
                    and isinstance(stmts[i + 1], JumpFalseStmt)):
                jf = stmts[i + 1]
                off = self.pool.add(st.name.encode("ascii"), st.pos)
                self._emit(LOAD, off, 0, st.pos)
                self._emit(BOOL, 0, 0, st.pos)
                jz = self._emit(JZ, 0, 0, jf.pos)
                self._patch_jump(ctx, jz, jf.label, jf.pos)
                i += 2
                continue
            if falls:
                falls = self._compile_stmt(st, ctx)
            else:
                self._compile_stmt(st, ctx)
                falls = False
            i += 1
        return falls

    def _compile_stmt(self, st: object, ctx: _Ctx) -> bool:
        if isinstance(st, Decl):
            if ctx.locals is None:
                self._expr(st.value, ctx)
                off = self.pool.add(st.name.encode("ascii"), st.pos)
                self._emit(STORE, off, 0, st.pos)
            else:
                self._expr(st.value, ctx)
                self._emit(SETLOCAL, ctx.locals[st.name], 0, st.pos)
            return True
        if isinstance(st, Assign):
            self._expr(st.value, ctx)
            if ctx.locals is not None and st.name in ctx.locals:
                self._emit(SETLOCAL, ctx.locals[st.name], 0, st.pos)
            else:
                off = self.pool.add(st.name.encode("ascii"), st.pos)
                self._emit(STORE, off, 0, st.pos)
            return True
        if isinstance(st, ExprStmt):
            self._expr(st.expr, ctx)
            self._emit(DROP, 0, 0, st.pos)
            return True
        if isinstance(st, IfStmt):
            self._expr(st.cond, ctx)
            self._emit(BOOL, 0, 0, st.pos)
            jz = self._emit(JZ, 0, 0, st.pos)
            then_falls = self.compile_seq(st.then_body, ctx)
            if st.else_body is not None:
                jmp = None
                if then_falls:
                    jmp = self._emit(JMP, 0, 0, st.pos)
                self.code[jz].a = len(self.code)
                else_falls = self.compile_seq(st.else_body, ctx)
                if jmp is not None:
                    self.code[jmp].a = len(self.code)
                return then_falls or else_falls
            self.code[jz].a = len(self.code)
            return True
        if isinstance(st, WhileStmt):
            start = len(self.code)
            self._expr(st.cond, ctx)
            self._emit(BOOL, 0, 0, st.pos)
            jz = self._emit(JZ, 0, 0, st.pos)
            self.compile_seq(st.body, ctx)
            self._emit(JMP, start, 0, st.pos)
            self.code[jz].a = len(self.code)
            return True
        if isinstance(st, ReturnStmt):
            if ctx.locals is not None:
                if st.value is None:
                    raise Reject(st.pos, "return_value_required")
                self._expr(st.value, ctx)
                self._emit(RET, 0, 0, st.pos)
            else:
                if st.value is not None:
                    self._expr(st.value, ctx)
                    self._emit(DROP, 0, 0, st.pos)
                self._emit(HALT, 0, 0, st.pos)
            return False
        if isinstance(st, MarkerStmt):
            off = self.pool.add(st.name, st.pos)
            self._emit(MARK, off, 0, st.pos)
            return True
        if isinstance(st, ReadStmt):
            off = self.pool.add(st.name.encode("ascii"), st.pos)
            self._emit(LOAD, off, 0, st.pos)
            self._emit(DROP, 0, 0, st.pos)
            return True
        if isinstance(st, JumpStmt):
            idx = self._emit(JMP, 0, 0, st.pos)
            self._patch_jump(ctx, idx, st.label, st.pos)
            return False
        if isinstance(st, JumpFalseStmt):
            raise Reject(st.pos, "missing_condition")
        if isinstance(st, BlockStmt):
            return self.compile_seq(st.body, ctx)
        if isinstance(st, LabelStmt):
            if st.name in ctx.labels:
                raise Reject(st.pos, "duplicate_label")
            ctx.labels[st.name] = len(self.code)
            return True
        if isinstance(st, FuncDecl):
            raise Reject(st.pos, "nested_function")
        raise Reject(getattr(st, "pos", 0), "unexpected_token")

    def _expr(self, node: object, ctx: _Ctx) -> None:
        self.expr_depth += 1
        if self.expr_depth > _CODEGEN_DEPTH:
            raise Reject(getattr(node, "pos", 0), "nesting_too_deep")
        try:
            if isinstance(node, Const):
                value = node.value
                if value < _INT64_MIN or value > _INT64_MAX:
                    raise Reject(node.pos, "integer_range")
                u = value & ((1 << 64) - 1)
                self._emit(CONST, u & _UINT32_MAX, (u >> 32) & _UINT32_MAX, node.pos)
                return
            if isinstance(node, Str):
                off = self.pool.add(node.value, node.pos)
                self._emit(STRING, off, 0, node.pos)
                return
            if isinstance(node, Var):
                if ctx.locals is not None and node.name in ctx.locals:
                    self._emit(LOCAL, ctx.locals[node.name], 0, node.pos)
                else:
                    off = self.pool.add(node.name.encode("ascii"), node.pos)
                    self._emit(LOAD, off, 0, node.pos)
                return
            if isinstance(node, Un):
                self._expr(node.operand, ctx)
                if node.op == "-":
                    self._emit(NEG, 0, 0, node.pos)
                else:
                    self._emit(BOOL, 0, 0, node.pos)
                    self._emit(NOT, 0, 0, node.pos)
                return
            if isinstance(node, Bin):
                if node.op == "&&":
                    self._expr(node.left, ctx)
                    self._emit(BOOL, 0, 0, node.pos)
                    jz = self._emit(JZ, 0, 0, node.pos)
                    self._expr(node.right, ctx)
                    self._emit(BOOL, 0, 0, node.pos)
                    jmp = self._emit(JMP, 0, 0, node.pos)
                    self.code[jz].a = len(self.code)
                    self._emit(CONST, 0, 0, node.pos)
                    self.code[jmp].a = len(self.code)
                    return
                if node.op == "||":
                    self._expr(node.left, ctx)
                    self._emit(BOOL, 0, 0, node.pos)
                    jz = self._emit(JZ, 0, 0, node.pos)
                    self._emit(CONST, 1, 0, node.pos)
                    jmp = self._emit(JMP, 0, 0, node.pos)
                    self.code[jz].a = len(self.code)
                    self._expr(node.right, ctx)
                    self._emit(BOOL, 0, 0, node.pos)
                    self.code[jmp].a = len(self.code)
                    return
                self._expr(node.left, ctx)
                self._expr(node.right, ctx)
                opcode = {
                    "+": ADD, "-": SUB, "*": MUL, "/": DIV, "%": MOD,
                    "==": EQ, "!=": NE, "<": LT, "<=": LE, ">": GT, ">=": GE,
                }[node.op]
                self._emit(opcode, 0, 0, node.pos)
                return
            if isinstance(node, Call):
                internal = self.funcs.get(node.name)
                if internal is not None and len(node.args) != len(internal.params):
                    raise Reject(node.pos, "arity_mismatch")
                for arg in node.args:
                    self._expr(arg, ctx)
                if internal is not None:
                    idx = self._emit(FUNC, 0, len(node.args), node.pos)
                    self.func_patches.append((idx, node.name, node.pos))
                else:
                    off = self.pool.add(node.name.encode("ascii"), node.pos)
                    self._emit(CALL, off, len(node.args), node.pos)
                return
            raise Reject(getattr(node, "pos", 0), "unexpected_token")
        finally:
            self.expr_depth -= 1


def compile_unit(raw: bytes, encoding: int) -> bytes:
    """Compile source bytes to one complete AR44 container."""
    if type(encoding) is not int or encoding not in (936, 932):
        raise Reject(0, "invalid_encoding")
    if not isinstance(raw, (bytes, bytearray, memoryview)):
        raise Reject(0, "invalid_input")
    raw = bytes(raw)
    raw_len = len(raw)
    if raw_len > _UINT32_MAX:
        raise Reject(0, "too_large")

    try:
        tokens = _Lexer(raw, encoding).run()
        stmts = _Parser(tokens).parse_program()

        funcs: dict[str, _FuncSig] = {}
        order: list[_FuncSig] = []
        top: list[object] = []
        for st in stmts:
            if isinstance(st, FuncDecl):
                if st.name in funcs:
                    raise Reject(st.name_pos, "duplicate_function")
                sig = _FuncSig(st.name, tuple(n for n, _ in st.params), st)
                funcs[st.name] = sig
                order.append(sig)
            else:
                top.append(st)

        pool = _Pool()
        comp = _Compiler(len(raw), funcs, pool)
        top_ctx = _Ctx(None, {}, [])
        comp.compile_seq(top, top_ctx)
        comp._emit(HALT, 0, 0, len(raw))
        comp._resolve_labels(top_ctx)

        for sig in order:
            comp.entry[sig.name] = len(comp.code)
            local_map: dict[str, int] = {}
            for idx, name in enumerate(sig.params):
                local_map[name] = idx
            decls: list[tuple[str, int]] = []
            comp._scan_decls(sig.decl.body, decls)
            for name, pos in decls:
                if name not in local_map:
                    if len(local_map) >= _MAX_LOCALS:
                        raise Reject(pos, "too_many_locals")
                    local_map[name] = len(local_map)
            fctx = _Ctx(local_map, {}, [])
            falls = comp.compile_seq(sig.decl.body, fctx)
            comp._resolve_labels(fctx)
            if falls:
                raise Reject(sig.decl.close_pos, "missing_return")

        comp._resolve_functions()
        pool_bytes = bytes(pool.data)
        if len(comp.code) > _UINT32_MAX or len(pool_bytes) > _UINT32_MAX:
            raise Reject(0, "too_large")

        inst_bytes = bytearray()
        for inst in comp.code:
            if inst.op < 0 or inst.op >= 28:
                raise Reject(0, "unexpected_token")
            if not (0 <= inst.a <= _UINT32_MAX and 0 <= inst.b <= _UINT32_MAX
                    and 0 <= inst.src <= raw_len):
                raise Reject(0, "too_large")
            inst_bytes += struct.pack("<4I", inst.op, inst.a, inst.b, inst.src)

        header = struct.pack(
            "<4s7I32s", b"AR44", 1, encoding, raw_len, len(comp.code),
            len(pool_bytes), 0, 0, hashlib.sha256(raw).digest(),
        )
        return header + bytes(inst_bytes) + pool_bytes
    except RecursionError:
        raise Reject(0, "nesting_too_deep") from None
