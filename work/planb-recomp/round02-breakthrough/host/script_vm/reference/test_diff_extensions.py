"""Extended selftests for Ticket 37: six faults, first-diff, UNVERIFIED gate."""
from __future__ import annotations

import copy
import json
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import script_diff  # noqa: E402


def rich_trace() -> dict:
    return {
        "dropped_events": 0,
        "alignment": "same_phase",
        "events": [
            {
                "seq": 1,
                "entry": "CFG_PARSE_473280",
                "caller_site": "0x004729AC",
                "logical_obj_id": 1,
                "instance_id": 1,
                "generation": 1,
                "input_bytes": 162096,
                "input_digest": "twin_162k",
                "clock_source": "REPLAY",
                "effect_order": 0,
                "origin": {"script_id": 1, "source_offset": 0, "converted_offset": 0, "statement_no": 1},
                "before": {"effect_count": 0},
                "after": {"effect_count": 0},
            },
            {
                "seq": 2,
                "entry": "SCRIPT_EVAL_438820",
                "caller_site": "0x00438820",
                "logical_obj_id": 1,
                "instance_id": 1,
                "generation": 1,
                "access_seq": 1,
                "logical_time": 100,
                "visible_chars": 0,
                "clock_source": "REPLAY",
                "origin": {"script_id": 1, "source_offset": 12, "converted_offset": 12, "statement_no": 2},
                "before": {"pc": 1, "visible_flag": 0},
                "after": {"pc": 2, "visible_flag": 1},
            },
            {
                "seq": 3,
                "entry": "BRANCH",
                "caller_site": "0x00438820",
                "logical_obj_id": 1,
                "instance_id": 1,
                "generation": 1,
                "access_seq": 2,
                "logical_time": 101,
                "branch_value": 1,
                "origin": {"script_id": 1, "source_offset": 16, "converted_offset": 16, "statement_no": 3},
                "before": {"pc": 2, "visible_flag": 1},
                "after": {"pc": 3, "visible_flag": 1},
            },
            {
                "seq": 4,
                "entry": "ENGINE_CMD",
                "caller_site": "0x00438820",
                "logical_obj_id": 1,
                "instance_id": 1,
                "generation": 1,
                "access_seq": 3,
                "logical_time": 102,
                "effect_order": 1,
                "command": "show_text",
                "params": {"voice_id": 3, "text_id": 10, "text": "秘密原文"},
                "origin": {"script_id": 1, "source_offset": 20, "converted_offset": 20, "statement_no": 4},
                "before": {"visible_flag": 1, "effect_count": 0},
                "after": {"visible_flag": 1, "effect_count": 1},
            },
            {
                "seq": 5,
                "entry": "WAIT",
                "caller_site": "0x00438820",
                "logical_obj_id": 1,
                "instance_id": 1,
                "generation": 1,
                "access_seq": 4,
                "logical_time": 120,
                "wait_ticks": 640000,
                "waiting": True,
                "legal_advance": False,
                "origin": {"script_id": 1, "source_offset": 24, "converted_offset": 24, "statement_no": 5},
                "before": {"pc": 3, "visible_flag": 1},
                "after": {"pc": 3, "visible_flag": 1},
            },
            {
                "seq": 6,
                "entry": "ADVANCE",
                "caller_site": "0x00438820",
                "logical_obj_id": 1,
                "instance_id": 1,
                "generation": 1,
                "access_seq": 5,
                "logical_time": 180,
                "wait_ticks": 0,
                "legal_advance": True,
                "origin": {"script_id": 1, "source_offset": 28, "converted_offset": 28, "statement_no": 6},
                "before": {"pc": 3, "visible_flag": 1},
                "after": {"pc": 4, "visible_flag": 1},
            },
            {
                "seq": 7,
                "entry": "PRESENT_FRAME",
                "caller_site": "0x00438820",
                "logical_obj_id": 1,
                "instance_id": 1,
                "generation": 1,
                "access_seq": 6,
                "logical_time": 181,
                "frame_hash": "deadbeef",
                "glyph_hash": "cafebabe",
                "glyph_count": 4,
                "visible_chars": 4,
                "origin": {"script_id": 1, "source_offset": 32, "converted_offset": 32, "statement_no": 7},
                "before": {"effect_count": 1},
                "after": {"effect_count": 3},
            },
        ],
    }


def main() -> int:
    ref = rich_trace()
    ref_again = change = copy.deepcopy(ref)

    # 1. Baseline self-match must stay a PASS (with non-zero events).
    r_match = script_diff.diff_traces(ref, ref_again)
    assert r_match["ok"] and r_match["status"] == "PASS" and r_match["compared_events"] == 7, r_match

    # 2. Six fault classes (including command loss AND duplicate) all yield a
    # structured first divergence at the exact first affected event.
    matrix = script_diff.verify_injected_faults(ref)
    assert matrix["ok"] and matrix["status"] == "PASS" and matrix["fault_count"] == 6, matrix
    assert matrix["all_detected"], matrix

    reorder = matrix["categories"][script_diff.FAULT_EVENT_REORDER]
    assert reorder["ok"] and len(reorder["subcases"]) == 1, reorder
    fd = reorder["subcases"][0]["first_diff"]
    assert fd["index"] == 0 and fd["field"] == "seq", fd
    assert fd["origin"]["statement_no"] == 1, fd

    param = matrix["categories"][script_diff.FAULT_PARAM_DRIFT]
    assert param["ok"], param
    fd = param["subcases"][0]["first_diff"]
    assert fd["index"] == 3 and fd["field"] == "params", fd
    assert fd["path"] == "params.text_id", fd
    assert fd["expected"] == 10 and fd["actual"] == 11, fd
    assert fd["origin"]["source_offset"] == 20 and fd["origin"]["statement_no"] == 4, fd
    assert fd["context"]["previous"]["reference"]["entry"] == "BRANCH", fd["context"]
    assert fd["context"]["current"]["reference"]["caller_site"] == "0x00438820", fd["context"]
    assert fd["context"]["next"]["reference"]["entry"] == "WAIT", fd["context"]
    # Desensitized handover diff must not echo raw script text.
    rendered = json.dumps(param, ensure_ascii=False)
    assert "秘密原文" not in rendered, rendered
    assert "redacted" in rendered, rendered

    command = matrix["categories"][script_diff.FAULT_COMMAND_PRESENCE]
    assert command["ok"] and len(command["subcases"]) == 2, command
    missing_fd = command["subcases"][0]["first_diff"]
    duplicate_fd = command["subcases"][1]["first_diff"]
    assert missing_fd["index"] == 3, missing_fd
    assert duplicate_fd["index"] == 4, duplicate_fd
    assert missing_fd["field"] in ("seq", "event_count"), missing_fd
    assert duplicate_fd["field"] in ("seq", "event_count"), duplicate_fd

    state = matrix["categories"][script_diff.FAULT_STATE_DRIFT]
    assert state["ok"], state
    fd = state["subcases"][0]["first_diff"]
    assert fd["index"] == 1 and fd["field"] == "after" and fd["path"] == "after.pc", fd
    assert fd["expected"] == 2 and fd["actual"] == 3, fd
    assert fd["context"]["current"]["reference"]["object_change"]["pc"] == {
        "before": 1,
        "after": 2,
    }, fd["context"]

    wait = matrix["categories"][script_diff.FAULT_WAIT_ADVANCE]
    assert wait["ok"] and len(wait["subcases"]) == 2, wait
    early_fd = wait["subcases"][0]["first_diff"]
    wrong_fd = wait["subcases"][1]["first_diff"]
    assert early_fd["index"] == 4 and early_fd["field"] == "wait_ticks", early_fd
    assert early_fd["expected"] == 640000 and early_fd["actual"] == 639999, early_fd
    assert wrong_fd["index"] == 4 and wrong_fd["field"] == "legal_advance", wrong_fd
    assert wrong_fd["expected"] is False and wrong_fd["actual"] is True, wrong_fd

    hash_fault = matrix["categories"][script_diff.FAULT_HASH_MISMATCH]
    assert hash_fault["ok"], hash_fault
    fd = hash_fault["subcases"][0]["first_diff"]
    assert fd["index"] == 6 and fd["field"] == "glyph_hash" and fd["path"] == "glyph_hash", fd
    assert fd["expected"] == "cafebabe" and fd["actual"] == "cafebab0", fd
    assert fd["context"]["current"]["reference"]["visible_output"]["glyph_count"] == 4, fd["context"]

    # 3. Chinese fault aliases inject the same six classes deterministically.
    zh = {
        "事件错序",
        "参数偏差",
        "漏发/双发命令",
        "状态/变量偏移",
        "等待提前/错推",
        "画面/字形哈希失配",
    }
    for alias in zh:
        bad = script_diff.inject_fault(ref, alias)
        result = script_diff.diff_traces(ref, bad)
        assert result["ok"] is False and result["first_diff"], (alias, result)
        assert result["fault_class"] in script_diff.FAULT_TYPES, (alias, result)

    # 4. Zero-hit, unalignable and strict-missing-metadata never PASS.
    zero = script_diff.diff_traces({"events": []}, {"events": []})
    assert zero["ok"] is False and zero["status"] == "UNVERIFIED" and zero["reason"] == "zero_hits", zero
    zero_decl = copy.deepcopy(ref)
    zero_decl["hits"] = 0
    rz = script_diff.diff_traces(ref, zero_decl)
    assert rz["status"] == "UNVERIFIED" and rz["reason"] == "zero_hits", rz
    mis = copy.deepcopy(ref)
    mis["aligned"] = False
    rm = script_diff.diff_traces(ref, mis)
    assert rm["status"] == "UNVERIFIED" and rm["reason"] == "unalignable", rm
    strict_missing = script_diff.diff_traces(
        {"events": ref["events"]}, {"events": ref["events"]}, strict_alignment=True
    )
    assert strict_missing["status"] == "UNVERIFIED", strict_missing
    one_side_zero = script_diff.diff_traces(ref, {"events": []})
    assert one_side_zero["status"] == "UNVERIFIED" and one_side_zero["reason"] == "zero_hits", one_side_zero

    # 5. Dropped event remains an explicit FAIL.
    dropped = copy.deepcopy(ref)
    dropped["dropped_events"] = 1
    rd = script_diff.diff_traces(ref, dropped)
    assert rd["status"] == "FAIL" and rd["reason"] == "dropped_events", rd

    # 6. Strict coverage gate: zero-hit, unalignable and count-only samples are
    # UNVERIFIED; only aligned semantic matches with non-zero hits pass.
    matrix_cov = script_diff.evaluate_coverage(
        [
            {
                "id": "zero",
                "operation": "text",
                "hit_count": 0,
                "aligned": True,
                "diff": {"ok": True, "compared_events": 2},
            },
            {
                "id": "unaligned",
                "operation": "branch",
                "hit_count": 1,
                "aligned": False,
                "diff": {"ok": True, "compared_events": 2},
            },
            {
                "id": "equal-count-only",
                "operation": "wait",
                "hit_count": 1,
                "aligned": True,
                "ref_count": 2,
                "cand_count": 2,
                "counts_equal": True,
            },
            {
                "id": "good",
                "operation": "text",
                "hit_count": 1,
                "aligned": True,
                "compiled": True,
                "executed": True,
                "diff": {"ok": True, "status": "PASS", "compared_events": 2},
            },
            {
                "id": "bad",
                "operation": "wait",
                "hit_count": 1,
                "aligned": True,
                "fault": True,
                "route": "fallback",
                "diff": {
                    "ok": False,
                    "status": "FAIL",
                    "reason": "field_mismatch",
                    "first_diff": {"index": 1, "field": "wait_ticks"},
                },
            },
            {
                "id": "uncovered",
                "operation": "glyph",
                "hit_count": 1,
                "aligned": True,
                "uncovered": True,
                "diff": {"ok": True, "status": "PASS", "compared_events": 1},
            },
        ]
    )
    assert matrix_cov["ok"] is False and matrix_cov["status"] == "FAIL", matrix_cov
    by_id = {sample["sample_id"]: sample for sample in matrix_cov["samples"]}
    assert by_id["zero"]["status"] == "UNVERIFIED" and by_id["zero"]["reason"] == "zero_hits", by_id["zero"]
    assert by_id["unaligned"]["status"] == "UNVERIFIED" and by_id["unaligned"]["reason"] == "unalignable", by_id["unaligned"]
    assert by_id["equal-count-only"]["status"] == "UNVERIFIED" and by_id["equal-count-only"]["reason"] == "count_only", by_id["equal-count-only"]
    assert by_id["good"]["status"] == "PASS", by_id["good"]
    assert by_id["bad"]["status"] == "FAIL", by_id["bad"]
    assert by_id["uncovered"]["status"] == "PASS", by_id["uncovered"]
    assert matrix_cov["summary"] == {"PASS": 2, "FAIL": 1, "UNVERIFIED": 3}, matrix_cov["summary"]
    assert matrix_cov["totals"]["compiled"] == 1 and matrix_cov["totals"]["executed"] == 1, matrix_cov["totals"]
    assert matrix_cov["totals"]["fallback"] == 1 and matrix_cov["totals"]["fault"] == 1, matrix_cov["totals"]
    assert matrix_cov["totals"]["uncovered"] == 1, matrix_cov["totals"]
    for key in ("compiled", "executed", "fallback", "fault", "uncovered"):
        assert key in matrix_cov["by_operation"]["text"] or key in matrix_cov["by_operation"]["wait"], matrix_cov["by_operation"]

    unvid = script_diff.coverage_gate(
        [
            {"id": "z", "hit_count": 0, "diff": {"ok": True}},
            {"id": "p", "hit_count": 1, "aligned": True, "diff": {"ok": True, "compared_events": 1}},
        ]
    )
    assert unvid["status"] == "UNVERIFIED" and unvid["ok"] is False, unvid

    empty_cov = script_diff.evaluate_coverage([])
    assert empty_cov["status"] == "UNVERIFIED" and empty_cov["reason"] == "no_samples", empty_cov

    # 7. Per-operation route accounting from a trace document.
    route_doc = {
        "events": [
            {"entry": "SCRIPT_EVAL_438820", "operation": "text", "compiled": True, "executed": True},
            {"entry": "SCRIPT_EVAL_438820", "operation": "text", "fallback": True},
            {"entry": "WAIT", "operation": "wait", "fault": True},
            {"entry": "BRANCH", "operation": "branch", "uncovered": True},
        ]
    }
    routes = script_diff.summarize_operations(route_doc)
    assert routes["status"] == "VERIFIED" and routes["totals"] == {
        "compiled": 1,
        "executed": 1,
        "fallback": 1,
        "fault": 1,
        "uncovered": 1,
    }, routes

    # 8. Public CLI emits JSON and nonzero on mismatch / fault matrix.
    with tempfile.TemporaryDirectory() as tmp:
        tmp_path = Path(tmp)
        ref_path = tmp_path / "ref.json"
        cand_path = tmp_path / "cand.json"
        out_path = tmp_path / "out.json"
        ref_path.write_text(json.dumps(ref), encoding="utf-8")
        cand_path.write_text(json.dumps(script_diff.inject_fault(ref, "参数偏差")), encoding="utf-8")
        proc = subprocess.run(
            [
                sys.executable,
                "-B",
                str(Path(__file__).resolve().parent / "script_diff.py"),
                "--reference",
                str(ref_path),
                "--candidate",
                str(cand_path),
                "--out",
                str(out_path),
                "--fault-matrix",
            ],
            capture_output=True,
            text=True,
            check=False,
        )
        assert proc.returncode == 1, (proc.returncode, proc.stdout, proc.stderr)
        out = json.loads(out_path.read_text(encoding="utf-8"))
        assert out["status"] == "FAIL" and out["first_diff"]["field"] == "params", out
        assert out["fault_matrix"]["ok"] is True, out["fault_matrix"]

    print("SCRIPT_DIFF_EXT_TEST PASS cases=8 assertions=all failed=0")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
