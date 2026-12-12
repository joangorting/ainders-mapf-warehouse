// Standalone, zero-shared-code exact MAPF verifier & tracker.pathfinding.ai CSV exporter.
// Classical MAPF semantics (stay-at-target, 4-connected grid, top-left (0,0) when flip_up_down=FALSE).
// Hardened for v1.1.0 offline corpus replay: C++17, requires all 7 CSV columns, nonnegative integer
// solution_cost, explicit TRUE/FALSE flip_up_down, strict RLE validation, and optional verified TSV output.
// Build: c++ -O3 -std=c++17 -Wall -Wextra -Werror -o mapf_verify code/verifier.cpp

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

struct GridMap {
    int width = 0;
    int height = 0;
    std::vector<uint8_t> passable; // 1 = passable, 0 = blocked

    inline bool in_bounds(int x, int y) const {
        return x >= 0 && x < width && y >= 0 && y < height;
    }
    inline bool is_passable(int x, int y) const {
        return in_bounds(x, y) && passable[static_cast<size_t>(y) * width + x] != 0;
    }
    inline int cell_id(int x, int y) const {
        return y * width + x;
    }
};

struct AgentTask {
    int sx = 0, sy = 0;
    int gx = 0, gy = 0;
};

struct VerifyResult {
    bool ok = false;
    int64_t soc = -1;
    int64_t makespan = -1;
    std::string error;
};

bool parse_strict_nonneg_int64(const std::string& s, int64_t& out, int64_t min_val = 0) {
    if (s.empty()) return false;
    int64_t val = 0;
    for (char c : s) {
        if (!std::isdigit(static_cast<unsigned char>(c))) return false;
        int d = c - '0';
        if (val > (std::numeric_limits<int64_t>::max() - d) / 10) return false;
        val = val * 10 + d;
    }
    if (val < min_val) return false;
    out = val;
    return true;
}

bool is_safe_name(const std::string& s) {
    if (s.empty()) return false;
    if (s.find("..") != std::string::npos) return false;
    for (char c : s) {
        if (c == '/' || c == '\\' || c == '\0') return false;
    }
    return true;
}

GridMap load_map(const std::string& path) {
    std::ifstream in(path);
    if (!in) throw std::runtime_error("Cannot open map file: " + path);
    GridMap g;
    std::string line;
    bool in_map = false;
    int row = 0;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!in_map) {
            if (line.rfind("height ", 0) == 0) {
                g.height = std::stoi(line.substr(7));
            } else if (line.rfind("width ", 0) == 0) {
                g.width = std::stoi(line.substr(6));
            } else if (line == "map") {
                if (g.width <= 0 || g.height <= 0)
                    throw std::runtime_error("Invalid map dimensions");
                g.passable.assign(static_cast<size_t>(g.width) * g.height, 0);
                in_map = true;
            }
        } else {
            if (row >= g.height) break;
            if (static_cast<int>(line.size()) < g.width)
                throw std::runtime_error("Map row too short at row " + std::to_string(row));
            for (int x = 0; x < g.width; ++x) {
                char c = line[x];
                bool ok = (c == '.' || c == 'G' || c == 'S');
                g.passable[static_cast<size_t>(row) * g.width + x] = ok ? 1 : 0;
            }
            ++row;
        }
    }
    if (!in_map || row != g.height)
        throw std::runtime_error("Incomplete map file: " + path);
    return g;
}

std::vector<AgentTask> load_scen_all(const std::string& path) {
    std::ifstream in(path);
    if (!in) throw std::runtime_error("Cannot open scen file: " + path);
    std::vector<AgentTask> tasks;
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line.rfind("version", 0) == 0) continue;
        std::istringstream iss(line);
        int bucket, w, h, sx, sy, gx, gy;
        std::string map_file;
        double opt_len;
        if (!(iss >> bucket >> map_file >> w >> h >> sx >> sy >> gx >> gy >> opt_len)) {
            throw std::runtime_error("Malformed scen line: " + line);
        }
        tasks.push_back({sx, sy, gx, gy});
    }
    return tasks;
}

std::vector<AgentTask> load_scen(const std::string& path, int k) {
    auto all = load_scen_all(path);
    if (static_cast<int>(all.size()) < k) {
        throw std::runtime_error("Scen file has fewer than " + std::to_string(k) + " agents");
    }
    all.resize(static_cast<size_t>(k));
    return all;
}

bool decode_rle_plan(const std::string& encoded, std::string& out, std::string& err, bool strict_rle = false) {
    out.clear();
    size_t i = 0;
    const size_t n = encoded.size();
    while (i < n) {
        if (encoded[i] == '\r' || encoded[i] == ' ' || encoded[i] == '\t') {
            err = "Unexpected whitespace in agent motion string";
            return false;
        }
        int64_t count = 0;
        bool has_digits = false;
        if (strict_rle && encoded[i] == '0') {
            err = "Strict RLE forbids zero or leading-zero run-length count";
            return false;
        }
        while (i < n && std::isdigit(static_cast<unsigned char>(encoded[i]))) {
            has_digits = true;
            count = count * 10 + (encoded[i] - '0');
            if (count > 10'000'000) {
                err = "Run-length count overflow";
                return false;
            }
            ++i;
        }
        if (i >= n) {
            err = "Trailing digits without action character";
            return false;
        }
        char act = encoded[i++];
        if (act != 'u' && act != 'd' && act != 'l' && act != 'r' && act != 'w') {
            err = std::string("Invalid action character: '") + act + "'";
            return false;
        }
        if (has_digits) {
            if (count <= 0) {
                err = "Zero run-length count";
                return false;
            }
            if (strict_rle && count == 1) {
                err = "Strict RLE forbids count 1 (use single char instead of 1x)";
                return false;
            }
            out.append(static_cast<size_t>(count), act);
        } else {
            out.push_back(act);
        }
    }
    return true;
}

std::string encode_rle_plan(const std::string& raw) {
    std::string out;
    out.reserve(raw.size());
    size_t i = 0;
    while (i < raw.size()) {
        char c = raw[i];
        size_t j = i + 1;
        while (j < raw.size() && raw[j] == c) ++j;
        size_t len = j - i;
        if (len > 1) out += std::to_string(len);
        out.push_back(c);
        i = j;
    }
    return out;
}

VerifyResult verify_solution(
    const GridMap& g,
    const std::vector<AgentTask>& tasks,
    const std::vector<std::string>& encoded_plans,
    bool flip_up_down = false,
    bool strict_rle = false,
    int64_t expected_cost = -1
) {
    VerifyResult res;
    const int k = static_cast<int>(tasks.size());
    if (static_cast<int>(encoded_plans.size()) != k) {
        res.error = "Plan line count (" + std::to_string(encoded_plans.size()) +
                    ") != agent_count (" + std::to_string(k) + ")";
        return res;
    }

    std::vector<std::vector<int>> paths(k);
    int max_len = 0;
    int64_t soc = 0;
    int64_t makespan = 0;

    for (int i = 0; i < k; ++i) {
        const auto& tk = tasks[i];
        if (!g.is_passable(tk.sx, tk.sy)) {
            res.error = "Agent " + std::to_string(i) + " start cell is blocked/out-of-bounds";
            return res;
        }
        if (!g.is_passable(tk.gx, tk.gy)) {
            res.error = "Agent " + std::to_string(i) + " goal cell is blocked/out-of-bounds";
            return res;
        }

        std::string raw, err;
        if (!decode_rle_plan(encoded_plans[i], raw, err, strict_rle)) {
            res.error = "Agent " + std::to_string(i) + " decode error: " + err;
            return res;
        }

        int x = tk.sx;
        int y = tk.sy;
        auto& p = paths[i];
        p.reserve(raw.size() + 1);
        p.push_back(g.cell_id(x, y));

        const int dy_u = flip_up_down ? +1 : -1;
        const int dy_d = flip_up_down ? -1 : +1;

        for (size_t t = 0; t < raw.size(); ++t) {
            char c = raw[t];
            int nx = x, ny = y;
            if (c == 'u') ny += dy_u;
            else if (c == 'd') ny += dy_d;
            else if (c == 'l') nx -= 1;
            else if (c == 'r') nx += 1;
            else if (c == 'w') { /* wait */ }
            if (!g.in_bounds(nx, ny)) {
                res.error = "Agent " + std::to_string(i) + " out of bounds at t=" + std::to_string(t + 1) +
                            " (" + std::to_string(nx) + "," + std::to_string(ny) + ")";
                return res;
            }
            if (!g.is_passable(nx, ny)) {
                res.error = "Agent " + std::to_string(i) + " hits obstacle at t=" + std::to_string(t + 1) +
                            " (" + std::to_string(nx) + "," + std::to_string(ny) + ")";
                return res;
            }
            x = nx;
            y = ny;
            p.push_back(g.cell_id(x, y));
        }

        if (x != tk.gx || y != tk.gy) {
            res.error = "Agent " + std::to_string(i) + " ends at (" + std::to_string(x) + "," +
                        std::to_string(y) + ") != goal (" + std::to_string(tk.gx) + "," +
                        std::to_string(tk.gy) + ")";
            return res;
        }

        int goal_cell = g.cell_id(tk.gx, tk.gy);
        int last_non_goal = -1;
        for (int t = 0; t < static_cast<int>(p.size()); ++t) {
            if (p[t] != goal_cell) last_non_goal = t;
        }
        int64_t arrival = (last_non_goal == -1) ? 0 : (last_non_goal + 1);
        soc += arrival;
        makespan = std::max(makespan, arrival);
        max_len = std::max(max_len, static_cast<int>(p.size()) - 1);
    }

    // Exact vertex + edge/swap collision check for t = 0..max_len (stay-at-target semantics).
    const int V = g.width * g.height;
    std::vector<int> occ_agent(V, -1);
    std::vector<int> occ_time(V, -1);
    std::vector<int> prev_occ_agent(V, -1);
    std::vector<int> prev_occ_time(V, -1);

    for (int t = 0; t <= max_len; ++t) {
        for (int i = 0; i < k; ++i) {
            const auto& p = paths[i];
            int cur = (t < static_cast<int>(p.size())) ? p[t] : p.back();
            if (occ_time[cur] == t) {
                int other = occ_agent[cur];
                int cx = cur % g.width, cy = cur / g.width;
                res.error = "Vertex collision at t=" + std::to_string(t) + " cell=(" +
                            std::to_string(cx) + "," + std::to_string(cy) + ") between agents " +
                            std::to_string(other) + " and " + std::to_string(i);
                return res;
            }
            occ_time[cur] = t;
            occ_agent[cur] = i;

            if (t > 0) {
                int prev = ((t - 1) < static_cast<int>(p.size())) ? p[t - 1] : p.back();
                if (prev != cur) {
                    if (prev_occ_time[cur] == t - 1) {
                        int j = prev_occ_agent[cur];
                        if (j != i) {
                            const auto& pj = paths[j];
                            int j_cur = (t < static_cast<int>(pj.size())) ? pj[t] : pj.back();
                            if (j_cur == prev) {
                                res.error = "Edge/swap collision at t=" + std::to_string(t - 1) +
                                            "->" + std::to_string(t) + " between agents " +
                                            std::to_string(j) + " and " + std::to_string(i);
                                return res;
                            }
                        }
                    }
                }
            }
        }
        for (int i = 0; i < k; ++i) {
            const auto& p = paths[i];
            int cur = (t < static_cast<int>(p.size())) ? p[t] : p.back();
            prev_occ_time[cur] = t;
            prev_occ_agent[cur] = i;
        }
    }

    if (expected_cost >= 0 && soc != expected_cost) {
        res.error = "SOC mismatch: computed " + std::to_string(soc) +
                    " != expected " + std::to_string(expected_cost);
        return res;
    }

    res.ok = true;
    res.soc = soc;
    res.makespan = makespan;
    return res;
}

std::vector<std::string> split_plan_lines(const std::string& plan_str) {
    std::vector<std::string> lines;
    std::string cur;
    for (size_t i = 0; i < plan_str.size(); ++i) {
        char c = plan_str[i];
        if (c == '\r') continue;
        if (c == '\n') {
            lines.push_back(cur);
            cur.clear();
        } else {
            cur.push_back(c);
        }
    }
    lines.push_back(cur);
    return lines;
}

// Parse CSV supporting quoted multiline fields (RFC 4180).
std::vector<std::vector<std::string>> parse_csv_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("Cannot open CSV file: " + path);
    std::string data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());

    std::vector<std::vector<std::string>> rows;
    std::vector<std::string> row;
    std::string field;
    bool in_quotes = false;
    size_t i = 0;
    while (i < data.size()) {
        char c = data[i];
        if (in_quotes) {
            if (c == '"') {
                if (i + 1 < data.size() && data[i + 1] == '"') {
                    field.push_back('"');
                    i += 2;
                } else {
                    in_quotes = false;
                    ++i;
                }
            } else {
                field.push_back(c);
                ++i;
            }
        } else {
            if (c == '"') {
                in_quotes = true;
                ++i;
            } else if (c == ',') {
                row.push_back(field);
                field.clear();
                ++i;
            } else if (c == '\r') {
                ++i;
            } else if (c == '\n') {
                row.push_back(field);
                field.clear();
                if (!(row.size() == 1 && row[0].empty())) rows.push_back(std::move(row));
                row.clear();
                ++i;
            } else {
                field.push_back(c);
                ++i;
            }
        }
    }
    if (in_quotes) throw std::runtime_error("Unterminated quote in CSV");
    if (!field.empty() || !row.empty()) {
        row.push_back(field);
        rows.push_back(std::move(row));
    }
    return rows;
}

int run_selftest() {
    GridMap g;
    g.width = 4;
    g.height = 3;
    g.passable.assign(12, 1);
    g.passable[1 * 4 + 1] = 0; // obstacle at (1,1)

    std::vector<AgentTask> tasks = {{0, 0, 3, 0}, {3, 0, 0, 0}};
    auto r_pos = verify_solution(g, tasks, {"3r", "2d3l2u"}, false, true, 10);
    if (!r_pos.ok || r_pos.soc != 10) {
        std::cerr << "FAIL positive control: " << r_pos.error << "\n";
        return 1;
    }

    auto r1 = verify_solution(g, {{0, 0, 0, 0}}, {"u"});
    if (r1.ok) { std::cerr << "FAIL tamper 1 (OOB) was accepted!\n"; return 1; }

    auto r2 = verify_solution(g, {{0, 1, 2, 1}}, {"rr"});
    if (r2.ok) { std::cerr << "FAIL tamper 2 (obstacle) was accepted!\n"; return 1; }

    auto r3 = verify_solution(g, {{0, 0, 2, 0}, {2, 0, 0, 0}}, {"rr", "ll"});
    if (r3.ok) { std::cerr << "FAIL tamper 3 (vertex collision) was accepted!\n"; return 1; }

    auto r4 = verify_solution(g, {{1, 0, 1, 0}, {0, 0, 2, 0}}, {"", "rr"});
    if (r4.ok) { std::cerr << "FAIL tamper 4 (parked-at-goal collision) was accepted!\n"; return 1; }

    auto r5 = verify_solution(g, {{0, 0, 1, 0}, {1, 0, 0, 0}}, {"r", "l"});
    if (r5.ok) { std::cerr << "FAIL tamper 5 (edge swap) was accepted!\n"; return 1; }

    auto r6 = verify_solution(g, {{0, 0, 2, 0}}, {"r"});
    if (r6.ok) { std::cerr << "FAIL tamper 6 (wrong goal) was accepted!\n"; return 1; }

    auto r7 = verify_solution(g, tasks, {"3r", "2d3l2u"}, false, true, 9);
    if (r7.ok) { std::cerr << "FAIL tamper 7 (SOC mismatch) was accepted!\n"; return 1; }

    auto r8 = verify_solution(g, {{0, 0, 1, 0}}, {"1r"}, false, true);
    if (r8.ok) { std::cerr << "FAIL tamper 8 (strict RLE 1r) was accepted!\n"; return 1; }

    auto r8b = verify_solution(g, {{0, 0, 2, 0}}, {"02r"}, false, true);
    if (r8b.ok) { std::cerr << "FAIL tamper 8b (strict RLE leading zero 02r) was accepted!\n"; return 1; }

    auto r9 = verify_solution(g, {{0, 0, 1, 0}}, {"rwlrww"}, false, false, 4);
    if (!r9.ok || r9.soc != 4) {
        std::cerr << "FAIL stay-at-goal SOC semantics: " << r9.error << "\n";
        return 1;
    }

    std::cout << "SELFTEST PASS: 1 positive control + 9 negative tamper controls + stay-at-goal SOC verified.\n";
    return 0;
}

std::vector<std::string> read_plan_file(const std::string& path) {
    std::ifstream in(path);
    if (!in) throw std::runtime_error("Cannot open plan file: " + path);
    std::vector<std::string> lines;
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        lines.push_back(line);
    }
    return lines;
}

std::string trim_trailing_goal_waits(const AgentTask& tk, const std::string& raw, bool flip_up_down) {
    int x = tk.sx, y = tk.sy;
    const int dy_u = flip_up_down ? +1 : -1;
    const int dy_d = flip_up_down ? -1 : +1;
    int last_non_goal = (x == tk.gx && y == tk.gy) ? -1 : 0;
    for (size_t t = 0; t < raw.size(); ++t) {
        char c = raw[t];
        if (c == 'u') y += dy_u;
        else if (c == 'd') y += dy_d;
        else if (c == 'l') x -= 1;
        else if (c == 'r') x += 1;
        if (x != tk.gx || y != tk.gy) last_non_goal = static_cast<int>(t + 1);
    }
    int len = (last_non_goal == -1) ? 0 : (last_non_goal + 1);
    return raw.substr(0, std::min<size_t>(raw.size(), static_cast<size_t>(len)));
}

} // namespace

int main(int argc, char** argv) {
    try {
        if (argc < 2) {
            std::cerr << "Usage:\n"
                      << "  mapf_verify --selftest\n"
                      << "  mapf_verify --map <map> --scen <scen> --k <k> --plan <plan_file> [--expected-cost <c>] [--strict-rle]\n"
                      << "  mapf_verify --verify-csv <csv> --bench-dir <benchmarks_dir> [--strict-rle] [--emit-verified-tsv <tsv>]\n"
                      << "  mapf_verify --export-csv <out_csv> --map <map> --scen <scen> --k <k> --plan <plan_file> "
                      << "--map-name <name> --scen-type <even|random> --type-id <id> [--append]\n";
            return 2;
        }

        std::string mode;
        std::string map_path, scen_path, plan_path, plan_dir, csv_path, bench_dir, emit_tsv_path;
        std::string map_name, scen_type;
        int k = -1, type_id = -1;
        int64_t expected_cost = -1;
        bool strict_rle = false;
        bool append_csv = false;

        for (int i = 1; i < argc; ++i) {
            std::string arg = argv[i];
            auto next = [&]() -> std::string {
                if (i + 1 >= argc) throw std::runtime_error("Missing value for " + arg);
                return argv[++i];
            };
            if (arg == "--selftest") mode = "selftest";
            else if (arg == "--verify-csv") { mode = "verify_csv"; csv_path = next(); }
            else if (arg == "--export-csv") { mode = "export_csv"; csv_path = next(); }
            else if (arg == "--batch-export-csv") { mode = "batch_export_csv"; csv_path = next(); }
            else if (arg == "--emit-verified-tsv") emit_tsv_path = next();
            else if (arg == "--map") map_path = next();
            else if (arg == "--scen") scen_path = next();
            else if (arg == "--plan") plan_path = next();
            else if (arg == "--plan-dir") plan_dir = next();
            else if (arg == "--bench-dir") bench_dir = next();
            else if (arg == "--map-name") map_name = next();
            else if (arg == "--scen-type") scen_type = next();
            else if (arg == "--k") k = std::stoi(next());
            else if (arg == "--type-id") type_id = std::stoi(next());
            else if (arg == "--expected-cost") expected_cost = std::stoll(next());
            else if (arg == "--strict-rle") strict_rle = true;
            else if (arg == "--append") append_csv = true;
            else throw std::runtime_error("Unknown arg: " + arg);
        }

        if (mode == "selftest") return run_selftest();

        if (mode == "verify_csv") {
            if (bench_dir.empty()) throw std::runtime_error("--bench-dir is required for --verify-csv");
            auto rows = parse_csv_file(csv_path);
            if (rows.size() < 2) throw std::runtime_error("CSV has no data rows");
            const auto& hdr = rows[0];
            auto col = [&](const std::string& name) -> int {
                for (size_t j = 0; j < hdr.size(); ++j) if (hdr[j] == name) return static_cast<int>(j);
                return -1;
            };
            int c_map = col("map_name"), c_st = col("scen_type"), c_tid = col("type_id");
            int c_k = col("agent_count"), c_plan = col("solution_plan");
            int c_flip = col("flip_up_down"), c_cost = col("solution_cost");
            if (c_map < 0 || c_st < 0 || c_tid < 0 || c_k < 0 || c_plan < 0 || c_flip < 0 || c_cost < 0)
                throw std::runtime_error(
                    "CSV missing one or more required 7 columns "
                    "(map_name,scen_type,type_id,agent_count,solution_plan,flip_up_down,solution_cost)"
                );

            std::ofstream tsv_out;
            if (!emit_tsv_path.empty()) {
                tsv_out.open(emit_tsv_path, std::ios::trunc);
                if (!tsv_out) throw std::runtime_error("Cannot open --emit-verified-tsv output: " + emit_tsv_path);
                tsv_out << "row_index\tmap_name\tscen_type\ttype_id\tagent_count\tflip_up_down\trecomputed_soc\tmakespan\n";
            }

            std::unordered_map<std::string, GridMap> map_cache;
            std::unordered_map<std::string, std::vector<AgentTask>> scen_cache;
            int passed = 0;

            for (size_t r = 1; r < rows.size(); ++r) {
                const auto& row = rows[r];
                if (row.size() != hdr.size()) {
                    std::cerr << "FAIL CSV row " << r << ": column count (" << row.size()
                              << ") != header count (" << hdr.size() << ")\n";
                    return 1;
                }
                const std::string& mn = row[c_map];
                const std::string& st = row[c_st];
                if (!is_safe_name(mn)) {
                    std::cerr << "FAIL CSV row " << r << ": invalid map_name '" << mn << "'\n";
                    return 1;
                }
                if (st != "even" && st != "random") {
                    std::cerr << "FAIL CSV row " << r << ": invalid scen_type '" << st << "'\n";
                    return 1;
                }

                int64_t tid64 = 0, ak64 = 0, claimed = -1;
                if (!parse_strict_nonneg_int64(row[c_tid], tid64, 1) || tid64 > std::numeric_limits<int>::max()) {
                    std::cerr << "FAIL CSV row " << r << ": invalid type_id '" << row[c_tid] << "'\n";
                    return 1;
                }
                if (!parse_strict_nonneg_int64(row[c_k], ak64, 1) || ak64 > std::numeric_limits<int>::max()) {
                    std::cerr << "FAIL CSV row " << r << ": invalid agent_count '" << row[c_k] << "'\n";
                    return 1;
                }
                if (!parse_strict_nonneg_int64(row[c_cost], claimed, 0)) {
                    std::cerr << "FAIL CSV row " << r << ": missing or malformed nonnegative integer solution_cost '"
                              << row[c_cost] << "'\n";
                    return 1;
                }

                const std::string& flip_str = row[c_flip];
                bool flip = false;
                if (flip_str == "TRUE") {
                    flip = true;
                } else if (flip_str == "FALSE") {
                    flip = false;
                } else {
                    std::cerr << "FAIL CSV row " << r << ": unrecognized flip_up_down orientation '"
                              << flip_str << "' (must be TRUE or FALSE)\n";
                    return 1;
                }

                int tid = static_cast<int>(tid64);
                int ak = static_cast<int>(ak64);

                auto mit = map_cache.find(mn);
                if (mit == map_cache.end()) {
                    mit = map_cache.emplace(mn, load_map(bench_dir + "/maps/" + mn + ".map")).first;
                }
                const GridMap& g = mit->second;

                std::string sp = bench_dir + "/scen-" + st + "/" + mn + "-" + st + "-" + std::to_string(tid) + ".scen";
                auto sit = scen_cache.find(sp);
                if (sit == scen_cache.end()) {
                    sit = scen_cache.emplace(sp, load_scen_all(sp)).first;
                }
                const auto& all_tasks = sit->second;
                if (static_cast<int>(all_tasks.size()) < ak) {
                    std::cerr << "FAIL CSV row " << r << ": scen file has fewer than " << ak << " agents\n";
                    return 1;
                }
                std::vector<AgentTask> tasks(all_tasks.begin(), all_tasks.begin() + ak);

                auto lines = split_plan_lines(row[c_plan]);
                auto vr = verify_solution(g, tasks, lines, flip, strict_rle, claimed);
                if (!vr.ok) {
                    std::cerr << "FAIL CSV row " << r << " (" << mn << " " << st << "-" << tid
                              << " k=" << ak << "): " << vr.error << "\n";
                    return 1;
                }
                if (tsv_out.is_open()) {
                    tsv_out << r << "\t" << mn << "\t" << st << "\t" << tid << "\t" << ak << "\t"
                            << flip_str << "\t" << vr.soc << "\t" << vr.makespan << "\n";
                }
                ++passed;
            }
            if (tsv_out.is_open()) tsv_out.flush();
            std::cout << "CSV VERIFY PASS: " << passed << " rows verified cleanly.\n";
            return 0;
        }

        if (mode == "batch_export_csv") {
            auto g = load_map(map_path);
            std::regex pat("^k([0-9]+)_soc([0-9]+)\\.plan$");
            struct Entry { int k; int64_t soc; std::string path; };
            std::vector<Entry> entries;
            int max_k_seen = 0;
            for (const auto& de : std::filesystem::directory_iterator(plan_dir)) {
                if (!de.is_regular_file()) continue;
                std::string fn = de.path().filename().string();
                std::smatch m;
                if (std::regex_match(fn, m, pat)) {
                    int kv = std::stoi(m[1].str());
                    int64_t sv = std::stoll(m[2].str());
                    entries.push_back({kv, sv, de.path().string()});
                    max_k_seen = std::max(max_k_seen, kv);
                }
            }
            if (entries.empty()) {
                std::cout << "BATCH EXPORT: 0 files.\n";
                return 0;
            }
            std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) {
                if (a.k != b.k) return a.k < b.k;
                return a.soc < b.soc;
            });
            std::vector<Entry> dedup;
            for (const auto& e : entries) {
                if (dedup.empty() || dedup.back().k != e.k) dedup.push_back(e);
            }
            auto all_tasks = load_scen(scen_path, max_k_seen);

            std::ofstream out(csv_path, std::ios::trunc);
            if (!out) throw std::runtime_error("Cannot open output CSV: " + csv_path);
            out << "map_name,scen_type,type_id,agent_count,solution_plan,flip_up_down,solution_cost\n";
            int exported = 0;
            for (const auto& e : dedup) {
                std::vector<AgentTask> sub_tasks(all_tasks.begin(), all_tasks.begin() + e.k);
                auto raw_lines = read_plan_file(e.path);
                auto vr = verify_solution(g, sub_tasks, raw_lines, false, false, e.soc);
                if (!vr.ok) {
                    std::cerr << "BATCH VERIFY FAIL k=" << e.k << ": " << vr.error << "\n";
                    return 1;
                }
                std::string rle_joined;
                std::vector<std::string> rle_lines(e.k);
                for (int i = 0; i < e.k; ++i) {
                    std::string raw, err;
                    if (!decode_rle_plan(raw_lines[i], raw, err, false)) throw std::runtime_error(err);
                    std::string trimmed = trim_trailing_goal_waits(sub_tasks[i], raw, false);
                    rle_lines[i] = encode_rle_plan(trimmed);
                    if (i > 0) rle_joined.push_back('\n');
                    rle_joined += rle_lines[i];
                }
                auto vr2 = verify_solution(g, sub_tasks, rle_lines, false, true, vr.soc);
                if (!vr2.ok) {
                    std::cerr << "BATCH RLE RE-VERIFY FAIL k=" << e.k << ": " << vr2.error << "\n";
                    return 1;
                }
                out << map_name << "," << scen_type << "," << type_id << "," << e.k << ",\""
                    << rle_joined << "\",FALSE," << vr2.soc << "\n";
                ++exported;
            }
            out.flush();
            std::cout << "BATCH EXPORT OK: exported=" << exported << " csv=" << csv_path << "\n";
            return 0;
        }

        if (mode == "export_csv") {
            auto g = load_map(map_path);
            auto tasks = load_scen(scen_path, k);
            auto raw_lines = read_plan_file(plan_path);
            auto vr = verify_solution(g, tasks, raw_lines, false, false, expected_cost);
            if (!vr.ok) {
                std::cerr << "EXPORT ABORTED (invalid plan): " << vr.error << "\n";
                return 1;
            }
            std::string rle_joined;
            std::vector<std::string> rle_lines(k);
            for (int i = 0; i < k; ++i) {
                std::string raw, err;
                if (!decode_rle_plan(raw_lines[i], raw, err, false))
                    throw std::runtime_error(err);
                std::string trimmed = trim_trailing_goal_waits(tasks[i], raw, false);
                rle_lines[i] = encode_rle_plan(trimmed);
                if (i > 0) rle_joined.push_back('\n');
                rle_joined += rle_lines[i];
            }
            auto vr2 = verify_solution(g, tasks, rle_lines, false, true, vr.soc);
            if (!vr2.ok) {
                std::cerr << "EXPORT INTERNAL ERROR (RLE re-verify failed): " << vr2.error << "\n";
                return 1;
            }
            bool need_header = true;
            if (append_csv) {
                std::ifstream chk(csv_path);
                if (chk.good() && chk.peek() != std::ifstream::traits_type::eof()) need_header = false;
            }
            std::ofstream out(csv_path, append_csv ? std::ios::app : std::ios::trunc);
            if (!out) throw std::runtime_error("Cannot open output CSV: " + csv_path);
            if (need_header) {
                out << "map_name,scen_type,type_id,agent_count,solution_plan,flip_up_down,solution_cost\n";
            }
            out << map_name << "," << scen_type << "," << type_id << "," << k << ",\""
                << rle_joined << "\",FALSE," << vr2.soc << "\n";
            out.flush();
            std::cout << "EXPORT OK: " << map_name << " " << scen_type << "-" << type_id
                      << " k=" << k << " soc=" << vr2.soc << " makespan=" << vr2.makespan << "\n";
            return 0;
        }

        auto g = load_map(map_path);
        auto tasks = load_scen(scen_path, k);
        auto lines = read_plan_file(plan_path);
        auto vr = verify_solution(g, tasks, lines, false, strict_rle, expected_cost);
        if (!vr.ok) {
            std::cerr << "VERIFY FAIL: " << vr.error << "\n";
            return 1;
        }
        std::cout << "VERIFY PASS: k=" << k << " soc=" << vr.soc << " makespan=" << vr.makespan << "\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "ERROR: " << ex.what() << "\n";
        return 1;
    }
}
