# Release Notes — `ainders-mapf-warehouse` `v1.1.0`

**Date:** 2026-12-08  
**Research Lead:** Anders Houlberg ([Ainders](https://www.ainders.dk), `anders@ainders.dk`)  
**Contributors:** Joan, Anton, and Gemini — Published by **Ainders** (`ainders.dk`)  
**Target Zenodo Concept DOI:** [`10.5281/zenodo.24815736`](https://doi.org/10.5281/zenodo.24815736) (supersedes `v1.0.0` at [`10.5281/zenodo.24815737`](https://doi.org/10.5281/zenodo.24815737) upon publication)

## What Changed from `v1.0.0` to `v1.1.0`

Version `1.1.0` upgrades the release from checksum + count checks to a **complete, self-contained, offline-verifiable package** that reproduces every feasibility check, tracker comparison, and headline statistic from a fresh extraction without network access:

1. **Frozen Tracker Snapshot Bundled & Deterministically Verified (`tracker/`):**
   - Ships all four raw `2026-12-02T21:32:41Z` `tracker.pathfinding.ai` JSON exports (`167,443` total rows) with exact source URLs, map object IDs, and SHA-256 digests.
   - Ships deterministic extractor `code/build_tracker_snapshot.py` and generated `tracker/tracker_snapshot.csv` (`167,443` rows + header, exact SHA-256 `98ab0a8660c7ef95f9bef8e8bc1294b6fbddcd5517c4948f277635e0cb321085`), preserving source `lower_date` and `bks_date` fields verbatim.
   - Preserves the separate `2026-12-05T20:33:15Z` live tracker re-diff reports under `tracker/rediff_2026-12-05/` with their own UTC timestamps and SHA-256 hashes (confirming byte-for-byte identical raw responses on all four maps).

2. **Full Offline MovingAI Benchmark Kit Shipped (`benchmarks/`):**
   - Ships all 4 verbatim MovingAI `.map` grids and all 200 `.scen` scenario files (`25` `even` + `25` `random` per map) with provenance and MovingAI attribution notices (`benchmarks/PROVENANCE.md`).

3. **Hardened C++17 & Python Verifiers + Full 144,919-Row Corpus Replay (`verify_all.sh`):**
   - `code/verifier.cpp` compiles cleanly under `-O3 -std=c++17 -Wall -Wextra -Werror` and now strictly requires all 7 packaged plan columns, a nonnegative integer `solution_cost` (rejecting missing or malformed costs), an explicit `TRUE`/`FALSE` `flip_up_down` orientation, and strict RLE (`--strict-rle`).
   - `./verify_all.sh` decompresses and replays all **266 gzipped plan archives** one file at a time (`44,477` Studio rows + `100,442` MacBook rows = `144,919` total rows, `0` rejected, `0` skipped → `104,227` unique winning plans across all 200 scenarios), plus both submission batches in `submit/` (`25` and `1,407` rows).
   - Exercises built-in self-tests plus **15 real-data positive and negative rejection controls** (missing cost, malformed cost, unrecognized orientation, missing column, malformed strict RLE, altered claimed cost, wrong scenario, missing benchmark file, and impossible LB/BKS/missing-key joins).
   - Runs an independent pure-Python cross-check (`code/verify_mapf.py`) across **18 winning plans** covering all 4 maps, both scenario types per map, largest `k` per map (`k=939`, `1000`, `1000`, `1040`), the 4 audit baseline keys, and all 6 `SOC == LB` optimal ties (`18/18 PASS`).
   - Emits a machine-readable replay receipt (`reports/replay_receipt.expected.json`) and canonical per-key winning-rows index (`reports/winning_keys.csv.gz`, 104,227 rows) and verifies exact canonical reproduction during `./verify_all.sh`.

4. **Regenerated Claims, Framing & Official Leaderboard Status:**
   - Leads with **median gap to LB (0.5283%, median absolute gap 337, 6 LB ties)** across **200 scenarios** (`104,227` distinct ordered scenario prefixes), qualifies all BKS improvement claims against the frozen `2026-12-02T21:32:41Z` tracker snapshot, fixes the `v1.0.0` `CITATION.cff` title typo (`104,283` → `104,227`), and reports exact comparison denominators, 2022 prior-BKS counts (`104,026`), and `< 0.1%` gains (`22,713`, `21.79%`).
   - Explicitly records official `tracker.pathfinding.ai` submission API status as **API key pending** (`submitted=0, accepted=0, superseded=0, rejected=0`).
