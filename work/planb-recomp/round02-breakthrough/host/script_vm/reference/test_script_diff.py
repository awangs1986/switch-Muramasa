"""Selftest for Ticket 06 (script_diff.py): repeat replay, branch flip, drop guard."""
from __future__ import annotations

import copy
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import script_diff  # noqa: E402


def sample_trace() -> dict:
    return {
        "dropped_events": 0,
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
                "effect_order": 3,
                "branch_value": 0,
                "origin": {"script_id": 1, "source_offset": 0, "converted_offset": 0, "statement_no": 1},
                "before": {"pc": 0, "stack_depth": 0, "visible_flag": 1, "effect_count": 0},
                "after": {"pc": 0, "stack_depth": 0, "visible_flag": 1, "effect_count": 3},
            },
            {
                "seq": 2,
                "entry": "BRANCH",
                "caller_site": "0x00438820",
                "logical_obj_id": 1,
                "instance_id": 1,
                "generation": 1,
                "input_bytes": 0,
                "input_digest": "0",
                "clock_source": "REPLAY",
                "effect_order": 3,
                "branch_value": 1,
                "origin": {"script_id": 2, "source_offset": 12, "converted_offset": 12, "statement_no": 10},
                "before": {"pc": 1, "stack_depth": 0, "visible_flag": 1, "effect_count": 3},
                "after": {"pc": 2, "stack_depth": 0, "visible_flag": 1, "effect_count": 3},
            },
        ],
    }


def main() -> int:
    ref = sample_trace()
    # 1. Identical replay matches
    r1 = script_diff.diff_traces(ref, copy.deepcopy(ref))
    assert r1["ok"] and r1["compared_events"] == 2, r1

    # 2. Mutated branch value reports exact first divergence
    bad_branch = copy.deepcopy(ref)
    bad_branch["events"][1]["branch_value"] = 0
    r2 = script_diff.diff_traces(ref, bad_branch)
    assert not r2["ok"] and r2["reason"] == "field_mismatch", r2
    assert r2["first_diff"]["index"] == 1 and r2["first_diff"]["field"] == "branch_value", r2

    # 3. Dropped event fails explicitly (never silent pass)
    dropped = copy.deepcopy(ref)
    dropped["dropped_events"] = 1
    r3 = script_diff.diff_traces(ref, dropped)
    assert not r3["ok"] and r3["reason"] == "dropped_events", r3

    # 4. Length mismatch caught
    short = copy.deepcopy(ref)
    short["events"].pop()
    r4 = script_diff.diff_traces(ref, short)
    assert not r4["ok"] and r4["reason"] == "length_mismatch" and r4["first_diff"]["index"] == 1, r4

    # 5. Distinct logical object caught even with identical content digest
    diff_obj = copy.deepcopy(ref)
    diff_obj["events"][0]["logical_obj_id"] = 2
    r5 = script_diff.diff_traces(ref, diff_obj)
    assert not r5["ok"] and r5["first_diff"]["field"] == "logical_obj_id", r5

    print("SCRIPT_DIFF_TEST PASS cases=5 failed=0")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
