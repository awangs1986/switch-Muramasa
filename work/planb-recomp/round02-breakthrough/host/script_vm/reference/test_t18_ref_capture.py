"""Selftests for Ticket 37 t18-ref-capture-v1 redacted trajectory analyzer."""
from __future__ import annotations

import copy
import json
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import analyze_t18_ref_capture as analyzer  # noqa: E402


SECRET_TEXT = "秘密原文_绝对不可入库"
SECRET_PATH = "private/secret/archive.nss"
SECRET_PIXELS = "RAW_PIXELS_SECRET"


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
            "path": SECRET_PATH,
            "input_digest": "nss-content-digest-001",
            "input_bytes": 4096,
            "caller_site": "0x004729AC",
        },
        {
            "type": "cfg_473280_enter",
            "seq": 2,
            "logical_obj_id": 1,
            "caller_site": "0x004729AC",
            "input_digest": "same-content-fingerprint-162k",
            "input_bytes": 162096,
            "origin": {"script_id": 1, "source_offset": 0, "converted_offset": 0, "statement_no": 1},
        },
        {
            "type": "cfg_473280_exit",
            "seq": 3,
            "logical_obj_id": 2,
            "caller_site": "0x0047051A",
            "input_digest": "same-content-fingerprint-162k",
            "input_bytes": 162096,
            "origin": {"script_id": 1, "source_offset": 0, "converted_offset": 0, "statement_no": 1},
        },
        {
            "type": "eval_438820_enter",
            "seq": 4,
            "logical_obj_id": 1,
            "instance_id": 1,
            "logical_time": 100,
            "origin": {"script_id": 1, "source_offset": 32, "converted_offset": 32, "statement_no": 10},
            "raw_text": SECRET_TEXT,
        },
        {
            "type": "text_milestone",
            "seq": 5,
            "logical_obj_id": 1,
            "logical_time": 101,
            "visible_chars": 12,
            "raw_text": SECRET_TEXT,
        },
        {
            "type": "glyph_burst",
            "seq": 6,
            "logical_obj_id": 1,
            "logical_time": 102,
            "glyph_count": 12,
            "glyph_hash": "abcdef0123456789",
            "raw_text": SECRET_TEXT,
        },
        {
            "type": "present_frame",
            "seq": 7,
            "logical_time": 103,
            "frame_hash": "deadbeef01234567",
            "pixels": SECRET_PIXELS,
        },
        {
            "type": "wait_edge",
            "seq": 8,
            "logical_obj_id": 1,
            "logical_time": 104,
            "waiting": True,
            "wait_ticks": 640000,
            "edge": "enter",
        },
        {
            "type": "input_edge",
            "seq": 9,
            "logical_time": 120,
            "legal": True,
            "advance": True,
            "key": "A",
        },
        {
            "type": "eval_438820_resume",
            "seq": 10,
            "logical_obj_id": 1,
            "logical_time": 121,
            "origin": {"script_id": 1, "source_offset": 48, "converted_offset": 48, "statement_no": 11},
        },
        {
            "type": "summary",
            "seq": 11,
            "events": 10,
            "dropped_events": 0,
            "cfg_473280": 2,
            "eval_438820": 2,
            "glyph_burst": 1,
            "wait_edges": 1,
            "input_edges": 1,
            "raw_text": SECRET_TEXT,
        },
    ]


def render(records: list[dict]) -> str:
    return "\n".join(json.dumps(record, ensure_ascii=False) for record in records) + "\n"


def test_full_capture() -> None:
    report = analyzer.analyze_jsonl_text(render(sample_records()))
    assert report["schema"] == "t18-ref-capture-v1", report
    assert report["status"] == "VERIFIED" and report["ok"] is True, report
    assert report["reason"] == "capture_summary_verified", report

    cov = report["coverage"]
    assert cov["header_present"] and cov["header_ok"] and cov["supported_events_only"], cov
    assert cov["categories"]["header"] == 1, cov
    assert cov["categories"]["nss_load"] == 1, cov
    assert cov["categories"]["cfg_473280"] == 2, cov
    assert cov["categories"]["eval_438820"] == 2, cov
    assert cov["categories"]["text_milestone"] == 1, cov
    assert cov["categories"]["glyph_burst"] == 1, cov
    assert cov["categories"]["present_frame"] == 1, cov
    assert cov["categories"]["wait_edge"] == 1, cov
    assert cov["categories"]["input_edge"] == 1, cov
    assert cov["categories"]["summary"] == 1, cov
    assert cov["issues"] == [] and cov["dropped_events_declared"] == 0, cov

    bindings = report["cfg_473280"]["same_content_different_object"]
    assert len(bindings) == 1, bindings
    binding = bindings[0]
    assert binding["binding_relation"] == "same_content_different_object", binding
    assert binding["distinct_object_count"] == 2, binding
    assert binding["logical_obj_ids"] == ["obj:1", "obj:2"], binding
    assert binding["distinct_caller_count"] == 2, binding
    assert binding["input_bytes"] == 162096, binding
    assert binding["content_id"].startswith("sha256:") and binding["content_id"] != "same-content-fingerprint-162k", binding
    assert report["cfg_473280"]["status"] == "VERIFIED", report["cfg_473280"]

    chain = report["first_sentence_chain"]
    assert chain["status"] == "VERIFIED" and chain["ok"] is True, chain
    assert chain["missing"] == [], chain
    assert chain["eval_438820"]["type"] == "eval_438820_enter", chain
    assert chain["glyph_burst"]["glyph_count"] == 12, chain
    assert chain["text_milestone"]["visible_chars"] == 12, chain
    assert chain["wait_edge"]["waiting"] is True and chain["wait_edge"]["wait_ticks"] == 640000, chain
    assert chain["input_edge"]["legal"] is True, chain
    assert chain["advance"] == {"legality": "legal", "detail": "legal=true", "legal": True}, chain["advance"]
    assert chain["visible_glyphs"] == 12 and chain["visible_text_chars"] == 12, chain
    assert chain["present_frame"]["frame_hash"] == "h:deadbeef01234567", chain
    assert chain["alignment"]["ok"] is True, chain
    assert [link["status"] for link in chain["links"]] == ["ok", "ok", "ok"], chain["links"]
    assert [link["from"] for link in chain["links"]] == [
        "eval_438820",
        "glyph_burst",
        "wait_edge",
    ], chain["links"]
    assert chain["links"][2]["legal_advance"] == "legal", chain["links"]

    assert report["nss_load"]["status"] == "VERIFIED" and report["nss_load"]["count"] == 1, report["nss_load"]
    assert report["declared_summary"]["count"] == 1 and report["declared_summary"]["dropped_events"] == 0, report["declared_summary"]

    # Desensitized whitelist: no raw script text, paths, pixels, or absolute addresses.
    output = json.dumps(report, ensure_ascii=False)
    assert SECRET_TEXT not in output, output
    assert SECRET_PATH not in output, output
    assert SECRET_PIXELS not in output, output
    assert "0x004729AC" not in output and "0x0047051A" not in output, output
    assert "same-content-fingerprint-162k" not in output, output
    assert report["redaction"]["raw_text_included"] is False, report["redaction"]
    assert report["redaction"]["sensitive_field_occurrences_dropped"] >= 4, report["redaction"]
    assert report["redaction"]["policy"] == "t18-redacted-whitelist-v1", report["redaction"]


def test_cfg_enter_exit_correlation_by_call_id() -> None:
    records = [
        {"type": "header", "schema": "t18-ref-capture-v1", "complete": True},
        {"type": "cfg_473280_enter", "seq": 1, "call_id": "c1", "logical_obj_id": 1, "caller_site": "0x004729AC"},
        {"type": "cfg_473280_exit", "seq": 2, "call_id": "c1", "input_digest": "fp-a", "input_bytes": 162096},
        {"type": "cfg_473280_enter", "seq": 3, "call_id": "c2", "logical_obj_id": 2, "caller_site": "0x0047051A"},
        {"type": "cfg_473280_exit", "seq": 4, "call_id": "c2", "input_digest": "fp-a", "input_bytes": 162096},
    ] + [
        record
        for record in sample_records()
        if record["type"] not in ("header", "nss_load", "summary")
        and not record["type"].startswith("cfg_473280_")
        and record.get("seq", 0) >= 4
    ]
    report = analyzer.analyze_records(records)
    # Minimal chain above lacks the exact same seq ordering? It keeps eval onward,
    # but cfg call merge itself must still pair enter+exit per call_id.
    bindings = report["cfg_473280"]["same_content_different_object"]
    assert len(bindings) == 1 and bindings[0]["distinct_object_count"] == 2, bindings


def test_fail_closed_cases() -> None:
    records = sample_records()

    # No cfg hits => binding UNVERIFIED, overall UNVERIFIED.
    no_cfg = [r for r in records if not r["type"].startswith("cfg_473280_")]
    report = analyzer.analyze_jsonl_text(render(no_cfg))
    assert report["status"] == "UNVERIFIED" and report["ok"] is False, report
    assert report["cfg_473280"]["status"] == "UNVERIFIED", report["cfg_473280"]
    assert report["cfg_473280"]["reason"] == "zero_cfg_473280_events", report["cfg_473280"]

    # Missing glyph => zero/missing hit UNVERIFIED, never VERIFIED.
    no_glyph = [r for r in records if r["type"] != "glyph_burst"]
    report = analyzer.analyze_jsonl_text(render(no_glyph))
    assert report["status"] == "UNVERIFIED" and report["first_sentence_chain"]["status"] == "UNVERIFIED", report
    assert "glyph_burst" in report["first_sentence_chain"]["missing"], report["first_sentence_chain"]

    # Zero glyph count => zero hit UNVERIFIED.
    zero_glyph = copy.deepcopy(records)
    for r in zero_glyph:
        if r["type"] == "glyph_burst":
            r["glyph_count"] = 0
    report = analyzer.analyze_jsonl_text(render(zero_glyph))
    assert report["first_sentence_chain"]["status"] == "UNVERIFIED", report["first_sentence_chain"]
    assert report["first_sentence_chain"]["reason"] == "zero_glyph_hit", report["first_sentence_chain"]

    # Illegal/premature advance => verified FAIL.
    illegal = copy.deepcopy(records)
    for r in illegal:
        if r["type"] == "input_edge":
            r["legal"] = False
            r["advance"] = False
    report = analyzer.analyze_jsonl_text(render(illegal))
    assert report["status"] == "FAIL" and report["first_sentence_chain"]["status"] == "FAIL", report
    assert "illegal_or_premature_advance" in report["first_sentence_chain"]["reason"], report["first_sentence_chain"]

    # Input edge before wait start => premature/pre-consumed key FAIL.
    early_input = copy.deepcopy(records)
    wait_idx = next(i for i, r in enumerate(early_input) if r["type"] == "wait_edge")
    input_idx = next(i for i, r in enumerate(early_input) if r["type"] == "input_edge")
    early_input.insert(wait_idx, early_input.pop(input_idx))
    report = analyzer.analyze_jsonl_text(render(early_input))
    assert report["first_sentence_chain"]["status"] == "FAIL", report["first_sentence_chain"]
    assert report["first_sentence_chain"]["reason"] == "premature_input_before_wait", report["first_sentence_chain"]
    assert len(report["first_sentence_chain"]["premature_inputs"]) == 1, report["first_sentence_chain"]

    # Missing legality evidence => UNVERIFIED (presence alone is not proof).
    no_legality = copy.deepcopy(records)
    for r in no_legality:
        if r["type"] == "input_edge":
            r.pop("legal", None)
            r.pop("advance", None)
    report = analyzer.analyze_jsonl_text(render(no_legality))
    assert report["first_sentence_chain"]["status"] == "UNVERIFIED", report["first_sentence_chain"]
    assert report["first_sentence_chain"]["reason"].startswith("advance_legality_unverified"), report["first_sentence_chain"]

    # Wrong order: glyph before eval => not VERIFIED.
    wrong_order = copy.deepcopy(records)
    eval_idx = next(i for i, r in enumerate(wrong_order) if r["type"] == "eval_438820_enter")
    glyph_idx = next(i for i, r in enumerate(wrong_order) if r["type"] == "glyph_burst")
    wrong_order.insert(eval_idx, wrong_order.pop(glyph_idx))
    report = analyzer.analyze_jsonl_text(render(wrong_order))
    assert report["first_sentence_chain"]["status"] == "UNVERIFIED", report["first_sentence_chain"]

    # Misaligned phase/header or duplicate seq => UNVERIFIED.
    unaligned = copy.deepcopy(records)
    unaligned[0]["aligned"] = False
    report = analyzer.analyze_jsonl_text(render(unaligned))
    assert report["status"] == "UNVERIFIED" and "header_aligned_false" in report["coverage"]["issues"], report

    dup_seq = copy.deepcopy(records)
    for r in dup_seq:
        if r["type"] == "glyph_burst":
            r["seq"] = 4
    report = analyzer.analyze_jsonl_text(render(dup_seq))
    assert report["first_sentence_chain"]["alignment"]["ok"] is False, report["first_sentence_chain"]
    assert report["first_sentence_chain"]["reason"].startswith("non_monotonic_seq"), report["first_sentence_chain"]

    # Unknown event type, dropped events, malformed JSON and schema mismatch.
    unknown = copy.deepcopy(records)
    unknown.append({"type": "unexpected_kind", "seq": 99})
    report = analyzer.analyze_jsonl_text(render(unknown))
    assert report["status"] == "UNVERIFIED" and report["coverage"]["unknown_types"] == ["unexpected_kind"], report

    dropped = copy.deepcopy(records)
    for r in dropped:
        if r["type"] == "summary":
            r["dropped_events"] = 2
    report = analyzer.analyze_jsonl_text(render(dropped))
    assert report["status"] == "UNVERIFIED" and report["coverage"]["dropped_events_declared"] == 2, report

    malformed = render(records) + "{not valid json}\n"
    report = analyzer.analyze_jsonl_text(malformed)
    assert report["status"] == "UNVERIFIED" and report["reason"] == "malformed_jsonl", report
    assert report["coverage"]["malformed_lines"] == [13], report["coverage"]

    bad_schema = copy.deepcopy(records)
    bad_schema[0]["schema"] = "t18-ref-capture-v0"
    report = analyzer.analyze_jsonl_text(render(bad_schema))
    assert report["status"] == "UNVERIFIED" and report["coverage"]["header_ok"] is False, report

    no_header = [r for r in records if r["type"] != "header"]
    report = analyzer.analyze_jsonl_text(render(no_header))
    assert report["status"] == "UNVERIFIED" and "missing_header" in report["coverage"]["issues"], report


def test_cli() -> None:
    with tempfile.TemporaryDirectory() as tmp:
        tmp_path = Path(tmp)
        good = tmp_path / "good.jsonl"
        bad = tmp_path / "bad.jsonl"
        out = tmp_path / "out.json"
        good.write_text(render(sample_records()), encoding="utf-8")
        bad.write_text(render([r for r in sample_records() if r["type"] != "glyph_burst"]), encoding="utf-8")
        script = str(Path(__file__).resolve().parent / "analyze_t18_ref_capture.py")

        proc = subprocess.run(
            [sys.executable, "-B", script, str(good), "--out", str(out)],
            capture_output=True,
            text=True,
            check=False,
        )
        assert proc.returncode == 0, (proc.returncode, proc.stdout, proc.stderr)
        report = json.loads(out.read_text(encoding="utf-8"))
        assert report["status"] == "VERIFIED", report
        assert SECRET_TEXT not in out.read_text(encoding="utf-8"), "raw text leaked into CLI output"

        proc = subprocess.run(
            [sys.executable, "-B", script, "-i", str(bad), "-o", str(out)],
            capture_output=True,
            text=True,
            check=False,
        )
        assert proc.returncode == 1, (proc.returncode, proc.stdout, proc.stderr)
        assert json.loads(out.read_text(encoding="utf-8"))["status"] == "UNVERIFIED", out.read_text(encoding="utf-8")

        proc = subprocess.run(
            [sys.executable, "-B", script, str(bad), "--out", str(out), "--allow-unverified"],
            capture_output=True,
            text=True,
            check=False,
        )
        assert proc.returncode == 0, (proc.returncode, proc.stdout, proc.stderr)


def main() -> int:
    test_full_capture()
    test_cfg_enter_exit_correlation_by_call_id()
    test_fail_closed_cases()
    test_cli()
    print("T18_REF_CAPTURE_TEST PASS cases=4 assertions=all failed=0")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
