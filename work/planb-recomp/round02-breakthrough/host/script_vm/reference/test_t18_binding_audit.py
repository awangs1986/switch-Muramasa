"""Selftests for Ticket 18 trace/binding audit (t18_binding_audit.py).

Runs positive and negative cases for:
* dual byte offsets (source / converted), logical object id/generation,
  caller sites and content identity against a t18-ref-capture-v1 trace;
* the seven hardcoded / false-positive hunters (fixed length gate, preset
  visible=1, three-glyph guess, fixed thread id, pack-header source_id copy,
  fabricated source position, same-content wrong object);
* T39_REAL_REPORT text and extended JSON snapshot formats;
* read-only desensitized audit of the real story trace (when present);
* CLI exit codes and redaction of raw text/paths/pixels.
"""
from __future__ import annotations

import copy
import json
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import t18_binding_audit as audit  # noqa: E402


SECRET_TEXT = "秘密原文_绝对不可入库_T18_AUDIT"
SECRET_PATH = "private/secret_dir/ref_trace_secret.nss"
SECRET_PIXELS = "RAW_PIXELS_SECRET_T18_AUDIT"

_ASSERTIONS = 0
_CASES = 0


def check(condition: bool, message: object) -> None:
    global _ASSERTIONS
    _ASSERTIONS += 1
    if not condition:
        raise AssertionError(message)


def sample_records() -> list[dict]:
    return [
        {
            "type": "header",
            "schema": "t18-ref-capture-v1",
            "complete": True,
            "seq": 0,
            "raw_text": SECRET_TEXT,
            "path": SECRET_PATH,
        },
        {
            "type": "nss_load",
            "seq": 1,
            "nss_id": 1,
            "story": 1,
            "raw_size": 162088,
            "rew_size": 162096,
            "path": SECRET_PATH,
            "raw_sha256": "secret-raw-sha",
        },
        {
            "type": "cfg_473280_enter",
            "seq": 2,
            "tid": 3,
            "call": 1,
            "caller": "0x004729AC",
            "obj_id": 1,
            "generation": 1,
            "nss_id": 1,
            "nss_off": 0,
            "input_len": 162096,
            "input_sha256": "same-content-fingerprint-twin",
            "origin": {"source_offset": 0, "converted_offset": 8},
            "raw_text": SECRET_TEXT,
        },
        {
            "type": "cfg_473280_leave",
            "seq": 3,
            "tid": 3,
            "caller": "0x004729AC",
            "obj_id": 1,
            "generation": 1,
            "nss_id": 1,
            "input_len": 162096,
            "changed": 1,
            "slist_delta": 12,
        },
        {
            "type": "cfg_473280_enter",
            "seq": 4,
            "tid": 4,
            "call": 2,
            "caller": "0x0047051a",
            "obj_id": 2,
            "generation": 2,
            "nss_id": 1,
            "nss_off": 0,
            "input_len": 162096,
            "input_sha256": "same-content-fingerprint-twin",
            "origin": {"source_offset": 128, "converted_offset": 136},
            "raw_text": SECRET_TEXT,
        },
        {
            "type": "cfg_473280_leave",
            "seq": 5,
            "tid": 4,
            "caller": "0x0047051a",
            "obj_id": 2,
            "generation": 2,
            "nss_id": 1,
            "input_len": 162096,
            "changed": 1,
            "slist_delta": 14,
        },
        {
            "type": "cfg_473280_enter",
            "seq": 6,
            "tid": 3,
            "call": 3,
            "caller": "0x004702f6",
            "obj_id": 5,
            "generation": 1,
            "nss_id": 1,
            "nss_off": 0,
            "input_len": 41737,
            "input_sha256": "other-content-fingerprint",
            "origin": {"source_offset": 4, "converted_offset": 12},
        },
        {
            "type": "cfg_473280_leave",
            "seq": 7,
            "tid": 3,
            "caller": "0x004702f6",
            "obj_id": 5,
            "generation": 1,
            "nss_id": 1,
            "input_len": 41737,
            "changed": 1,
        },
        {
            "type": "eval_438820_enter",
            "seq": 8,
            "tid": 3,
            "eval": 1,
            "story": 1,
            "nss_id": 1,
            "off0": 0,
            "off1": 8,
            "len": 10,
            "raw_text": SECRET_TEXT,
        },
        {
            "type": "eval_438820_enter",
            "seq": 9,
            "tid": 4,
            "eval": 2,
            "story": 1,
            "nss_id": 1,
            "off0": 0,
            "off1": 8,
            "len": 10,
        },
        {
            "type": "wait_edge",
            "seq": 10,
            "tid": 4,
            "story": 1,
            "waiting": True,
        },
        {
            "type": "input_edge",
            "seq": 11,
            "tid": 2,
            "down": 1,
            "legal": True,
            "advance": True,
        },
        {
            "type": "summary",
            "seq": 12,
            "dropped": 0,
            "nss_loads": 1,
            "cfg_calls": 3,
            "story_evals": 2,
            "input_edges": 2,
            "glyphs": 100,
            "raw_text": SECRET_TEXT,
        },
    ]


def render(records: list[dict]) -> str:
    return "\n".join(json.dumps(record, ensure_ascii=False) for record in records) + "\n"


def sample_trace_text() -> str:
    return render(sample_records())


def positive_snapshot() -> dict:
    return {
        "schema": "t18-binding-snapshot-v1",
        "complete": True,
        "bindings": [
            {
                "call": 1,
                "caller_site": "0x004729AC",
                "logical_obj_id": 1,
                "generation": 1,
                "source_offset": 0,
                "converted_offset": 8,
                "input_bytes": 162096,
                "input_digest": "same-content-fingerprint-twin",
                "source_id": "same-content-fingerprint-twin",
            },
            {
                "call": 2,
                "caller_site": "0x0047051a",
                "logical_obj_id": 2,
                "generation": 2,
                "source_offset": 128,
                "converted_offset": 136,
                "input_bytes": 162096,
                "input_digest": "same-content-fingerprint-twin",
                "source_id": "same-content-fingerprint-twin",
            },
            {
                "call": 3,
                "caller_site": "0x004702f6",
                "logical_obj_id": 5,
                "generation": 1,
                "source_offset": 4,
                "converted_offset": 12,
                "input_bytes": 41737,
                "input_digest": "other-content-fingerprint",
                "source_id": "other-content-fingerprint",
            },
        ],
    }


def snapshot_with(mutator) -> dict:
    doc = copy.deepcopy(positive_snapshot())
    mutator(doc)
    return doc


def audit_snapshot(doc, trace_text: str | None = None) -> dict:
    return audit.audit_jsonl_text(trace_text or sample_trace_text(), doc)


def assert_no_secret(text: str) -> None:
    check(SECRET_TEXT not in text, "raw text leaked into audit output")
    check(SECRET_PATH not in text, "raw path leaked into audit output")
    check(SECRET_PIXELS not in text, "raw pixels leaked into audit output")


# ---------------------------------------------------------------------------
# 1. Positive case: dual offsets, object/generation, callers, content
# ---------------------------------------------------------------------------

def test_positive_extended_snapshot() -> None:
    global _CASES
    _CASES += 1
    report = audit_snapshot(positive_snapshot())
    check(report["schema"] == audit.AUDIT_SCHEMA, report["schema"])
    check(report["status"] == "VERIFIED", report)
    check(report["ok"] is True, report)
    check(report["reason"] == "binding_audit_verified", report["reason"])
    check(report["failure_codes"] == [], report["failure_codes"])
    check(report["hardcode_hunter"]["status"] == "CLEAN", report["hardcode_hunter"])
    check(report["hardcode_hunter"]["failure_codes"] == [], report["hardcode_hunter"])

    trace = report["trace"]
    check(trace["status"] == "VERIFIED", trace)
    check(trace["cfg"]["call_count"] == 3, trace["cfg"])
    check(trace["cfg"]["logical_obj_ids"] == ["obj:1", "obj:2", "obj:5"], trace["cfg"])
    check(trace["cfg"]["caller_sites"] == ["0x004702f6", "0x0047051a", "0x004729ac"], trace["cfg"])
    check(trace["cfg"]["distinct_caller_count"] == 3, trace["cfg"])
    check(trace["cfg"]["same_content_same_object_count"] == 0, trace["cfg"])
    diff_groups = trace["cfg"]["same_content_different_object"]
    check(len(diff_groups) == 1, diff_groups)
    check(diff_groups[0]["binding_relation"] == "same_content_different_object", diff_groups[0])
    check(diff_groups[0]["logical_obj_ids"] == ["obj:1", "obj:2"], diff_groups[0])
    check(diff_groups[0]["input_bytes"] == 162096, diff_groups[0])
    check(diff_groups[0]["caller_sites"] == ["0x0047051a", "0x004729ac"], diff_groups[0])
    check(trace["eval_438820"]["story_tids"] == [3, 4], trace["eval_438820"])
    check(trace["nss_load"]["rewrite_changed_count"] == 1, trace["nss_load"])

    checks = {item["name"]: item for item in report["checks"]}
    for name in (
        "trace_integrity",
        "report_format",
        "hardcode_hunter",
        "trace_coverage",
        "caller_site",
        "object_identity",
        "generation",
        "source_offset",
        "converted_offset",
        "content_identity",
    ):
        check(name in checks and checks[name]["status"] == "PASS", (name, checks.get(name)))
    check(checks["source_offset"]["checked"] == 3 and checks["source_offset"]["ok"] == 3, checks["source_offset"])
    check(checks["converted_offset"]["checked"] == 3 and checks["converted_offset"]["ok"] == 3, checks["converted_offset"])
    check(checks["object_identity"]["checked"] == 3 and checks["object_identity"]["ok"] == 3, checks["object_identity"])
    check(checks["generation"]["checked"] == 3 and checks["generation"]["ok"] == 3, checks["generation"])
    check(checks["caller_site"]["checked"] == 3 and checks["caller_site"]["ok"] == 3, checks["caller_site"])
    check(checks["content_identity"]["checked"] == 3 and checks["content_identity"]["ok"] == 3, checks["content_identity"])
    check(report["candidate"]["binding_count"] == 3, report["candidate"])
    rendered = json.dumps(report, ensure_ascii=False, sort_keys=True)
    assert_no_secret(rendered)
    check(report["redaction"]["raw_text_included"] is False, report["redaction"])

    # Matching without explicit call references also works (identity based).
    no_calls = copy.deepcopy(positive_snapshot())
    for binding in no_calls["bindings"]:
        binding.pop("call")
    report_no_calls = audit_snapshot(no_calls)
    check(report_no_calls["status"] == "VERIFIED", report_no_calls["failure_codes"])
    check(report_no_calls["candidate"]["binding_count"] == 3, report_no_calls["candidate"])


# ---------------------------------------------------------------------------
# 2. Consistency negatives: offsets / object / generation / caller / coverage
# ---------------------------------------------------------------------------

def test_consistency_negatives() -> None:
    global _CASES
    _CASES += 1

    def expect_code(mutator, code: str, status: str = "FAIL") -> dict:
        report = audit_snapshot(snapshot_with(mutator))
        check(report["status"] == status, (code, report["status"], report["failure_codes"]))
        check(code in report["failure_codes"], (code, report["failure_codes"]))
        return report

    expect_code(lambda d: d["bindings"][0].__setitem__("caller_site", "0xdeadbeef"), audit.CALLER_SITE_MISMATCH)
    expect_code(lambda d: d["bindings"][0].__setitem__("logical_obj_id", 99), audit.OBJECT_ID_MISMATCH)
    expect_code(lambda d: d["bindings"][0].__setitem__("generation", 9), audit.GENERATION_MISMATCH)
    expect_code(lambda d: d["bindings"][0].__setitem__("input_bytes", 162088), audit.LENGTH_MISMATCH)
    expect_code(lambda d: d["bindings"][0].__setitem__("input_digest", "wrong-digest"), audit.CONTENT_DIGEST_MISMATCH)
    expect_code(lambda d: d["bindings"][0].__setitem__("source_id", "wrong-source"), audit.SOURCE_ID_MISMATCH)

    # Source offset drift: 128 exists in the trace (call 2), so it is a mismatch, not fabrication.
    report = expect_code(
        lambda d: d["bindings"][0].__setitem__("source_offset", 128),
        audit.SOURCE_OFFSET_MISMATCH,
    )
    check(audit.FABRICATED_SOURCE_POSITION not in report["failure_codes"], report["failure_codes"])

    # Converted offset drift (source stays correct).
    report = expect_code(
        lambda d: d["bindings"][0].__setitem__("converted_offset", 136),
        audit.CONVERTED_OFFSET_MISMATCH,
    )
    check(audit.FABRICATED_SOURCE_POSITION not in report["failure_codes"], report["failure_codes"])

    # Fabricated source position absent from trace.
    report = expect_code(
        lambda d: d["bindings"][0].update({"source_offset": 9999, "converted_offset": 10007}),
        audit.FABRICATED_SOURCE_POSITION,
    )
    check(report["hardcode_hunter"]["status"] == "FAIL", report["hardcode_hunter"])
    violation = next(v for v in report["hardcode_hunter"]["violations"] if v["code"] == audit.FABRICATED_SOURCE_POSITION)
    check(violation["match_count"] >= 1 and violation["evidence"], violation)

    # Out-of-bounds offset is fabricated.
    expect_code(lambda d: d["bindings"][0].__setitem__("source_offset", -1), audit.FABRICATED_SOURCE_POSITION)
    expect_code(lambda d: d["bindings"][0].__setitem__("converted_offset", 9999999), audit.FABRICATED_SOURCE_POSITION)

    # Duplicate binding to the same trace call.
    def make_duplicate(doc: dict) -> None:
        doc["bindings"].append(copy.deepcopy(doc["bindings"][0]))

    expect_code(make_duplicate, audit.DUPLICATE_BINDING)

    # Fabricated binding with nonexistent call reference.
    def add_unknown_call(doc: dict) -> None:
        doc["bindings"].append(
            {
                "call": 99,
                "caller_site": "0x004729ac",
                "logical_obj_id": 9,
                "generation": 1,
                "source_offset": 0,
                "converted_offset": 8,
                "input_bytes": 162096,
                "input_digest": "same-content-fingerprint-twin",
            }
        )

    expect_code(add_unknown_call, audit.FABRICATED_BINDING)

    # Complete snapshot missing a trace binding.
    def drop_third(doc: dict) -> None:
        doc["bindings"] = doc["bindings"][:2]

    report = expect_code(drop_third, audit.TRACE_BINDING_NOT_COVERED)
    check(report["checks"][-1]["name"] == "content_identity" or any(c["name"] == "trace_coverage" for c in report["checks"]), report["checks"])

    # Missing object id / generation / zero bindings are UNVERIFIED (fail closed).
    report = audit_snapshot(snapshot_with(lambda d: d["bindings"][0].pop("logical_obj_id")))
    check(report["status"] == "UNVERIFIED", report["status"])
    check(audit.OBJECT_ID_MISSING in report["failure_codes"], report["failure_codes"])

    report = audit_snapshot(snapshot_with(lambda d: d["bindings"][0].pop("generation")))
    check(report["status"] == "UNVERIFIED", report["status"])
    check(audit.GENERATION_MISSING in report["failure_codes"], report["failure_codes"])

    report = audit_snapshot({"schema": "t18-binding-snapshot-v1", "complete": True, "bindings": []})
    check(report["status"] == "UNVERIFIED", report["status"])
    check(audit.ZERO_BINDINGS in report["failure_codes"], report["failure_codes"])

    # Trace without generation: candidate generation cannot be verified.
    records_no_gen = sample_records()
    for record in records_no_gen:
        if "generation" in record:
            record.pop("generation")
    report = audit.audit_jsonl_text(render(records_no_gen), snapshot_with(lambda d: None))
    check(report["status"] == "UNVERIFIED", report["status"])
    check(audit.GENERATION_UNVERIFIED in report["failure_codes"], report["failure_codes"])


# ---------------------------------------------------------------------------
# 3. Hardcoding / false-positive hunters (all seven classes)
# ---------------------------------------------------------------------------

def test_hardcode_hunters() -> None:
    global _CASES
    _CASES += 1

    def expect_hunter(doc, code: str, trace_text: str | None = None) -> dict:
        report = audit_snapshot(doc, trace_text)
        check(report["status"] == "FAIL", (code, report["status"], report["failure_codes"]))
        check(code in report["failure_codes"], (code, report["failure_codes"]))
        check(code in report["hardcode_hunter"]["failure_codes"], (code, report["hardcode_hunter"]))
        check(report["hardcode_hunter"]["status"] == "FAIL", report["hardcode_hunter"])
        violation = next(v for v in report["hardcode_hunter"]["violations"] if v["code"] == code)
        check(violation["match_count"] >= 1, violation)
        check(bool(violation["evidence"]), violation)
        check(any(item.get("path") for item in violation["evidence"]), violation)
        assert_no_secret(json.dumps(report, ensure_ascii=False, sort_keys=True))
        return report

    # 1) Fixed length gate (field, arbitrary fixed number, source literal).
    expect_hunter(snapshot_with(lambda d: d.update({"length_gate": 162096})), audit.FIXED_LENGTH_GATE)
    report = expect_hunter(snapshot_with(lambda d: d.update({"fixed_length": 4096})), audit.FIXED_LENGTH_GATE)
    check(report["candidate"]["counters"]["fixed_length"] == 4096, report["candidate"]["counters"])
    expect_hunter(
        snapshot_with(lambda d: d.update({"implementation": "if (len != 162096u) return;"})),
        audit.FIXED_LENGTH_GATE,
    )
    # Negative control: input_bytes=162096 alone is data, not a length gate.
    positive = audit_snapshot(positive_snapshot())
    check(audit.FIXED_LENGTH_GATE not in positive["failure_codes"], positive["failure_codes"])

    # 2) Preset visible=1.
    expect_hunter(
        snapshot_with(lambda d: d["bindings"][0].__setitem__("visible", 1)),
        audit.PRESET_VISIBLE_ONE,
    )
    expect_hunter(snapshot_with(lambda d: d.update({"preset_visible": 1})), audit.PRESET_VISIBLE_ONE)
    expect_hunter(
        snapshot_with(lambda d: d.update({"implementation": "b->inst.slots[0] = 1u; /* visible=1 */"})),
        audit.PRESET_VISIBLE_ONE,
    )
    # Observed visibility from trace is allowed.
    observed = audit_snapshot(snapshot_with(lambda d: d["bindings"][0].update({"visible": 1, "visible_source": "trace"})))
    check(observed["status"] == "VERIFIED", observed["failure_codes"])

    # 3) Three-glyph guessing sentence.
    expect_hunter(snapshot_with(lambda d: d.update({"text10": 1, "text20": 0})), audit.THREE_GLYPH_GUESS)
    expect_hunter(snapshot_with(lambda d: d.update({"glyph_guess": "three-glyph"})), audit.THREE_GLYPH_GUESS)
    expect_hunter(snapshot_with(lambda d: d.update({"glyph_window": 3})), audit.THREE_GLYPH_GUESS)
    expect_hunter(
        snapshot_with(lambda d: d.update({"implementation": "static uint32_t prev1, prev2; text10_seen=1;"})),
        audit.THREE_GLYPH_GUESS,
    )

    # 4) Fixed thread id assumption.
    expect_hunter(snapshot_with(lambda d: d.update({"fixed_thread_id": 3})), audit.FIXED_THREAD_ID)
    expect_hunter(
        snapshot_with(lambda d: d["bindings"][1].__setitem__("tid", 3)),  # trace call 2 is tid=4
        audit.FIXED_THREAD_ID,
    )
    expect_hunter(snapshot_with(lambda d: d.update({"thread_id": 3})), audit.FIXED_THREAD_ID)
    expect_hunter(
        snapshot_with(lambda d: d.update({"implementation": "if (b04_thread_id != 3) return;"})),
        audit.FIXED_THREAD_ID,
    )
    # Correct per-binding observed tid is allowed.
    observed_tid = audit_snapshot(snapshot_with(lambda d: d["bindings"][1].__setitem__("tid", 4)))
    check(observed_tid["status"] == "VERIFIED", observed_tid["failure_codes"])

    # 5) Source id copied from pack header.
    def pack_copy(doc: dict) -> None:
        doc["pack_header"] = {"source_id": "pack-header-sha-001"}
        doc["bindings"][0]["source_id"] = "pack-header-sha-001"

    expect_hunter(snapshot_with(pack_copy), audit.SOURCE_ID_FROM_PACK_HEADER)
    expect_hunter(
        snapshot_with(lambda d: d["bindings"][0].update({"source_id_source": "pack_header"})),
        audit.SOURCE_ID_FROM_PACK_HEADER,
    )

    # 6) Fabricated source position (explicit provenance and semantic random offset).
    expect_hunter(
        snapshot_with(lambda d: d["bindings"][0].update({"source_position_source": "fabricated"})),
        audit.FABRICATED_SOURCE_POSITION,
    )
    expect_hunter(
        snapshot_with(lambda d: d.update({"fabricated_source_position": True})),
        audit.FABRICATED_SOURCE_POSITION,
    )
    expect_hunter(
        snapshot_with(lambda d: d["bindings"][0].update({"source_offset": 7777, "converted_offset": 7785})),
        audit.FABRICATED_SOURCE_POSITION,
    )

    # 7) Same content wrongly bound to one object.
    def collapse_same_object(doc: dict) -> None:
        doc["bindings"][1]["logical_obj_id"] = 1

    expect_hunter(snapshot_with(collapse_same_object), audit.SAME_CONTENT_WRONG_OBJECT)

    def wrong_object_for_content(doc: dict) -> None:
        doc["bindings"][0]["logical_obj_id"] = 99

    expect_hunter(snapshot_with(wrong_object_for_content), audit.SAME_CONTENT_WRONG_OBJECT)

    def complete_single_twin(doc: dict) -> None:
        doc["bindings"] = [doc["bindings"][0]]

    expect_hunter(snapshot_with(complete_single_twin), audit.SAME_CONTENT_WRONG_OBJECT)
    expect_hunter(snapshot_with(lambda d: d.update({"same_content_wrong_object": True})), audit.SAME_CONTENT_WRONG_OBJECT)


# ---------------------------------------------------------------------------
# 4. T39_REAL_REPORT / embedded report compatibility and counters
# ---------------------------------------------------------------------------

GOOD_T39_REPORT = (
    "T39_REAL_REPORT mode=native cfg_checks=3 bound_objs=3 mount_ok=1 "
    "miss_fb=0 err_fb=0 last_err=0 native_steps=5 shadow_cmds=0 native_cmds=2 "
    "show_cmds=1 real_glyphs=4 text10=0 text20=0 wait_holds=1 legal_adv=1 vm_state=4"
)


def test_t39_real_report() -> None:
    global _CASES
    _CASES += 1

    report = audit_snapshot(GOOD_T39_REPORT)
    check(report["status"] == "VERIFIED", report["failure_codes"])
    check(report["candidate"]["format"] == "t39_real_report", report["candidate"])
    check(report["candidate"]["counters"]["mode"] == "native", report["candidate"]["counters"])
    check(report["candidate"]["counters"]["cfg_checks"] == 3, report["candidate"]["counters"])
    check("counters" in {item["name"] for item in report["checks"]}, report["checks"])

    # Log prefix before T39_REAL_REPORT is accepted.
    prefixed = "[14:44:53] " + GOOD_T39_REPORT + "\n"
    check(audit_snapshot(prefixed)["status"] == "VERIFIED", "log-prefixed report should verify")

    bad_glyph = GOOD_T39_REPORT.replace("text10=0", "text10=1")
    report = audit_snapshot(bad_glyph)
    check(report["status"] == "FAIL", report["status"])
    check(audit.THREE_GLYPH_GUESS in report["failure_codes"], report["failure_codes"])

    bad_visible = GOOD_T39_REPORT + " visible=1"
    report = audit_snapshot(bad_visible)
    check(audit.PRESET_VISIBLE_ONE in report["failure_codes"], report["failure_codes"])

    bad_cfg = GOOD_T39_REPORT.replace("cfg_checks=3", "cfg_checks=999")
    report = audit_snapshot(bad_cfg)
    check(audit.COUNTER_MISMATCH in report["failure_codes"], report["failure_codes"])

    bad_bound = GOOD_T39_REPORT.replace("bound_objs=3", "bound_objs=99")
    report = audit_snapshot(bad_bound)
    check(audit.COUNTER_MISMATCH in report["failure_codes"], report["failure_codes"])

    mixed_mode = GOOD_T39_REPORT.replace("shadow_cmds=0", "shadow_cmds=1")
    report = audit_snapshot(mixed_mode)
    check(audit.COUNTER_MISMATCH in report["failure_codes"], report["failure_codes"])

    off_nonzero = GOOD_T39_REPORT.replace("mode=native", "mode=off")
    report = audit_snapshot(off_nonzero)
    check(audit.COUNTER_MISMATCH in report["failure_codes"], report["failure_codes"])

    # Embedded T39_REAL_REPORT inside an extended snapshot is parsed and scanned.
    embedded = positive_snapshot()
    embedded["report_line"] = bad_glyph
    report = audit_snapshot(embedded)
    check(audit.THREE_GLYPH_GUESS in report["failure_codes"], report["failure_codes"])
    check(report["candidate"]["counters"].get("mode") == "native", report["candidate"]["counters"])

    # Unsupported/empty reports fail closed as UNVERIFIED.
    for report_text in ("", "{not valid json", "hello world without report"):
        report = audit_snapshot(report_text)
        check(report["status"] == "UNVERIFIED", (report_text, report["status"]))
        check(audit.UNSUPPORTED_REPORT_FORMAT in report["failure_codes"], report["failure_codes"])


# ---------------------------------------------------------------------------
# 5. Trace integrity / fallback offset evidence
# ---------------------------------------------------------------------------

def test_trace_integrity_cases() -> None:
    global _CASES
    _CASES += 1

    def expect_trace_code(records_or_text, code: str) -> dict:
        text = records_or_text if isinstance(records_or_text, str) else render(records_or_text)
        report = audit.audit_jsonl_text(text, positive_snapshot())
        check(report["status"] == "UNVERIFIED", (code, report["status"], report["failure_codes"]))
        check(code in report["failure_codes"], (code, report["failure_codes"]))
        return report

    records = sample_records()
    expect_trace_code([r for r in records if r.get("type") != "header"], audit.TRACE_MISSING_HEADER)

    wrong_schema = copy.deepcopy(records)
    wrong_schema[0]["schema"] = "t18-ref-capture-v0"
    expect_trace_code(wrong_schema, audit.TRACE_SCHEMA_MISMATCH)

    incomplete = copy.deepcopy(records)
    incomplete[0]["truncated"] = True
    expect_trace_code(incomplete, audit.TRACE_HEADER_INCOMPLETE)

    dropped = copy.deepcopy(records)
    for record in dropped:
        if record.get("type") == "summary":
            record["dropped"] = 2
    expect_trace_code(dropped, audit.TRACE_DROPPED_EVENTS)

    expect_trace_code(render(records) + "{bad json}\n", audit.TRACE_MALFORMED_JSONL)

    unknown = copy.deepcopy(records)
    unknown.append({"type": "unexpected_event_kind", "seq": 13})
    expect_trace_code(unknown, audit.TRACE_UNKNOWN_EVENT_TYPES)

    unpaired_leave = copy.deepcopy(records)
    unpaired_leave.insert(1, {"type": "cfg_473280_leave", "seq": 99, "caller": "0x004729ac", "obj_id": 77, "input_len": 5})
    expect_trace_code(unpaired_leave, audit.TRACE_UNPAIRED_CFG_EVENT)

    mismatch_leave = copy.deepcopy(records)
    mismatch_leave[3]["caller"] = "0x0047051a"  # leave does not match enter caller
    expect_trace_code(mismatch_leave, audit.TRACE_CFG_CORRELATION_MISMATCH)

    missing_identity = copy.deepcopy(records)
    missing_identity[2].pop("input_sha256")
    expect_trace_code(missing_identity, audit.TRACE_CFG_IDENTITY_INCOMPLETE)

    no_cfg = [r for r in records if not str(r.get("type", "")).startswith("cfg_473280")]
    expect_trace_code(no_cfg, audit.TRACE_ZERO_CFG_EVENTS)

    # Non-monotonic seq.
    non_mono = copy.deepcopy(records)
    non_mono[2]["seq"] = 0
    expect_trace_code(non_mono, audit.TRACE_NON_MONOTONIC_SEQ)

    # nss_off / identity-rewrite offset fallback: raw==rew allows converted==source.
    fallback_records = [
        {"type": "header", "schema": "t18-ref-capture-v1", "complete": True},
        {"type": "nss_load", "nss_id": 1, "raw_size": 100, "rew_size": 100},
        {"type": "cfg_473280_enter", "tid": 3, "call": 1, "caller": "0x0047051a", "obj_id": 7, "generation": 1, "nss_id": 1, "nss_off": 4, "input_len": 100, "input_sha256": "abc12345"},
        {"type": "cfg_473280_leave", "tid": 3, "caller": "0x0047051a", "obj_id": 7, "nss_id": 1, "input_len": 100, "changed": 0},
    ]
    fallback_candidate = {
        "bindings": [
            {
                "call": 1,
                "caller_site": "0x0047051a",
                "logical_obj_id": 7,
                "generation": 1,
                "source_offset": 4,
                "converted_offset": 4,
                "input_bytes": 100,
                "input_digest": "abc12345",
            }
        ]
    }
    report = audit.audit_jsonl_text(render(fallback_records), fallback_candidate)
    check(report["status"] == "VERIFIED", (report["failure_codes"], report["checks"]))

    # When rewrite changed size, converted offset falls back to unverified.
    changed_records = copy.deepcopy(fallback_records)
    changed_records[1]["rew_size"] = 108
    report = audit.audit_jsonl_text(render(changed_records), fallback_candidate)
    check(report["status"] == "UNVERIFIED", report["status"])
    check(audit.CONVERTED_OFFSET_UNVERIFIED in report["failure_codes"], report["failure_codes"])


# ---------------------------------------------------------------------------
# 6. Real trace read-only desensitized verification (if present)
# ---------------------------------------------------------------------------

def test_real_trace_readonly() -> None:
    global _CASES
    _CASES += 1
    real_path = Path(audit.REAL_TRACE_STORY2)
    if not real_path.exists():
        print(f"T18_BINDING_AUDIT_TEST NOTE real trace not present, skipped: {real_path}")
        return
    before = real_path.stat()
    report = audit.audit_real_trace_file()
    after = real_path.stat()
    check(before.st_size == after.st_size and before.st_mtime_ns == after.st_mtime_ns, "real trace was modified")
    check(report["status"] == "VERIFIED", report["failure_codes"])
    check(report["ok"] is True, report)
    trace = report["trace"]
    check(trace["cfg"]["call_count"] == 22, trace["cfg"]["call_count"])
    check(trace["cfg"]["distinct_object_count"] == 4, trace["cfg"]["distinct_object_count"])
    check(trace["cfg"]["logical_obj_ids"] == ["obj:5", "obj:24", "obj:32", "obj:56"], trace["cfg"]["logical_obj_ids"])
    check("0x004729ac" in trace["cfg"]["caller_sites"], trace["cfg"]["caller_sites"])
    check("0x0047051a" in trace["cfg"]["caller_sites"], trace["cfg"]["caller_sites"])
    check(trace["cfg"]["caller_counts"]["0x004729ac"] == 6, trace["cfg"]["caller_counts"])
    check(trace["cfg"]["caller_counts"]["0x0047051a"] == 13, trace["cfg"]["caller_counts"])
    check(trace["cfg"]["caller_counts"]["0x004702f6"] == 3, trace["cfg"]["caller_counts"])
    check(len(trace["cfg"]["same_content_different_object"]) == 9, trace["cfg"]["same_content_different_object"])
    twin = [
        group
        for group in trace["cfg"]["same_content_different_object"]
        if group["input_bytes"] == 162096
    ]
    check(len(twin) == 1, twin)
    check(twin[0]["logical_obj_ids"] == ["obj:24", "obj:56"], twin[0])
    check(twin[0]["calls"] == [21, 22], twin[0])
    check(trace["eval_438820"]["story_tids"] == [3, 4], trace["eval_438820"])
    check(trace["nss_load"]["count"] == 24, trace["nss_load"])
    check(trace["nss_load"]["rewrite_changed_count"] == 2, trace["nss_load"])
    rendered = json.dumps(report, ensure_ascii=False, sort_keys=True)
    check("nss.npa:" not in rendered, "trace path leaked into audit output")
    check("ma00_000" not in rendered, "trace path leaked into audit output")
    check("ref_trace_story2" not in rendered, "trace filename leaked into audit output")

    # T39_REAL_REPORT counter compatibility against the real trace.
    good_real = (
        "T39_REAL_REPORT mode=native cfg_checks=2 bound_objs=2 mount_ok=1 "
        "miss_fb=0 err_fb=0 last_err=0 native_steps=5 shadow_cmds=0 native_cmds=2 "
        "show_cmds=1 real_glyphs=4 text10=0 text20=0 wait_holds=3 legal_adv=1 vm_state=4"
    )
    report_real = audit.audit_real_trace_file(candidate=good_real)
    check(report_real["status"] == "VERIFIED", report_real["failure_codes"])
    bad_real = good_real.replace("text10=0", "text10=1")
    report_bad = audit.audit_real_trace_file(candidate=bad_real)
    check(audit.THREE_GLYPH_GUESS in report_bad["failure_codes"], report_bad["failure_codes"])
    fixed_tid = audit.audit_jsonl_file(real_path, {"fixed_thread_id": 3, "bindings": []})
    check(audit.FIXED_THREAD_ID in fixed_tid["failure_codes"], fixed_tid["failure_codes"])


# ---------------------------------------------------------------------------
# 7. CLI exit codes and redaction
# ---------------------------------------------------------------------------

def test_cli() -> None:
    global _CASES
    _CASES += 1
    script = str(Path(__file__).resolve().parent / "t18_binding_audit.py")
    with tempfile.TemporaryDirectory() as tmp:
        tmp_path = Path(tmp)
        trace = tmp_path / "trace.jsonl"
        good = tmp_path / "good.json"
        bad = tmp_path / "bad.json"
        out = tmp_path / "out.json"
        trace.write_text(sample_trace_text(), encoding="utf-8")
        good.write_text(json.dumps(positive_snapshot()), encoding="utf-8")
        bad_doc = snapshot_with(lambda d: d.update({"length_gate": 162096}))
        bad_doc["raw_text"] = SECRET_TEXT
        bad_doc["pixels"] = SECRET_PIXELS
        bad.write_text(json.dumps(bad_doc), encoding="utf-8")

        proc = subprocess.run(
            [sys.executable, "-B", script, "--trace", str(trace), "--report", str(good), "--out", str(out)],
            capture_output=True,
            text=True,
            check=False,
        )
        check(proc.returncode == 0, (proc.returncode, proc.stdout, proc.stderr))
        report = json.loads(out.read_text(encoding="utf-8"))
        check(report["status"] == "VERIFIED", report["failure_codes"])
        out_text = out.read_text(encoding="utf-8")
        assert_no_secret(out_text)
        check('"raw_text"' not in out_text and '"pixels"' not in out_text, "sensitive field key leaked")

        proc = subprocess.run(
            [sys.executable, "-B", script, str(trace), "-r", str(bad), "-o", str(out)],
            capture_output=True,
            text=True,
            check=False,
        )
        check(proc.returncode == 1, (proc.returncode, proc.stdout, proc.stderr))
        report = json.loads(out.read_text(encoding="utf-8"))
        check(report["status"] == "FAIL", report["status"])
        check(audit.FIXED_LENGTH_GATE in report["failure_codes"], report["failure_codes"])
        assert_no_secret(out.read_text(encoding="utf-8"))

        proc = subprocess.run(
            [sys.executable, "-B", script, str(trace), "-r", str(bad), "-o", str(out), "--allow-unverified"],
            capture_output=True,
            text=True,
            check=False,
        )
        check(proc.returncode == 0, (proc.returncode, proc.stdout, proc.stderr))

        # Trace-only mode verifies the trace structure without a candidate.
        proc = subprocess.run(
            [sys.executable, "-B", script, "-t", str(trace), "-o", str(out)],
            capture_output=True,
            text=True,
            check=False,
        )
        check(proc.returncode == 0, (proc.returncode, proc.stdout, proc.stderr))
        report = json.loads(out.read_text(encoding="utf-8"))
        check(report["status"] == "VERIFIED" and report["candidate"] is None, report["status"])
        assert_no_secret(out.read_text(encoding="utf-8"))

        # Malformed JSON candidate fails closed with exit 1.
        malformed = tmp_path / "malformed.json"
        malformed.write_text("{not valid json", encoding="utf-8")
        proc = subprocess.run(
            [sys.executable, "-B", script, "-t", str(trace), "-r", str(malformed), "-o", str(out)],
            capture_output=True,
            text=True,
            check=False,
        )
        check(proc.returncode == 1, (proc.returncode, proc.stdout, proc.stderr))
        check(json.loads(out.read_text(encoding="utf-8"))["status"] == "UNVERIFIED", out.read_text(encoding="utf-8"))

        # Missing trace file returns 2.
        proc = subprocess.run(
            [sys.executable, "-B", script, "-t", str(tmp_path / "missing.jsonl"), "-o", str(out)],
            capture_output=True,
            text=True,
            check=False,
        )
        check(proc.returncode == 2, (proc.returncode, proc.stdout, proc.stderr))

        # Real trace CLI (read-only) if present.
        real_path = Path(audit.REAL_TRACE_STORY2)
        if real_path.exists():
            proc = subprocess.run(
                [sys.executable, "-B", script, "--real-trace", "-o", str(out)],
                capture_output=True,
                text=True,
                check=False,
            )
            check(proc.returncode == 0, (proc.returncode, proc.stdout, proc.stderr))
            report = json.loads(out.read_text(encoding="utf-8"))
            check(report["status"] == "VERIFIED", report["failure_codes"])
            out_text = out.read_text(encoding="utf-8")
            check("nss.npa:" not in out_text and "ma00_000" not in out_text, "real trace path leaked via CLI")


def main() -> int:
    test_positive_extended_snapshot()
    test_consistency_negatives()
    test_hardcode_hunters()
    test_t39_real_report()
    test_trace_integrity_cases()
    test_real_trace_readonly()
    test_cli()
    print(f"T18_BINDING_AUDIT_TEST PASS cases={_CASES} assertions={_ASSERTIONS} failed=0")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
