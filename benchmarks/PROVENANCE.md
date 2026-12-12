# MovingAI MAPF Warehouse Benchmark Files — Provenance & Attribution

The four `.map` grid files and 200 `.scen` scenario files shipped under `benchmarks/` are verbatim copies of the standard MovingAI / MAPF Benchmark automated-warehouse instances distributed via MovingAI (`https://movingai.com/benchmarks/mapf.html`) and mirrored by the MAPF Tracker (`https://tracker.pathfinding.ai/`).

## Included Files

- `benchmarks/maps/` — 4 grid files (preserved verbatim):
  - `warehouse-10-20-10-2-1.map` (`161x63`, SHA-256 `c8d1b2f24788ed6bd1ccf45065b96b4ce82d65f88c72de750e03e2758637bff0`)
  - `warehouse-10-20-10-2-2.map` (`170x84`, SHA-256 `4f06e82c2b87238daa8e308086afdba701112bf023e94e740e5bf9508a6adec3`)
  - `warehouse-20-40-10-2-1.map` (`321x123`, SHA-256 `bd3bec2d1c20a8bbf900583cb4c2cf9dc16101470fbfae93b272ee0fb575d3ec`)
  - `warehouse-20-40-10-2-2.map` (`340x164`, SHA-256 `eae2a3f5298b1e113bfc32b5b4404f5de5105365d237df63cc9dc9e2d1c73713`)
- `benchmarks/scen-even/` — 100 scenario files (`25` even scenarios per map, `*-even-1.scen` through `*-even-25.scen`), preserving original filenames and scenario row order.
- `benchmarks/scen-random/` — 100 scenario files (`25` random scenarios per map, `*-random-1.scen` through `*-random-25.scen`), preserving original filenames and scenario row order.

All 204 benchmark files were downloaded on 2026-12-02 UTC, cross-checked byte-for-byte against `https://tracker.pathfinding.ai/assets/`, and hashed in the top-level `SHA256SUMS.txt`.

## Scenario Prefix Structure

Each `.scen` file defines an ordered list of `(start, goal)` agent tasks. A MAPF instance with `agent_count = k` binds to the **first `k` task rows** of its named scenario file. Consequently, multiple agent counts `k` within the same `(map_name, scen_type, type_id)` share a common ordered prefix of tasks. Across the 4 maps there are `200` distinct scenarios (`4 maps × 2 scenario types × 25 scenario IDs`); the `104,227` unique packaged plans are distinct `(map_name, scen_type, type_id, agent_count)` prefixes of those 200 scenarios.

## Attribution & Data-Use Notice

Please cite the MovingAI MAPF benchmark suite and MAPF Tracker when using these benchmark grids and scenarios:

- R. Stern, N. R. Sturtevant, A. Felner, S. Koenig, H. Ma, T. T. Walker, J. Li, D. Atzmon, L. Cohen, T. K. S. Kumar, E. Boyarski, and R. Barták. "Multi-Agent Pathfinding: Definitions, Variants, and Benchmarks." *Symposium on Combinatorial Search (SoCS)*, 2019.
- N. R. Sturtevant. "Benchmarks for Grid-Based Pathfinding." *IEEE Transactions on Computational Intelligence and AI in Games*, 4(2):144–148, 2012.
- MAPF Tracker: `https://tracker.pathfinding.ai/`

The MIT License in the top-level `LICENSE` file applies to Ainders' source code, verifiers, verification harness, and generated solution plans. The MovingAI `.map` and `.scen` benchmark files in `benchmarks/` are redistributed verbatim solely to enable self-contained offline verification under MovingAI's **Open Data Commons Attribution License 1.0 (ODC-By 1.0)** (`https://opendatacommons.org/licenses/by/1-0/`, per `https://movingai.com/benchmarks/mapf.html`) and retain their full attribution above.
