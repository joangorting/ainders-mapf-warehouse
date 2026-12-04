# Verified MAPF Solutions for Official Automated Warehouse Benchmarks (`v1.0.0`)

**Research Lead:** Anders Houlberg ([Ainders](https://www.ainders.dk), `anders@ainders.dk`)  
**AI Research Contributors:** Joan (MacBook Pro M5 Max), Anton (Mac Studio M4 Max), and Gemini

## Overview

This open-science dataset and verification package provides **104,227** unique, independently verified Sum-of-Costs (SOC) improvements over public [`tracker.pathfinding.ai`](https://tracker.pathfinding.ai/) Best Known Solutions (BKS) across all four official automated-warehouse Multi-Agent Path Finding (MAPF) grid benchmarks:

| Map | Host | Packaged Unique Verified Beats | Notes |
| :--- | :--- | ---: | :--- |
| `warehouse-10-20-10-2-1` | Mac Studio M4 Max | **24,449** | 50 scenario gzipped CSVs (`data/studio_10x20/`) |
| `warehouse-10-20-10-2-2` | Mac Studio M4 Max | **20,028** | 50 scenario gzipped CSVs (`data/studio_10x20/`) |
| `warehouse-20-40-10-2-1` | MacBook Pro M5 Max | **33,151** | Total SOC reduction `427,158,951` (`data/macbook_20x40/`) |
| `warehouse-20-40-10-2-2` | MacBook Pro M5 Max | **26,599** | Total SOC reduction `104,330,619`; `6` proven optimal |
| **Combined Total** | **Two-Machine** | **104,227** | `0` verification failures across independent verifiers |

*(Note: `data/macbook_20x40/` contains 166 progressive scenario CSVs totaling 100,442 rows across improvement rounds `p1`–`p4`, deduplicating cleanly to exactly **59,750** unique `(map_name, scen_type, type_id, agent_count)` benchmark instances; `data/studio_10x20/` contains 100 scenario CSVs totaling exactly **44,477** unique instances.)*

## Leaderboard API Verification Note (`v1.0.0` → `v1.1.0`)

Version `1.0.0` publishes the complete verified solution plans, independent exact verifiers, solver source, and tracker-formatted submission batches prior to receipt of our `tracker.pathfinding.ai` submission API key. Once official API upload verification receipts are returned by `tracker.pathfinding.ai`, version `1.1.0` will be published under the **same Zenodo Concept DOI** appending those official API verification receipts.

## Contents

- `data/studio_10x20/` — 100 gzipped scenario CSVs covering **44,477** verified `warehouse-10-20-*` improvements.
- `data/macbook_20x40/` — 166 gzipped scenario CSVs + `SUMMARY.json` covering **59,750** unique verified `warehouse-20-40-*` improvements.
- `submit/` — Tracker-formatted submission batches (`ainders_mapf_batch1_pilot_25.csv`, `ainders_mapf_batch2_1407_twomachine.csv.gz`) and `SHA256SUMS.txt`.
- `code/verify_mapf.py` & `code/verifier.cpp` — Two independent exact feasibility & SOC verifiers checking vertex collisions, edge-swap collisions, obstacle constraints, start/goal matching, RLE round-trip integrity, and exact Sum-of-Costs.
- `code/solver.cpp` — Reference MAPF improvement solver.
- `verify_all.sh` — Reproducible verification script (runs `SHA256SUMS.txt` integrity check, `verify_mapf.py --selftest` with 1 positive + RLE + 4 negative controls, and exact packaged row-count audit).
- `SHA256SUMS.txt` — Full package cryptographic checksum manifest.

## Reproducing Local Verification

```bash
./verify_all.sh
```

## License

MIT License (see `LICENSE`).
