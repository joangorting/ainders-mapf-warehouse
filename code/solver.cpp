// Ultra-fast C++20 Warehouse MAPF Solver:
// - Precomputed exact 2D BFS goal-distance tables per agent
// - Multi-strategy initializer: Hard SIPP-PP + LNS2 Soft-Collision Space-Time A* Repair + PIBT-Swap fallback
// - Island-Model Multi-Threaded ALNS with Lazy-Cached Exact SIPP, 6 Warehouse Destroy Operators,
//   Multi-Order PP with Exact LB Pruning, 2-Opt Priority Swaps, and Single-Agent Polish Sweeps
// - Warm-Start & Downward Cascade mode for beating full scenario k-curves
//
// Build: clang++ -O3 -std=c++20 -Wall -Wextra -march=native -pthread -o bin/mapf_solver src/solver.cpp

#include <algorithm>
#include <atomic>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <mutex>
#include <numeric>
#include <queue>
#include <random>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace {

constexpr int INF_T = 1'000'000'000;
constexpr uint16_t INF_DIST = 65535;
// Directions: 0=u(0,-1), 1=d(0,+1), 2=l(-1,0), 3=r(+1,0)
constexpr int DX[4] = {0, 0, -1, 1};
constexpr int DY[4] = {-1, 1, 0, 0};
constexpr char DCH[4] = {'u', 'd', 'l', 'r'};
constexpr int OPP_DIR[4] = {1, 0, 3, 2};

struct Grid {
    int W = 0, H = 0, V = 0;
    std::vector<uint8_t> passable;
    std::vector<int> degree;
    // neighbors[v][0..3] = neighbor vertex or -1
    std::vector<std::array<int, 4>> nbr;
    // Warehouse corridor ids: -1 if not a narrow corridor (deg != 2), else corridor index
    std::vector<int> corridor_of_cell;
    std::vector<std::vector<int>> corridors; // cells in each corridor (including junction endpoints)
    // Preferred highway direction per cell (-1 if none, else 0..3)
    std::vector<int8_t> hw_dir;

    inline int id(int x, int y) const { return y * W + x; }
    inline int gx(int v) const { return v % W; }
    inline int gy(int v) const { return v / W; }
    inline bool in_bounds(int x, int y) const { return x >= 0 && x < W && y >= 0 && y < H; }

    int dir_between(int u, int v) const {
        if (u == v) return -1;
        for (int d = 0; d < 4; ++d) if (nbr[u][d] == v) return d;
        return -1;
    }

    void build_topology() {
        V = W * H;
        degree.assign(V, 0);
        nbr.assign(V, {-1, -1, -1, -1});
        for (int y = 0; y < H; ++y) {
            for (int x = 0; x < W; ++x) {
                int v = id(x, y);
                if (!passable[v]) continue;
                int deg = 0;
                for (int d = 0; d < 4; ++d) {
                    int nx = x + DX[d], ny = y + DY[d];
                    if (in_bounds(nx, ny) && passable[id(nx, ny)]) {
                        nbr[v][d] = id(nx, ny);
                        ++deg;
                    }
                }
                degree[v] = deg;
            }
        }

        // Detect corridors (connected components of degree <= 2 cells, plus adjacent junctions).
        corridor_of_cell.assign(V, -1);
        corridors.clear();
        for (int v = 0; v < V; ++v) {
            if (!passable[v] || degree[v] != 2 || corridor_of_cell[v] != -1) continue;
            int cid = static_cast<int>(corridors.size());
            std::vector<int> cells;
            std::queue<int> q;
            q.push(v);
            corridor_of_cell[v] = cid;
            std::vector<int> endpoints;
            while (!q.empty()) {
                int u = q.front();
                q.pop();
                cells.push_back(u);
                for (int d = 0; d < 4; ++d) {
                    int w = nbr[u][d];
                    if (w == -1) continue;
                    if (degree[w] == 2 && corridor_of_cell[w] == -1) {
                        corridor_of_cell[w] = cid;
                        q.push(w);
                    } else if (degree[w] >= 3) {
                        endpoints.push_back(w);
                    }
                }
            }
            for (int ep : endpoints) cells.push_back(ep);
            std::sort(cells.begin(), cells.end());
            cells.erase(std::unique(cells.begin(), cells.end()), cells.end());
            if (cells.size() >= 3) corridors.push_back(std::move(cells));
        }

        // Subtle alternating one-way warehouse highway preference (used ONLY for tie-breaking during init).
        hw_dir.assign(V, -1);
        for (int y = 0; y < H; ++y) {
            for (int x = 0; x < W; ++x) {
                int v = id(x, y);
                if (!passable[v]) continue;
                bool horiz = (nbr[v][2] != -1 || nbr[v][3] != -1);
                bool vert = (nbr[v][0] != -1 || nbr[v][1] != -1);
                if (horiz && !vert) {
                    hw_dir[v] = (y % 2 == 0) ? 3 : 2; // even rows East, odd rows West
                } else if (vert && !horiz) {
                    hw_dir[v] = (x % 2 == 0) ? 1 : 0; // even cols South, odd cols North
                } else {
                    // 2-wide aisle or open area: alternate by row/col parity
                    hw_dir[v] = (y % 2 == 0) ? 3 : 2;
                }
            }
        }
    }
};

struct Task {
    int start = -1;
    int goal = -1;
};

Grid load_map(const std::string& path) {
    std::ifstream in(path);
    if (!in) throw std::runtime_error("Cannot open map: " + path);
    Grid g;
    std::string line;
    bool in_map = false;
    int row = 0;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!in_map) {
            if (line.rfind("height ", 0) == 0) g.H = std::stoi(line.substr(7));
            else if (line.rfind("width ", 0) == 0) g.W = std::stoi(line.substr(6));
            else if (line == "map") {
                g.passable.assign(static_cast<size_t>(g.W) * g.H, 0);
                in_map = true;
            }
        } else {
            if (row >= g.H) break;
            for (int x = 0; x < g.W; ++x) {
                char c = line[x];
                g.passable[row * g.W + x] = (c == '.' || c == 'G' || c == 'S') ? 1 : 0;
            }
            ++row;
        }
    }
    g.build_topology();
    return g;
}

std::vector<Task> load_scen(const Grid& g, const std::string& path, int k) {
    std::ifstream in(path);
    if (!in) throw std::runtime_error("Cannot open scen: " + path);
    std::vector<Task> tasks;
    tasks.reserve(k);
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line.rfind("version", 0) == 0) continue;
        std::istringstream iss(line);
        int bucket, w, h, sx, sy, gx, gy;
        std::string mf;
        double opt;
        if (!(iss >> bucket >> mf >> w >> h >> sx >> sy >> gx >> gy >> opt)) continue;
        tasks.push_back({g.id(sx, sy), g.id(gx, gy)});
        if (static_cast<int>(tasks.size()) == k) break;
    }
    if (static_cast<int>(tasks.size()) < k)
        throw std::runtime_error("Scen has fewer than k agents");
    return tasks;
}

// Precomputed exact 2D BFS distances from every agent's goal.
struct DistTable {
    int K = 0, V = 0;
    std::vector<uint16_t> data; // data[a * V + v]
    std::vector<int> lb;        // lb[a] = dist(start[a], goal[a])
    int64_t total_lb = 0;

    inline uint16_t get(int a, int v) const {
        return data[static_cast<size_t>(a) * V + v];
    }

    void build(const Grid& g, const std::vector<Task>& tasks, int num_threads) {
        K = static_cast<int>(tasks.size());
        V = g.V;
        data.assign(static_cast<size_t>(K) * V, INF_DIST);
        lb.assign(K, 0);

        std::atomic<int> next_a{0};
        auto worker = [&]() {
            std::vector<int> q;
            q.reserve(V);
            while (true) {
                int a = next_a.fetch_add(1);
                if (a >= K) break;
                uint16_t* d = data.data() + static_cast<size_t>(a) * V;
                int goal = tasks[a].goal;
                d[goal] = 0;
                q.clear();
                q.push_back(goal);
                size_t head = 0;
                while (head < q.size()) {
                    int u = q[head++];
                    uint16_t nd = d[u] + 1;
                    for (int dir = 0; dir < 4; ++dir) {
                        int w = g.nbr[u][dir];
                        if (w != -1 && d[w] == INF_DIST) {
                            d[w] = nd;
                            q.push_back(w);
                        }
                    }
                }
                lb[a] = d[tasks[a].start];
            }
        };

        int T = std::max(1, std::min(num_threads, K));
        std::vector<std::thread> threads;
        for (int t = 0; t < T; ++t) threads.emplace_back(worker);
        for (auto& th : threads) th.join();

        total_lb = 0;
        for (int a = 0; a < K; ++a) total_lb += lb[a];
    }
};

using Path = std::vector<int>; // path[t] = vertex at timestep t; trimmed so path.back() == goal and cost = size()-1

inline int path_cost(const Path& p) {
    return p.empty() ? 0 : static_cast<int>(p.size()) - 1;
}

void trim_path(Path& p, int goal) {
    while (p.size() > 1 && p.back() == goal && p[p.size() - 2] == goal) {
        p.pop_back();
    }
}

// Extract exact shortest single-agent BFS path (optionally highway-tie-broken).
Path shortest_path(const Grid& g, const DistTable& dt, int a, int start, int goal, bool use_hw, std::mt19937& rng) {
    Path p;
    int cur = start;
    p.push_back(cur);
    while (cur != goal) {
        uint16_t cd = dt.get(a, cur);
        int best_d = -1;
        int best_score = INT_MAX;
        for (int d = 0; d < 4; ++d) {
            int nxt = g.nbr[cur][d];
            if (nxt == -1 || dt.get(a, nxt) != cd - 1) continue;
            int sc = 0;
            if (use_hw && g.hw_dir[cur] != -1) {
                sc = (d == g.hw_dir[cur]) ? 0 : (d == OPP_DIR[g.hw_dir[cur]] ? 20 : 5);
            }
            sc += static_cast<int>(rng() % 3);
            if (sc < best_score) {
                best_score = sc;
                best_d = d;
            }
        }
        if (best_d == -1) break;
        cur = g.nbr[cur][best_d];
        p.push_back(cur);
    }
    return p;
}

// ============================================================================
// Lazy-Cached Exact Reservation Table for SIPP (Zero-allocation hot path)
// ============================================================================
struct SafeInterval {
    int low;
    int high; // inclusive; INF_T means forever
};

struct ReservationTable {
    int V = 0;
    // Per vertex: sorted list of finite occupied timesteps (may have duplicates if soft mode, normally unique)
    std::vector<std::vector<int>> v_occ;
    // Per vertex: sorted list of goal arrival times of parked agents (min is goal_block)
    std::vector<std::vector<int>> g_occ;
    // Per vertex + direction d: sorted list of times t when some agent traverses v -> nbr[v][d] at t -> t+1
    std::vector<std::vector<int>> e_occ; // index: v * 4 + d

    // Lazy cached safe intervals per vertex
    std::vector<std::vector<SafeInterval>> si_cache;
    std::vector<uint8_t> si_dirty;

    // Also track which agents visit which vertex (optional for fast destroy operators)
    std::vector<std::vector<std::pair<int, int>>> v_agent_time; // (t, agent)
    std::vector<std::vector<std::pair<int, int>>> g_agent_time; // (t_goal, agent)
    bool track_agents = false;

    void init(int num_v, bool track = false) {
        V = num_v;
        track_agents = track;
        v_occ.assign(V, {});
        g_occ.assign(V, {});
        e_occ.assign(static_cast<size_t>(V) * 4, {});
        si_cache.assign(V, {{0, INF_T}});
        si_dirty.assign(V, 0);
        if (track_agents) {
            v_agent_time.assign(V, {});
            g_agent_time.assign(V, {});
        }
    }

    static inline void insert_sorted(std::vector<int>& vec, int val) {
        auto it = std::lower_bound(vec.begin(), vec.end(), val);
        vec.insert(it, val);
    }
    static inline void erase_one(std::vector<int>& vec, int val) {
        auto it = std::lower_bound(vec.begin(), vec.end(), val);
        if (it != vec.end() && *it == val) vec.erase(it);
    }

    void add_path(const Grid& g, int agent, const Path& p) {
        if (p.empty()) return;
        int L = static_cast<int>(p.size()) - 1;
        for (int t = 0; t < L; ++t) {
            int u = p[t], v = p[t + 1];
            insert_sorted(v_occ[u], t);
            si_dirty[u] = 1;
            if (track_agents) v_agent_time[u].push_back({t, agent});
            if (u != v) {
                int d = g.dir_between(u, v);
                if (d >= 0) insert_sorted(e_occ[static_cast<size_t>(u) * 4 + d], t);
            }
        }
        int gv = p[L];
        insert_sorted(g_occ[gv], L);
        si_dirty[gv] = 1;
        if (track_agents) g_agent_time[gv].push_back({L, agent});
    }

    void remove_path(const Grid& g, int agent, const Path& p) {
        if (p.empty()) return;
        int L = static_cast<int>(p.size()) - 1;
        for (int t = 0; t < L; ++t) {
            int u = p[t], v = p[t + 1];
            erase_one(v_occ[u], t);
            si_dirty[u] = 1;
            if (track_agents) {
                auto& vec = v_agent_time[u];
                for (size_t i = 0; i < vec.size(); ++i) {
                    if (vec[i].first == t && vec[i].second == agent) {
                        vec[i] = vec.back();
                        vec.pop_back();
                        break;
                    }
                }
            }
            if (u != v) {
                int d = g.dir_between(u, v);
                if (d >= 0) erase_one(e_occ[static_cast<size_t>(u) * 4 + d], t);
            }
        }
        int gv = p[L];
        erase_one(g_occ[gv], L);
        si_dirty[gv] = 1;
        if (track_agents) {
            auto& vec = g_agent_time[gv];
            for (size_t i = 0; i < vec.size(); ++i) {
                if (vec[i].first == L && vec[i].second == agent) {
                    vec[i] = vec.back();
                    vec.pop_back();
                    break;
                }
            }
        }
    }

    inline const std::vector<SafeInterval>& get_safe_intervals(int v) {
        if (si_dirty[v]) rebuild_si(v);
        return si_cache[v];
    }

    void rebuild_si(int v) {
        si_dirty[v] = 0;
        auto& si = si_cache[v];
        si.clear();
        int gblock = g_occ[v].empty() ? INF_T : g_occ[v].front();
        if (gblock == 0) return; // blocked from t=0 forever!
        int cur = 0;
        for (int t : v_occ[v]) {
            if (t >= gblock) break;
            if (t > cur) {
                si.push_back({cur, t - 1});
            }
            if (t >= cur) cur = t + 1;
        }
        if (gblock == INF_T) {
            si.push_back({cur, INF_T});
        } else if (cur < gblock) {
            si.push_back({cur, gblock - 1});
        }
    }

    // Is directed edge (u -> v) at timestep t->t+1 reserved?
    inline bool edge_reserved(int u, int dir, int t) const {
        const auto& vec = e_occ[static_cast<size_t>(u) * 4 + dir];
        if (vec.empty()) return false;
        return std::binary_search(vec.begin(), vec.end(), t);
    }

    // Count how many agents occupy vertex v at time t (for soft-collision A*).
    inline int vertex_conflicts(int v, int t) const {
        int c = 0;
        const auto& vo = v_occ[v];
        auto it = std::lower_bound(vo.begin(), vo.end(), t);
        while (it != vo.end() && *it == t) { ++c; ++it; }
        const auto& go = g_occ[v];
        for (int gt : go) {
            if (gt <= t) ++c; else break;
        }
        return c;
    }

    // Count conflicts if an agent parks at goal v from time t_arr forever.
    inline int goal_stay_conflicts(int v, int t_arr) const {
        int c = 0;
        const auto& vo = v_occ[v];
        auto it = std::lower_bound(vo.begin(), vo.end(), t_arr);
        c += static_cast<int>(vo.end() - it);
        // Any other agent parked at v overlaps forever -> treat as huge conflict!
        if (!g_occ[v].empty()) c += 1000;
        return c;
    }

    // Count edge swap conflicts when moving u -> nbr[u][d] at t->t+1 (someone moving nbr[u][d] -> u).
    inline int edge_swap_conflicts(int v, int opp_dir, int t) const {
        const auto& vec = e_occ[static_cast<size_t>(v) * 4 + opp_dir];
        if (vec.empty()) return 0;
        int c = 0;
        auto it = std::lower_bound(vec.begin(), vec.end(), t);
        while (it != vec.end() && *it == t) { ++c; ++it; }
        return c;
    }
};

// ============================================================================
// Exact Fast SIPP Planner (Reusable memory buffers -> near-zero allocations)
// ============================================================================
struct SIPPPlanner {
    struct Node {
        int v;
        int si_idx;
        int g;
        int f;
        int parent;
    };
    struct PQItem {
        int f;
        int neg_g; // tie-break: larger g first
        int node_id;
        bool operator>(const PQItem& o) const {
            if (f != o.f) return f > o.f;
            if (neg_g != o.neg_g) return neg_g > o.neg_g;
            return node_id > o.node_id;
        }
    };

    int V = 0;
    uint32_t search_id = 0;
    // Flat best_g table: for each vertex, store small vector of (search_id, g) per safe interval?
    // Even faster: flat hash map or per-vertex timestamped vector!
    std::vector<uint32_t> v_stamp;
    std::vector<std::vector<int>> v_best_g;
    std::vector<Node> nodes;
    std::priority_queue<PQItem, std::vector<PQItem>, std::greater<PQItem>> pq;

    void init(int num_v) {
        V = num_v;
        v_stamp.assign(V, 0);
        v_best_g.assign(V, {});
        nodes.reserve(65536);
    }

    // Returns true if valid path found with cost <= max_cost; writes trimmed Path to `out`.
    bool plan(
        const Grid& g,
        const DistTable& dt,
        ReservationTable& rt,
        int agent,
        int start,
        int goal,
        int max_cost,
        Path& out,
        int max_expansions = 150000
    ) {
        ++search_id;
        if (search_id == 0) {
            std::fill(v_stamp.begin(), v_stamp.end(), 0);
            search_id = 1;
        }
        nodes.clear();
        while (!pq.empty()) pq.pop();

        int h0 = dt.get(agent, start);
        if (h0 == INF_DIST || h0 > max_cost) return false;

        const auto& start_si = rt.get_safe_intervals(start);
        if (start_si.empty() || start_si[0].low != 0) return false;

        v_stamp[start] = search_id;
        v_best_g[start].assign(start_si.size(), INF_T);
        v_best_g[start][0] = 0;

        nodes.push_back({start, 0, 0, h0, -1});
        pq.push({h0, 0, 0});

        int expansions = 0;
        while (!pq.empty()) {
            auto top = pq.top();
            pq.pop();
            if (top.f > max_cost) return false;

            const Node cur = nodes[top.node_id];
            if (cur.g > v_best_g[cur.v][cur.si_idx]) continue;

            const auto& u_si_vec = rt.get_safe_intervals(cur.v);
            const SafeInterval u_si = u_si_vec[cur.si_idx];

            // Goal check: must be able to stay at goal forever (high == INF_T)!
            if (cur.v == goal && u_si.high == INF_T) {
                // Reconstruct path
                std::vector<std::pair<int, int>> seq; // (v, arrive_t)
                int nid = top.node_id;
                while (nid != -1) {
                    seq.push_back({nodes[nid].v, nodes[nid].g});
                    nid = nodes[nid].parent;
                }
                std::reverse(seq.begin(), seq.end());
                out.clear();
                out.reserve(cur.g + 1);
                out.push_back(seq[0].first);
                for (size_t i = 1; i < seq.size(); ++i) {
                    int prev_v = seq[i - 1].first;
                    int next_v = seq[i].first;
                    int arr_t = seq[i].second;
                    while (static_cast<int>(out.size()) < arr_t) {
                        out.push_back(prev_v); // wait at prev_v
                    }
                    out.push_back(next_v);
                }
                trim_path(out, goal);
                return true;
            }

            if (++expansions > max_expansions) return false;

            for (int d = 0; d < 4; ++d) {
                int nxt = g.nbr[cur.v][d];
                if (nxt == -1) continue;
                uint16_t h = dt.get(agent, nxt);
                if (h == INF_DIST) continue;
                int min_arr_possible = cur.g + 1;
                if (min_arr_possible + h > max_cost) continue;

                const auto& v_si_vec = rt.get_safe_intervals(nxt);
                if (v_si_vec.empty()) continue;

                if (v_stamp[nxt] != search_id) {
                    v_stamp[nxt] = search_id;
                    v_best_g[nxt].assign(v_si_vec.size(), INF_T);
                }
                auto& best_g_vec = v_best_g[nxt];

                int opp = OPP_DIR[d];
                for (int si_i = 0; si_i < static_cast<int>(v_si_vec.size()); ++si_i) {
                    const auto& vsi = v_si_vec[si_i];
                    if (vsi.high < min_arr_possible) continue;
                    // Max departure time from u is min(u_si.high, vsi.high - 1).
                    // Arrival time = dep + 1 <= min(u_si.high + 1, vsi.high) (careful with INF_T overflow).
                    int max_dep = (u_si.high == INF_T) ? (vsi.high == INF_T ? INF_T : vsi.high - 1)
                                                       : std::min(u_si.high, vsi.high == INF_T ? INF_T : vsi.high - 1);
                    int min_dep = std::max(cur.g, vsi.low - 1);
                    if (min_dep > max_dep) {
                        if (vsi.low - 1 > u_si.high) break; // subsequent intervals are even later
                        continue;
                    }
                    // Also bounded by max_cost and best_g_vec[si_i]
                    int cost_cap_dep = max_cost - h - 1;
                    if (best_g_vec[si_i] < INF_T) {
                        cost_cap_dep = std::min(cost_cap_dep, best_g_vec[si_i] - 2);
                    }
                    if (max_dep > cost_cap_dep) max_dep = cost_cap_dep;
                    if (min_dep > max_dep) continue;

                    // Find earliest departure d_t in [min_dep, max_dep] with no edge swap (nxt -> cur.v at d_t).
                    int dep = min_dep;
                    while (dep <= max_dep && rt.edge_reserved(nxt, opp, dep)) {
                        ++dep;
                    }
                    if (dep > max_dep) continue;

                    int arr = dep + 1;
                    if (arr < best_g_vec[si_i]) {
                        best_g_vec[si_i] = arr;
                        int nf = arr + h;
                        int nid = static_cast<int>(nodes.size());
                        nodes.push_back({nxt, si_i, arr, nf, top.node_id});
                        pq.push({nf, -arr, nid});
                    }
                }
            }
        }
        return false;
    }
};

// ============================================================================
// Soft-Collision Space-Time A* (for LNS2 Initialization & Hard-Case Repair)
// Minimizes lexicographically: (collisions, path_length), bounded by max_t.
// ============================================================================
struct SoftSTAStar {
    struct Node {
        int v;
        int t;
        int col;
        int parent;
    };
    struct PQItem {
        int col;
        int f;
        int neg_t;
        int nid;
        bool operator>(const PQItem& o) const {
            if (col != o.col) return col > o.col;
            if (f != o.f) return f > o.f;
            if (neg_t != o.neg_t) return neg_t > o.neg_t;
            return nid > o.nid;
        }
    };

    std::vector<Node> nodes;
    std::unordered_map<uint64_t, int> best_col; // key = (v << 20) | t -> min col
    std::priority_queue<PQItem, std::vector<PQItem>, std::greater<PQItem>> pq;

    bool plan(
        const Grid& g,
        const DistTable& dt,
        const ReservationTable& rt,
        int agent,
        int start,
        int goal,
        int max_t,
        Path& out,
        int& out_cols,
        int max_expansions = 120000
    ) {
        nodes.clear();
        best_col.clear();
        best_col.reserve(16384);
        while (!pq.empty()) pq.pop();

        int h0 = dt.get(agent, start);
        if (h0 == INF_DIST || h0 > max_t) return false;

        int c0 = rt.vertex_conflicts(start, 0);
        uint64_t k0 = (static_cast<uint64_t>(start) << 20) | 0ULL;
        best_col[k0] = c0;
        nodes.push_back({start, 0, c0, -1});
        pq.push({c0, h0, 0, 0});

        int best_goal_nid = -1;
        int best_goal_col = INT_MAX;
        int best_goal_t = INT_MAX;

        int exp = 0;
        while (!pq.empty()) {
            auto top = pq.top();
            pq.pop();
            if (top.col > best_goal_col || (top.col == best_goal_col && top.f >= best_goal_t)) break;

            const Node cur = nodes[top.nid];
            uint64_t ck = (static_cast<uint64_t>(cur.v) << 20) | static_cast<uint64_t>(cur.t);
            auto it = best_col.find(ck);
            if (it != best_col.end() && cur.col > it->second) continue;

            if (cur.v == goal) {
                int total_c = cur.col + rt.goal_stay_conflicts(goal, cur.t + 1);
                if (total_c < best_goal_col || (total_c == best_goal_col && cur.t < best_goal_t)) {
                    best_goal_col = total_c;
                    best_goal_t = cur.t;
                    best_goal_nid = top.nid;
                    if (best_goal_col == 0) break; // Optimal 0-collision found!
                }
            }

            if (++exp > max_expansions) break;
            int nt = cur.t + 1;
            if (nt > max_t) continue;

            // 4 moves + wait
            for (int d = 0; d < 5; ++d) {
                int nxt = (d < 4) ? g.nbr[cur.v][d] : cur.v;
                if (nxt == -1) continue;
                int h = dt.get(agent, nxt);
                if (h == INF_DIST || nt + h > max_t) continue;

                int add_c = rt.vertex_conflicts(nxt, nt);
                if (d < 4) add_c += rt.edge_swap_conflicts(nxt, OPP_DIR[d], cur.t);
                int nc = cur.col + add_c;
                if (nc > best_goal_col || (nc == best_goal_col && nt + h >= best_goal_t)) continue;

                uint64_t nk = (static_cast<uint64_t>(nxt) << 20) | static_cast<uint64_t>(nt);
                auto nit = best_col.find(nk);
                if (nit != best_col.end() && nit->second <= nc) continue;
                best_col[nk] = nc;
                int nid = static_cast<int>(nodes.size());
                nodes.push_back({nxt, nt, nc, top.nid});
                pq.push({nc, nt + h, -nt, nid});
            }
        }

        if (best_goal_nid == -1) return false;
        out.clear();
        int nid = best_goal_nid;
        while (nid != -1) {
            out.push_back(nodes[nid].v);
            nid = nodes[nid].parent;
        }
        std::reverse(out.begin(), out.end());
        trim_path(out, goal);
        out_cols = best_goal_col;
        return true;
    }
};

// ============================================================================
// PIBT + Okumura Swap Fallback Initializer (Instant guaranteed feasible init)
// ============================================================================
bool run_pibt_swap(
    const Grid& g,
    const DistTable& dt,
    const std::vector<Task>& tasks,
    int max_steps,
    uint64_t seed,
    std::vector<Path>& out_paths
) {
    const int K = static_cast<int>(tasks.size());
    const int V = g.V;
    std::mt19937 rng(seed);
    std::uniform_real_distribution<double> uni(0.0, 0.001);

    std::vector<int> cur(K), nxt(K, -1);
    std::vector<int> occ_now(V, -1), occ_next(V, -1);
    std::vector<double> prio(K);
    std::vector<int> order(K);

    out_paths.assign(K, {});
    for (int i = 0; i < K; ++i) {
        cur[i] = tasks[i].start;
        occ_now[cur[i]] = i;
        prio[i] = uni(rng);
        order[i] = i;
        out_paths[i].push_back(cur[i]);
    }

    auto is_swap_required = [&](int pusher, int /*puller*/, int v_pusher_origin, int v_puller_origin) -> bool {
        int v_push = v_pusher_origin;
        int v_pull = v_puller_origin;
        int tmp = -1;
        while (dt.get(pusher, v_pull) < dt.get(pusher, v_push)) {
            int n_nbr = g.degree[v_pull];
            if (n_nbr >= 3) return false; // puller can escape at a junction
            if (n_nbr <= 1) return true;  // dead end -> swap required
            // degree == 2: continue away from v_push
            tmp = v_pull;
            int next_v = -1;
            for (int d = 0; d < 4; ++d) {
                int w = g.nbr[v_pull][d];
                if (w != -1 && w != v_push) { next_v = w; break; }
            }
            if (next_v == -1) return true;
            v_push = tmp;
            v_pull = next_v;
            if (v_pull == v_pusher_origin) return false; // cycle
        }
        return false;
    };

    auto is_swap_possible = [&](int v_pusher_origin, int v_puller_origin) -> bool {
        int v_push = v_pusher_origin;
        int v_pull = v_puller_origin;
        while (v_pull != v_pusher_origin) {
            int n_nbr = g.degree[v_push];
            if (n_nbr >= 3) return true; // pusher has an escape branch to reverse swap
            if (n_nbr <= 1) return false;
            int next_v = -1;
            for (int d = 0; d < 4; ++d) {
                int w = g.nbr[v_push][d];
                if (w != -1 && w != v_pull) { next_v = w; break; }
            }
            if (next_v == -1) return false;
            v_pull = v_push;
            v_push = next_v;
        }
        return false;
    };

    std::function<bool(int, int)> pibt_step = [&](int ai, int aj_forbid) -> bool {
        int u = cur[ai];
        // Collect candidates: 4 neighbors + stay
        std::array<int, 5> cands;
        int nc = 0;
        for (int d = 0; d < 4; ++d) {
            if (g.nbr[u][d] != -1) cands[nc++] = g.nbr[u][d];
        }
        cands[nc++] = u;

        // Sort candidates by (dist to goal, occupied_now?, random tie)
        std::array<double, 5> keys;
        for (int k = 0; k < nc; ++k) {
            int v = cands[k];
            double key = static_cast<double>(dt.get(ai, v)) * 10.0;
            if (occ_now[v] != -1 && occ_now[v] != ai) key += 2.0;
            if (v == u) key += 0.5;
            key += uni(rng);
            keys[k] = key;
        }
        // Simple insertion sort (nc <= 5)
        for (int i = 1; i < nc; ++i) {
            int cv = cands[i]; double ck = keys[i];
            int j = i - 1;
            while (j >= 0 && keys[j] > ck) { cands[j + 1] = cands[j]; keys[j + 1] = keys[j]; --j; }
            cands[j + 1] = cv; keys[j + 1] = ck;
        }

        // Check Okumura swap with top candidate
        int swap_agent = -1;
        if (nc >= 2 && cands[0] != u && occ_now[cands[0]] != -1 && occ_now[cands[0]] != ai && nxt[occ_now[cands[0]]] == -1) {
            int ak = occ_now[cands[0]];
            if (ak != aj_forbid && is_swap_required(ai, ak, u, cands[0]) && is_swap_possible(u, cands[0])) {
                swap_agent = ak;
                std::reverse(cands.begin(), cands.begin() + nc);
            }
        }

        for (int k = 0; k < nc; ++k) {
            int v = cands[k];
            if (occ_next[v] != -1) continue;
            if (aj_forbid != -1 && v == cur[aj_forbid]) continue; // prevent edge swap with parent

            int ak = occ_now[v];
            if (ak != -1 && ak != ai && nxt[ak] == u) continue; // edge swap check

            nxt[ai] = v;
            occ_next[v] = ai;

            if (ak != -1 && ak != ai && nxt[ak] == -1) {
                if (!pibt_step(ak, ai)) {
                    occ_next[v] = -1;
                    nxt[ai] = -1;
                    continue;
                }
            }
            // If swap_agent is still unassigned and u is free, pull swap_agent into u!
            if (swap_agent != -1 && nxt[swap_agent] == -1 && occ_next[u] == -1) {
                nxt[swap_agent] = u;
                occ_next[u] = swap_agent;
            }
            return true;
        }
        nxt[ai] = u;
        occ_next[u] = ai;
        return false;
    };

    for (int step = 0; step < max_steps; ++step) {
        bool all_goal = true;
        for (int i = 0; i < K; ++i) {
            if (cur[i] != tasks[i].goal) {
                all_goal = false;
                prio[i] += 1.0;
            } else {
                prio[i] = prio[i] - std::floor(prio[i]); // reset integer part when at goal
            }
        }
        if (all_goal) {
            for (int i = 0; i < K; ++i) trim_path(out_paths[i], tasks[i].goal);
            return true;
        }

        std::sort(order.begin(), order.end(), [&](int a, int b) { return prio[a] > prio[b]; });
        std::fill(nxt.begin(), nxt.end(), -1);
        for (int i : order) {
            if (nxt[i] == -1) pibt_step(i, -1);
        }

        for (int i = 0; i < K; ++i) {
            occ_now[cur[i]] = -1;
            occ_next[nxt[i]] = -1;
        }
        for (int i = 0; i < K; ++i) {
            cur[i] = nxt[i];
            occ_now[cur[i]] = i;
            out_paths[i].push_back(cur[i]);
        }
    }
    return false;
}

// ============================================================================
// Exact Independent Collision Checker (fast internal sanity check)
// ============================================================================
int64_t check_solution_exact(const Grid& g, const std::vector<Task>& tasks, const std::vector<Path>& paths, int& out_collisions) {
    const int K = static_cast<int>(tasks.size());
    int max_len = 0;
    int64_t soc = 0;
    for (int i = 0; i < K; ++i) {
        if (paths[i].empty() || paths[i].front() != tasks[i].start || paths[i].back() != tasks[i].goal) {
            out_collisions = 999999;
            return -1;
        }
        int L = static_cast<int>(paths[i].size()) - 1;
        int last_non_goal = -1;
        for (int t = 0; t <= L; ++t) if (paths[i][t] != tasks[i].goal) last_non_goal = t;
        int arr = (last_non_goal == -1) ? 0 : (last_non_goal + 1);
        soc += arr;
        max_len = std::max(max_len, L);
    }

    std::vector<int> occ_a(g.V, -1), occ_t(g.V, -1);
    std::vector<int> prev_a(g.V, -1), prev_t(g.V, -1);
    int cols = 0;
    for (int t = 0; t <= max_len; ++t) {
        for (int i = 0; i < K; ++i) {
            int cur = (t < static_cast<int>(paths[i].size())) ? paths[i][t] : paths[i].back();
            if (occ_t[cur] == t) ++cols;
            occ_t[cur] = t;
            occ_a[cur] = i;
            if (t > 0) {
                int prev = (t - 1 < static_cast<int>(paths[i].size())) ? paths[i][t - 1] : paths[i].back();
                if (prev != cur && prev_t[cur] == t - 1) {
                    int j = prev_a[cur];
                    if (j != i) {
                        int j_cur = (t < static_cast<int>(paths[j].size())) ? paths[j][t] : paths[j].back();
                        if (j_cur == prev) ++cols;
                    }
                }
            }
        }
        for (int i = 0; i < K; ++i) {
            int cur = (t < static_cast<int>(paths[i].size())) ? paths[i][t] : paths[i].back();
            prev_t[cur] = t;
            prev_a[cur] = i;
        }
    }
    out_collisions = cols;
    return soc;
}

// Count collisions involving each agent (for LNS2 collision repair).
int count_agent_collisions(const Grid& g, const std::vector<Path>& paths, std::vector<int>& col_agents) {
    const int K = static_cast<int>(paths.size());
    int max_len = 0;
    for (const auto& p : paths) max_len = std::max(max_len, static_cast<int>(p.size()) - 1);

    std::vector<int> occ_a(g.V, -1), occ_t(g.V, -1);
    std::vector<int> prev_a(g.V, -1), prev_t(g.V, -1);
    std::vector<uint8_t> has_col(K, 0);
    int total = 0;

    for (int t = 0; t <= max_len; ++t) {
        for (int i = 0; i < K; ++i) {
            int cur = (t < static_cast<int>(paths[i].size())) ? paths[i][t] : paths[i].back();
            if (occ_t[cur] == t) {
                ++total;
                has_col[i] = 1;
                has_col[occ_a[cur]] = 1;
            }
            occ_t[cur] = t;
            occ_a[cur] = i;
            if (t > 0) {
                int prev = (t - 1 < static_cast<int>(paths[i].size())) ? paths[i][t - 1] : paths[i].back();
                if (prev != cur && prev_t[cur] == t - 1) {
                    int j = prev_a[cur];
                    if (j != i) {
                        int j_cur = (t < static_cast<int>(paths[j].size())) ? paths[j][t] : paths[j].back();
                        if (j_cur == prev) {
                            ++total;
                            has_col[i] = 1;
                            has_col[j] = 1;
                        }
                    }
                }
            }
        }
        for (int i = 0; i < K; ++i) {
            int cur = (t < static_cast<int>(paths[i].size())) ? paths[i][t] : paths[i].back();
            prev_t[cur] = t;
            prev_a[cur] = i;
        }
    }
    col_agents.clear();
    for (int i = 0; i < K; ++i) if (has_col[i]) col_agents.push_back(i);
    return total;
}

// ============================================================================
// Initializer: Fast Hard SIPP-PP + LNS2 Soft-Collision Repair + PIBT Fallback
// ============================================================================
bool build_initial_solution(
    const Grid& g,
    const DistTable& dt,
    const std::vector<Task>& tasks,
    uint64_t seed,
    double init_time_sec,
    std::vector<Path>& paths
) {
    const int K = static_cast<int>(tasks.size());
    std::mt19937 rng(seed);
    auto t0 = std::chrono::steady_clock::now();
    auto elapsed = [&]() {
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    };

    // Strategy 1: Prioritized SIPP (longest-first with slight jitter) + Soft-STA* for any failed agents,
    // followed by LNS2 collision-reduction repair!
    ReservationTable rt;
    rt.init(g.V, true);
    SIPPPlanner sipp;
    sipp.init(g.V);
    SoftSTAStar soft;

    std::vector<int> order(K);
    std::iota(order.begin(), order.end(), 0);
    // Mix longest-first and random order depending on seed parity!
    if (seed % 3 == 0) {
        std::sort(order.begin(), order.end(), [&](int a, int b) { return dt.lb[a] > dt.lb[b]; });
    } else if (seed % 3 == 1) {
        std::shuffle(order.begin(), order.end(), rng);
    } else {
        // Ascending goal-degree + descending LB
        std::sort(order.begin(), order.end(), [&](int a, int b) {
            int da = g.degree[tasks[a].goal], db = g.degree[tasks[b].goal];
            if (da != db) return da < db;
            return dt.lb[a] > dt.lb[b];
        });
    }

    paths.assign(K, {});
    for (int a : order) {
        Path p;
        int cap = dt.lb[a] + 600;
        if (sipp.plan(g, dt, rt, a, tasks[a].start, tasks[a].goal, cap, p, 80000)) {
            paths[a] = std::move(p);
            rt.add_path(g, a, paths[a]);
        } else {
            int out_c = 0;
            if (soft.plan(g, dt, rt, a, tasks[a].start, tasks[a].goal, dt.lb[a] + 400, p, out_c, 60000)) {
                paths[a] = std::move(p);
            } else {
                paths[a] = shortest_path(g, dt, a, tasks[a].start, tasks[a].goal, true, rng);
            }
            rt.add_path(g, a, paths[a]);
        }
    }

    std::vector<int> col_agents;
    int total_cols = count_agent_collisions(g, paths, col_agents);
    if (total_cols == 0) return true;

    // LNS2 Collision-Repair Loop
    std::vector<uint8_t> in_sub(K, 0);
    std::vector<int> subset;
    while (total_cols > 0 && elapsed() < init_time_sec) {
        subset.clear();
        int seed_a = col_agents[rng() % col_agents.size()];
        subset.push_back(seed_a);
        in_sub[seed_a] = 1;

        int target_n = std::min(K, 6 + static_cast<int>(rng() % 18));
        // Collect conflicting / nearby agents along seed_a's path
        const auto& sp = paths[seed_a];
        for (int tries = 0; tries < 60 && static_cast<int>(subset.size()) < target_n; ++tries) {
            int t_idx = rng() % sp.size();
            int v = sp[t_idx];
            // Check agents visiting v or parked at v
            for (const auto& [tt, oa] : rt.v_agent_time[v]) {
                if (!in_sub[oa] && std::abs(tt - t_idx) <= 4) {
                    in_sub[oa] = 1;
                    subset.push_back(oa);
                    if (static_cast<int>(subset.size()) >= target_n) break;
                }
            }
            for (const auto& [gt, oa] : rt.g_agent_time[v]) {
                if (!in_sub[oa]) {
                    in_sub[oa] = 1;
                    subset.push_back(oa);
                    if (static_cast<int>(subset.size()) >= target_n) break;
                }
            }
        }
        // Pad with other colliding agents if needed
        while (static_cast<int>(subset.size()) < std::min(target_n, static_cast<int>(col_agents.size()))) {
            int oa = col_agents[rng() % col_agents.size()];
            if (!in_sub[oa]) { in_sub[oa] = 1; subset.push_back(oa); }
            else break;
        }

        // Remove subset
        std::vector<Path> old_paths(subset.size());
        for (size_t i = 0; i < subset.size(); ++i) {
            int a = subset[i];
            old_paths[i] = paths[a];
            rt.remove_path(g, a, paths[a]);
        }

        std::shuffle(subset.begin(), subset.end(), rng);
        for (int a : subset) {
            Path p;
            if (sipp.plan(g, dt, rt, a, tasks[a].start, tasks[a].goal, dt.lb[a] + 500, p, 40000)) {
                paths[a] = std::move(p);
            } else {
                int c = 0;
                if (soft.plan(g, dt, rt, a, tasks[a].start, tasks[a].goal, dt.lb[a] + 450, p, c, 35000)) {
                    paths[a] = std::move(p);
                }
            }
            rt.add_path(g, a, paths[a]);
        }

        int next_cols = count_agent_collisions(g, paths, col_agents);
        if (next_cols <= total_cols) {
            total_cols = next_cols;
        } else {
            // Rollback
            for (int a : subset) rt.remove_path(g, a, paths[a]);
            for (size_t i = 0; i < subset.size(); ++i) {
                int a = subset[i];
                paths[a] = std::move(old_paths[i]);
                rt.add_path(g, a, paths[a]);
            }
            count_agent_collisions(g, paths, col_agents);
        }
        for (int a : subset) in_sub[a] = 0;
    }

    if (total_cols == 0) return true;

    // Fallback: PIBT + Okumura Swap!
    for (int attempt = 0; attempt < 5; ++attempt) {
        if (run_pibt_swap(g, dt, tasks, 2500, seed + 7919 * (attempt + 1), paths)) {
            int chk_c = 0;
            check_solution_exact(g, tasks, paths, chk_c);
            if (chk_c == 0) return true;
        }
    }
    return false;
}

// ============================================================================
// Single-Agent Optimal SIPP Polish Sweep (monotonically non-increasing SOC!)
// ============================================================================
int64_t polish_sweep(
    const Grid& g,
    const DistTable& dt,
    const std::vector<Task>& tasks,
    ReservationTable& rt,
    SIPPPlanner& sipp,
    std::vector<Path>& paths,
    int max_passes = 3
) {
    const int K = static_cast<int>(tasks.size());
    int64_t total_gain = 0;
    std::vector<int> order(K);
    std::iota(order.begin(), order.end(), 0);

    for (int pass = 0; pass < max_passes; ++pass) {
        std::sort(order.begin(), order.end(), [&](int a, int b) {
            return (path_cost(paths[a]) - dt.lb[a]) > (path_cost(paths[b]) - dt.lb[b]);
        });
        int64_t pass_gain = 0;
        for (int a : order) {
            int cur_c = path_cost(paths[a]);
            if (cur_c <= dt.lb[a]) break; // sorted descending by delay
            rt.remove_path(g, a, paths[a]);
            Path np;
            if (sipp.plan(g, dt, rt, a, tasks[a].start, tasks[a].goal, cur_c - 1, np, 100000)) {
                int nc = path_cost(np);
                if (nc < cur_c) {
                    pass_gain += (cur_c - nc);
                    paths[a] = std::move(np);
                }
            }
            rt.add_path(g, a, paths[a]);
        }
        total_gain += pass_gain;
        if (pass_gain == 0) break;
    }
    return total_gain;
}

// ============================================================================
// ALNS Optimizer State (per thread / island)
// ============================================================================
struct ALNSWorker {
    const Grid& g;
    const DistTable& dt;
    const std::vector<Task>& tasks;
    int K = 0;
    std::vector<Path> paths;
    int64_t soc = 0;
    ReservationTable rt;
    SIPPPlanner sipp;
    std::mt19937 rng;

    // Adaptive operator weights (6 destroy operators)
    static constexpr int NUM_OPS = 6;
    std::array<double, NUM_OPS> op_weight = {2.0, 2.0, 1.5, 1.5, 1.5, 0.8};
    std::vector<uint8_t> in_sub;
    std::vector<int> subset;

    // Precomputed list of cells with high traffic (updated periodically)
    std::vector<int> wait_count_cell;

    ALNSWorker(const Grid& g_, const DistTable& dt_, const std::vector<Task>& tasks_, uint64_t seed)
        : g(g_), dt(dt_), tasks(tasks_), K(static_cast<int>(tasks_.size())), rng(seed) {
        in_sub.assign(K, 0);
        wait_count_cell.assign(g.V, 0);
        rt.init(g.V, true);
        sipp.init(g.V);
    }

    void load_solution(const std::vector<Path>& init_paths) {
        paths = init_paths;
        rt.init(g.V, true);
        soc = 0;
        for (int a = 0; a < K; ++a) {
            trim_path(paths[a], tasks[a].goal);
            soc += path_cost(paths[a]);
            rt.add_path(g, a, paths[a]);
        }
    }

    int pick_delayed_agent(bool squared_weight) {
        double sum = 0.0;
        for (int a = 0; a < K; ++a) {
            int d = std::max(0, path_cost(paths[a]) - dt.lb[a]);
            if (d > 0) sum += squared_weight ? (double)d * d : (double)d;
        }
        if (sum <= 0.0) return rng() % K;
        std::uniform_real_distribution<double> dist(0.0, sum);
        double r = dist(rng);
        for (int a = 0; a < K; ++a) {
            int d = std::max(0, path_cost(paths[a]) - dt.lb[a]);
            if (d > 0) {
                r -= squared_weight ? (double)d * d : (double)d;
                if (r <= 0.0) return a;
            }
        }
        return rng() % K;
    }

    void add_agent(int a) {
        if (!in_sub[a]) {
            in_sub[a] = 1;
            subset.push_back(a);
        }
    }

    // Collect agents that touch vertex v within [t_lo, t_hi]
    void collect_at_vertex(int v, int t_lo, int t_hi, int max_n) {
        for (const auto& [tt, oa] : rt.v_agent_time[v]) {
            if (tt >= t_lo && tt <= t_hi) {
                add_agent(oa);
                if (static_cast<int>(subset.size()) >= max_n) return;
            }
        }
        for (const auto& [gt, oa] : rt.g_agent_time[v]) {
            if (gt <= t_hi) {
                add_agent(oa);
                if (static_cast<int>(subset.size()) >= max_n) return;
            }
        }
    }

    void build_destroy_subset(int op, int target_n) {
        subset.clear();
        target_n = std::min(K, std::max(2, target_n));

        if (op == 0) {
            // WORST_DELAY_CONFLICT: trace delayed agent's ideal BFS path AND actual path
            int a = pick_delayed_agent(true);
            add_agent(a);
            Path ideal = shortest_path(g, dt, a, tasks[a].start, tasks[a].goal, false, rng);
            // Sample along ideal path
            int L = static_cast<int>(ideal.size());
            int start_idx = (L > 1) ? (rng() % L) : 0;
            for (int step = 0; step < L && static_cast<int>(subset.size()) < target_n; ++step) {
                int t = (start_idx + step) % L;
                collect_at_vertex(ideal[t], std::max(0, t - 6), t + 12, target_n);
            }
            // Also sample along actual path where agent waited
            const auto& ap = paths[a];
            for (int t = 1; t < static_cast<int>(ap.size()) && static_cast<int>(subset.size()) < target_n; ++t) {
                if (ap[t] == ap[t - 1]) {
                    int v = ap[t];
                    for (int d = 0; d < 4 && static_cast<int>(subset.size()) < target_n; ++d) {
                        int w = g.nbr[v][d];
                        if (w != -1) collect_at_vertex(w, std::max(0, t - 4), t + 6, target_n);
                    }
                }
            }
        } else if (op == 1 && !g.corridors.empty()) {
            // AISLE_CORRIDOR: pick a delayed agent, find a corridor on its path (or random corridor)
            int a = pick_delayed_agent(false);
            int cid = -1;
            const auto& ap = paths[a];
            int t_center = 0;
            for (int tries = 0; tries < 20; ++tries) {
                int idx = rng() % ap.size();
                if (g.corridor_of_cell[ap[idx]] != -1) {
                    cid = g.corridor_of_cell[ap[idx]];
                    t_center = idx;
                    break;
                }
            }
            if (cid == -1) {
                cid = rng() % g.corridors.size();
                t_center = 10 + (rng() % 200);
            }
            add_agent(a);
            int win = 15 + (rng() % 35);
            for (int cell : g.corridors[cid]) {
                collect_at_vertex(cell, std::max(0, t_center - win), t_center + win, target_n);
                if (static_cast<int>(subset.size()) >= target_n) break;
            }
        } else if (op == 2) {
            // INTERSECTION_BOX: pick a cell where a delayed agent waited or detoured, collect nearby box
            int a = pick_delayed_agent(false);
            const auto& ap = paths[a];
            int t0 = rng() % ap.size();
            // Prefer a wait position if one exists
            for (int tries = 0; tries < 15; ++tries) {
                int ti = 1 + (rng() % std::max(1, static_cast<int>(ap.size()) - 1));
                if (ti < static_cast<int>(ap.size()) && ap[ti] == ap[ti - 1]) { t0 = ti; break; }
            }
            int cx = g.gx(ap[t0]), cy = g.gy(ap[t0]);
            int R = 2 + (rng() % 5);
            int W = 8 + (rng() % 20);
            add_agent(a);
            for (int dy = -R; dy <= R && static_cast<int>(subset.size()) < target_n; ++dy) {
                for (int dx = -R; dx <= R && static_cast<int>(subset.size()) < target_n; ++dx) {
                    if (std::abs(dx) + std::abs(dy) > R + 1) continue;
                    int nx = cx + dx, ny = cy + dy;
                    if (!g.in_bounds(nx, ny)) continue;
                    int nv = g.id(nx, ny);
                    if (!g.passable[nv]) continue;
                    collect_at_vertex(nv, std::max(0, t0 - W), t0 + W, target_n);
                }
            }
        } else if (op == 3) {
            // RANDOM_WALK: classic MAPF-LNS random walk from delayed agent
            int cur_a = pick_delayed_agent(true);
            add_agent(cur_a);
            for (int step = 0; step < target_n * 4 && static_cast<int>(subset.size()) < target_n; ++step) {
                const auto& ap = paths[cur_a];
                int t = rng() % ap.size();
                int v = ap[t];
                // Step 1-2 hops from v
                for (int h = 0; h < 2; ++h) {
                    int d = rng() % 4;
                    if (g.nbr[v][d] != -1) v = g.nbr[v][d];
                }
                size_t before = subset.size();
                collect_at_vertex(v, std::max(0, t - 5), t + 5, target_n);
                if (subset.size() > before) cur_a = subset.back();
            }
        } else if (op == 4) {
            // GOAL_BLOCKER: pick delayed agent whose goal is visited by others after lb[a]
            int a = pick_delayed_agent(true);
            add_agent(a);
            int gv = tasks[a].goal;
            int t_lb = dt.lb[a];
            collect_at_vertex(gv, std::max(0, t_lb - 5), INF_T, target_n);
            for (int d = 0; d < 4 && static_cast<int>(subset.size()) < target_n; ++d) {
                int w = g.nbr[gv][d];
                if (w != -1) collect_at_vertex(w, std::max(0, t_lb - 5), path_cost(paths[a]) + 5, target_n);
            }
        } else {
            // RANDOM_DELAY_BIASED
            for (int i = 0; i < target_n * 2 && static_cast<int>(subset.size()) < target_n; ++i) {
                add_agent(pick_delayed_agent(false));
            }
        }

        // Pad if subset too small
        while (static_cast<int>(subset.size()) < std::min(4, target_n)) {
            add_agent(rng() % K);
        }
    }

    // One ALNS iteration: destroy + multi-order SIPP repair + optional 2-opt swap!
    // Returns gain (>= 0).
    int64_t step(int target_n, int num_trials, double plateau_prob) {
        // Pick operator proportional to weight
        double wsum = 0.0;
        for (double w : op_weight) wsum += w;
        std::uniform_real_distribution<double> wd(0.0, wsum);
        double r = wd(rng);
        int op = 0;
        for (int i = 0; i < NUM_OPS; ++i) {
            r -= op_weight[i];
            if (r <= 0.0) { op = i; break; }
        }

        build_destroy_subset(op, target_n);
        const int N = static_cast<int>(subset.size());

        int64_t old_sub_cost = 0;
        int64_t sub_lb_sum = 0;
        std::vector<Path> old_paths(N);
        for (int i = 0; i < N; ++i) {
            int a = subset[i];
            old_paths[i] = paths[a];
            old_sub_cost += path_cost(paths[a]);
            sub_lb_sum += dt.lb[a];
            rt.remove_path(g, a, paths[a]);
        }

        // If subset is already at exact lower bound, cannot improve!
        if (old_sub_cost <= sub_lb_sum) {
            for (int i = 0; i < N; ++i) rt.add_path(g, subset[i], old_paths[i]);
            for (int a : subset) in_sub[a] = 0;
            return 0;
        }

        int64_t best_sub_cost = old_sub_cost;
        bool accept_equal = (std::uniform_real_distribution<double>(0.0, 1.0)(rng) < plateau_prob);
        std::vector<Path> best_paths;
        std::vector<int> best_order;
        bool improved = false;
        bool equal_found = false;

        std::vector<int> order = subset;
        std::vector<Path> trial_paths(N);

        auto eval_order = [&](const std::vector<int>& ord, int64_t budget_limit, bool allow_tie) -> int64_t {
            int64_t rem_lb = sub_lb_sum;
            int64_t cur_cost = 0;
            int placed = 0;
            bool ok = true;
            for (int i = 0; i < N; ++i) {
                int a = ord[i];
                rem_lb -= dt.lb[a];
                int64_t max_allowed = budget_limit - cur_cost - rem_lb - (allow_tie ? 0 : 1);
                if (max_allowed < dt.lb[a]) { ok = false; break; }
                int cap = static_cast<int>(std::min<int64_t>(max_allowed, dt.lb[a] + 900));
                if (!sipp.plan(g, dt, rt, a, tasks[a].start, tasks[a].goal, cap, trial_paths[i], 60000)) {
                    ok = false;
                    break;
                }
                cur_cost += path_cost(trial_paths[i]);
                rt.add_path(g, a, trial_paths[i]);
                ++placed;
            }
            // Remove placed trial paths from rt
            for (int i = placed - 1; i >= 0; --i) {
                rt.remove_path(g, ord[i], trial_paths[i]);
            }
            if (!ok) return -1;
            return cur_cost;
        };

        for (int tr = 0; tr < num_trials; ++tr) {
            if (tr == 0) {
                std::shuffle(order.begin(), order.end(), rng);
            } else if (tr == 1) {
                std::sort(order.begin(), order.end(), [&](int a, int b) {
                    return (path_cost(paths[a]) - dt.lb[a]) > (path_cost(paths[b]) - dt.lb[b]);
                });
            } else if (tr == 2) {
                std::sort(order.begin(), order.end(), [&](int a, int b) {
                    return dt.lb[a] > dt.lb[b];
                });
            } else if (tr == 3) {
                std::reverse(order.begin(), order.end());
            } else {
                std::shuffle(order.begin(), order.end(), rng);
            }

            bool allow_tie = (accept_equal && !improved && !equal_found);
            int64_t c = eval_order(order, best_sub_cost, allow_tie);
            if (c >= 0) {
                if (c < best_sub_cost) {
                    best_sub_cost = c;
                    best_paths = trial_paths;
                    best_order = order;
                    improved = true;
                    if (best_sub_cost == sub_lb_sum) break; // exact LB hit!
                } else if (allow_tie && c == best_sub_cost) {
                    best_paths = trial_paths;
                    best_order = order;
                    equal_found = true;
                }
            }
        }

        // 2-Opt Priority Swap Polish when N <= 14 and we found a good solution with room above LB!
        if (improved && N <= 14 && best_sub_cost > sub_lb_sum) {
            std::vector<int> cur_ord = best_order;
            for (int s = 0; s < std::min(N, 6); ++s) {
                int i = rng() % N;
                int j = rng() % N;
                if (i == j) continue;
                std::swap(cur_ord[i], cur_ord[j]);
                int64_t c = eval_order(cur_ord, best_sub_cost, false);
                if (c >= 0 && c < best_sub_cost) {
                    best_sub_cost = c;
                    best_paths = trial_paths;
                    best_order = cur_ord;
                    if (best_sub_cost == sub_lb_sum) break;
                } else {
                    std::swap(cur_ord[i], cur_ord[j]);
                }
            }
        }

        int64_t gain = 0;
        if (improved || equal_found) {
            gain = old_sub_cost - best_sub_cost;
            for (int i = 0; i < N; ++i) {
                int a = best_order[i];
                paths[a] = std::move(best_paths[i]);
                rt.add_path(g, a, paths[a]);
            }
            soc -= gain;
            if (gain > 0) {
                op_weight[op] = 0.95 * op_weight[op] + 0.05 * std::min(15.0, 1.0 + std::log2(1.0 + gain));
            }
        } else {
            for (int i = 0; i < N; ++i) {
                rt.add_path(g, subset[i], old_paths[i]);
            }
            op_weight[op] = std::max(0.25, 0.998 * op_weight[op]);
        }

        for (int a : subset) in_sub[a] = 0;
        return gain;
    }
};

// ============================================================================
// I/O: Save/Load raw plan files (1 line per agent, raw udlrw)
// ============================================================================
std::string path_to_moves(const Grid& g, const Path& p) {
    std::string s;
    if (p.size() <= 1) return s;
    s.reserve(p.size() - 1);
    for (size_t t = 0; t + 1 < p.size(); ++t) {
        int u = p[t], v = p[t + 1];
        if (u == v) {
            s.push_back('w');
        } else {
            int d = g.dir_between(u, v);
            if (d < 0) throw std::runtime_error("Invalid step in path_to_moves!");
            s.push_back(DCH[d]);
        }
    }
    return s;
}

void save_plan_file(const Grid& g, const std::vector<Path>& paths, const std::string& path) {
    std::string tmp = path + ".tmp";
    std::ofstream out(tmp);
    if (!out) throw std::runtime_error("Cannot write plan file: " + tmp);
    for (const auto& p : paths) {
        out << path_to_moves(g, p) << "\n";
    }
    out.flush();
    out.close();
    std::rename(tmp.c_str(), path.c_str());
}

std::vector<Path> load_plan_file(const Grid& g, const std::vector<Task>& tasks, const std::string& path) {
    std::ifstream in(path);
    if (!in) throw std::runtime_error("Cannot open init plan file: " + path);
    const int K = static_cast<int>(tasks.size());
    std::vector<Path> paths(K);
    std::string line;
    int i = 0;
    while (i < K && std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        int cur = tasks[i].start;
        paths[i].push_back(cur);
        size_t pos = 0;
        while (pos < line.size()) {
            int cnt = 0;
            bool has_num = false;
            while (pos < line.size() && std::isdigit(static_cast<unsigned char>(line[pos]))) {
                has_num = true;
                cnt = cnt * 10 + (line[pos++] - '0');
            }
            if (pos >= line.size()) break;
            char c = line[pos++];
            int reps = has_num ? cnt : 1;
            int d = -1;
            if (c == 'u') d = 0;
            else if (c == 'd') d = 1;
            else if (c == 'l') d = 2;
            else if (c == 'r') d = 3;
            for (int r = 0; r < reps; ++r) {
                if (d >= 0) cur = g.nbr[cur][d];
                paths[i].push_back(cur);
            }
        }
        trim_path(paths[i], tasks[i].goal);
        ++i;
    }
    if (i < K) throw std::runtime_error("Init plan file has fewer than K lines");
    return paths;
}

std::unordered_map<int, int64_t> load_bks_table(const std::string& path) {
    std::unordered_map<int, int64_t> m;
    if (path.empty()) return m;
    std::ifstream in(path);
    int k;
    int64_t bks;
    while (in >> k >> bks) m[k] = bks;
    return m;
}

} // namespace

int main(int argc, char** argv) {
    try {
        std::string map_path, scen_path, out_plan, init_plan, bks_file, cascade_dir;
        int K = 0;
        int threads = 4;
        double time_sec = 60.0;
        double init_sec = 20.0;
        uint64_t seed = 42;
        int min_n = 4, max_n = 36;
        int num_trials = 3;
        int cascade_min_k = 0;
        int cascade_iters = 80;
        int cascade_extra_iters = 300;
        int64_t target_bks = -1;

        for (int i = 1; i < argc; ++i) {
            std::string a = argv[i];
            auto nxt = [&]() -> std::string {
                if (i + 1 >= argc) throw std::runtime_error("Missing value for " + a);
                return argv[++i];
            };
            if (a == "--map") map_path = nxt();
            else if (a == "--scen") scen_path = nxt();
            else if (a == "--k") K = std::stoi(nxt());
            else if (a == "--out") out_plan = nxt();
            else if (a == "--init") init_plan = nxt();
            else if (a == "--threads") threads = std::stoi(nxt());
            else if (a == "--time") time_sec = std::stod(nxt());
            else if (a == "--init-time") init_sec = std::stod(nxt());
            else if (a == "--seed") seed = std::stoull(nxt());
            else if (a == "--min-n") min_n = std::stoi(nxt());
            else if (a == "--max-n") max_n = std::stoi(nxt());
            else if (a == "--trials") num_trials = std::stoi(nxt());
            else if (a == "--target-bks") target_bks = std::stoll(nxt());
            else if (a == "--bks-file") bks_file = nxt();
            else if (a == "--cascade-min-k") cascade_min_k = std::stoi(nxt());
            else if (a == "--cascade-dir") cascade_dir = nxt();
            else if (a == "--cascade-iters") cascade_iters = std::stoi(nxt());
            else if (a == "--cascade-extra-iters") cascade_extra_iters = std::stoi(nxt());
            else throw std::runtime_error("Unknown arg: " + a);
        }

        if (map_path.empty() || scen_path.empty() || K <= 0 || out_plan.empty()) {
            std::cerr << "Usage: mapf_solver --map <m> --scen <s> --k <k> --out <plan> "
                      << "[--threads T] [--time S] [--init <plan>] [--target-bks B]\n";
            return 2;
        }

        auto wall0 = std::chrono::steady_clock::now();
        auto wall_sec = [&]() {
            return std::chrono::duration<double>(std::chrono::steady_clock::now() - wall0).count();
        };

        Grid g = load_map(map_path);
        auto tasks = load_scen(g, scen_path, K);
        DistTable dt;
        dt.build(g, tasks, threads);

        std::cout << "[INFO] Loaded " << map_path << " (" << g.W << "x" << g.H
                  << ", corridors=" << g.corridors.size() << "), K=" << K
                  << ", exact_LB=" << dt.total_lb
                  << (target_bks > 0 ? (", target_BKS=" + std::to_string(target_bks)) : "")
                  << ", bfs_time=" << std::fixed << std::setprecision(2) << wall_sec() << "s\n"
                  << std::flush;

        // Shared global incumbent across island threads
        std::mutex best_mtx;
        std::vector<Path> global_best;
        int64_t global_best_soc = INT64_MAX;

        if (!init_plan.empty()) {
            auto ip = load_plan_file(g, tasks, init_plan);
            int cols = 0;
            int64_t c = check_solution_exact(g, tasks, ip, cols);
            if (cols != 0) throw std::runtime_error("Loaded init plan has collisions=" + std::to_string(cols));
            global_best = std::move(ip);
            global_best_soc = c;
            std::cout << "[INIT] Loaded warm-start SOC=" << global_best_soc
                      << " (gap=" << (global_best_soc - dt.total_lb) << ")\n" << std::flush;
        } else {
            // Parallel multi-start initialization across min(threads, 6) seeds!
            int init_threads = std::max(1, std::min(threads, 6));
            std::vector<std::thread> iths;
            for (int t = 0; t < init_threads; ++t) {
                iths.emplace_back([&, t]() {
                    std::vector<Path> p;
                    if (build_initial_solution(g, dt, tasks, seed + t * 1009ULL, init_sec, p)) {
                        int cols = 0;
                        int64_t c = check_solution_exact(g, tasks, p, cols);
                        if (cols == 0) {
                            std::lock_guard<std::mutex> lk(best_mtx);
                            if (c < global_best_soc) {
                                global_best_soc = c;
                                global_best = std::move(p);
                                std::cout << "[INIT t=" << t << "] Feasible SOC=" << c
                                          << " (gap=" << (c - dt.total_lb)
                                          << (target_bks > 0 ? (", vs_BKS=" + std::to_string(c - target_bks)) : "")
                                          << ") at " << std::fixed << std::setprecision(2) << wall_sec() << "s\n"
                                          << std::flush;
                            }
                        }
                    }
                });
            }
            for (auto& th : iths) th.join();
        }

        if (global_best.empty()) {
            std::cerr << "[FAIL] Could not find an initial collision-free solution.\n";
            return 1;
        }

        // Save initial best right away
        save_plan_file(g, global_best, out_plan);

        // Island-Model Multi-Threaded ALNS!
        double opt_deadline = wall_sec() + time_sec;
        std::atomic<uint64_t> total_iters{0};
        std::atomic<bool> stop_flag{false};

        auto island_fn = [&](int tid) {
            ALNSWorker worker(g, dt, tasks, seed + 104729ULL * (tid + 1));
            {
                std::lock_guard<std::mutex> lk(best_mtx);
                worker.load_solution(global_best);
            }
            // Immediate single-agent polish sweep on thread 0
            if (tid == 0) {
                int64_t pg = polish_sweep(g, dt, tasks, worker.rt, worker.sipp, worker.paths, 3);
                if (pg > 0) {
                    worker.soc -= pg;
                    std::lock_guard<std::mutex> lk(best_mtx);
                    if (worker.soc < global_best_soc) {
                        global_best_soc = worker.soc;
                        global_best = worker.paths;
                        save_plan_file(g, global_best, out_plan);
                        std::cout << "[POLISH] SOC=" << global_best_soc
                                  << " (gap=" << (global_best_soc - dt.total_lb)
                                  << (target_bks > 0 ? (", vs_BKS=" + std::to_string(global_best_soc - target_bks)) : "")
                                  << ") at " << std::fixed << std::setprecision(2) << wall_sec() << "s\n"
                                  << std::flush;
                    }
                }
            }

            // Diversified neighborhood range per island!
            int local_min_n = min_n;
            int local_max_n = (tid % 3 == 0) ? std::min(max_n, 16) : (tid % 3 == 1 ? std::min(max_n, 28) : max_n);
            double last_sync = wall_sec();
            double last_polish = wall_sec();

            while (!stop_flag.load(std::memory_order_relaxed) && wall_sec() < opt_deadline) {
                int N = local_min_n + static_cast<int>(worker.rng() % std::max(1, local_max_n - local_min_n + 1));
                int64_t gain = worker.step(N, num_trials, 0.25);
                total_iters.fetch_add(1, std::memory_order_relaxed);

                if (gain > 0) {
                    std::lock_guard<std::mutex> lk(best_mtx);
                    if (worker.soc < global_best_soc) {
                        global_best_soc = worker.soc;
                        global_best = worker.paths;
                        save_plan_file(g, global_best, out_plan);
                        std::cout << "[ALNS t=" << tid << " it=" << total_iters.load() << "] NEW BEST SOC="
                                  << global_best_soc << " (gap=" << (global_best_soc - dt.total_lb)
                                  << (target_bks > 0 ? (", vs_BKS=" + std::to_string(global_best_soc - target_bks)) : "")
                                  << ") at " << std::fixed << std::setprecision(1) << wall_sec() << "s\n"
                                  << std::flush;
                        if (global_best_soc <= dt.total_lb) stop_flag.store(true);
                    }
                }

                double now = wall_sec();
                if (now - last_polish > 8.0) {
                    last_polish = now;
                    int64_t pg = polish_sweep(g, dt, tasks, worker.rt, worker.sipp, worker.paths, 1);
                    if (pg > 0) {
                        worker.soc -= pg;
                        std::lock_guard<std::mutex> lk(best_mtx);
                        if (worker.soc < global_best_soc) {
                            global_best_soc = worker.soc;
                            global_best = worker.paths;
                            save_plan_file(g, global_best, out_plan);
                            std::cout << "[POLISH t=" << tid << "] NEW BEST SOC=" << global_best_soc
                                      << " (gap=" << (global_best_soc - dt.total_lb) << ") at "
                                      << std::fixed << std::setprecision(1) << wall_sec() << "s\n"
                                      << std::flush;
                        }
                    }
                }

                if (now - last_sync > 10.0) {
                    last_sync = now;
                    std::lock_guard<std::mutex> lk(best_mtx);
                    // Pull global best if lagging behind
                    if (worker.soc > global_best_soc + std::max<int64_t>(50, (global_best_soc - dt.total_lb) / 50)) {
                        worker.load_solution(global_best);
                    }
                }
            }
        };

        if (time_sec > 0.0 && global_best_soc > dt.total_lb) {
            std::vector<std::thread> ths;
            for (int t = 0; t < threads; ++t) ths.emplace_back(island_fn, t);
            for (auto& th : ths) th.join();
        }

        // Final exact sanity check + save
        int final_cols = 0;
        int64_t exact_soc = check_solution_exact(g, tasks, global_best, final_cols);
        if (final_cols != 0) {
            std::cerr << "[FATAL] Internal collision check failed! cols=" << final_cols << "\n";
            return 1;
        }
        save_plan_file(g, global_best, out_plan);
        std::cout << "[DONE] K=" << K << " exact_SOC=" << exact_soc << " LB=" << dt.total_lb
                  << " gap=" << (exact_soc - dt.total_lb)
                  << (target_bks > 0 ? (" vs_BKS=" + std::to_string(exact_soc - target_bks)) : "")
                  << " iters=" << total_iters.load()
                  << " wall=" << std::fixed << std::setprecision(1) << wall_sec() << "s\n"
                  << std::flush;

        // Optional Downward Cascade Mode: step k = K-1 down to cascade_min_k!
        if (cascade_min_k > 0 && !cascade_dir.empty()) {
            auto bks_map = load_bks_table(bks_file);
            std::vector<Path> cur_paths = global_best;
            ALNSWorker cw(g, dt, tasks, seed + 999983ULL);
            cw.load_solution(cur_paths);

            int beats = 0;
            int closed_cnt = 0;
            int64_t total_gain_vs_bks = 0;
            int64_t sub_lb = dt.total_lb;
            // Also check k = K itself
            if (bks_map.count(K) && exact_soc < bks_map[K]) {
                std::string fp = cascade_dir + "/k" + std::to_string(K) + "_soc" + std::to_string(exact_soc) + ".plan";
                save_plan_file(g, cur_paths, fp);
                ++beats;
                if (exact_soc == sub_lb) ++closed_cnt;
                total_gain_vs_bks += (bks_map[K] - exact_soc);
                std::cout << "[CASCADE BEAT] k=" << K << " soc=" << exact_soc
                          << " lb=" << sub_lb << " bks=" << bks_map[K]
                          << " gain=" << (bks_map[K] - exact_soc)
                          << (exact_soc == sub_lb ? " [CLOSED]" : "") << "\n" << std::flush;
            }

            for (int ck = K - 1; ck >= cascade_min_k; --ck) {
                // Remove agent ck (0-indexed)
                cw.rt.remove_path(g, ck, cw.paths[ck]);
                cw.soc -= path_cost(cw.paths[ck]);
                sub_lb -= dt.lb[ck];
                cw.paths.pop_back();
                cw.K = ck;

                // Fast 1-pass single-agent polish sweep on remaining agents
                std::vector<Task> sub_tasks(tasks.begin(), tasks.begin() + ck);
                if (cw.soc > sub_lb) {
                    int64_t pg = polish_sweep(g, dt, sub_tasks, cw.rt, cw.sipp, cw.paths, 1);
                    cw.soc -= pg;
                }

                int64_t bks = bks_map.count(ck) ? bks_map[ck] : -1;
                if (cw.soc > sub_lb && bks > sub_lb) {
                    int iters_to_run = (bks > 0 && cw.soc >= bks) ? cascade_extra_iters : cascade_iters;
                    for (int it = 0; it < iters_to_run && cw.soc > sub_lb; ++it) {
                        int N = 4 + static_cast<int>(cw.rng() % 18);
                        cw.step(N, 2, 0.2);
                    }
                }

                if (bks > 0 && cw.soc < bks) {
                    int chk = 0;
                    int64_t csoc = check_solution_exact(g, sub_tasks, cw.paths, chk);
                    if (chk == 0 && csoc < bks) {
                        std::string fp = cascade_dir + "/k" + std::to_string(ck) + "_soc" + std::to_string(csoc) + ".plan";
                        save_plan_file(g, cw.paths, fp);
                        ++beats;
                        if (csoc == sub_lb) ++closed_cnt;
                        total_gain_vs_bks += (bks - csoc);
                        std::cout << "[CASCADE BEAT] k=" << ck << " soc=" << csoc
                                  << " lb=" << sub_lb << " bks=" << bks
                                  << " gain=" << (bks - csoc)
                                  << (csoc == sub_lb ? " [CLOSED]" : "") << "\n" << std::flush;
                    }
                }
            }
            std::cout << "[CASCADE DONE] beats=" << beats << " closed=" << closed_cnt
                      << " total_gain_vs_bks=" << total_gain_vs_bks
                      << " wall=" << std::fixed << std::setprecision(1) << wall_sec() << "s\n" << std::flush;
        }

        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "ERROR: " << ex.what() << "\n";
        return 1;
    }
}
