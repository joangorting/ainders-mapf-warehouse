# Release Notes — `ainders-mapf-warehouse` `v1.0.0`

**Date:** 2026-12-04  
**Research Lead:** Anders Houlberg (Ainders, `anders@ainders.dk`)  
**Contributors:** Joan (MacBook Pro M5 Max), Anton (Mac Studio M4 Max), and Gemini

## Highlights
- **104,227 unique verified MAPF Sum-of-Costs (SOC) improvements** across all four official `tracker.pathfinding.ai` automated-warehouse grids:
  - `warehouse-10-20-10-2-1`: **24,449** beats (Mac Studio M4 Max)
  - `warehouse-10-20-10-2-2`: **20,028** beats (Mac Studio M4 Max)
  - `warehouse-20-40-10-2-1`: **33,151** beats, total SOC reduction `427,158,951` (MacBook Pro M5 Max)
  - `warehouse-20-40-10-2-2`: **26,599** beats, total SOC reduction `104,330,619`, `6` proven optimal (MacBook Pro M5 Max)
- **Independent Exact Verification:** Includes both Python (`code/verify_mapf.py`) and C++ (`code/verifier.cpp`) collision-free feasibility verifiers + built-in positive/RLE/negative control suite (`./verify_all.sh`).
- **Roadmap to `v1.1.0`:** Upon receipt of our `tracker.pathfinding.ai` API key, official leaderboard submission receipts will be appended in `v1.1.0` under the same Zenodo Concept DOI.
