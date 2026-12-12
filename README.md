# Offline-Verified MAPF Solutions for Automated Warehouse Grids: Median 0.5283% Gap to Lower Bound across 200 Scenarios (104,227 Prefixes vs. 2026-12-02 `tracker.pathfinding.ai` Snapshot) — `v1.1.0`

**Research Lead:** Anders Houlberg ([Ainders](https://www.ainders.dk), `anders@ainders.dk`)  
**Contributors:** Joan, Anton, and Gemini — Published by **Ainders** ([`ainders.dk`](https://www.ainders.dk))  
**Zenodo Concept DOI (all versions):** [`10.5281/zenodo.24815736`](https://doi.org/10.5281/zenodo.24815736) (prior `v1.0.0` version DOI: [`10.5281/zenodo.24815737`](https://doi.org/10.5281/zenodo.24815737))

## Abstract & Verified Summary

Across all **200 official MovingAI automated-warehouse MAPF scenarios** (4 warehouse grids × 25 `even` + 25 `random` scenarios), this self-contained, offline-verifiable package ships **104,227 distinct agent-count prefixes** whose independently replayed Sum-of-Costs (SOC) achieves a **median gap of 0.5283% above the frozen 2 December 2026 (`2026-12-02T21:32:41Z`) `tracker.pathfinding.ai` lower bound** (median absolute gap **337**), with **6 exact `SOC == LB` optimal ties** (all on `warehouse-20-40-10-2-2`). Every one of the **144,919 packaged solution rows** across all **266 gzipped plan archives** (44,477 Studio rows + 100,442 MacBook rows across progressive rounds) is replayed from scratch during `./verify_all.sh` using the shipped C++17 exact verifier (`0` rejected, `0` skipped, `0` missing benchmark files), before selecting the lowest feasible recomputed SOC per unique `(map_name, scen_type, type_id, agent_count)` prefix.

Compared against the frozen **2026-12-02T21:32:41Z** `tracker.pathfinding.ai` snapshot (`167,443` total instances, `tracker/tracker_snapshot.csv` SHA-256 `98ab0a8660c7ef95f9bef8e8bc1294b6fbddcd5517c4948f277635e0cb321085`), all **104,227** independently replayed winning plans satisfy `LB <= SOC < BKS` (`0` missing keys, `0` zero denominators, `0` below LB, `0` ties with snapshot BKS, `0` worse than snapshot BKS), yielding a combined SOC reduction of **682,439,398** (median per-key gain **1.5340%** over snapshot BKS). Of the 104,227 prior snapshot BKS entries, **104,026** are dated 2022, and **22,713** gains (**21.79%**) are strictly under 0.1% (`1000 × (BKS − SOC) < BKS`).

> **Scenario Prefix Structure:** Each MovingAI `.scen` file defines an ordered list of `(start, goal)` agent tasks, and an instance with `agent_count = k` uses the **first `k` rows** of that scenario. Multiple agent counts within the same `(map_name, scen_type, type_id)` therefore share a common ordered scenario prefix. The 104,227 unique winning plans are distinct prefixes drawn from 200 underlying scenarios.

> **Official Leaderboard Status (`tracker.pathfinding.ai`):** Official submission API key is **pending** (`submitted = 0`, `accepted = 0`, `superseded = 0`, `rejected = 0`). Offline feasibility replay and improvements against a dated tracker snapshot do **not** establish live leaderboard acceptance. A separate live public-export re-diff performed at **2026-12-05T20:33:15Z** (preserved in `tracker/rediff_2026-12-05/`) confirmed byte-for-byte identical raw tracker responses on all four maps (`104,227` surviving strict beats, `6` LB ties, `682,439,398` total SOC reduction).

## Per-Map Comparison Table (vs. Frozen `2026-12-02T21:32:41Z` Snapshot)

All metrics below are computed directly from the **104,227 independently replayed C++17 winning plans** (per-key gap to LB = `100 × (SOC − LB) / LB`; per-key gain vs. BKS = `100 × (BKS − SOC) / BKS`; gains under 0.1% counted with exact integer arithmetic `1000 × (BKS − SOC) < BKS`):

| Map | Scenarios | Unique Prefixes | Max `k` | Median Gap to LB | Median Abs Gap | Median Gain vs. BKS | Total SOC Reduction | LB Ties | Prior BKS Dated 2022 | Gain `< 0.1%` |
| :--- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `warehouse-10-20-10-2-1` | 50 | 24,449 | 939 | 4.0254% | 1,373 | 2.2148% | 101,816,107 | 0 | 24,265 | 1,536 (6.28%) |
| `warehouse-10-20-10-2-2` | 50 | 20,028 | 1,000 | 0.6194% | 321.5 | 0.6767% | 49,133,721 | 0 | 20,028 | 4,900 (24.47%) |
| `warehouse-20-40-10-2-1` | 50 | 33,151 | 1,000 | 0.5241% | 579 | 4.6327% | 427,158,951 | 0 | 33,134 | 5,644 (17.03%) |
| `warehouse-20-40-10-2-2` | 50 | 26,599 | 1,040 | 0.0626% | 94 | 0.3587% | 104,330,619 | 6 | 26,599 | 10,633 (39.98%) |
| **All Four Maps** | **200** | **104,227** | **1,040** | **0.5283%** | **337** | **1.5340%** | **682,439,398** | **6** | **104,026** | **22,713 (21.79%)** |

Comparison denominator: `104,227` unique verified prefixes across `200` scenarios (from `167,443` total instances in the frozen 2026-12-02 tracker snapshot). Explicit anomaly counts: `missing_from_snapshot = 0`, `zero_lb_denominators = 0`, `zero_bks_denominators = 0`, `impossible_soc_below_lb = 0`, `ties_with_snapshot_bks = 0`, `worse_than_snapshot_bks = 0`.

## Full Replay vs. Independent Python Cross-Check Coverage

- **Full C++17 Corpus Replay (`code/verifier.cpp`, compiled with `-O3 -std=c++17 -Wall -Wextra -Werror`):**
  - Replays **every row** of all **266 gzipped plan archives** one archive at a time (`100` files in `data/studio_10x20/` totaling `44,477` rows / `44,477` unique keys; `166` files in `data/macbook_20x40/` totaling `100,442` rows / `59,750` unique keys; combined `144,919` rows / `104,227` unique keys; `0` rejected, `0` skipped).
  - Duplicate progressive rounds in `data/macbook_20x40/` are all replayed and verified as alternative candidate plans before selecting the lowest feasible recomputed SOC per key.
  - Separately replays both tracker-formatted submission batches in `submit/` (`25` rows and `1,407` rows, `0` failures).
  - Requires all 7 CSV columns, nonnegative integer `solution_cost`, explicit `TRUE`/`FALSE` `flip_up_down`, strict RLE (`--strict-rle`), exact starts/goals, traversable cells, stay-at-target vertex collision checks, and opposing-edge swap checks across the full makespan.
- **Independent Pure-Python Cross-Check Sample (`code/verify_mapf.py`):**
  - Separately cross-checks **18 winning plans** (distinct from the full 144,919-row C++17 replay), covering:
    - All 4 maps and both scenario types (`even` and `random`) on every map;
    - The 4 audit baseline instances (`10-20-10-2-1 even-1 k=174 -> 17383`, `10-20-10-2-2 random-1 k=322 -> 28553`, `20-40-10-2-1 even-1 k=256 -> 51811`, `20-40-10-2-2 random-1 k=615 -> 110796`);
    - The largest `k` per map (`k=939`, `k=1000`, `k=1000`, `k=1040`);
    - All **6** `SOC == LB` optimal ties (`warehouse-20-40-10-2-2 even-7` at `k ∈ {373, 375, 377, 380, 383, 384}`).
  - All 18 Python cross-checks match C++17 recomputed SOC and makespan exactly (`18/18 PASS`).

## Package Contents

- `verify_all.sh` — Self-contained offline verification entry point: checks all SHA-256 manifests, rebuilds and verifies `tracker_snapshot.csv` from the frozen raw JSONs, compiles `code/verifier.cpp` (C++17), runs built-in self-tests + 15 real-data positive/negative rejection controls, replays all 266 plan archives + 2 submit batches, runs the 18-plan independent Python cross-check, regenerates all summary metrics and the per-key winning-rows index, and asserts exact canonical match against `reports/replay_receipt.expected.json`.
- `benchmarks/` — All 4 verbatim MovingAI `.map` grids (`maps/`), all 200 `.scen` scenario files (`scen-even/`, `scen-random/`), and `PROVENANCE.md`.
- `tracker/` — Frozen `2026-12-02T21:32:41Z` raw JSON responses (`raw_2026-12-02/`), deterministic `tracker_snapshot.csv` (`167,443` rows + header, SHA-256 `98ab0a8660c7ef95f9bef8e8bc1294b6fbddcd5517c4948f277635e0cb321085`), `SNAPSHOT_METADATA.json`, `warehouse_gap_summary.json`, `GAP_TABLE_REPORT.md`, and preserved `2026-12-05T20:33:15Z` live re-diff reports (`rediff_2026-12-05/`).
- `data/studio_10x20/` & `data/macbook_20x40/` — All 266 gzipped plan CSVs (`144,919` total rows, `104,227` unique keys) + `SUMMARY.json`.
- `code/` — Hardened C++17 `verifier.cpp`, independent Python `verify_mapf.py`, deterministic `build_tracker_snapshot.py`, offline verification driver `run_full_verification.py`, and reference `solver.cpp`.
- `reports/` — Canonical expected replay receipt (`replay_receipt.expected.json`) and canonical per-key winning-rows index (`winning_keys.csv.gz`, 104,227 rows).
- `submit/` — Tracker-formatted submission batches (`ainders_mapf_batch1_pilot_25.csv`, `ainders_mapf_batch2_1407_twomachine.csv.gz`) and `SHA256SUMS.txt`.
- `SHA256SUMS.txt` — Complete cryptographic checksum manifest covering every payload file.

## Reproducing Offline Verification

Extract the release archive into a clean directory and run completely offline (requires only a C++17 compiler and Python 3):

```bash
./verify_all.sh
```

A machine-readable runtime receipt is written to `replay_receipt.local.json` (override path with `./verify_all.sh --receipt-out /path/to/receipt.json`).

## License & Benchmark Attribution

Ainders' source code, verifiers, verification harness, and generated solution plans are released under the **MIT License** (see `LICENSE`). The verbatim MovingAI `.map` and `.scen` benchmark files under `benchmarks/` are included solely for offline reproducibility under their original MovingAI benchmark attribution and terms (see `benchmarks/PROVENANCE.md`).
