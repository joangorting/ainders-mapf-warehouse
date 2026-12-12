#!/usr/bin/env bash
set -euo pipefail

HERE="$(cd "$(dirname "$0")" && pwd)"
cd "$HERE"

if command -v shasum >/dev/null 2>&1; then
    SHA256_CHECK=(shasum -a 256 -c)
elif command -v sha256sum >/dev/null 2>&1; then
    SHA256_CHECK=(sha256sum -c)
else
    echo "ERROR: Neither shasum nor sha256sum is available." >&2
    exit 1
fi

echo "=== 1. Verifying top-level SHA256SUMS.txt ==="
"${SHA256_CHECK[@]}" SHA256SUMS.txt >/dev/null
echo "SHA256SUMS.txt: ALL $(wc -l < SHA256SUMS.txt | tr -d ' ') FILES OK"

echo "=== 2. Verifying submit/SHA256SUMS.txt ==="
(cd submit && "${SHA256_CHECK[@]}" SHA256SUMS.txt >/dev/null)
echo "submit/SHA256SUMS.txt: ALL $(wc -l < submit/SHA256SUMS.txt | tr -d ' ') FILES OK"

echo "=== 3. Running full offline C++17 corpus replay, controls, tracker join, and Python cross-check ==="
TMP_OUT="$(mktemp -d "${TMPDIR:-/tmp}/ainders_mapf_v11_verify.XXXXXX")"
cleanup() {
    rm -rf "$TMP_OUT"
}
trap cleanup EXIT

RECEIPT_OUT="$HERE/replay_receipt.local.json"
if [ "${1:-}" = "--receipt-out" ] && [ -n "${2:-}" ]; then
    RECEIPT_OUT="$2"
fi

NICE_PREFIX=()
if command -v nice >/dev/null 2>&1; then
    NICE_PREFIX=(nice -n 10)
fi

"${NICE_PREFIX[@]}" python3 -B "$HERE/code/run_full_verification.py" \
    --root "$HERE" \
    --out-receipt "$RECEIPT_OUT" \
    --out-winning-csv-gz "$TMP_OUT/winning_keys.csv.gz" \
    --compare-expected "$HERE/reports/replay_receipt.expected.json"

echo "=== 4. Cross-checking shipped reports/winning_keys.csv.gz uncompressed content ==="
python3 -B - "$HERE/reports/winning_keys.csv.gz" "$TMP_OUT/winning_keys.csv.gz" <<'PY'
import gzip, hashlib, sys

def raw_sha(path):
    h = hashlib.sha256()
    with gzip.open(path, "rb") as f:
        while True:
            chunk = f.read(1 << 20)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest()

s_ship = raw_sha(sys.argv[1])
s_new = raw_sha(sys.argv[2])
assert s_ship == s_new, f"Shipped winning_keys.csv.gz mismatch: {s_ship} != {s_new}"
print(f"WINNING KEYS INDEX MATCH: uncompressed sha256={s_ship}")
PY

echo "=== ALL OFFLINE VERIFICATION CHECKS PASSED ==="
echo "Runtime replay receipt written to: $RECEIPT_OUT"
