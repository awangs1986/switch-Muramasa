#!/usr/bin/env python3
"""Read the two Stage 36 ticket 03 numeric CSVs and print a compact summary.

Usage: python -B host/s36_config_explain.py <prefix>
Reads <prefix>.csv and <prefix>-4751f0.csv.  Standard library only; no guest
input is opened.  Times are raw 19.2 MHz svcGetSystemTick ticks, kept separate
from operation counts and actual byte volumes.
"""
import csv
import sys

GROUPS = ("scan", "lookup", "copy", "zero", "alloc", "list")


def main(path):
    with open(path + ".csv", newline="", encoding="ascii") as f:
        outer = list(csv.DictReader(f))
    with open(path + "-4751f0.csv", newline="", encoding="ascii") as f:
        sub = list(csv.DictReader(f))
    by_outer = {}
    for row in sub:
        by_outer.setdefault(row["outer_seq"], []).append(row)
    for row in outer:
        seq = row["outer_seq"]
        total = int(row["k474920_total_ticks"])
        gsum = sum(int(row["k474920_%s_ticks" % g]) for g in GROUPS)
        bsum = sum(int(row["k4751f0_%s" % b]) for b in
                   ("hit", "notfound", "rebuild_len", "fail", "unknown"))
        print("outer_seq=%s gate=%s tid=%s wall_ticks=%s cfg=%s native=%s lifted=%s "
              "reentry=%s abnormal=0x%s src_len_known=%s src_len=%s" % (
                  seq, row["gate_epoch"], row["tid"], row["wall_ticks"],
                  row["cfg_calls"], row["cfg_native"], row["cfg_lifted"],
                  row["reentry_count"], format(int(row["abnormal_flags"]), "x"),
                  row["src_len_known"], row["src_len"]))
        print("  473990 calls=%s reuse=%s create=%s fail=%s unknown_br=%s nodes=%s "
              "alloc_bytes=%s zero_bytes=%s helper_zero=%s boundary_fallback=%s" % (
                  row["k473990_calls"], row["k473990_reuse"], row["k473990_create"],
                  row["k473990_fail"], row["k473990_unknown_branch"],
                  row["k473990_nodes"], row["k473990_alloc_bytes"],
                  row["k473990_zero_bytes"], row["k473990_helper_zero_bytes"],
                  row["k473990_boundary_fallback"]))
        print("  474920 calls=%s impl=%s abnormal=%s unknown=%s total_ticks=%s "
              "sum_groups=%s tick_conserved=%s scan_calls(line/dbs)=%s/%s "
              "copy_bytes=%s zero_bytes=%s alloc_bytes=%s list_steps=%s" % (
                  row["k474920_calls"], row["k474920_impl_calls"],
                  row["k474920_abnormal"], row["k474920_unknown_path"], total,
                  gsum, gsum == total, row["k474920_scan_line_calls"],
                  row["k474920_scan_dbs_calls"], row["k474920_copy_bytes"],
                  row["k474920_zero_bytes"], row["k474920_alloc_bytes"],
                  row["k474920_list_steps"]))
        print("  4751f0 calls=%s branch_sum=%s hit=%s notfound=%s rebuild_len=%s "
              "fail=%s unknown=%s nodes=%s compares=%s rewrites=%s "
              "first_scan_bytes=%s second_scan_bytes=%s line_scans=%s "
              "range_fills=%s range_fill_bytes=%s alloc_bytes=%s zero_bytes=%s" % (
                  row["k4751f0_calls"], bsum, row["k4751f0_hit"],
                  row["k4751f0_notfound"], row["k4751f0_rebuild_len"],
                  row["k4751f0_fail"], row["k4751f0_unknown"],
                  row["k4751f0_nodes"], row["k4751f0_path_compares"],
                  row["k4751f0_rewrites"], row["k4751f0_first_scan_bytes"],
                  row["k4751f0_second_scan_bytes"], row["k4751f0_line_scans"],
                  row["k4751f0_range_fills"], row["k4751f0_range_fill_bytes"],
                  row["k4751f0_alloc_bytes"], row["k4751f0_zero_bytes"]))
        for r in by_outer.get(seq, []):
            print("    sub_seq=%s branch=%s result=%s wall_ticks=%s node_visits=%s "
                  "compares=%s src_len=%s buffer_size=%s alloc=%s zero=%s "
                  "path_zero=%s path_copy=%s rewrites=%s first=%s second=%s "
                  "line=%s/%s/%s range=%s/%s abnormal=%s" % (
                      r["seq"], r["branch"], r["result"], r["wall_ticks"],
                      r["node_visits"], r["path_compares"], r["src_len"],
                      r["buffer_size"], r["alloc_bytes"], r["zero_bytes"],
                      r["path_zero_bytes"], r["path_copy_bytes"],
                      r["normalize_rewrites"], r["first_scan_bytes"],
                      r["second_scan_bytes"], r["line_scan_calls"],
                      r["line_scan_zero"], r["line_scan_nonzero"],
                      r["range_fill_calls"], r["range_fill_bytes"],
                      r["abnormal"]))
    return 0


if __name__ == "__main__":
    if len(sys.argv) != 2:
        raise SystemExit("usage: s36_config_explain.py <csv-prefix>")
    raise SystemExit(main(sys.argv[1]))
