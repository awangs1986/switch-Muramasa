"""Synthetic tests for ar_compile.compile_unit (no external assets)."""
from __future__ import annotations

import hashlib
import struct
import unittest

from ar_compile import Reject, compile_unit

(
    HALT, CONST, STRING, LOAD, STORE, DROP, NEG, NOT, BOOL,
    ADD, SUB, MUL, DIV, MOD, EQ, NE, LT, LE, GT, GE,
    JMP, JZ, CALL, FUNC, RET, LOCAL, SETLOCAL, MARK,
) = range(28)


def unpack_package(data: bytes) -> dict:
    assert len(data) >= 64
    (magic, version, encoding, source_len, count, pool_len,
     entry, flags, digest) = struct.unpack_from("<4s7I32s", data, 0)
    assert magic == b"AR44"
    assert version == 1
    assert encoding in (936, 932)
    assert entry == 0 and flags == 0
    assert 64 + 16 * count + pool_len == len(data)

    code = []
    pos = 64
    for _ in range(count):
        assert pos + 16 <= len(data)
        code.append(struct.unpack_from("<4I", data, pos))
        pos += 16

    pool = data[pos:pos + pool_len]
    entries = {}
    p = 0
    while p < pool_len:
        assert p + 4 <= pool_len
        size = struct.unpack_from("<I", pool, p)[0]
        p += 4
        assert p + size <= pool_len
        item = pool[p:p + size]
        assert b"\x00" not in item
        entries[p - 4] = item
        p += size
    assert p == pool_len

    for op, a, b, src in code:
        assert 0 <= op < 28
        assert src <= source_len
        if op in (STRING, LOAD, STORE, CALL, MARK):
            assert a in entries

    return {
        "encoding": encoding, "source_len": source_len, "count": count,
        "pool_len": pool_len, "entry": entry, "flags": flags,
        "digest": digest, "code": code, "entries": entries,
    }


def run(pkg: dict, globals_map: dict | None = None, host=None, limit: int = 100000) -> dict:
    """Small reference interpreter for the emitted subset; asserts RET/HALT invariants."""
    code = pkg["code"]
    entries = pkg["entries"]
    globs = {} if globals_map is None else globals_map
    stack: list = []
    frames: list = []
    marks: list = []
    calls: list = []
    pc = 0
    steps = 0

    def truth(v) -> bool:
        if v is None:
            return False
        if isinstance(v, int):
            return v != 0
        if isinstance(v, (bytes, bytearray, str)):
            return len(v) != 0
        return bool(v)

    def pop_args(n: int) -> list:
        if n == 0:
            return []
        assert n <= len(stack)
        out = stack[-n:]
        del stack[-n:]
        return out

    def default_host(name, args):
        return 0

    host_fn = host or default_host

    while True:
        steps += 1
        assert steps <= limit, "step limit"
        assert 0 <= pc < len(code), f"pc out of range: {pc}"
        op, a, b, _src = code[pc]
        pc += 1

        if op == HALT:
            assert not frames, "HALT inside a frame"
            assert not stack, "HALT with non-empty main stack"
            return {"marks": marks, "calls": calls, "globals": globs, "steps": steps}
        if op == CONST:
            u = a | (b << 32)
            if u >= (1 << 63):
                u -= 1 << 64
            stack.append(u)
        elif op == STRING:
            stack.append(entries[a])
        elif op == LOAD:
            stack.append(globs.get(entries[a], 0))
        elif op == STORE:
            globs[entries[a]] = stack.pop()
        elif op == DROP:
            stack.pop()
        elif op == NEG:
            stack.append(-stack.pop())
        elif op == NOT:
            stack.append(0 if truth(stack.pop()) else 1)
        elif op == BOOL:
            stack.append(1 if truth(stack.pop()) else 0)
        elif op in (ADD, SUB, MUL, DIV, MOD, EQ, NE, LT, LE, GT, GE):
            right = stack.pop()
            left = stack.pop()
            if op == ADD:
                stack.append(left + right)
            elif op == SUB:
                stack.append(left - right)
            elif op == MUL:
                stack.append(left * right)
            elif op == DIV:
                stack.append(left // right)
            elif op == MOD:
                stack.append(left % right)
            elif op == EQ:
                stack.append(1 if left == right else 0)
            elif op == NE:
                stack.append(1 if left != right else 0)
            elif op == LT:
                stack.append(1 if left < right else 0)
            elif op == LE:
                stack.append(1 if left <= right else 0)
            elif op == GT:
                stack.append(1 if left > right else 0)
            else:
                stack.append(1 if left >= right else 0)
        elif op == JMP:
            pc = a
        elif op == JZ:
            if not truth(stack.pop()):
                pc = a
        elif op == CALL:
            name = entries[a]
            args = pop_args(b)
            calls.append((name, args))
            stack.append(host_fn(name, args))
        elif op == FUNC:
            args = pop_args(b)
            locals_arr = [None] * 32
            for i, value in enumerate(args):
                locals_arr[i] = value
            frames.append((pc, len(stack), locals_arr))
            pc = a
        elif op == RET:
            assert frames, "RET outside a function"
            ret_pc, base, _locals_arr = frames.pop()
            assert len(stack) == base + 1, "RET must see one frame result"
            result = stack.pop()
            stack.append(result)
            pc = ret_pc
        elif op == LOCAL:
            assert frames
            stack.append(frames[-1][2][a])
        elif op == SETLOCAL:
            assert frames
            frames[-1][2][a] = stack.pop()
        elif op == MARK:
            marks.append(entries[a])
        else:
            raise AssertionError(f"unknown op {op}")


def find_pair(encoding: int, trail: int) -> bytes:
    codec = "cp936" if encoding == 936 else "cp932"
    for lead in range(0x81, 0xFF):
        pair = bytes((lead, trail))
        try:
            text = pair.decode(codec, "strict")
        except UnicodeDecodeError:
            continue
        if len(text) != 1:
            continue
        try:
            if text.encode(codec, "strict") == pair:
                return pair
        except UnicodeEncodeError:
            continue
    raise AssertionError("no round-tripping double-byte character found")


class CompileUnitTests(unittest.TestCase):
    def reject(self, raw: bytes, encoding: int = 936) -> Reject:
        with self.assertRaises(Reject) as caught:
            compile_unit(raw, encoding)
        exc = caught.exception
        self.assertIsInstance(exc, ValueError)
        self.assertIsInstance(exc.offset, int)
        self.assertIsInstance(exc.reason, str)
        return exc

    def test_header_and_empty_program(self) -> None:
        data = compile_unit(b"", 936)
        pkg = unpack_package(data)
        self.assertEqual(pkg["encoding"], 936)
        self.assertEqual(pkg["source_len"], 0)
        self.assertEqual(pkg["digest"], hashlib.sha256(b"").digest())
        self.assertEqual(pkg["entries"], {})
        self.assertEqual(pkg["code"], [(HALT, 0, 0, 0)])
        self.assertEqual(len(data), 64 + 16)
        result = run(pkg)
        self.assertEqual(result["marks"], [])
        self.assertEqual(result["calls"], [])

    def test_raw_offsets_pool_and_global_variables(self) -> None:
        pair = find_pair(932, 0x5C)
        raw = b"// " + pair + b"\nvar x = 1; x = x + 2\n"
        data = compile_unit(raw, 932)
        pkg = unpack_package(data)
        self.assertEqual(pkg["encoding"], 932)
        self.assertEqual(pkg["source_len"], len(raw))
        self.assertEqual(pkg["digest"], hashlib.sha256(raw).digest())

        x_decl = raw.index(b"var x") + 4
        digit1 = raw.index(b"1")
        second_x = raw.index(b"x + 2")
        plus = raw.index(b"+")
        digit2 = raw.index(b"2")
        x_assign = raw.rindex(b"x = x")

        code = pkg["code"]
        self.assertEqual(len(code), 7)
        self.assertEqual(code[0], (CONST, 1, 0, digit1))
        self.assertEqual(code[1][0], STORE)
        self.assertEqual(code[1][3], x_decl)
        self.assertEqual(pkg["entries"][code[1][1]], b"x")
        self.assertEqual(code[2], (LOAD, code[1][1], 0, second_x))
        self.assertEqual(code[3], (CONST, 2, 0, digit2))
        self.assertEqual(code[4], (ADD, 0, 0, plus))
        self.assertEqual(code[5][0], STORE)
        self.assertEqual(code[5][3], x_assign)
        self.assertEqual(code[5][1], code[1][1])
        self.assertEqual(code[6], (HALT, 0, 0, len(raw)))

        result = run(pkg)
        self.assertEqual(result["globals"][b"x"], 3)

    def test_double_byte_trail_backslash_in_strings_and_comments(self) -> None:
        for encoding in (932, 936):
            pair = find_pair(encoding, 0x5C)
            self.assertEqual(pair[1], 0x5C)
            raw = (b'emit("' + pair + b'") // ' + pair + b'\n'
                   b'/* outer /* ' + pair + b' */ */ emit("ok")\n')
            pkg = unpack_package(compile_unit(raw, encoding))
            log = []

            def host(name, args, sink=log):
                sink.append((name, args))
                return 0

            run(pkg, host=host)
            self.assertEqual(log, [(b"emit", [pair]), (b"emit", [b"ok"])])

    def test_escapes_nested_comments_and_quotes(self) -> None:
        raw = (b'emit("a\\"b\\n\\x21")\r\n'
               b'// "quoted line comment\n'
               b'/* outer /* inner " */ still */\n'
               b'emit("// not comment /* neither */")\n'
               b"emit('single \\'quote\\'')")
        pkg = unpack_package(compile_unit(raw, 936))
        log = []

        def host(name, args):
            log.append((name, args))
            return 0

        run(pkg, host=host)
        self.assertEqual(log, [
            (b"emit", [b'a"b\n!']),
            (b"emit", [b"// not comment /* neither */"]),
            (b"emit", [b"single 'quote'"]),
        ])

    def test_reject_encoding_and_lexical_errors(self) -> None:
        exc = self.reject(b"emit(1)\xff", 936)
        self.assertEqual((exc.offset, exc.reason), (7, "encoding"))
        exc2 = self.reject(b"emit(1)\xff", 936)
        self.assertEqual((exc2.offset, exc2.reason), (7, "encoding"))

        exc = self.reject(b"", 950)
        self.assertEqual((exc.offset, exc.reason), (0, "invalid_encoding"))
        exc = self.reject(b"", 936.0)  # type: ignore[arg-type]
        self.assertEqual(exc.reason, "invalid_encoding")

        exc = self.reject(b"\x81", 932)
        self.assertEqual((exc.offset, exc.reason), (0, "encoding"))

        raw = b'emit("abc'
        exc = self.reject(raw)
        self.assertEqual((exc.offset, exc.reason), (raw.index(b'"'), "unterminated_string"))

        raw = b'emit("ab\ncd")'
        exc = self.reject(raw)
        self.assertEqual((exc.offset, exc.reason), (raw.index(b'"'), "unterminated_string"))

        raw = b"/* /* */"
        exc = self.reject(raw)
        self.assertEqual((exc.offset, exc.reason), (0, "unterminated_comment"))

        raw = b'emit("a\\q")'
        exc = self.reject(raw)
        self.assertEqual((exc.offset, exc.reason), (raw.index(b"\\"), "invalid_escape"))

        raw = b'emit("a\\x00b")'
        exc = self.reject(raw)
        self.assertEqual((exc.offset, exc.reason), (raw.index(b"\\"), "nul_in_string"))

        raw = b'emit("a\x00b")'
        exc = self.reject(raw)
        self.assertEqual((exc.offset, exc.reason), (raw.index(b"\x00"), "nul_in_string"))

        raw = b"emit(1) ?"
        exc = self.reject(raw)
        self.assertEqual((exc.offset, exc.reason), (raw.index(b"?"), "unexpected_character"))

        raw = b"emit(12x)"
        exc = self.reject(raw)
        self.assertEqual((exc.offset, exc.reason), (5, "malformed_number"))

    def test_reject_unknown_syntax_and_semantic_errors(self) -> None:
        for raw in (b"chapter 1 \"x\" { }", b"break", b"for (i = 0; i < 2; i = i + 1) {}"):
            exc = self.reject(raw)
            self.assertEqual(exc.offset, 0)
            self.assertEqual(exc.reason, "unexpected_token")

        raw = b"emit(1"
        exc = self.reject(raw)
        self.assertEqual((exc.offset, exc.reason), (len(raw), "unexpected_token"))

        raw = b"if (1) { emit(1) \n"
        exc = self.reject(raw)
        self.assertEqual((exc.offset, exc.reason), (len(raw), "unexpected_eof"))

        raw = b"if (1) { } else\n"
        exc = self.reject(raw)
        self.assertEqual((exc.offset, exc.reason), (len(raw), "missing_body"))

        raw = b"var x\n"
        exc = self.reject(raw)
        self.assertEqual((exc.offset, exc.reason), (raw.index(b"\n"), "initializer_required"))

        raw = b"var x = \n"
        exc = self.reject(raw)
        self.assertEqual((exc.offset, exc.reason), (raw.index(b"\n"), "missing_expression"))

        raw = b"emit(1 ** 2)"
        exc = self.reject(raw)
        self.assertEqual((exc.offset, exc.reason), (raw.rindex(b"*"), "unexpected_token"))

        raw = b"jump_false done\n"
        exc = self.reject(raw)
        self.assertEqual((exc.offset, exc.reason), (0, "missing_condition"))

        raw = b"jump nowhere\n"
        exc = self.reject(raw)
        self.assertEqual((exc.offset, exc.reason), (0, "unknown_label"))

        raw = b"label a\nlabel a\n"
        exc = self.reject(raw)
        self.assertEqual((exc.offset, exc.reason), (raw.rindex(b"label"), "duplicate_label"))

        raw = b"function f() { return }\n"
        exc = self.reject(raw)
        self.assertEqual((exc.offset, exc.reason), (raw.index(b"return"), "return_value_required"))

        raw = b"function f() { var x = 1 }\n"
        exc = self.reject(raw)
        self.assertEqual((exc.offset, exc.reason), (raw.rindex(b"}"), "missing_return"))

        raw = b"function f() { function g() { return 1 } return 1 }\n"
        exc = self.reject(raw)
        self.assertEqual((exc.offset, exc.reason), (raw.index(b"function g"), "nested_function"))

        raw = b"function f() { return 1 }\nfunction f() { return 2 }\n"
        second_func = raw.index(b"function", raw.index(b"function") + 1)
        exc = self.reject(raw)
        self.assertEqual((exc.offset, exc.reason), (second_func + 9, "duplicate_function"))

        raw = b"function f(a, a) { return a }\n"
        second_a = raw.index(b"a, a") + 3
        exc = self.reject(raw)
        self.assertEqual((exc.offset, exc.reason), (second_a, "duplicate_param"))

        raw = b"function f(a) { return a }\nemit(f())\n"
        exc = self.reject(raw)
        self.assertEqual((exc.offset, exc.reason), (raw.index(b"f()"), "arity_mismatch"))

        raw = b"var x = " + b"(" * 70 + b"1" + b")" * 70 + b"\n"
        exc = self.reject(raw)
        self.assertEqual(exc.reason, "nesting_too_deep")

    def test_functions_predecl_recursion_and_nested_calls(self) -> None:
        raw = b"""
emit(fib(8))
emit(add(mul(2, 3), 4))
emit(even(6))
function fib(n) {
  if (n < 2) { return n }
  return fib(n - 1) + fib(n - 2)
}
function add(a, b) { return a + b }
function mul(a, b) { return a * b }
function even(n) { if (n == 0) { return 1 } return odd(n - 1) }
function odd(n) { if (n == 0) { return 0 } return even(n - 1) }
"""
        pkg = unpack_package(compile_unit(raw, 936))
        calls = []

        def host(name, args):
            calls.append((name, args))
            return 0

        run(pkg, host=host)
        self.assertEqual(calls, [
            (b"emit", [21]),
            (b"emit", [10]),
            (b"emit", [1]),
        ])

    def test_precedence_unary_and_conditionals(self) -> None:
        raw = b"""
function calc(a, b) {
  var x = a + b * 2
  var y = (a + b) * 2
  var z = -x + !(y == a)
  return z + (10 - 3 % 2)
}
emit(calc(2, 3))
emit("a" == "a")
emit(2 >= 3 || 4 < 5)
emit(10 - 3 % 2)
emit(!(0))
emit(-(1 + 2) * 3)
emit(true && false)
"""
        pkg = unpack_package(compile_unit(raw, 936))
        calls = []

        def host(name, args):
            calls.append((name, args))
            return 0

        run(pkg, host=host)
        self.assertEqual(calls, [
            (b"emit", [2]),
            (b"emit", [1]),
            (b"emit", [1]),
            (b"emit", [9]),
            (b"emit", [1]),
            (b"emit", [-9]),
            (b"emit", [0]),
        ])

    def test_if_else_while_and_function_local_declarations(self) -> None:
        raw = b"""
function sum(n) {
  var s = 0
  var i = 1
  while (i <= n) {
    if (i % 2 == 0) { s = s + i } else { s = s + i * 10 }
    i = i + 1
  }
  return s
}
function choose(c) {
  if (c) { var v = 7 } else { var v = 9 }
  return v
}
emit(sum(3))
emit(sum(0))
emit(choose(1))
emit(choose(0))
"""
        pkg = unpack_package(compile_unit(raw, 936))
        calls = []

        def host(name, args):
            calls.append((name, args))
            return 0

        run(pkg, host=host)
        self.assertEqual(calls, [
            (b"emit", [42]),
            (b"emit", [0]),
            (b"emit", [7]),
            (b"emit", [9]),
        ])

    def test_logical_short_circuit_skips_side_effects(self) -> None:
        raw = b"""
emit(0 && side(1))
emit(1 || side(2))
emit(1 && side(3))
emit(0 || side(4))
emit(1 && 0)
emit(0 || 0)
"""
        pkg = unpack_package(compile_unit(raw, 936))
        log = []

        def host(name, args):
            log.append((name, args))
            return args[0] + 10 if name == b"side" else 0

        run(pkg, host=host)
        self.assertEqual(log, [
            (b"emit", [0]),
            (b"emit", [1]),
            (b"side", [3]),
            (b"emit", [1]),
            (b"side", [4]),
            (b"emit", [1]),
            (b"emit", [0]),
            (b"emit", [0]),
        ])

    def test_external_calls_markers_waits_and_order(self) -> None:
        raw = b"""<PRE>
[text00FF]
Wait(100)
WaitKey()
WaitKey(2)
wait_input
show "hi"
"""
        pkg = unpack_package(compile_unit(raw, 936))
        result = run(pkg)
        self.assertEqual(result["marks"], [b"<PRE>", b"[text00FF]"])
        self.assertEqual(result["calls"], [
            (b"Wait", [100]),
            (b"WaitKey", []),
            (b"WaitKey", [2]),
            (b"wait_input", []),
            (b"show", [b"hi"]),
        ])
        code = pkg["code"]
        self.assertEqual(code[0][0], MARK)
        self.assertEqual(code[1][0], MARK)
        self.assertEqual(code[0][3], raw.index(b"<PRE>"))
        self.assertEqual(code[1][3], raw.index(b"[text00FF]"))

        raw = b"outer(inner(1), inner(2) + inner(3))\n"
        pkg = unpack_package(compile_unit(raw, 936))
        log = []

        def host(name, args):
            log.append((name, args))
            return args[0] * 10 if name == b"inner" else 0

        run(pkg, host=host)
        self.assertEqual(log, [
            (b"inner", [1]),
            (b"inner", [2]),
            (b"inner", [3]),
            (b"outer", [10, 50]),
        ])

    def test_labels_read_jump_false_and_jump(self) -> None:
        raw = b"""read flag
jump_false done
show "hit"
label done
return
"""
        pkg = unpack_package(compile_unit(raw, 936))
        result = run(pkg, {b"flag": 0})
        self.assertEqual(result["calls"], [])
        result = run(pkg, {b"flag": 1})
        self.assertEqual(result["calls"], [(b"show", [b"hit"])])

        raw = b'jump skip\nshow "no"\nlabel skip\nshow "yes"\nreturn\n'
        pkg = unpack_package(compile_unit(raw, 936))
        result = run(pkg)
        self.assertEqual(result["calls"], [(b"show", [b"yes"])])

    def test_integer_range_and_int64_min(self) -> None:
        raw = b"emit(-9223372036854775808)\n"
        pkg = unpack_package(compile_unit(raw, 936))
        log = []

        def host(name, args):
            log.append((name, args))
            return 0

        run(pkg, host=host)
        self.assertEqual(log, [(b"emit", [-9223372036854775808])])

        raw = b"emit(9223372036854775808)\n"
        exc = self.reject(raw)
        self.assertEqual((exc.offset, exc.reason), (raw.index(b"9"), "integer_range"))

        raw = b"emit(9223372036854775809)\n"
        exc = self.reject(raw)
        self.assertEqual((exc.offset, exc.reason), (raw.index(b"9"), "integer_range"))

        raw = b"emit(--9223372036854775808)\n"
        exc = self.reject(raw)
        self.assertEqual((exc.offset, exc.reason), (raw.index(b"-"), "integer_range"))

    def test_pool_dedup_empty_string_and_bounds(self) -> None:
        raw = b'var a = "same"; var b = "same"; emit("")\n'
        pkg = unpack_package(compile_unit(raw, 936))
        code = pkg["code"]
        strings = [inst for inst in code if inst[0] == STRING]
        self.assertEqual(len(strings), 3)
        self.assertEqual(strings[0][1], strings[1][1])
        self.assertEqual(pkg["entries"][strings[0][1]], b"same")
        self.assertEqual(pkg["entries"][strings[2][1]], b"")
        self.assertCountEqual(pkg["entries"].values(), [b"a", b"b", b"same", b"emit", b""])

        log = []

        def host(name, args):
            log.append((name, args))
            return 0

        result = run(pkg, host=host)
        self.assertEqual(result["globals"][b"a"], b"same")
        self.assertEqual(result["globals"][b"b"], b"same")
        self.assertEqual(log, [(b"emit", [b""])])

        raw = b"emit(" + b",".join(b"1" for _ in range(33)) + b")\n"
        exc = self.reject(raw)
        self.assertEqual((exc.offset, exc.reason), (0, "too_many_args"))


if __name__ == "__main__":
    unittest.main()
