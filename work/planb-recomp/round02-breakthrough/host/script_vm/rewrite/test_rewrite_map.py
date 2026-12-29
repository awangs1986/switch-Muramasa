#!/usr/bin/env python3
"""Python self-test + optional C parity check for rewrite_map.py (T42.1)."""
from __future__ import annotations

import argparse
from dataclasses import replace
import hashlib
from pathlib import Path
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))
import rewrite_map as rm  # noqa: E402

ASSERTIONS = 0
FAILURES = 0
CASES = 0
CASE = "setup"


def check(cond, detail=""):
    global ASSERTIONS, FAILURES
    ASSERTIONS += 1
    if not cond:
        FAILURES += 1
        print(f"FAIL case={CASE} {detail}", file=sys.stderr)


def check_eq(actual, expected, label=""):
    check(actual == expected, f"{label} actual={actual!r} expected={expected!r}")


def expect_failure(status, fn, *args, **kwargs):
    try:
        fn(*args, **kwargs)
    except rm.RewriteFailure as exc:
        check_eq(exc.status, status, "failure status")
        return
    check(False, f"expected failure {rm.status_name(status)}")


def check_map_consistent(res):
    orig = 0
    conv = 0
    for span in res.spans:
        check_eq(span.orig_offset, orig, "span orig_offset")
        check_eq(span.conv_offset, conv, "span conv_offset")
        check(span.orig_len > 0, "span orig_len")
        check(span.conv_len > 0, "span conv_len")
        if span.kind == rm.SPAN_COPY:
            check_eq(span.orig_len, span.conv_len, "copy lengths")
            check_eq(span.rule_id, rm.REWRITE_RULE_NONE, "copy rule")
        else:
            check(span.kind in (rm.SPAN_TOKEN, rm.SPAN_STATEMENT),
                  "rewrite span kind")
            check(span.rule_id != rm.REWRITE_RULE_NONE, "rewrite rule")
            check(span.rule_id < 46, "rule id range")
        for k in range(span.orig_len):
            mapped = res.orig_to_conv(orig + k)
            expect = conv + k if span.kind == rm.SPAN_COPY else conv
            check_eq(mapped, expect, "orig_to_conv")
            check(res.span_at_orig(orig + k) is span, "span_at_orig")
        for k in range(span.conv_len):
            mapped = res.conv_to_orig(conv + k)
            expect = orig + k if span.kind == rm.SPAN_COPY else orig
            check_eq(mapped, expect, "conv_to_orig")
            check(res.span_at_conv(conv + k) is span, "span_at_conv")
        orig += span.orig_len
        conv += span.conv_len
    check_eq(orig, res.original_size, "covered original")
    check_eq(conv, res.byte_count, "covered converted")
    check_eq(res.orig_to_conv(res.original_size), res.byte_count,
             "orig end sentinel")
    check_eq(res.conv_to_orig(res.byte_count), res.original_size,
             "conv end sentinel")
    check(res.span_at_orig(res.original_size) is None, "orig end span")
    check(res.span_at_conv(res.byte_count) is None, "conv end span")
    for bad_fn in (res.orig_to_conv, res.conv_to_orig):
        try:
            bad_fn(res.original_size + 1 if bad_fn == res.orig_to_conv
                   else res.byte_count + 1)
        except ValueError:
            check(True)
        else:
            check(False, "out-of-range offset did not raise")


VECTORS = [
    ("noop", bytes.fromhex(
        "706c61696e2074657874203132333b2046756e6374696f6e43616c6c2831293b0a"),
     "ma00_vector.nss"),
    ("basic", bytes.fromhex(
        "54797065426567696e4349464f2831293b205365745465787441282261626322"
        "293b204677432831293b2054797065426567696e48492830293b"),
     "ma00_vector.nss"),
    ("colors", bytes.fromhex(
        "53657454657874455843436f6c6f72282252454422293b536574546578744558"
        "43436f6c6f7228222339393030303022293b5365745465787441482831293b"),
     "ma00_vector.nss"),
    ("boundary", bytes.fromhex(
        "7853657454657874412831292054797065426567696e58283129204677283129"
        "204e774328312920536574467743"),
     "ma00_vector.nss"),
    ("growth", bytes.fromhex(
        "536574546578744128226122293b536574546578744128226222293b"),
     "ma00_vector.nss"),
    ("multibyte", bytes.fromhex(
        "b2e2cad42053657454657874412831293b20c4e3205365745465787445584343"
        "6f6c6f7228222339393030303022293b2082a0204677432832293b20e040204e"
        "774c2833293b208153657454657874412834293b208128536574546578744128"
        "35293b2081"),
     "ma00_vector.nss"),
]

ALL_RULES = (
    b" ".join(frm + b"(1);" for frm, _ in rm.TOKEN_RULES) +
    b' SetTextEXCColor("RED"); SetTextEXCColor("#990000");'
)
VECTORS.append(("all_rules", ALL_RULES, "ma00_vector.nss"))

NOOP = VECTORS[0][1]
BASIC = VECTORS[1][1]
COLORS = VECTORS[2][1]
BOUNDARY = VECTORS[3][1]
GROWTH = VECTORS[4][1]
MULTIBYTE = VECTORS[5][1]


def test_sha256():
    global CASE, CASES
    CASE = "sha256_vectors"
    CASES += 1
    check_eq(rm.sha256(b"").hex(), hashlib.sha256(b"").hexdigest(), "empty")
    check_eq(rm.sha256(b"abc").hex(),
             "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
             "abc")
    long_msg = b"abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"
    check_eq(rm.sha256(long_msg).hex(),
             "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1",
             "long")


def test_no_conversion():
    global CASE, CASES
    CASE = "no_conversion_input"
    CASES += 1
    res = rm.rewrite(NOOP, "ma00_noop.nss")
    check_eq(res.converted, NOOP)
    check_eq(res.original_size, len(NOOP))
    check_eq(res.changes, 0)
    check_eq(res.identity.direction_flag, rm.REWRITE_DIRECTION_HORIZONTAL)
    check_eq(res.identity.rewrite_rule_version, rm.REWRITE_RULE_VERSION)
    check_eq(res.identity.rewritten_flag, 0)
    check_eq(res.identity.source_sha256, hashlib.sha256(NOOP).digest())
    check_eq(len(res.spans), 1)
    check_eq(res.spans[0], rm.Span(0, len(NOOP), 0, len(NOOP),
                                   rm.SPAN_COPY, rm.REWRITE_RULE_NONE))
    check_map_consistent(res)

    for path, expected in [
        ("ma00_000.nss", True), ("nss/ma00_000.NSS", True),
        ("nss\\mb12_009.nSs", True), ("m.nss", True),
        ("function.nss", False), ("cm00.nss", False),
        ("ma00.nss.bak", False), (None, False),
    ]:
        check_eq(rm.is_story_script(path), expected, f"story {path!r}")

    for path in ("nss/ma00_000.NSS", "nss\\mb12_009.nSs"):
        res = rm.rewrite(BASIC, path)
        check_eq(res.converted, b"TypeBeginHIFO(1); SetTextAH(\"abc\"); "
                              b"FwH(1); TypeBeginHI(0);")
        check_eq(res.changes, 3)

    res = rm.rewrite(BASIC, "function.nss")
    check_eq(res.converted, BASIC)
    check_eq(res.changes, 0)
    check_eq(res.identity.rewritten_flag, 0)
    check_map_consistent(res)

    res = rm.rewrite(BASIC, "ma00_noop.nss",
                     direction_flag=rm.REWRITE_DIRECTION_VERTICAL)
    check_eq(res.converted, BASIC)
    check_eq(res.changes, 0)
    check_eq(res.identity.direction_flag, rm.REWRITE_DIRECTION_VERTICAL)
    check_eq(res.identity.rewritten_flag, 0)
    check_map_consistent(res)

    gbk_noop = bytes([0xB2, 0xE2, 0xCA, 0xD4, 0x20, 0xC4, 0xE3, 0x20,
                      0x82, 0xA0])
    res = rm.rewrite(gbk_noop, "ma00_gbk_noop.nss")
    check_eq(res.converted, gbk_noop)
    check_eq(res.changes, 0)
    check_map_consistent(res)

    res = rm.rewrite(b"", "ma00_empty.nss")
    check_eq(res.byte_count, 0)
    check_eq(res.original_size, 0)
    check_eq(res.changes, 0)
    check_eq(res.spans, ())
    check_eq(res.orig_to_conv(0), 0)
    check_eq(res.conv_to_orig(0), 0)
    check_eq(res.identity.source_sha256, hashlib.sha256(b"").digest())
    check_map_consistent(res)


def test_normal_rewrite():
    global CASE, CASES
    CASE = "normal_rewrite"
    CASES += 1

    res = rm.rewrite(BASIC, "ma00_basic.nss")
    expected = (b"TypeBeginHIFO(1); SetTextAH(\"abc\"); FwH(1); "
                b"TypeBeginHI(0);")
    check_eq(res.converted, expected)
    check_eq(res.changes, 3)
    check_eq(res.identity.rewritten_flag, 1)
    pos = BASIC.index(b"SetTextA(")
    span = res.span_at_orig(pos)
    check(span is not None, "SetTextA span")
    if span is not None:
        check_eq(span.kind, rm.SPAN_TOKEN)
        check_eq(span.rule_id, 29)
        check_eq(span.orig_offset, pos)
    check_map_consistent(res)

    res = rm.rewrite(COLORS, "ma00_colors.nss")
    check_eq(res.converted, b"SetTextEXH();SetTextEXH();SetTextAH(1);")
    check_eq(res.changes, 2)
    first = res.span_at_orig(0)
    second = res.span_at_orig(len(b'SetTextEXCColor("RED");'))
    check(first is not None and first.kind == rm.SPAN_STATEMENT and
          first.rule_id == rm.REWRITE_RULE_STATEMENT_RED and
          first.orig_len == 23 and first.conv_len == 13,
          "red statement span")
    check(second is not None and second.kind == rm.SPAN_STATEMENT and
          second.rule_id == rm.REWRITE_RULE_STATEMENT_DARK and
          second.orig_len == 27 and second.conv_len == 13,
          "dark statement span")
    check_map_consistent(res)

    res = rm.rewrite(BOUNDARY, "ma00_boundary.nss")
    check_eq(res.converted,
             b"xSetTextA(1) TypeBeginX(1) Fw(1) NwH(1) SetFwC")
    check_eq(res.changes, 1)
    check_map_consistent(res)

    res = rm.rewrite(ALL_RULES, "ma00_allrules.nss")
    check_eq(res.changes, 46)
    check_eq(res.identity.rewritten_flag, 1)
    check_map_consistent(res)


def test_inserted_mapping():
    global CASE, CASES
    CASE = "inserted_length_mapping"
    CASES += 1
    res = rm.rewrite(GROWTH, "ma00_growth.nss")
    check_eq(res.original_size, 28)
    check_eq(res.byte_count, 30)
    check_eq(res.changes, 2)
    check_eq(len(res.spans), 4)
    s0 = res.span_at_orig(0)
    s1 = res.span_at_orig(14)
    check(s0 is not None and s0.kind == rm.SPAN_TOKEN and
          (s0.orig_offset, s0.orig_len, s0.conv_offset, s0.conv_len) ==
          (0, 8, 0, 9), "growth span 0")
    check(s1 is not None and s1.kind == rm.SPAN_TOKEN and
          (s1.orig_offset, s1.orig_len, s1.conv_offset, s1.conv_len) ==
          (14, 8, 15, 9), "growth span 1")
    check_eq(res.converted[8], ord("H"))
    check_eq(res.converted[23], ord("H"))
    check_eq(res.conv_to_orig(8), 0)
    check_eq(res.conv_to_orig(23), 14)
    check_eq(res.orig_to_conv(8), 9)
    check_eq(res.conv_to_orig(9), 8)
    check_eq(res.orig_to_conv(22), 24)
    check_eq(res.conv_to_orig(24), 22)
    check_map_consistent(res)

    shrink_src = b'SetTextEXCColor("RED");SetTextA(1);'
    res = rm.rewrite(shrink_src, "ma00_shrink.nss")
    check_eq(res.converted, b"SetTextEXH();SetTextAH(1);")
    check_eq(res.changes, 2)
    red_len = len(b'SetTextEXCColor("RED");')
    span = res.span_at_orig(0)
    check(span is not None and span.kind == rm.SPAN_STATEMENT and
          span.orig_len == red_len and span.conv_len == 13, "shrink span")
    check_eq(res.conv_to_orig(12), 0)
    check_eq(res.orig_to_conv(red_len), 13)
    check_eq(res.conv_to_orig(13), red_len)
    check_map_consistent(res)


def test_multibyte_boundaries():
    global CASE, CASES
    CASE = "multibyte_boundaries"
    CASES += 1
    res = rm.rewrite(MULTIBYTE, "ma00_mb.nss")
    check_eq(res.changes, 5)
    for needle in (
        b"\xb2\xe2\xca\xd4", b"\xc4\xe3", b"\x82\xa0", b"\xe0\x40",
        b"\x81SetTextA(4);",
        b"\x81(SetTextAH(5);",
    ):
        check(needle in res.converted, f"preserved {needle!r}")
    check(b"SetTextAH(4" not in res.converted, "swallowed token not rewritten")
    check_eq(res.converted[-1], 0x81)
    span = res.span_at_orig(0)
    check(span is not None and span.kind == rm.SPAN_COPY, "pair copy span")
    check_map_consistent(res)

    edge_threshold = b"\x81(FwC(1);"
    res = rm.rewrite(edge_threshold, "ma00_edge1.nss")
    check_eq(res.converted, b"\x81(FwH(1);")
    check_eq(res.changes, 1)
    check_map_consistent(res)

    edge_swallow = b"\x81SetTextA(1)"
    res = rm.rewrite(edge_swallow, "ma00_edge2.nss")
    check_eq(res.converted, edge_swallow)
    check_eq(res.changes, 0)
    check_map_consistent(res)

    edge_pair_rewrite = b"\x82\xa0FwC(1)"
    res = rm.rewrite(edge_pair_rewrite, "ma00_edge3.nss")
    check_eq(res.converted, b"\x82\xa0FwH(1)")
    check_eq(res.changes, 1)
    span = res.span_at_orig(0)
    check(span is not None and span.kind == rm.SPAN_COPY and
          span.orig_len == 2, "pair rewrite copy span")
    check_map_consistent(res)

    res = rm.rewrite(b"\x81", "ma00_edge4.nss")
    check_eq(res.converted, b"\x81")
    check_eq(res.changes, 0)
    check_map_consistent(res)


def test_identity_cache_invalidation():
    global CASE, CASES
    CASE = "identity_cache_invalidation"
    CASES += 1
    src_a = b'SetTextA("hi"); FwC(1);'
    src_b = b'SetTextA("bye"); NwL(2);'
    path = "ma00_cache.nss"
    rebuilds = 0
    cached = rm.rewrite(src_a, path)
    rebuilds += 1
    check_eq(cached.identity.direction_flag, rm.REWRITE_DIRECTION_HORIZONTAL)
    check_eq(cached.identity.rewrite_rule_version, rm.REWRITE_RULE_VERSION)
    check_eq(cached.identity.rewritten_flag, 1)
    check_eq(cached.identity.source_sha256, hashlib.sha256(src_a).digest())
    hash_a = hashlib.sha256(src_a).digest()

    check_eq(rm.validate(cached.identity, src_a,
                         rm.REWRITE_DIRECTION_HORIZONTAL), rm.REWRITE_OK)
    check_eq(rebuilds, 1)
    check_eq(rm.validate(cached.identity, src_a,
                         rm.REWRITE_DIRECTION_VERTICAL),
             rm.REWRITE_ERR_DIRECTION_MISMATCH)
    check_eq(rm.validate(cached.identity, src_a,
                         rm.REWRITE_DIRECTION_HORIZONTAL, 2),
             rm.REWRITE_ERR_RULE_VERSION)
    check_eq(rm.validate(cached.identity, src_b,
                         rm.REWRITE_DIRECTION_HORIZONTAL),
             rm.REWRITE_ERR_SOURCE_MISMATCH)
    check_eq(rm.validate(cached.identity, src_a, 2),
             rm.REWRITE_ERR_DIRECTION_INVALID)
    check_eq(rm.validate(None, src_a, rm.REWRITE_DIRECTION_HORIZONTAL),
             rm.REWRITE_ERR_ARGUMENT)

    if rm.validate(cached.identity, src_a,
                   rm.REWRITE_DIRECTION_VERTICAL) != rm.REWRITE_OK:
        rebuilds += 1
    cached = rm.rewrite(src_a, path,
                        direction_flag=rm.REWRITE_DIRECTION_VERTICAL)
    check_eq(rebuilds, 2)
    check_eq(cached.converted, src_a)
    check_eq(cached.identity.direction_flag, rm.REWRITE_DIRECTION_VERTICAL)
    check_eq(cached.identity.rewritten_flag, 0)
    check_eq(cached.changes, 0)
    check_map_consistent(cached)
    check_eq(rm.validate(cached.identity, src_a,
                         rm.REWRITE_DIRECTION_VERTICAL), rm.REWRITE_OK)
    check_eq(rm.validate(cached.identity, src_a,
                         rm.REWRITE_DIRECTION_HORIZONTAL),
             rm.REWRITE_ERR_DIRECTION_MISMATCH)

    if rm.validate(cached.identity, src_a,
                   rm.REWRITE_DIRECTION_HORIZONTAL) != rm.REWRITE_OK:
        rebuilds += 1
    cached = rm.rewrite(src_a, path,
                        direction_flag=rm.REWRITE_DIRECTION_HORIZONTAL)
    check_eq(rebuilds, 3)
    check_eq(cached.identity.rewritten_flag, 1)
    check_eq(rm.validate(cached.identity, src_a,
                         rm.REWRITE_DIRECTION_HORIZONTAL), rm.REWRITE_OK)

    check_eq(rm.validate(cached.identity, src_b,
                         rm.REWRITE_DIRECTION_HORIZONTAL),
             rm.REWRITE_ERR_SOURCE_MISMATCH)
    if rm.validate(cached.identity, src_b,
                   rm.REWRITE_DIRECTION_HORIZONTAL) != rm.REWRITE_OK:
        rebuilds += 1
    cached = rm.rewrite(src_b, path)
    check_eq(rebuilds, 4)
    check_eq(cached.identity.source_sha256, hashlib.sha256(src_b).digest())
    check(b'SetTextAH("bye")' in cached.converted)
    check_eq(rm.validate(cached.identity, src_b,
                         rm.REWRITE_DIRECTION_HORIZONTAL), rm.REWRITE_OK)
    check_eq(rm.validate(cached.identity, src_a,
                         rm.REWRITE_DIRECTION_HORIZONTAL),
             rm.REWRITE_ERR_SOURCE_MISMATCH)
    check_map_consistent(cached)

    expect_failure(rm.REWRITE_ERR_SOURCE_MISMATCH, rm.rewrite, src_b, path,
                   expected_source_sha256=hash_a)
    guarded = rm.rewrite(src_b, path,
                         expected_source_sha256=cached.identity.source_sha256)
    check_eq(guarded.converted, cached.converted)
    check_map_consistent(guarded)

    expect_failure(rm.REWRITE_ERR_RULE_VERSION, rm.rewrite, src_b, path,
                   rewrite_rule_version=2)
    old = replace(cached.identity, rewrite_rule_version=2)
    check_eq(rm.validate(old, src_b, rm.REWRITE_DIRECTION_HORIZONTAL),
             rm.REWRITE_ERR_RULE_MISMATCH)
    if rm.validate(old, src_b, rm.REWRITE_DIRECTION_HORIZONTAL) != rm.REWRITE_OK:
        rebuilds += 1
    cached = rm.rewrite(src_b, path)
    check_eq(rebuilds, 5)
    check_eq(cached.identity.rewrite_rule_version, rm.REWRITE_RULE_VERSION)
    check_eq(rm.validate(cached.identity, src_b,
                         rm.REWRITE_DIRECTION_HORIZONTAL), rm.REWRITE_OK)
    check_map_consistent(cached)


def test_repeated_rewrite_rejected():
    global CASE, CASES
    CASE = "repeated_rewrite_rejected"
    CASES += 1
    first = rm.rewrite(GROWTH, "ma00_repeat.nss")
    check_eq(first.identity.rewritten_flag, 1)
    expect_failure(rm.REWRITE_ERR_ALREADY_REWRITTEN, rm.rewrite,
                   first.converted, "ma00_repeat.nss",
                   input_rewritten_flag=first.identity.rewritten_flag)
    expect_failure(rm.REWRITE_ERR_ALREADY_REWRITTEN, rm.rewrite,
                   GROWTH, "ma00_repeat.nss", input_rewritten_flag=1)
    expect_failure(rm.REWRITE_ERR_ARGUMENT, rm.rewrite,
                   GROWTH, "ma00_repeat.nss", input_rewritten_flag=2)

    passed = rm.rewrite(NOOP, "ma00_repeat.nss")
    check_eq(passed.identity.rewritten_flag, 0)
    again = rm.rewrite(passed.converted, "ma00_repeat.nss",
                       input_rewritten_flag=passed.identity.rewritten_flag)
    check_eq(again.converted, passed.converted)
    check_eq(again.changes, 0)
    check_eq(again.identity.rewritten_flag, 0)

    already_h = b"SetTextAH(1); TypeBeginHI(2); FwH(3);"
    res = rm.rewrite(already_h, "ma00_hsource.nss")
    check_eq(res.changes, 0)
    check_eq(res.identity.rewritten_flag, 0)
    check_eq(res.converted, already_h)

    expect_failure(rm.REWRITE_ERR_DIRECTION_INVALID, rm.rewrite, NOOP,
                   "ma00.nss", direction_flag=2)
    expect_failure(rm.REWRITE_ERR_ARGUMENT, rm.rewrite, object(),
                   "ma00.nss")
    expect_failure(rm.REWRITE_ERR_RULE_VERSION, rm.rewrite, NOOP,
                   "ma00.nss", rewrite_rule_version=2)
    check_eq(rm.status_name(rm.REWRITE_ERR_ALREADY_REWRITTEN),
             "ALREADY_REWRITTEN")


def compare_c_vectors(c_test: Path):
    global CASE, CASES
    CASE = "c_vector_parity"
    CASES += 1
    proc = subprocess.run([str(c_test)], capture_output=True, text=True,
                          encoding="utf-8")
    check_eq(proc.returncode, 0, "C self-test return code")
    check("REWRITE_MAP_SELFTEST PASS" in proc.stdout,
          "C self-test PASS marker")
    seen = {}
    for line in proc.stdout.splitlines():
        if not line.startswith("VECTOR "):
            continue
        parts = line.split()
        values = dict(part.split("=", 1) for part in parts[2:])
        seen[parts[1]] = values
    for name, data, path in VECTORS:
        res = rm.rewrite(data, path)
        digest = hashlib.sha256(res.converted).hexdigest()
        check(name in seen, f"C vector {name} present")
        if name not in seen:
            continue
        got = seen[name]
        check_eq(got.get("len"), str(res.byte_count), f"{name}.len")
        check_eq(got.get("changes"), str(res.changes), f"{name}.changes")
        check_eq(got.get("spans"), str(len(res.spans)), f"{name}.spans")
        check_eq(got.get("sha"), digest, f"{name}.sha")
    return len(seen)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--c-test", type=Path,
                        help="optional compiled rewrite_map_test.exe for parity")
    args = parser.parse_args()

    test_sha256()
    test_no_conversion()
    test_normal_rewrite()
    test_inserted_mapping()
    test_multibyte_boundaries()
    test_identity_cache_invalidation()
    test_repeated_rewrite_rejected()
    vector_count = 0
    if args.c_test is not None:
        vector_count = compare_c_vectors(args.c_test.resolve(strict=True))

    if FAILURES == 0:
        print(f"REWRITE_MAP_PY_SELFTEST PASS cases={CASES} "
              f"assertions={ASSERTIONS} vectors={vector_count}")
        return 0
    print(f"REWRITE_MAP_PY_SELFTEST FAIL cases={CASES} "
          f"assertions={ASSERTIONS} failures={FAILURES}", file=sys.stderr)
    return 1


if __name__ == "__main__":
    raise SystemExit(main())
