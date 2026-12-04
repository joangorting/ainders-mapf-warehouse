#!/usr/bin/env bash
set -euo pipefail
HERE="$(cd "$(dirname "$0")" && pwd)"
cd "$HERE"

echo "=== 1. Verifying SHA256SUMS.txt ==="
shasum -a 256 -c SHA256SUMS.txt >/dev/null
echo "SHA256SUMS.txt: ALL $(wc -l < SHA256SUMS.txt | tr -d ' ') FILES OK"

echo "=== 2. Running verify_mapf.py --selftest (1 positive + RLE + 4 negative controls) ==="
python3 code/verify_mapf.py --selftest

echo "=== 3. Auditing exact packaged unique instance counts ==="
python3 - <<'PY'
import csv, glob, gzip, sys

def audit(pattern):
    seen = set()
    rows = 0
    by_map = {}
    for fp in sorted(glob.glob(pattern)):
        with gzip.open(fp, "rt", encoding="utf-8", errors="replace") as f:
            r = csv.reader(f)
            next(r, None)
            for row in r:
                if len(row) < 4:
                    continue
                rows += 1
                key = (row[0], row[1], row[2], row[3])
                if key not in seen:
                    seen.add(key)
                    by_map[row[0]] = by_map.get(row[0], 0) + 1
    return len(seen), rows, by_map

st_u, st_r, st_m = audit("data/studio_10x20/*.csv.gz")
mb_u, mb_r, mb_m = audit("data/macbook_20x40/*.csv.gz")
total_u = st_u + mb_u
print(f"Studio 10x20:  {st_u} unique ({st_r} rows) -> {st_m}")
print(f"MacBook 20x40: {mb_u} unique ({mb_r} rows) -> {mb_m}")
print(f"Combined unique verified improvements: {total_u}")
assert st_u == 44477, f"Expected 44477 studio unique, got {st_u}"
assert mb_u == 59750, f"Expected 59750 macbook unique, got {mb_u}"
assert total_u == 104227, f"Expected 104227 total unique, got {total_u}"
print("EXACT COUNT AUDIT: PASS (104,227 unique verified improvements)")
PY
