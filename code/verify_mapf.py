#!/usr/bin/env python3
"""
Standalone, zero-shared-code exact MAPF Tracker verifier & CSV formatter.

Verifies:
  1. Exact starts at t=0.
  2. Grid bounds (0 <= x < width, 0 <= y < height) at all timesteps.
  3. Passable cells only ('.' / 'G' / 'S' passable; '@' / 'T' / 'O' / 'W' blocked).
  4. Unit Manhattan step (|dx| + |dy| <= 1) per timestep.
  5. Zero vertex collisions at any timestep t (including after agents settle at goal).
  6. Zero edge/swap collisions between t-1 and t.
  7. All agents reach exact goal and remain at goal through makespan.
  8. Exact MAPF Tracker Sum-of-Costs: sum_i T_i where T_i is the earliest
     timestep after which agent i remains at goal forever.

Outputs MAPF Tracker compatible CSV rows (ASCII "udlrw" or RLE-compressed).
"""

import argparse
import csv
import hashlib
import json
import os
import re
import sys
from typing import Dict, List, Optional, Tuple

PASSABLE_CHARS = {".", "G", "S"}
ACTION_DELTA = {
    "u": (0, -1),
    "d": (0, 1),
    "l": (-1, 0),
    "r": (1, 0),
    "w": (0, 0),
}
ACTION_DELTA_FLIPPED = {
    "u": (0, 1),
    "d": (0, -1),
    "l": (-1, 0),
    "r": (1, 0),
    "w": (0, 0),
}
DELTA_ACTION = {v: k for k, v in ACTION_DELTA.items()}


def parse_map(map_path: str) -> Tuple[int, int, List[str]]:
    with open(map_path, "r", encoding="utf-8") as f:
        lines = [line.rstrip("\r\n") for line in f]
    height = None
    width = None
    map_idx = None
    for idx, line in enumerate(lines):
        if line.startswith("height "):
            height = int(line.split()[1])
        elif line.startswith("width "):
            width = int(line.split()[1])
        elif line.strip() == "map":
            map_idx = idx + 1
            break
    if height is None or width is None or map_idx is None:
        raise ValueError(f"Invalid MovingAI map header in {map_path}")
    grid = lines[map_idx : map_idx + height]
    if len(grid) != height:
        raise ValueError(f"Expected {height} map rows, got {len(grid)}")
    for r, row in enumerate(grid):
        if len(row) != width:
            raise ValueError(f"Row {r} width {len(row)} != {width}")
    return width, height, grid


def parse_scen(scen_path: str, num_agents: int) -> Tuple[List[Tuple[int, int]], List[Tuple[int, int]]]:
    starts: List[Tuple[int, int]] = []
    goals: List[Tuple[int, int]] = []
    with open(scen_path, "r", encoding="utf-8") as f:
        for line in f:
            s = line.strip()
            if not s or s.startswith("version"):
                continue
            parts = s.split()
            if len(parts) < 8:
                raise ValueError(f"Malformed scen line: {line!r}")
            sx, sy = int(parts[4]), int(parts[5])
            gx, gy = int(parts[6]), int(parts[7])
            starts.append((sx, sy))
            goals.append((gx, gy))
            if len(starts) >= num_agents:
                break
    if len(starts) < num_agents:
        raise ValueError(f"Scenario has only {len(starts)} agents, requested {num_agents}")
    return starts, goals


def rle_decode(s: str, strict_rle: bool = False) -> str:
    out: List[str] = []
    num_buf = ""
    if strict_rle:
        for ch in s:
            if ch in (" ", "\t", "\r"):
                raise ValueError(f"Unexpected whitespace {ch!r} in strict RLE string")
    raw_str = s if strict_rle else s.strip()
    for ch in raw_str:
        if ch.isdigit():
            if strict_rle and not num_buf and ch == "0":
                raise ValueError("Strict RLE forbids zero or leading-zero run-length count")
            num_buf += ch
            if len(num_buf) > 8:
                raise ValueError("Run-length count overflow")
        elif ch in ACTION_DELTA:
            if num_buf:
                count = int(num_buf)
                if count <= 0:
                    raise ValueError(f"Non-positive run-length count {count}")
                if strict_rle and count == 1:
                    raise ValueError("Strict RLE forbids explicit count 1")
            else:
                count = 1
            out.append(ch * count)
            num_buf = ""
        else:
            raise ValueError(f"Invalid character {ch!r} in action string")
    if num_buf:
        raise ValueError(f"Trailing digits {num_buf!r} in RLE action string")
    return "".join(out)


def rle_encode(s: str) -> str:
    if not s:
        return ""
    out: List[str] = []
    prev = s[0]
    cnt = 1
    for ch in s[1:]:
        if ch == prev:
            cnt += 1
        else:
            out.append(f"{cnt}{prev}" if cnt > 1 else prev)
            prev = ch
            cnt = 1
    out.append(f"{cnt}{prev}" if cnt > 1 else prev)
    return "".join(out)


def parse_lacam_result(path: str, num_agents: int) -> List[List[Tuple[int, int]]]:
    """Parse lacam3 result.txt (configs per timestep t:(x,y),...) into per-agent coordinate lists."""
    configs: List[List[Tuple[int, int]]] = []
    in_sol = False
    coord_re = re.compile(r"\((\d+),(\d+)\)")
    with open(path, "r", encoding="utf-8") as f:
        for line in f:
            s = line.strip()
            if s == "solution=":
                in_sol = True
                continue
            if not in_sol or not s:
                continue
            coords = [(int(x), int(y)) for x, y in coord_re.findall(s)]
            if len(coords) != num_agents:
                raise ValueError(f"Expected {num_agents} coords at {s[:40]!r}, got {len(coords)}")
            configs.append(coords)
    if not configs:
        raise ValueError(f"No solution= block found in {path}")
    agent_paths = [[configs[t][i] for t in range(len(configs))] for i in range(num_agents)]
    return agent_paths


def parse_plan_actions(
    plan_str: str,
    starts: List[Tuple[int, int]],
    flip_up_down: bool = False,
    strict_rle: bool = False,
) -> List[List[Tuple[int, int]]]:
    """Parse newline-separated action strings (raw udlrw or RLE) into per-agent coordinate trajectories."""
    lines = plan_str.replace("\r", "").split("\n")
    if len(lines) == len(starts) + 1 and lines[-1] == "":
        lines = lines[:-1]
    if len(lines) != len(starts):
        raise ValueError(f"Plan has {len(lines)} agent lines, expected {len(starts)}")
    delta_map = ACTION_DELTA_FLIPPED if flip_up_down else ACTION_DELTA
    agent_paths: List[List[Tuple[int, int]]] = []
    for i, raw in enumerate(lines):
        acts = rle_decode(raw, strict_rle=strict_rle)
        x, y = starts[i]
        traj = [(x, y)]
        for ch in acts:
            dx, dy = delta_map[ch]
            x += dx
            y += dy
            traj.append((x, y))
        agent_paths.append(traj)
    return agent_paths


def verify_trajectories(
    width: int,
    height: int,
    grid: List[str],
    starts: List[Tuple[int, int]],
    goals: List[Tuple[int, int]],
    trajectories: List[List[Tuple[int, int]]],
    expected_cost: Optional[int] = None,
) -> Tuple[int, int, List[str]]:
    """
    Exact MAPF verification. Raises ValueError on any violation.
    Returns (sum_of_costs, makespan, trimmed_action_strings).
    """
    n = len(starts)
    if len(trajectories) != n or len(goals) != n:
        raise ValueError("Agent count mismatch")

    max_len = max((len(p) for p in trajectories), default=1)

    # Pad each trajectory to max_len by holding its last position (matching MAPF Tracker engine)
    padded: List[List[Tuple[int, int]]] = []
    for i, path in enumerate(trajectories):
        if not path:
            raise ValueError(f"Agent {i} has empty trajectory")
        if path[0] != starts[i]:
            raise ValueError(f"Agent {i} start mismatch: {path[0]} != {starts[i]}")
        last = path[-1]
        if last != goals[i]:
            raise ValueError(f"Agent {i} final position {last} != goal {goals[i]}")
        p = list(path)
        while len(p) < max_len:
            p.append(last)
        padded.append(p)

    # Check bounds, obstacles, unit steps, vertex collisions, and edge swaps
    for t in range(max_len):
        seen_pos: Dict[Tuple[int, int], int] = {}
        for i in range(n):
            x, y = padded[i][t]
            if not (0 <= x < width and 0 <= y < height):
                raise ValueError(f"Out of bounds: agent {i} at ({x},{y}) timestep {t}")
            if grid[y][x] not in PASSABLE_CHARS:
                raise ValueError(
                    f"Obstacle collision: agent {i} on {grid[y][x]!r} at ({x},{y}) timestep {t}"
                )
            if (x, y) in seen_pos:
                j = seen_pos[(x, y)]
                raise ValueError(
                    f"Vertex collision: agents {j} and {i} at ({x},{y}) timestep {t}"
                )
            seen_pos[(x, y)] = i

            if t > 0:
                px, py = padded[i][t - 1]
                if abs(x - px) + abs(y - py) > 1:
                    raise ValueError(
                        f"Illegal move: agent {i} from ({px},{py}) to ({x},{y}) at timestep {t}"
                    )

        if t > 0:
            moves: Dict[Tuple[Tuple[int, int], Tuple[int, int]], int] = {}
            for i in range(n):
                u = padded[i][t - 1]
                v = padded[i][t]
                if u != v:
                    if (v, u) in moves:
                        j = moves[(v, u)]
                        raise ValueError(
                            f"Edge/swap collision: agents {j} and {i} swapped {v}<->{u} at timestep {t}"
                        )
                    moves[(u, v)] = i

    # Compute exact MAPF Tracker Sum-of-Costs and action strings
    soc = 0
    true_makespan = 0
    action_strings: List[str] = []
    for i in range(n):
        p = padded[i]
        g = goals[i]
        t_i = max_len - 1
        while t_i > 0 and p[t_i - 1] == g:
            t_i -= 1
        soc += t_i
        if t_i > true_makespan:
            true_makespan = t_i
        acts = []
        for t in range(1, t_i + 1):
            dx = p[t][0] - p[t - 1][0]
            dy = p[t][1] - p[t - 1][1]
            acts.append(DELTA_ACTION[(dx, dy)])
        action_strings.append("".join(acts))

    if expected_cost is not None and soc != expected_cost:
        raise ValueError(f"Cost mismatch: verified SoC={soc} != expected {expected_cost}")

    return soc, true_makespan, action_strings


def run_selftest() -> int:
    width, height = 4, 3
    grid = [
        "....",
        ".@..",
        "....",
    ]
    starts = [(0, 0), (2, 0)]
    goals = [(2, 0), (0, 0)]

    pos_traj = [
        [(0, 0), (1, 0), (2, 0)],
        [(2, 0), (2, 1), (2, 2), (1, 2), (0, 2), (0, 1), (0, 0)],
    ]
    soc, mk, acts = verify_trajectories(width, height, grid, starts, goals, pos_traj)
    assert soc == 2 + 6 == 8 and mk == 6, f"Unexpected positive metrics: {soc}, {mk}"
    assert acts == ["rr", "ddlluu"], f"Unexpected acts: {acts}"
    rle = "\n".join(rle_encode(a) for a in acts)
    assert rle == "2r\n2d2l2u", f"Unexpected RLE: {rle!r}"
    decoded = parse_plan_actions(rle, starts, flip_up_down=False, strict_rle=True)
    soc2, _, _ = verify_trajectories(width, height, grid, starts, goals, decoded, expected_cost=8)
    assert soc2 == 8

    # Negative control 1: Vertex collision (both at (1,0) at t=1)
    neg_vertex = [
        [(0, 0), (1, 0), (2, 0)],
        [(2, 0), (1, 0), (0, 0)],
    ]
    try:
        verify_trajectories(width, height, grid, starts, goals, neg_vertex)
        print("FAIL: Negative control 1 (vertex collision) was NOT rejected!", file=sys.stderr)
        return 1
    except ValueError as e:
        assert "Vertex collision" in str(e), f"Wrong error for NC1: {e}"

    # Negative control 2: Edge/swap collision ((0,0)<->(1,0) at t=1)
    neg_edge = [
        [(0, 0), (1, 0)],
        [(1, 0), (0, 0)],
    ]
    try:
        verify_trajectories(width, height, grid, [(0, 0), (1, 0)], [(1, 0), (0, 0)], neg_edge)
        print("FAIL: Negative control 2 (edge swap) was NOT rejected!", file=sys.stderr)
        return 1
    except ValueError as e:
        assert "Edge/swap collision" in str(e), f"Wrong error for NC2: {e}"

    # Negative control 3: Obstacle hit ((1,1) is '@')
    neg_obs = [
        [(0, 0), (0, 1), (1, 1), (2, 1), (2, 0)],
        [(2, 0), (2, 1), (2, 2), (1, 2), (0, 2), (0, 1), (0, 0)],
    ]
    try:
        verify_trajectories(width, height, grid, starts, goals, neg_obs)
        print("FAIL: Negative control 3 (obstacle hit) was NOT rejected!", file=sys.stderr)
        return 1
    except ValueError as e:
        assert "Obstacle collision" in str(e), f"Wrong error for NC3: {e}"

    # Negative control 4: Wrong goal
    neg_goal = [
        [(0, 0), (1, 0), (2, 0)],
        [(2, 0), (2, 1), (2, 2), (1, 2), (0, 2), (0, 1)],
    ]
    try:
        verify_trajectories(width, height, grid, starts, goals, neg_goal)
        print("FAIL: Negative control 4 (wrong goal) was NOT rejected!", file=sys.stderr)
        return 1
    except ValueError as e:
        assert "goal" in str(e).lower(), f"Wrong error for NC4: {e}"

    # Negative control 5: Strict RLE rejects "1r" and "02r"
    for bad in ("1r", "02r", "0r", "3z"):
        try:
            rle_decode(bad, strict_rle=True)
            print(f"FAIL: Strict RLE did NOT reject {bad!r}!", file=sys.stderr)
            return 1
        except ValueError:
            pass

    print("SELFTEST PASS: 1 positive + RLE round-trip + 5 negative controls (vertex, edge, obstacle, wrong_goal, strict_rle) all behaved as expected.")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description="Standalone MAPF Tracker verifier & CSV exporter")
    ap.add_argument("--selftest", action="store_true", help="Run built-in positive and negative control tests")
    ap.add_argument("--map", help="Path to MovingAI .map file")
    ap.add_argument("--scen", help="Path to MovingAI .scen file")
    ap.add_argument("--agents", "-N", type=int, help="Number of agents")
    ap.add_argument("--lacam-sol", help="Path to lacam3 result.txt output")
    ap.add_argument("--plan-file", help="Path to newline-separated udlrw/RLE plan file")
    ap.add_argument("--expected-cost", type=int, default=None, help="Expected Sum-of-Costs to cross-check")
    ap.add_argument("--flip-up-down", choices=["TRUE", "FALSE"], default="FALSE", help="Explicit orientation flag")
    ap.add_argument("--strict-rle", action="store_true", help="Enforce strict RLE decoding")
    ap.add_argument("--map-name", help="Map name for CSV metadata")
    ap.add_argument("--scen-type", help="Scenario type (random/even) for CSV metadata")
    ap.add_argument("--type-id", type=int, help="Scenario type_id (1..25) for CSV metadata")
    ap.add_argument("--lower-cost", type=int, default=None, help="Optional lower bound for CSV")
    ap.add_argument("--out-csv", help="Write MAPF Tracker CSV file to this path")
    ap.add_argument("--out-plan", help="Write raw udlrw plan file to this path")
    ap.add_argument("--rle", action="store_true", help="RLE-encode solution_plan in CSV")
    ap.add_argument("--json", action="store_true", help="Print verification summary as JSON")
    args = ap.parse_args()

    if args.selftest:
        return run_selftest()

    if not args.map or not args.scen or not args.agents:
        ap.error("--map, --scen, and --agents are required unless --selftest is specified")
    if bool(args.lacam_sol) == bool(args.plan_file):
        ap.error("Specify exactly one of --lacam-sol or --plan-file")

    width, height, grid = parse_map(args.map)
    starts, goals = parse_scen(args.scen, args.agents)
    if args.lacam_sol:
        trajectories = parse_lacam_result(args.lacam_sol, args.agents)
    else:
        with open(args.plan_file, "r", encoding="utf-8") as f:
            trajectories = parse_plan_actions(
                f.read(),
                starts,
                flip_up_down=(args.flip_up_down == "TRUE"),
                strict_rle=args.strict_rle,
            )

    soc, makespan, acts = verify_trajectories(
        width, height, grid, starts, goals, trajectories, expected_cost=args.expected_cost
    )
    raw_plan = "\n".join(acts)
    plan_for_csv = "\n".join(rle_encode(a) for a in acts) if args.rle else raw_plan
    sha = hashlib.sha256(raw_plan.encode("utf-8")).hexdigest()

    if args.out_plan:
        os.makedirs(os.path.dirname(os.path.abspath(args.out_plan)), exist_ok=True)
        with open(args.out_plan, "w", encoding="utf-8") as f:
            f.write(raw_plan + "\n")

    if args.out_csv:
        if not args.map_name or not args.scen_type or args.type_id is None:
            ap.error("--out-csv requires --map-name, --scen-type, and --type-id")
        os.makedirs(os.path.dirname(os.path.abspath(args.out_csv)), exist_ok=True)
        with open(args.out_csv, "w", encoding="utf-8", newline="") as f:
            w = csv.writer(f)
            if args.lower_cost is not None:
                w.writerow(["map_name", "scen_type", "type_id", "agents", "lower_cost", "solution_cost", "solution_plan", "flip_up_down"])
                w.writerow([args.map_name, args.scen_type, args.type_id, args.agents, args.lower_cost, soc, plan_for_csv, args.flip_up_down])
            else:
                w.writerow(["map_name", "scen_type", "type_id", "agents", "solution_cost", "solution_plan", "flip_up_down"])
                w.writerow([args.map_name, args.scen_type, args.type_id, args.agents, soc, plan_for_csv, args.flip_up_down])

    if args.json:
        print(json.dumps({
            "verified": True,
            "agents": args.agents,
            "sum_of_costs": soc,
            "makespan": makespan,
            "sha256": sha,
        }))
    else:
        print(f"VERIFIED OK: agents={args.agents} soc={soc} makespan={makespan} sha256={sha[:16]}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
