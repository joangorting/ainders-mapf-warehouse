#!/usr/bin/env python3
"""
Deterministic extractor from frozen tracker.pathfinding.ai JSON exports to tracker_snapshot.csv.

Snapshot provenance:
  - Source API: https://fe2410d1.pathfinding.ai/api/instance/download/map/<object_id>
  - Frozen snapshot UTC: 2026-12-02T21:32:41Z
  - Output schema: map_name,scen_type,type_id,agent_count,lower_cost,bks,lower_date,bks_date
  - Encoding: UTF-8 without BOM, comma delimiter, QUOTE_MINIMAL, LF terminator on every row
  - Sort order: (map_name, scen_type, int(type_id), int(agent_count))
"""

import argparse
import csv
import datetime
import hashlib
import json
import math
import os
import sys
import tempfile
from decimal import Decimal, InvalidOperation
from typing import Any, Dict, List, Tuple

EXPECTED_RAW_FILES: Dict[str, Dict[str, Any]] = {
    "warehouse-10-20-10-2-1.json": {
        "object_id": "63761f255d814f08ecdbf3b4",
        "rows": 32493,
        "sha256": "4304b857d4686acca83088619d6bd80a7ec6c323c5c20867ef9ea27cf39ff453",
    },
    "warehouse-10-20-10-2-2.json": {
        "object_id": "63761f265d814f08ecdbf3b9",
        "rows": 37230,
        "sha256": "e2a7450a0b06cb8c74cd00f55f8a765291ea04e1bd4cd972824ad9ecdbcaf5a9",
    },
    "warehouse-20-40-10-2-1.json": {
        "object_id": "63761f255d814f08ecdbf3b0",
        "rows": 47730,
        "sha256": "1efd3890df685f53fdba0b000edb2fa0873f1c3368e73e48b87de77271886480",
    },
    "warehouse-20-40-10-2-2.json": {
        "object_id": "63761f255d814f08ecdbf3b5",
        "rows": 49990,
        "sha256": "a85ec8837ffedafc6e05605478554eb32501155e5413717c8eb2ff84589a9a91",
    },
}

EXPECTED_TOTAL_ROWS = 167443
EXPECTED_CSV_SHA256 = "98ab0a8660c7ef95f9bef8e8bc1294b6fbddcd5517c4948f277635e0cb321085"

CSV_HEADER = [
    "map_name",
    "scen_type",
    "type_id",
    "agent_count",
    "lower_cost",
    "bks",
    "lower_date",
    "bks_date",
]

UNKNOWN_SENTINELS = {"unknown", "n/a", "na"}


def sha256_file(path: str) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        while True:
            chunk = f.read(1 << 20)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest()


def validate_date_str(raw: Any, field_name: str, key: Tuple[str, str, int, int]) -> str:
    if raw is None or raw == "":
        return "UNKNOWN"
    if not isinstance(raw, str):
        raise ValueError(f"Non-string {field_name} for {key}: {raw!r}")
    s = raw.strip()
    if s.lower() in UNKNOWN_SENTINELS:
        return raw
    # Accept ISO YYYY-MM-DD
    if len(s) == 10 and s[4] == "-" and s[7] == "-":
        try:
            datetime.datetime.strptime(s, "%Y-%m-%d")
            return raw
        except ValueError as exc:
            raise ValueError(f"Unparseable ISO {field_name} for {key}: {raw!r}") from exc
    # Accept JS Date.toString() UTC format observed in tracker responses
    js_suffix = " GMT+0000 (Coordinated Universal Time)"
    if s.endswith(js_suffix):
        prefix = s[: -len(js_suffix)]
        try:
            datetime.datetime.strptime(prefix, "%a %b %d %Y %H:%M:%S")
            return raw
        except ValueError as exc:
            raise ValueError(f"Unparseable JS UTC {field_name} for {key}: {raw!r}") from exc
    # Accept ISO-8601 UTC timestamp with Z
    if s.endswith("Z") and "T" in s:
        try:
            datetime.datetime.strptime(s, "%Y-%m-%dT%H:%M:%SZ")
            return raw
        except ValueError as exc:
            raise ValueError(f"Unparseable ISO-8601 {field_name} for {key}: {raw!r}") from exc
    raise ValueError(f"Unparseable {field_name} for {key}: {raw!r}")


def parse_bound(raw: Any, field_name: str, key: Tuple[str, str, int, int], require_int: bool) -> Tuple[Any, Decimal]:
    if raw is None or raw == "":
        raise ValueError(f"Missing {field_name} for {key}")
    if isinstance(raw, bool):
        raise ValueError(f"Boolean {field_name} for {key}: {raw!r}")
    if isinstance(raw, int):
        if raw < 0:
            raise ValueError(f"Negative {field_name} for {key}: {raw!r}")
        return raw, Decimal(raw)
    if isinstance(raw, float):
        if require_int or not math.isfinite(raw) or raw < 0:
            raise ValueError(f"Invalid float {field_name} for {key}: {raw!r}")
        return raw, Decimal(str(raw))
    if isinstance(raw, str):
        s = raw.strip()
        if s.lower() in UNKNOWN_SENTINELS:
            raise ValueError(f"Unknown {field_name} for {key}: {raw!r}")
        try:
            d = Decimal(s)
        except InvalidOperation as exc:
            raise ValueError(f"Non-numeric {field_name} for {key}: {raw!r}") from exc
        if not d.is_finite() or d < 0:
            raise ValueError(f"Invalid numeric {field_name} for {key}: {raw!r}")
        if require_int and d != int(d):
            raise ValueError(f"Non-integer {field_name} for {key}: {raw!r}")
        return raw, d
    raise ValueError(f"Unsupported type for {field_name} at {key}: {raw!r}")


def build_snapshot(
    raw_dir: str,
    out_csv: str,
    verify_expected: bool = True,
) -> Dict[str, Any]:
    rows: List[Tuple[str, str, int, int, Any, Any, str, str]] = []
    seen_keys = set()
    raw_hashes: Dict[str, str] = {}
    raw_counts: Dict[str, int] = {}

    file_names = sorted(EXPECTED_RAW_FILES.keys()) if verify_expected else sorted(
        f for f in os.listdir(raw_dir) if f.endswith(".json")
    )
    if not file_names:
        raise ValueError(f"No JSON files found in {raw_dir}")

    for fn in file_names:
        fp = os.path.join(raw_dir, fn)
        if not os.path.isfile(fp):
            raise FileNotFoundError(f"Missing required tracker raw JSON: {fp}")
        digest = sha256_file(fp)
        raw_hashes[fn] = digest
        if verify_expected:
            exp = EXPECTED_RAW_FILES[fn]
            if digest != exp["sha256"]:
                raise ValueError(
                    f"Raw JSON SHA-256 mismatch for {fn}: got {digest}, expected {exp['sha256']}"
                )
        map_name = os.path.splitext(fn)[0]
        with open(fp, "r", encoding="utf-8") as f:
            data = json.load(f)
        if not isinstance(data, list):
            raise ValueError(f"Expected JSON list in {fn}")
        raw_counts[fn] = len(data)
        if verify_expected and len(data) != EXPECTED_RAW_FILES[fn]["rows"]:
            raise ValueError(
                f"Raw JSON row count mismatch for {fn}: got {len(data)}, expected {EXPECTED_RAW_FILES[fn]['rows']}"
            )
        for idx, rec in enumerate(data):
            if not isinstance(rec, dict):
                raise ValueError(f"Non-object row {idx} in {fn}")
            st = rec.get("scen_type")
            if st not in ("even", "random"):
                raise ValueError(f"Invalid scen_type at {fn}[{idx}]: {st!r}")
            tid = rec.get("type_id")
            ag = rec.get("agents")
            if isinstance(tid, bool) or not isinstance(tid, int) or tid < 1:
                raise ValueError(f"Invalid type_id at {fn}[{idx}]: {tid!r}")
            if isinstance(ag, bool) or not isinstance(ag, int) or ag < 1:
                raise ValueError(f"Invalid agents at {fn}[{idx}]: {ag!r}")
            key = (map_name, st, tid, ag)
            if key in seen_keys:
                raise ValueError(f"Duplicate tracker key detected: {key}")
            seen_keys.add(key)

            lc_raw = rec.get("lower_cost")
            sc_raw = rec.get("solution_cost")
            if lc_raw is None or lc_raw == "":
                lc_out: Any = "UNKNOWN"
                lc_dec = None
            else:
                lc_out, lc_dec = parse_bound(lc_raw, "lower_cost", key, require_int=False)

            if sc_raw is None or sc_raw == "":
                sc_out: Any = "UNKNOWN"
                sc_dec = None
            else:
                sc_out, sc_dec = parse_bound(sc_raw, "solution_cost", key, require_int=True)

            if verify_expected and (lc_dec is None or sc_dec is None):
                raise ValueError(f"Missing bound in frozen snapshot at {key}")
            if lc_dec is not None and sc_dec is not None and lc_dec > sc_dec:
                raise ValueError(f"Inconsistent tracker bounds at {key}: lower_cost={lc_dec} > bks={sc_dec}")

            ld_out = validate_date_str(rec.get("lower_date"), "lower_date", key)
            sd_out = validate_date_str(rec.get("solution_date"), "solution_date", key)

            rows.append((map_name, st, tid, ag, lc_out, sc_out, ld_out, sd_out))

    rows.sort(key=lambda r: (r[0], r[1], r[2], r[3]))

    os.makedirs(os.path.dirname(os.path.abspath(out_csv)), exist_ok=True)
    with open(out_csv, "w", encoding="utf-8", newline="") as f:
        w = csv.writer(f, delimiter=",", quoting=csv.QUOTE_MINIMAL, lineterminator="\n")
        w.writerow(CSV_HEADER)
        w.writerows(rows)

    csv_sha = sha256_file(out_csv)
    if verify_expected:
        if len(rows) != EXPECTED_TOTAL_ROWS:
            raise ValueError(f"Expected {EXPECTED_TOTAL_ROWS} rows, wrote {len(rows)}")
        if csv_sha != EXPECTED_CSV_SHA256:
            raise ValueError(
                f"tracker_snapshot.csv SHA-256 mismatch: got {csv_sha}, expected {EXPECTED_CSV_SHA256}"
            )

    return {
        "total_rows": len(rows),
        "csv_sha256": csv_sha,
        "raw_hashes": raw_hashes,
        "raw_counts": raw_counts,
    }


def run_selftest() -> int:
    with tempfile.TemporaryDirectory(prefix="tracker_snap_selftest_") as td:
        # 1. Duplicate key must be rejected
        d1 = os.path.join(td, "dup")
        os.makedirs(d1)
        dup_rec = {
            "scen_type": "even",
            "type_id": 1,
            "agents": 1,
            "lower_cost": 10,
            "lower_date": "2022-11-18",
            "solution_cost": 12,
            "solution_date": "2022-11-18",
        }
        with open(os.path.join(d1, "warehouse-test.json"), "w", encoding="utf-8") as f:
            json.dump([dup_rec, dup_rec], f)
        try:
            build_snapshot(d1, os.path.join(td, "out1.csv"), verify_expected=False)
            print("FAIL: duplicate key was NOT rejected", file=sys.stderr)
            return 1
        except ValueError as e:
            assert "Duplicate tracker key" in str(e), str(e)

        # 2. Unparseable date must be rejected
        d2 = os.path.join(td, "baddate")
        os.makedirs(d2)
        bad_rec = dict(dup_rec, solution_date="not-a-valid-date")
        with open(os.path.join(d2, "warehouse-test.json"), "w", encoding="utf-8") as f:
            json.dump([bad_rec], f)
        try:
            build_snapshot(d2, os.path.join(td, "out2.csv"), verify_expected=False)
            print("FAIL: unparseable date was NOT rejected", file=sys.stderr)
            return 1
        except ValueError as e:
            assert "Unparseable" in str(e), str(e)

        # 3. Inconsistent bounds (LB > BKS) must be rejected
        d3 = os.path.join(td, "badbounds")
        os.makedirs(d3)
        bad_b = dict(dup_rec, lower_cost=20, solution_cost=12)
        with open(os.path.join(d3, "warehouse-test.json"), "w", encoding="utf-8") as f:
            json.dump([bad_b], f)
        try:
            build_snapshot(d3, os.path.join(td, "out3.csv"), verify_expected=False)
            print("FAIL: LB > BKS was NOT rejected", file=sys.stderr)
            return 1
        except ValueError as e:
            assert "Inconsistent tracker bounds" in str(e), str(e)

        # 4. Unknown source values preserved explicitly when verify_expected=False
        d4 = os.path.join(td, "unknown")
        os.makedirs(d4)
        unk = dict(dup_rec, lower_cost=None, solution_cost=None, lower_date=None, solution_date=None)
        with open(os.path.join(d4, "warehouse-test.json"), "w", encoding="utf-8") as f:
            json.dump([unk], f)
        out4 = os.path.join(td, "out4.csv")
        build_snapshot(d4, out4, verify_expected=False)
        with open(out4, "r", encoding="utf-8") as f:
            lines = [ln.strip() for ln in f]
        assert lines[1] == "warehouse-test,even,1,1,UNKNOWN,UNKNOWN,UNKNOWN,UNKNOWN", lines

        # 5. Raw SHA-256 mismatch must be rejected when verify_expected=True
        d5 = os.path.join(td, "badsha")
        os.makedirs(d5)
        for fn in EXPECTED_RAW_FILES:
            with open(os.path.join(d5, fn), "w", encoding="utf-8") as f:
                f.write("[]")
        try:
            build_snapshot(d5, os.path.join(td, "out5.csv"), verify_expected=True)
            print("FAIL: mismatched raw JSON SHA-256 was NOT rejected", file=sys.stderr)
            return 1
        except ValueError as e:
            assert "SHA-256 mismatch" in str(e), str(e)

    print("TRACKER SNAPSHOT SELFTEST PASS: duplicate key, unparseable date, LB>BKS, explicit UNKNOWN preservation, and raw SHA-256 mismatch controls OK.")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description="Build frozen tracker_snapshot.csv from raw tracker JSON responses")
    ap.add_argument("--raw-dir", help="Directory containing the four warehouse-*.json tracker responses")
    ap.add_argument("--out-csv", help="Output path for tracker_snapshot.csv")
    ap.add_argument("--no-verify-expected", action="store_true", help="Skip frozen Dec 2 SHA-256/count checks")
    ap.add_argument("--selftest", action="store_true", help="Run negative/positive controls for snapshot extractor")
    args = ap.parse_args()

    if args.selftest:
        return run_selftest()
    if not args.raw_dir or not args.out_csv:
        ap.error("--raw-dir and --out-csv are required unless --selftest is given")

    res = build_snapshot(args.raw_dir, args.out_csv, verify_expected=not args.no_verify_expected)
    print(
        f"TRACKER SNAPSHOT OK: rows={res['total_rows']} sha256={res['csv_sha256']}"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
