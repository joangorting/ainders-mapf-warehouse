#!/usr/bin/env python3
"""
Offline end-to-end verification and replay receipt generator for ainders-mapf-warehouse v1.1.0.

Performs:
  1. Tracker snapshot self-test and deterministic rebuild check from frozen 2026-12-02 raw JSONs.
  2. C++17 compilation of code/verifier.cpp and built-in self-tests for both C++ and Python verifiers.
  3. End-to-end positive and negative rejection controls on real benchmark data.
  4. Full offline C++17 replay of all 266 gzipped plan archives (144,919 rows -> 104,227 unique keys),
     decompressing strictly one archive at a time into a temporary file and deleting it immediately.
  5. Separate C++17 replay of the 2 submission batches under submit/.
  6. Exact tracker join and statistical regeneration from independently replayed winning plans.
  7. Independent Python cross-check (code/verify_mapf.py) across all 4 maps, both scenario types,
     largest k per map, audit baseline keys, and all 6 SOC == LB optimal closures.
  8. Machine-readable replay receipt + canonical per-key winning-rows index generation and
     optional strict deterministic comparison against reports/replay_receipt.expected.json.
"""

import argparse
import csv
import datetime
import glob
import gzip
import hashlib
import json
import os
import platform
import shutil
import statistics
import subprocess
import sys
import tempfile
import time
from decimal import Decimal
from typing import Any, Dict, List, Optional, Tuple

from build_tracker_snapshot import (
    EXPECTED_CSV_SHA256,
    EXPECTED_RAW_FILES,
    EXPECTED_TOTAL_ROWS,
    build_snapshot,
    run_selftest as run_tracker_selftest,
    sha256_file,
)

EXPECTED_STUDIO_ARCHIVES = 100
EXPECTED_MACBOOK_ARCHIVES = 166
EXPECTED_STUDIO_ROWS = 44477
EXPECTED_STUDIO_UNIQUE = 44477
EXPECTED_MACBOOK_ROWS = 100442
EXPECTED_MACBOOK_UNIQUE = 59750
EXPECTED_TOTAL_PLAN_ROWS = 144919
EXPECTED_TOTAL_UNIQUE = 104227

AUDIT_BASELINE_KEYS = [
    ("warehouse-10-20-10-2-1", "even", 1, 174),
    ("warehouse-10-20-10-2-2", "random", 1, 322),
    ("warehouse-20-40-10-2-1", "even", 1, 256),
    ("warehouse-20-40-10-2-2", "random", 1, 615),
]

EXPECTED_MAPS = [
    "warehouse-10-20-10-2-1",
    "warehouse-10-20-10-2-2",
    "warehouse-20-40-10-2-1",
    "warehouse-20-40-10-2-2",
]


def run_cmd(cmd: List[str], check: bool = True) -> subprocess.CompletedProcess:
    proc = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    if check and proc.returncode != 0:
        raise RuntimeError(
            f"Command failed (rc={proc.returncode}): {' '.join(cmd)}\n"
            f"STDOUT:\n{proc.stdout}\nSTDERR:\n{proc.stderr}"
        )
    return proc


def find_cxx_compiler() -> str:
    env_cxx = os.environ.get("CXX")
    if env_cxx and shutil.which(env_cxx):
        return env_cxx
    for cand in ("c++", "clang++", "g++"):
        if shutil.which(cand):
            return cand
    raise RuntimeError("No C++17 compiler found (tried $CXX, c++, clang++, g++)")


def load_tracker_snapshot(csv_path: str) -> Dict[Tuple[str, str, int, int], Dict[str, Any]]:
    snap: Dict[Tuple[str, str, int, int], Dict[str, Any]] = {}
    with open(csv_path, "r", encoding="utf-8", newline="") as f:
        r = csv.DictReader(f)
        expected_hdr = [
            "map_name",
            "scen_type",
            "type_id",
            "agent_count",
            "lower_cost",
            "bks",
            "lower_date",
            "bks_date",
        ]
        if r.fieldnames != expected_hdr:
            raise ValueError(f"Unexpected tracker_snapshot.csv header: {r.fieldnames}")
        for row in r:
            key = (
                row["map_name"],
                row["scen_type"],
                int(row["type_id"]),
                int(row["agent_count"]),
            )
            if key in snap:
                raise ValueError(f"Duplicate key in tracker_snapshot.csv: {key}")
            snap[key] = {
                "lower_cost_str": row["lower_cost"],
                "lower_cost": Decimal(row["lower_cost"]),
                "bks_str": row["bks"],
                "bks": int(row["bks"]),
                "lower_date": row["lower_date"],
                "bks_date": row["bks_date"],
            }
    if len(snap) != EXPECTED_TOTAL_ROWS:
        raise ValueError(f"Expected {EXPECTED_TOTAL_ROWS} snapshot rows, loaded {len(snap)}")
    return snap


def validate_join_row(
    key: Tuple[str, str, int, int],
    soc: int,
    snap: Dict[Tuple[str, str, int, int], Dict[str, Any]],
) -> Dict[str, Any]:
    if key not in snap:
        raise ValueError(f"Missing tracker key for claimed comparison: {key}")
    entry = snap[key]
    lb: Decimal = entry["lower_cost"]
    bks: int = entry["bks"]
    if lb <= 0:
        raise ValueError(f"Non-positive LB denominator at {key}: lb={lb}")
    if bks <= 0:
        raise ValueError(f"Non-positive BKS denominator at {key}: bks={bks}")
    if Decimal(soc) < lb:
        raise ValueError(f"Impossible cost below LB at {key}: soc={soc} < lb={lb}")
    if soc >= bks:
        raise ValueError(f"Non-improving cost vs snapshot BKS at {key}: soc={soc} >= bks={bks}")
    return entry


def extract_row_from_gz(gz_path: str, target_row_index: int) -> Tuple[List[str], List[str]]:
    with gzip.open(gz_path, "rt", encoding="utf-8", newline="") as f:
        r = csv.reader(f)
        hdr = next(r)
        for idx, row in enumerate(r, start=1):
            if idx == target_row_index:
                return hdr, row
    raise ValueError(f"Row {target_row_index} not found in {gz_path}")


def write_single_row_csv(path: str, hdr: List[str], row: List[str]) -> None:
    with open(path, "w", encoding="utf-8", newline="") as f:
        w = csv.writer(f, delimiter=",", quoting=csv.QUOTE_MINIMAL, lineterminator="\n")
        w.writerow(hdr)
        w.writerow(row)


def run_negative_controls(
    root: str,
    cpp_bin: str,
    snap: Dict[Tuple[str, str, int, int], Dict[str, Any]],
) -> Dict[str, Any]:
    bench_dir = os.path.join(root, "benchmarks")
    py_verifier = os.path.join(root, "code", "verify_mapf.py")
    base_gz = os.path.join(root, "data", "studio_10x20", "warehouse-10-20-10-2-1__even-1.csv.gz")
    hdr, base_row = extract_row_from_gz(base_gz, 1)
    assert (base_row[0], base_row[1], int(base_row[2]), int(base_row[3])) == (
        "warehouse-10-20-10-2-1",
        "even",
        1,
        174,
    ), f"Unexpected baseline row: {base_row[:4]}"
    assert int(base_row[6]) == 17383, f"Unexpected baseline cost: {base_row[6]}"

    controls: Dict[str, Any] = {}
    with tempfile.TemporaryDirectory(prefix="mapf_neg_ctrl_") as td:
        # Positive control: untouched real row must pass BOTH C++ and Python verifiers
        pos_csv = os.path.join(td, "pos.csv")
        write_single_row_csv(pos_csv, hdr, base_row)
        run_cmd([cpp_bin, "--verify-csv", pos_csv, "--bench-dir", bench_dir, "--strict-rle"], check=True)
        pos_plan = os.path.join(td, "pos.plan")
        with open(pos_plan, "w", encoding="utf-8", newline="\n") as f:
            f.write(base_row[4])
        run_cmd(
            [
                sys.executable,
                py_verifier,
                "--map",
                os.path.join(bench_dir, "maps", f"{base_row[0]}.map"),
                "--scen",
                os.path.join(bench_dir, f"scen-{base_row[1]}", f"{base_row[0]}-{base_row[1]}-{base_row[2]}.scen"),
                "--agents",
                base_row[3],
                "--plan-file",
                pos_plan,
                "--expected-cost",
                base_row[6],
                "--flip-up-down",
                base_row[5],
                "--strict-rle",
                "--json",
            ],
            check=True,
        )
        controls["positive_real_row_both_verifiers"] = "PASS"

        def expect_cpp_reject(name: str, csv_file: str, bdir: str = bench_dir) -> None:
            proc = run_cmd([cpp_bin, "--verify-csv", csv_file, "--bench-dir", bdir, "--strict-rle"], check=False)
            if proc.returncode == 0:
                raise RuntimeError(f"Negative control {name} was UNEXPECTEDLY ACCEPTED by C++ verifier!")
            controls[name] = "REJECTED_AS_EXPECTED"

        # 1. Missing solution_cost
        r_miss_cost = list(base_row)
        r_miss_cost[6] = ""
        p1 = os.path.join(td, "miss_cost.csv")
        write_single_row_csv(p1, hdr, r_miss_cost)
        expect_cpp_reject("missing_solution_cost", p1)

        # 2. Malformed solution_cost
        r_bad_cost = list(base_row)
        r_bad_cost[6] = "17383abc"
        p2 = os.path.join(td, "bad_cost.csv")
        write_single_row_csv(p2, hdr, r_bad_cost)
        expect_cpp_reject("malformed_solution_cost", p2)

        # 3. Unrecognized flip_up_down orientation
        r_bad_flip = list(base_row)
        r_bad_flip[5] = "MAYBE"
        p3 = os.path.join(td, "bad_flip.csv")
        write_single_row_csv(p3, hdr, r_bad_flip)
        expect_cpp_reject("unrecognized_orientation", p3)

        # 4. Missing required column (drop solution_cost column from header and row)
        p4 = os.path.join(td, "missing_col.csv")
        write_single_row_csv(p4, hdr[:-1], base_row[:-1])
        expect_cpp_reject("missing_required_column", p4)

        # 5. Malformed RLE (strict RLE rejects '1r' / '0r') in BOTH C++ and Python
        r_bad_rle = list(base_row)
        r_bad_rle[4] = "1r" + r_bad_rle[4]
        p5 = os.path.join(td, "bad_rle.csv")
        write_single_row_csv(p5, hdr, r_bad_rle)
        expect_cpp_reject("malformed_rle_cpp", p5)
        p5_plan = os.path.join(td, "bad_rle.plan")
        with open(p5_plan, "w", encoding="utf-8", newline="\n") as f:
            f.write(r_bad_rle[4])
        proc_py_rle = run_cmd(
            [
                sys.executable,
                py_verifier,
                "--map",
                os.path.join(bench_dir, "maps", f"{base_row[0]}.map"),
                "--scen",
                os.path.join(bench_dir, f"scen-{base_row[1]}", f"{base_row[0]}-{base_row[1]}-{base_row[2]}.scen"),
                "--agents",
                base_row[3],
                "--plan-file",
                p5_plan,
                "--expected-cost",
                base_row[6],
                "--flip-up-down",
                base_row[5],
                "--strict-rle",
            ],
            check=False,
        )
        if proc_py_rle.returncode == 0:
            raise RuntimeError("Negative control malformed_rle_python was UNEXPECTEDLY ACCEPTED!")
        controls["malformed_rle_python"] = "REJECTED_AS_EXPECTED"

        # 6. Altered claimed cost (17382 instead of 17383) in BOTH C++ and Python
        r_alt_cost = list(base_row)
        r_alt_cost[6] = str(int(base_row[6]) - 1)
        p6 = os.path.join(td, "alt_cost.csv")
        write_single_row_csv(p6, hdr, r_alt_cost)
        expect_cpp_reject("altered_claimed_cost_cpp", p6)
        proc_py_cost = run_cmd(
            [
                sys.executable,
                py_verifier,
                "--map",
                os.path.join(bench_dir, "maps", f"{base_row[0]}.map"),
                "--scen",
                os.path.join(bench_dir, f"scen-{base_row[1]}", f"{base_row[0]}-{base_row[1]}-{base_row[2]}.scen"),
                "--agents",
                base_row[3],
                "--plan-file",
                pos_plan,
                "--expected-cost",
                r_alt_cost[6],
                "--flip-up-down",
                base_row[5],
                "--strict-rle",
            ],
            check=False,
        )
        if proc_py_cost.returncode == 0:
            raise RuntimeError("Negative control altered_claimed_cost_python was UNEXPECTEDLY ACCEPTED!")
        controls["altered_claimed_cost_python"] = "REJECTED_AS_EXPECTED"

        # 7. Wrong scenario (type_id 2 instead of 1) in BOTH C++ and Python
        r_wrong_scen = list(base_row)
        r_wrong_scen[2] = "2"
        p7 = os.path.join(td, "wrong_scen.csv")
        write_single_row_csv(p7, hdr, r_wrong_scen)
        expect_cpp_reject("wrong_scenario_cpp", p7)
        proc_py_scen = run_cmd(
            [
                sys.executable,
                py_verifier,
                "--map",
                os.path.join(bench_dir, "maps", f"{base_row[0]}.map"),
                "--scen",
                os.path.join(bench_dir, f"scen-{base_row[1]}", f"{base_row[0]}-{base_row[1]}-2.scen"),
                "--agents",
                base_row[3],
                "--plan-file",
                pos_plan,
                "--expected-cost",
                base_row[6],
                "--flip-up-down",
                base_row[5],
                "--strict-rle",
            ],
            check=False,
        )
        if proc_py_scen.returncode == 0:
            raise RuntimeError("Negative control wrong_scenario_python was UNEXPECTEDLY ACCEPTED!")
        controls["wrong_scenario_python"] = "REJECTED_AS_EXPECTED"

        # 8. Missing benchmark file (empty bench dir)
        empty_bench = os.path.join(td, "empty_bench")
        os.makedirs(empty_bench)
        expect_cpp_reject("missing_benchmark_file", pos_csv, bdir=empty_bench)

        # 9. Impossible LB/BKS join controls (SOC < LB, SOC >= BKS, missing key)
        base_key = ("warehouse-10-20-10-2-1", "even", 1, 174)
        base_lb = int(snap[base_key]["lower_cost"])
        base_bks = int(snap[base_key]["bks"])
        for label, test_key, test_soc in [
            ("impossible_join_soc_below_lb", base_key, base_lb - 1),
            ("impossible_join_soc_ge_bks", base_key, base_bks),
            ("impossible_join_missing_key", ("warehouse-nonexistent", "even", 1, 1), 10),
        ]:
            try:
                validate_join_row(test_key, test_soc, snap)
                raise RuntimeError(f"Negative control {label} was UNEXPECTEDLY ACCEPTED!")
            except ValueError:
                controls[label] = "REJECTED_AS_EXPECTED"

    return controls


def replay_archive_one_by_one(
    root: str,
    cpp_bin: str,
    archive_relpaths: List[str],
    td: str,
    progress_every: int = 25,
) -> Tuple[int, int, int, Dict[Tuple[str, str, int, int], Dict[str, Any]], Dict[str, Any]]:
    bench_dir = os.path.join(root, "benchmarks")
    tmp_csv = os.path.join(td, "active_shard.csv")
    tmp_tsv = os.path.join(td, "active_shard.tsv")

    total_rows = 0
    passed_rows = 0
    rejected_rows = 0
    winners: Dict[Tuple[str, str, int, int], Dict[str, Any]] = {}
    scenarios_seen = set()
    maps_seen = set()

    for idx, rel in enumerate(archive_relpaths, start=1):
        gz_path = os.path.join(root, rel)
        if not os.path.isfile(gz_path):
            raise FileNotFoundError(f"Missing plan archive: {gz_path}")
        try:
            with gzip.open(gz_path, "rb") as src, open(tmp_csv, "wb") as dst:
                shutil.copyfileobj(src, dst, length=1 << 20)

            proc = run_cmd(
                [
                    cpp_bin,
                    "--verify-csv",
                    tmp_csv,
                    "--bench-dir",
                    bench_dir,
                    "--strict-rle",
                    "--emit-verified-tsv",
                    tmp_tsv,
                ],
                check=False,
            )
            if proc.returncode != 0:
                rejected_rows += 1
                raise RuntimeError(
                    f"C++17 replay failed on {rel} (rc={proc.returncode}):\n"
                    f"STDOUT: {proc.stdout}\nSTDERR: {proc.stderr}"
                )
        finally:
            if os.path.exists(tmp_csv):
                os.remove(tmp_csv)

        shard_rows = 0
        try:
            with open(tmp_tsv, "r", encoding="utf-8") as f:
                hdr = f.readline().rstrip("\n").split("\t")
                if hdr != [
                    "row_index",
                    "map_name",
                    "scen_type",
                    "type_id",
                    "agent_count",
                    "flip_up_down",
                    "recomputed_soc",
                    "makespan",
                ]:
                    raise RuntimeError(f"Unexpected TSV header from C++ verifier: {hdr}")
                for line in f:
                    parts = line.rstrip("\n").split("\t")
                    row_idx = int(parts[0])
                    mn = parts[1]
                    st = parts[2]
                    tid = int(parts[3])
                    ak = int(parts[4])
                    flip = parts[5]
                    soc = int(parts[6])
                    makespan = int(parts[7])
                    key = (mn, st, tid, ak)
                    maps_seen.add(mn)
                    scenarios_seen.add((mn, st, tid))
                    shard_rows += 1
                    total_rows += 1
                    passed_rows += 1
                    cand = {
                        "archive": rel,
                        "row_index": row_idx,
                        "flip_up_down": flip,
                        "soc": soc,
                        "makespan": makespan,
                    }
                    prev = winners.get(key)
                    if prev is None or (soc, rel, row_idx) < (prev["soc"], prev["archive"], prev["row_index"]):
                        winners[key] = cand
        finally:
            if os.path.exists(tmp_tsv):
                os.remove(tmp_tsv)

        if idx % progress_every == 0 or idx == len(archive_relpaths):
            print(
                f"  [replay {idx:3d}/{len(archive_relpaths)}] {rel}: {shard_rows} rows OK "
                f"(cumulative rows={total_rows}, unique={len(winners)})",
                flush=True,
            )

    coverage = {
        "maps": sorted(maps_seen),
        "scenario_count": len(scenarios_seen),
    }
    return total_rows, passed_rows, rejected_rows, winners, coverage


def select_python_crosscheck_sample(
    winners: Dict[Tuple[str, str, int, int], Dict[str, Any]],
    snap: Dict[Tuple[str, str, int, int], Dict[str, Any]],
) -> List[Tuple[Tuple[str, str, int, int], List[str]]]:
    reasons: Dict[Tuple[str, str, int, int], List[str]] = {}

    def add(key: Tuple[str, str, int, int], tag: str) -> None:
        reasons.setdefault(key, [])
        if tag not in reasons[key]:
            reasons[key].append(tag)

    # 1. Audit baseline 4 keys (1 per map)
    for k in AUDIT_BASELINE_KEYS:
        if k not in winners:
            raise ValueError(f"Audit baseline key missing from winners: {k}")
        add(k, "audit_baseline")

    # 2. Ensure both scenario types ('even' and 'random') are covered on all 4 maps
    for mn in EXPECTED_MAPS:
        for st in ("even", "random"):
            already = [k for k in reasons if k[0] == mn and k[1] == st]
            if not already:
                cands = sorted(k for k in winners if k[0] == mn and k[1] == st and k[2] == 1)
                if not cands:
                    cands = sorted(k for k in winners if k[0] == mn and k[1] == st)
                add(cands[0], f"map_scen_type_coverage:{st}")

    # 3. Largest k per map (deterministic tie-break by smallest (scen_type, type_id))
    for mn in EXPECTED_MAPS:
        cands = [k for k in winners if k[0] == mn]
        max_k = max(k[3] for k in cands)
        best = sorted(k for k in cands if k[3] == max_k)[0]
        add(best, "largest_k_for_map")

    # 4. All 6 SOC == LB ties
    lb_ties = sorted(
        k for k, info in winners.items() if Decimal(info["soc"]) == snap[k]["lower_cost"]
    )
    for k in lb_ties:
        add(k, "soc_equals_lb_tie")

    return sorted(reasons.items(), key=lambda kv: kv[0])


def run_python_crosscheck(
    root: str,
    sample_items: List[Tuple[Tuple[str, str, int, int], List[str]]],
    winners: Dict[Tuple[str, str, int, int], Dict[str, Any]],
    snap: Dict[Tuple[str, str, int, int], Dict[str, Any]],
    td: str,
) -> List[Dict[str, Any]]:
    bench_dir = os.path.join(root, "benchmarks")
    py_verifier = os.path.join(root, "code", "verify_mapf.py")
    plan_tmp = os.path.join(td, "py_crosscheck.plan")
    results: List[Dict[str, Any]] = []

    for idx, (key, tags) in enumerate(sample_items, start=1):
        mn, st, tid, ak = key
        win = winners[key]
        gz_path = os.path.join(root, win["archive"])
        _, row = extract_row_from_gz(gz_path, win["row_index"])
        assert (row[0], row[1], int(row[2]), int(row[3])) == key, f"Row key mismatch at {win}"
        with open(plan_tmp, "w", encoding="utf-8", newline="\n") as f:
            f.write(row[4])
        try:
            proc = run_cmd(
                [
                    sys.executable,
                    py_verifier,
                    "--map",
                    os.path.join(bench_dir, "maps", f"{mn}.map"),
                    "--scen",
                    os.path.join(bench_dir, f"scen-{st}", f"{mn}-{st}-{tid}.scen"),
                    "--agents",
                    str(ak),
                    "--plan-file",
                    plan_tmp,
                    "--expected-cost",
                    str(win["soc"]),
                    "--flip-up-down",
                    win["flip_up_down"],
                    "--strict-rle",
                    "--json",
                ],
                check=True,
            )
        finally:
            if os.path.exists(plan_tmp):
                os.remove(plan_tmp)

        payload = json.loads(proc.stdout)
        if not payload.get("verified") or payload["sum_of_costs"] != win["soc"] or payload["makespan"] != win["makespan"]:
            raise RuntimeError(f"Python cross-check mismatch on {key}: py={payload} vs cpp={win}")

        sn = snap[key]
        results.append(
            {
                "map_name": mn,
                "scen_type": st,
                "type_id": tid,
                "agent_count": ak,
                "selection_reasons": tags,
                "winning_archive": win["archive"],
                "winning_row_index": win["row_index"],
                "verified_soc": win["soc"],
                "verified_makespan": win["makespan"],
                "snapshot_lb": sn["lower_cost_str"],
                "snapshot_bks": sn["bks"],
                "soc_equals_lb": Decimal(win["soc"]) == sn["lower_cost"],
                "raw_plan_sha256": payload["sha256"],
            }
        )
        print(
            f"  [py-crosscheck {idx:2d}/{len(sample_items)}] {mn} {st}-{tid} k={ak} "
            f"SOC={win['soc']} makespan={win['makespan']} tags={','.join(tags)} OK",
            flush=True,
        )
    return results


def format_decimal_4(d: Decimal) -> float:
    return float(round(d, 4))


def compute_statistics(
    winners: Dict[Tuple[str, str, int, int], Dict[str, Any]],
    snap: Dict[Tuple[str, str, int, int], Dict[str, Any]],
) -> Dict[str, Any]:
    missing_keys = 0
    zero_lb_denominators = 0
    zero_bks_denominators = 0
    impossible_below_lb = 0
    ties_with_bks = 0
    worse_than_bks = 0

    all_gap_pcts: List[Decimal] = []
    all_gain_pcts: List[Decimal] = []
    all_abs_gaps: List[Decimal] = []
    total_soc_reduction = 0
    total_lb_ties = 0
    total_bks_2022 = 0
    total_gain_under_0_1_pct = 0

    by_map_acc: Dict[str, Dict[str, Any]] = {
        m: {
            "unique_prefixes": 0,
            "gap_pcts": [],
            "gain_pcts": [],
            "abs_gaps": [],
            "total_soc_reduction": 0,
            "max_single_gain": 0,
            "lb_ties": 0,
            "prior_bks_dated_2022": 0,
            "gain_under_0_1_pct": 0,
            "scenarios": set(),
            "max_k": 0,
        }
        for m in EXPECTED_MAPS
    }

    for key in sorted(winners):
        win = winners[key]
        soc = win["soc"]
        if key not in snap:
            missing_keys += 1
            continue
        sn = snap[key]
        lb: Decimal = sn["lower_cost"]
        bks: int = sn["bks"]
        if lb <= 0:
            zero_lb_denominators += 1
            continue
        if bks <= 0:
            zero_bks_denominators += 1
            continue
        if Decimal(soc) < lb:
            impossible_below_lb += 1
            continue
        if soc == bks:
            ties_with_bks += 1
            continue
        if soc > bks:
            worse_than_bks += 1
            continue

        abs_gap = Decimal(soc) - lb
        gap_pct = (Decimal(100) * abs_gap) / lb
        gain = bks - soc
        gain_pct = (Decimal(100) * Decimal(gain)) / Decimal(bks)
        is_tie = Decimal(soc) == lb
        is_2022 = sn["bks_date"].startswith("2022")
        # Exact integer arithmetic for strictly under 0.1%: 1000 * (BKS - SOC) < BKS
        is_u01 = (1000 * gain) < bks

        all_gap_pcts.append(gap_pct)
        all_gain_pcts.append(gain_pct)
        all_abs_gaps.append(abs_gap)
        total_soc_reduction += gain
        total_lb_ties += int(is_tie)
        total_bks_2022 += int(is_2022)
        total_gain_under_0_1_pct += int(is_u01)

        bm = by_map_acc[key[0]]
        bm["unique_prefixes"] += 1
        bm["gap_pcts"].append(gap_pct)
        bm["gain_pcts"].append(gain_pct)
        bm["abs_gaps"].append(abs_gap)
        bm["total_soc_reduction"] += gain
        if gain > bm["max_single_gain"]:
            bm["max_single_gain"] = gain
        bm["lb_ties"] += int(is_tie)
        bm["prior_bks_dated_2022"] += int(is_2022)
        bm["gain_under_0_1_pct"] += int(is_u01)
        bm["scenarios"].add((key[1], key[2]))
        if key[3] > bm["max_k"]:
            bm["max_k"] = key[3]

    if (
        missing_keys
        or zero_lb_denominators
        or zero_bks_denominators
        or impossible_below_lb
        or ties_with_bks
        or worse_than_bks
    ):
        raise RuntimeError(
            f"Tracker comparison anomalies detected: missing={missing_keys}, zero_lb={zero_lb_denominators}, "
            f"zero_bks={zero_bks_denominators}, below_lb={impossible_below_lb}, "
            f"ties_bks={ties_with_bks}, worse_bks={worse_than_bks}"
        )

    n = len(all_gap_pcts)
    med_abs = statistics.median(all_abs_gaps)
    by_map_out: Dict[str, Any] = {}
    for m in EXPECTED_MAPS:
        bm = by_map_acc[m]
        m_med_abs = statistics.median(bm["abs_gaps"])
        by_map_out[m] = {
            "unique_prefixes": bm["unique_prefixes"],
            "scenarios_covered": len(bm["scenarios"]),
            "max_agent_count_k": bm["max_k"],
            "median_gap_to_lb_pct": format_decimal_4(statistics.median(bm["gap_pcts"])),
            "median_abs_gap_to_lb": float(m_med_abs) if m_med_abs != int(m_med_abs) else int(m_med_abs),
            "median_gain_vs_bks_pct": format_decimal_4(statistics.median(bm["gain_pcts"])),
            "total_soc_reduction": bm["total_soc_reduction"],
            "max_single_gain": bm["max_single_gain"],
            "lb_ties": bm["lb_ties"],
            "prior_bks_dated_2022": bm["prior_bks_dated_2022"],
            "gain_under_0_1_pct_count": bm["gain_under_0_1_pct"],
            "gain_under_0_1_pct_share": round(100.0 * bm["gain_under_0_1_pct"] / bm["unique_prefixes"], 2),
        }

    return {
        "snapshot_utc": "2026-12-02T21:32:41Z",
        "snapshot_total_instances": len(snap),
        "comparison_denominator_unique_prefixes": n,
        "missing_from_snapshot": missing_keys,
        "zero_lb_denominators": zero_lb_denominators,
        "zero_bks_denominators": zero_bks_denominators,
        "impossible_soc_below_lb": impossible_below_lb,
        "ties_with_snapshot_bks": ties_with_bks,
        "worse_than_snapshot_bks": worse_than_bks,
        "strict_beats_vs_snapshot_bks": n,
        "median_gap_to_lb_pct": format_decimal_4(statistics.median(all_gap_pcts)),
        "median_abs_gap_to_lb": float(med_abs) if med_abs != int(med_abs) else int(med_abs),
        "median_gain_vs_bks_pct": format_decimal_4(statistics.median(all_gain_pcts)),
        "total_soc_reduction": total_soc_reduction,
        "lb_ties": total_lb_ties,
        "prior_bks_dated_2022": total_bks_2022,
        "gain_under_0_1_pct_count": total_gain_under_0_1_pct,
        "gain_under_0_1_pct_share": round(100.0 * total_gain_under_0_1_pct / n, 2),
        "by_map": by_map_out,
    }


def write_winning_keys_csv_gz(
    out_gz_path: str,
    winners: Dict[Tuple[str, str, int, int], Dict[str, Any]],
    snap: Dict[Tuple[str, str, int, int], Dict[str, Any]],
) -> Tuple[str, str, int]:
    """Write deterministic gzipped CSV (mtime=0) of all winning keys and return (raw_csv_sha256, gz_sha256, rows)."""
    raw_hasher = hashlib.sha256()
    os.makedirs(os.path.dirname(os.path.abspath(out_gz_path)), exist_ok=True)
    header = [
        "map_name",
        "scen_type",
        "type_id",
        "agent_count",
        "winning_archive",
        "winning_row_index",
        "recomputed_soc",
        "makespan",
        "lower_cost",
        "bks",
        "lower_date",
        "bks_date",
        "soc_eq_lb",
        "gain_under_0_1_pct",
    ]
    count = 0
    with open(out_gz_path, "wb") as raw_f:
        with gzip.GzipFile(filename="winning_keys.csv", mode="wb", fileobj=raw_f, mtime=0) as gz_f:
            class HashingWriter:
                def write(self, s: str) -> int:
                    b = s.encode("utf-8")
                    raw_hasher.update(b)
                    gz_f.write(b)
                    return len(s)

            w = csv.writer(HashingWriter(), delimiter=",", quoting=csv.QUOTE_MINIMAL, lineterminator="\n")
            w.writerow(header)
            for key in sorted(winners):
                mn, st, tid, ak = key
                win = winners[key]
                sn = snap[key]
                soc = win["soc"]
                bks = sn["bks"]
                w.writerow(
                    [
                        mn,
                        st,
                        tid,
                        ak,
                        win["archive"],
                        win["row_index"],
                        soc,
                        win["makespan"],
                        sn["lower_cost_str"],
                        bks,
                        sn["lower_date"],
                        sn["bks_date"],
                        "TRUE" if Decimal(soc) == sn["lower_cost"] else "FALSE",
                        "TRUE" if (1000 * (bks - soc) < bks) else "FALSE",
                    ]
                )
                count += 1
    return raw_hasher.hexdigest(), sha256_file(out_gz_path), count


def verify_submit_batches(root: str, cpp_bin: str, td: str) -> Dict[str, Any]:
    bench_dir = os.path.join(root, "benchmarks")
    out: Dict[str, Any] = {}

    b1 = os.path.join(root, "submit", "ainders_mapf_batch1_pilot_25.csv")
    proc1 = run_cmd([cpp_bin, "--verify-csv", b1, "--bench-dir", bench_dir, "--strict-rle"], check=True)
    out["submit/ainders_mapf_batch1_pilot_25.csv"] = {
        "sha256": sha256_file(b1),
        "status": proc1.stdout.strip(),
    }

    b2_gz = os.path.join(root, "submit", "ainders_mapf_batch2_1407_twomachine.csv.gz")
    b2_tmp = os.path.join(td, "submit_batch2.csv")
    try:
        with gzip.open(b2_gz, "rb") as src, open(b2_tmp, "wb") as dst:
            shutil.copyfileobj(src, dst, length=1 << 20)
        proc2 = run_cmd([cpp_bin, "--verify-csv", b2_tmp, "--bench-dir", bench_dir, "--strict-rle"], check=True)
    finally:
        if os.path.exists(b2_tmp):
            os.remove(b2_tmp)
    out["submit/ainders_mapf_batch2_1407_twomachine.csv.gz"] = {
        "sha256": sha256_file(b2_gz),
        "status": proc2.stdout.strip(),
    }
    return out


def main() -> int:
    ap = argparse.ArgumentParser(description="Run full offline verification and emit replay receipt JSON")
    ap.add_argument("--root", default=".", help="Release root directory")
    ap.add_argument("--out-receipt", required=True, help="Output path for replay receipt JSON")
    ap.add_argument("--out-winning-csv-gz", required=True, help="Output path for canonical winning_keys.csv.gz")
    ap.add_argument(
        "--compare-expected",
        default=None,
        help="Optional path to expected replay_receipt.expected.json; fails on any canonical mismatch",
    )
    args = ap.parse_args()

    t0 = time.monotonic()
    root = os.path.abspath(args.root)

    print("=== Step A: Tracker snapshot extractor self-test & deterministic rebuild ===", flush=True)
    if run_tracker_selftest() != 0:
        raise RuntimeError("Tracker snapshot extractor self-test failed")

    shipped_snap_csv = os.path.join(root, "tracker", "tracker_snapshot.csv")
    if not os.path.isfile(shipped_snap_csv):
        raise FileNotFoundError(f"Missing shipped tracker_snapshot.csv: {shipped_snap_csv}")
    shipped_snap_sha = sha256_file(shipped_snap_csv)
    if shipped_snap_sha != EXPECTED_CSV_SHA256:
        raise RuntimeError(
            f"Shipped tracker_snapshot.csv SHA-256 mismatch: {shipped_snap_sha} != {EXPECTED_CSV_SHA256}"
        )

    with tempfile.TemporaryDirectory(prefix="mapf_verify_run_") as td:
        rebuilt_snap_csv = os.path.join(td, "rebuilt_tracker_snapshot.csv")
        snap_build = build_snapshot(
            os.path.join(root, "tracker", "raw_2026-12-02"),
            rebuilt_snap_csv,
            verify_expected=True,
        )
        assert snap_build["csv_sha256"] == shipped_snap_sha == EXPECTED_CSV_SHA256
        os.remove(rebuilt_snap_csv)
        print(
            f"  tracker_snapshot.csv deterministically rebuilt & matched: "
            f"{snap_build['total_rows']} rows, sha256={shipped_snap_sha}",
            flush=True,
        )

        # Load verified snapshot
        snap = load_tracker_snapshot(shipped_snap_csv)

        # Verify preserved Dec 5 re-diff artifacts
        rediff_full_path = os.path.join(
            root, "tracker", "rediff_2026-12-05", "v11_full_4map_rediff_replay_2026-12-05.json"
        )
        rediff_mb_path = os.path.join(
            root, "tracker", "rediff_2026-12-05", "v11_macbook_rediff_replay_2026-12-05.json"
        )
        with open(rediff_full_path, "r", encoding="utf-8") as f:
            rediff_full = json.load(f)
        rediff_info = {
            "snapshot_utc": rediff_full["live_tracker_date_utc"],
            "generated_utc": rediff_full["generated_utc"],
            "identical_to_2026_12_02_all_4_maps": rediff_full["live_tracker_identical_to_dec02_all_4_maps"],
            "surviving_strict_bks_beats": rediff_full["full_4map_rediff_totals"]["surviving_strict_bks_beats"],
            "exact_soc_eq_lb_total": rediff_full["full_4map_rediff_totals"]["exact_soc_eq_lb_total"],
            "total_soc_reduction": rediff_full["full_4map_rediff_totals"]["total_soc_reduction"],
            "full_report_sha256": sha256_file(rediff_full_path),
            "macbook_report_sha256": sha256_file(rediff_mb_path),
        }

        print("=== Step B: Compile C++17 verifier & run built-in self-tests ===", flush=True)
        cxx = find_cxx_compiler()
        cpp_src = os.path.join(root, "code", "verifier.cpp")
        py_src = os.path.join(root, "code", "verify_mapf.py")
        cpp_bin = os.path.join(td, "mapf_verify")
        compile_cmd = [cxx, "-O3", "-std=c++17", "-Wall", "-Wextra", "-Werror", cpp_src, "-o", cpp_bin]
        run_cmd(compile_cmd, check=True)
        cpp_bin_sha = sha256_file(cpp_bin)
        print(f"  Compiled C++17 verifier cleanly with {cxx} (binary sha256={cpp_bin_sha[:16]}...)", flush=True)

        p_cpp_st = run_cmd([cpp_bin, "--selftest"], check=True)
        print(f"  C++17 selftest: {p_cpp_st.stdout.strip()}", flush=True)
        p_py_st = run_cmd([sys.executable, py_src, "--selftest"], check=True)
        print(f"  Python selftest: {p_py_st.stdout.strip()}", flush=True)

        print("=== Step C: Real-data positive & negative rejection controls ===", flush=True)
        neg_controls = run_negative_controls(root, cpp_bin, snap)
        print(f"  All {len(neg_controls)} real-data controls passed/rejected as expected.", flush=True)

        print("=== Step D: Full offline C++17 replay of all 266 plan archives (one at a time) ===", flush=True)
        studio_archives = sorted(
            os.path.relpath(p, root).replace(os.sep, "/")
            for p in glob.glob(os.path.join(root, "data", "studio_10x20", "*.csv.gz"))
        )
        macbook_archives = sorted(
            os.path.relpath(p, root).replace(os.sep, "/")
            for p in glob.glob(os.path.join(root, "data", "macbook_20x40", "*.csv.gz"))
        )
        if len(studio_archives) != EXPECTED_STUDIO_ARCHIVES:
            raise RuntimeError(f"Expected {EXPECTED_STUDIO_ARCHIVES} Studio archives, found {len(studio_archives)}")
        if len(macbook_archives) != EXPECTED_MACBOOK_ARCHIVES:
            raise RuntimeError(f"Expected {EXPECTED_MACBOOK_ARCHIVES} MacBook archives, found {len(macbook_archives)}")

        st_rows, st_pass, st_rej, st_winners, st_cov = replay_archive_one_by_one(
            root, cpp_bin, studio_archives, td, progress_every=25
        )
        mb_rows, mb_pass, mb_rej, mb_winners, mb_cov = replay_archive_one_by_one(
            root, cpp_bin, macbook_archives, td, progress_every=25
        )

        # Combine winners (disjoint map sets verified explicitly)
        overlap = set(st_winners.keys()) & set(mb_winners.keys())
        if overlap:
            raise RuntimeError(f"Unexpected key overlap between Studio and MacBook archives: {len(overlap)}")
        winners: Dict[Tuple[str, str, int, int], Dict[str, Any]] = {}
        winners.update(st_winners)
        winners.update(mb_winners)

        if st_rows != EXPECTED_STUDIO_ROWS or len(st_winners) != EXPECTED_STUDIO_UNIQUE:
            raise RuntimeError(f"Studio replay count mismatch: rows={st_rows}, unique={len(st_winners)}")
        if mb_rows != EXPECTED_MACBOOK_ROWS or len(mb_winners) != EXPECTED_MACBOOK_UNIQUE:
            raise RuntimeError(f"MacBook replay count mismatch: rows={mb_rows}, unique={len(mb_winners)}")
        if (st_rows + mb_rows) != EXPECTED_TOTAL_PLAN_ROWS or len(winners) != EXPECTED_TOTAL_UNIQUE:
            raise RuntimeError(f"Combined replay count mismatch: rows={st_rows+mb_rows}, unique={len(winners)}")

        print("=== Step E: Replaying submit/ batches separately ===", flush=True)
        submit_replay = verify_submit_batches(root, cpp_bin, td)
        for k, v in submit_replay.items():
            print(f"  {k}: {v['status']}", flush=True)

        print("=== Step F: Computing exact tracker comparison statistics from replayed winners ===", flush=True)
        stats = compute_statistics(winners, snap)
        print(
            f"  Unique winners={stats['comparison_denominator_unique_prefixes']} | "
            f"median gap to LB={stats['median_gap_to_lb_pct']:.4f}% (median abs={stats['median_abs_gap_to_lb']}) | "
            f"total SOC reduction={stats['total_soc_reduction']} | LB ties={stats['lb_ties']} | "
            f"prior 2022 BKS={stats['prior_bks_dated_2022']} | gains <0.1%={stats['gain_under_0_1_pct_count']} ({stats['gain_under_0_1_pct_share']}%)",
            flush=True,
        )

        print("=== Step G: Independent Python cross-check sample (code/verify_mapf.py) ===", flush=True)
        sample_items = select_python_crosscheck_sample(winners, snap)
        py_sample_results = run_python_crosscheck(root, sample_items, winners, snap, td)

        print("=== Step H: Writing canonical winning-keys index & replay receipt ===", flush=True)
        win_raw_sha, win_gz_sha, win_count = write_winning_keys_csv_gz(args.out_winning_csv_gz, winners, snap)
        assert win_count == EXPECTED_TOTAL_UNIQUE

        # Compute benchmark & archive manifest digest summary
        bench_map_hashes = {
            os.path.basename(p): sha256_file(p)
            for p in sorted(glob.glob(os.path.join(root, "benchmarks", "maps", "*.map")))
        }
        scen_even_count = len(glob.glob(os.path.join(root, "benchmarks", "scen-even", "*.scen")))
        scen_rand_count = len(glob.glob(os.path.join(root, "benchmarks", "scen-random", "*.scen")))
        if len(bench_map_hashes) != 4 or scen_even_count != 100 or scen_rand_count != 100:
            raise RuntimeError(
                f"Benchmark file count mismatch: maps={len(bench_map_hashes)}, even={scen_even_count}, random={scen_rand_count}"
            )

        canonical_results = {
            "receipt_schema_version": "1.1.0",
            "release_version": "1.1.0",
            "input_and_verifier_hashes": {
                "verifier_cpp_sha256": sha256_file(cpp_src),
                "verify_mapf_py_sha256": sha256_file(py_src),
                "build_tracker_snapshot_py_sha256": sha256_file(
                    os.path.join(root, "code", "build_tracker_snapshot.py")
                ),
                "tracker_snapshot_csv_sha256": shipped_snap_sha,
                "tracker_raw_json_sha256": {
                    fn: EXPECTED_RAW_FILES[fn]["sha256"] for fn in sorted(EXPECTED_RAW_FILES)
                },
                "benchmark_maps_sha256": bench_map_hashes,
                "benchmark_scen_even_count": scen_even_count,
                "benchmark_scen_random_count": scen_rand_count,
            },
            "controls": {
                "tracker_snapshot_extractor_selftest": "PASS",
                "cpp17_verifier_selftest": "PASS",
                "python_verifier_selftest": "PASS",
                "real_data_positive_and_negative_controls": neg_controls,
            },
            "full_cpp17_corpus_replay": {
                "scope_declaration": (
                    "Every single row across all 266 gzipped plan archives in data/studio_10x20/ (100 files) "
                    "and data/macbook_20x40/ (166 files) was decompressed one file at a time and verified via "
                    "compiled C++17 mapf_verify --verify-csv --bench-dir benchmarks --strict-rle before "
                    "selecting the lowest feasible recomputed SOC per unique (map_name, scen_type, type_id, agent_count) key. "
                    "Duplicate progressive rounds in data/macbook_20x40/ are treated as verified alternative candidate plans."
                ),
                "archives_expected": EXPECTED_STUDIO_ARCHIVES + EXPECTED_MACBOOK_ARCHIVES,
                "archives_observed": len(studio_archives) + len(macbook_archives),
                "studio_10x20": {
                    "archives": len(studio_archives),
                    "expected_rows": EXPECTED_STUDIO_ROWS,
                    "observed_rows": st_rows,
                    "passed_rows": st_pass,
                    "rejected_rows": st_rej,
                    "skipped_rows": 0,
                    "expected_unique_keys": EXPECTED_STUDIO_UNIQUE,
                    "observed_unique_keys": len(st_winners),
                    "maps_covered": st_cov["maps"],
                    "scenarios_covered": st_cov["scenario_count"],
                },
                "macbook_20x40": {
                    "archives": len(macbook_archives),
                    "expected_rows": EXPECTED_MACBOOK_ROWS,
                    "observed_rows": mb_rows,
                    "passed_rows": mb_pass,
                    "rejected_rows": mb_rej,
                    "skipped_rows": 0,
                    "expected_unique_keys": EXPECTED_MACBOOK_UNIQUE,
                    "observed_unique_keys": len(mb_winners),
                    "maps_covered": mb_cov["maps"],
                    "scenarios_covered": mb_cov["scenario_count"],
                },
                "combined": {
                    "expected_rows": EXPECTED_TOTAL_PLAN_ROWS,
                    "observed_rows": st_rows + mb_rows,
                    "passed_rows": st_pass + mb_pass,
                    "rejected_rows": st_rej + mb_rej,
                    "skipped_rows": 0,
                    "expected_unique_keys": EXPECTED_TOTAL_UNIQUE,
                    "observed_unique_keys": len(winners),
                    "maps_covered": sorted(set(st_cov["maps"]) | set(mb_cov["maps"])),
                    "scenarios_covered": st_cov["scenario_count"] + mb_cov["scenario_count"],
                },
            },
            "per_key_winning_rows_index": {
                "filename": os.path.basename(args.out_winning_csv_gz),
                "unique_keys": win_count,
                "uncompressed_csv_sha256": win_raw_sha,
            },
            "submit_batches_replay": submit_replay,
            "frozen_2026_12_02_tracker_comparison": stats,
            "later_2026_12_05_rediff_snapshot": rediff_info,
            "independent_python_crosscheck_sample": {
                "scope_note": (
                    "Independent pure-Python cross-check sample (distinct from the full 144,919-row C++17 corpus replay). "
                    "Covers all 4 maps, both scenario types (even and random) on every map, largest k per map, "
                    "the 4 audit baseline keys, and all 6 SOC == LB ties."
                ),
                "sample_count": len(py_sample_results),
                "passed_count": len(py_sample_results),
                "failed_count": 0,
                "entries": py_sample_results,
            },
            "official_tracker_api_status": {
                "status": "api_key_pending",
                "submitted": 0,
                "accepted": 0,
                "superseded": 0,
                "rejected": 0,
                "note": "Official tracker.pathfinding.ai submission API key is pending. Offline feasibility replay and dated snapshot beats do not establish live leaderboard acceptance.",
            },
        }

        receipt = {
            "canonical_results": canonical_results,
            "runtime_metadata": {
                "generated_utc": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
                "platform": platform.platform(),
                "machine": platform.machine(),
                "python_version": platform.python_version(),
                "cxx_compiler": cxx,
                "compiled_cpp_binary_sha256": cpp_bin_sha,
                "generated_winning_keys_csv_gz_sha256": win_gz_sha,
                "elapsed_seconds": round(time.monotonic() - t0, 2),
            },
        }

        os.makedirs(os.path.dirname(os.path.abspath(args.out_receipt)), exist_ok=True)
        with open(args.out_receipt, "w", encoding="utf-8", newline="\n") as f:
            json.dump(receipt, f, indent=2)
            f.write("\n")

        if args.compare_expected:
            with open(args.compare_expected, "r", encoding="utf-8") as f:
                expected_doc = json.load(f)
            expected_canonical = expected_doc.get("canonical_results", expected_doc)
            if canonical_results != expected_canonical:
                # Print compact diff
                got_s = json.dumps(canonical_results, indent=2, sort_keys=True)
                exp_s = json.dumps(expected_canonical, indent=2, sort_keys=True)
                raise RuntimeError(
                    "Canonical replay receipt MISMATCH vs expected report!\n"
                    f"Expected length={len(exp_s)}, Observed length={len(got_s)}"
                )
            print(f"  EXACT DETERMINISTIC MATCH vs {args.compare_expected}!", flush=True)

        print(
            f"FULL OFFLINE VERIFICATION PASS in {receipt['runtime_metadata']['elapsed_seconds']}s: "
            f"{st_pass + mb_pass}/{EXPECTED_TOTAL_PLAN_ROWS} rows replayed, "
            f"{len(winners)} unique winning plans, {len(py_sample_results)} Python cross-checks OK.",
            flush=True,
        )
    return 0


if __name__ == "__main__":
    sys.exit(main())
