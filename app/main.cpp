#include "ast_dump.hpp"
#include "directives.hpp"
#include "fs_resolver.hpp"
#include "inspect.hpp"
#include "ls.hpp"
#include "modules.hpp"
#include "render_gif.hpp"
#include "render_png.hpp"
#include "seed_arg.hpp"
#include "version.hpp"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#elif defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

// levelscript — the LevelScript CLI. A thin client of the public API: everything it
// does (compile, generate, read cells) a game can do the same way.

static void usage(char const* argv0) {
    std::cerr << "Usage: " << argv0
              << " [--seed N] [--entry name] [--param name=value ...] [--inspect | --profile]\n"
              << "       [--png out.png [--scale N] | --gif out.gif [--scale N] [--fps N] [--end-hold N] [--steady]\n"
              << "        | --json] <file.lvs>\n"
              << "       " << argv0 << " --check [--seed N] [--param name=value ...] <file.lvs>\n"
              << "       " << argv0 << " --ast [--no-spans] <file.lvs>\n"
              << "       " << argv0 << " --version\n"
              << "  --seed   the seed (default: the file's // @seed=N, else the clock); decimal,\n"
              << "           or hex as the debugger shows it (72B709BB, 0x00012345)\n"
              << "  --entry  the sequence to run (default: the file's @entry, else main)\n"
              << "  --check  verify the file's // @expect directives, run with its @seed (else 42)\n"
              << "           and @param values; prints each failure, exit 1 if any\n"
              << "  --ast    print the file's syntax tree; --no-spans leaves out source ranges\n"
              << "  --profile  run once and print time and rule applications per statement\n"
              << "           instead of the level\n"
              << "  --png    write the level as an image instead of printing it, drawn from\n"
              << "           the debugger's <file.lvs>.json (its fill, ramp, tiles, corner and\n"
              << "           shape views; numbers on their @ramp); --scale sizes each tile\n"
              << "           pixel (default 1)\n"
              << "  --gif    write the generation as it plays, drawn like --png and paced like\n"
              << "           the lab's Play: statements with no @speed speed up as they play\n"
              << "           (--steady: one change per tick, as the debugger plays), the others\n"
              << "           as their @speed says, each result held for its @hold ticks; --fps\n"
              << "           sets the ticks per second (default 30, at most 50), --end-hold the\n"
              << "           ticks the finished level stays before the loop (default 60)\n"
              << "  --json   print the level as JSON instead: every grid layer, cell by cell,\n"
              << "           and every graph layer derived from it (nodes, regions, edges);\n"
              << "           for figures and other tools\n";
}

static void print_level(ls::level const& lv, std::ostream& out) {
    for (int i = 0; i < lv.layer_count(); ++i) {
        out << "=== " << lv.layer_name(i) << " ===\n";
        ls::grid g = lv.layer(i);
        for (int y = 0; y < lv.height(); ++y) {
            for (int x = 0; x < lv.width(); ++x) {
                int v = g.at(x, y);
                if (g.is_empty(x, y))    out << '.';   // a number cell may hold -1
                else if (g.is_number())  out << v;
                else                     out << g.valueName(v)[0];
                if (x + 1 < lv.width()) out << ' ';
            }
            out << '\n';
        }
        out << '\n';
    }
}

// --json: the level as data for figures and other tools. Rows are y, top first.
//   {"file","entry","seed","width","height",
//    "layers":[{"name","kind":"tags"|"number","cells":[[...row]...]}],
//    "graphs":[{"name","source","nodes":[{"id","size"}],"edges":[[a,b]...],
//               "node_of":[[...row]...]}]}
// A tag cell is its value name, "." when empty, "a|b" for a union; a number
// cell is its number, null when empty. node_of is -1 where no node covers
// the cell. Each edge is listed once, a < b.
static void json_string(std::ostream& out, std::string const& s) {
    out << '"';
    for (char c : s) {
        if (c == '"' || c == '\\') out << '\\' << c;
        else if ((unsigned char)c < 0x20) { char b[8]; std::snprintf(b, sizeof b, "\\u%04x", c); out << b; }
        else out << c;
    }
    out << '"';
}

static void print_json(ls::level const& lv, std::string const& file,
                       std::string const& entry, uint64_t seed, std::ostream& out) {
    int const w = lv.width(), h = lv.height();
    out << "{\"file\":";  json_string(out, file);
    out << ",\"entry\":"; json_string(out, entry);
    out << ",\"seed\":" << seed << ",\"width\":" << w << ",\"height\":" << h;
    out << ",\n\"layers\":[";
    for (int i = 0; i < lv.layer_count(); ++i) {
        ls::grid g = lv.layer(i);
        out << (i ? ",\n" : "\n") << "{\"name\":"; json_string(out, lv.layer_name(i));
        out << ",\"kind\":\"" << (g.is_number() ? "number" : "tags") << "\",\"cells\":[";
        for (int y = 0; y < h; ++y) {
            out << (y ? ",\n " : "\n ") << '[';
            for (int x = 0; x < w; ++x) {
                if (x) out << ',';
                if (g.is_empty(x, y)) { out << (g.is_number() ? "null" : "\".\""); continue; }
                int v = g.at(x, y);
                if (g.is_number()) { out << v; continue; }
                std::string names;
                for (int b = 0; b < 31; ++b)
                    if (v & (1 << b)) {
                        std::string n = g.valueName(1 << b);
                        if (n.empty()) continue;
                        if (!names.empty()) names += '|';
                        names += n;
                    }
                json_string(out, names.empty() ? "." : names);
            }
            out << ']';
        }
        out << "]}";
    }
    out << "],\n\"graphs\":[";
    for (int i = 0; i < lv.graph_count(); ++i) {
        std::string gname = lv.graph_name(i);
        ls::graph g = lv.graph(gname);
        out << (i ? ",\n" : "\n") << "{\"name\":"; json_string(out, gname);
        out << ",\"source\":"; json_string(out, lv.graph_source(i));
        out << ",\"nodes\":[";
        for (int n = 0; n < g.node_count(); ++n)
            out << (n ? "," : "") << "{\"id\":" << n << ",\"size\":" << g.node_size(n) << '}';
        out << "],\"edges\":[";
        bool first = true;
        for (int n = 0; n < g.node_count(); ++n)
            for (int m : g.neighbors(n))
                if (n < m) { out << (first ? "" : ",") << '[' << n << ',' << m << ']'; first = false; }
        out << "],\"node_of\":[";
        for (int y = 0; y < h; ++y) {
            out << (y ? ",\n " : "\n ") << '[';
            for (int x = 0; x < w; ++x) out << (x ? "," : "") << g.node_at(x, y);
            out << ']';
        }
        out << "]}";
    }
    out << "]}\n";
}

// --check: the file's test directives (spec Appendix B). Runs --entry, else
// @entry, else main, with
// --seed, else @seed, else 42, and the @param values (--param overrides
// them), then verifies every @expect:
//   error                          the compile fails
//   stderr-contains TEXT           a compile error contains TEXT - or, with
//                                  run-ok, a warning of the compile or the run
//   run-ok                         the compile succeeds (also without @expect)
//   grid G count(CELL) OP N        cells of G holding CELL (a value, '.' or a number)
static int check_expectations(std::string const& source, std::string const& name,
                              std::optional<uint64_t> seed,
                              std::vector<std::pair<std::string, int>> const& cli_params,
                              std::string const& cli_entry) {
    auto dirs = ls::read_directives(source, name, fs_resolver());
    std::cerr << dirs.warnings.format_all();
    std::string const entry_name = cli_entry.empty() ? dirs.entry() : cli_entry;

    bool want_error = false, run_ok = false;
    std::vector<std::string> contains, counts;
    for (auto const& e : dirs.expects()) {
        if (e == "error")                               want_error = true;
        else if (e == "run-ok")                         run_ok = true;
        else if (e.rfind("stderr-contains ", 0) == 0)   contains.push_back(e.substr(16));
        else                                            counts.push_back(e);
    }
    if (!contains.empty() && !run_ok) want_error = true;

    std::string warnings;
    auto gen = ls::generator::compile(source, name, fs_resolver(),
                                      [&](std::string const& w) { warnings += w + "\n"; });
    std::vector<std::string> failures;
    if (want_error) {
        if (gen) failures.push_back("expected a compile error, got none");
        for (auto const& c : contains)
            if (gen.error().find(c) == std::string::npos)
                failures.push_back("expected an error containing '" + c + "'");
    } else if (!gen) {
        failures.push_back("expected a clean compile, got:\n" + gen.error());
    } else if (int entry = gen.sequence(entry_name); entry < 0) {
        if (!counts.empty()) failures.push_back("no sequence '" + entry_name + "' to run");
    } else {
        auto params = dirs.params();
        for (auto const& p : cli_params) params.push_back(p);   // later ones win
        ls::level lv = gen.generate(entry, seed.value_or(dirs.seed().value_or(42)), params);
        for (auto const& c : contains)
            if (warnings.find(c) == std::string::npos)
                failures.push_back("expected a warning containing '" + c + "'");
        for (auto const& e : counts) {
            std::istringstream in(e);
            std::string kw, layer, call, op;
            long long n = 0;
            in >> kw >> layer >> call >> op >> n;
            std::string cell = call.substr(6, call.size() - 7);   // count(CELL)
            ls::grid g = lv[layer];
            if (g.name().empty()) {
                failures.push_back("'" + e + "': no grid '" + layer + "'");
                continue;
            }
            long long got = 0;
            for (int y = 0; y < lv.height(); ++y)
                for (int x = 0; x < lv.width(); ++x) {
                    if (cell == ".")
                        got += g.is_empty(x, y);
                    else if (g.is_number())
                        got += !g.is_empty(x, y) && std::to_string(g.at(x, y)) == cell;
                    else
                        got += g.valueName(g.at(x, y)) == cell;
                }
            bool holds = op == "==" ? got == n : op == "!=" ? got != n : op == "<" ? got < n
                       : op == "<=" ? got <= n : op == ">" ? got > n : got >= n;
            if (!holds) failures.push_back("'" + e + "': got " + std::to_string(got));
        }
    }
    for (auto const& f : failures) std::cout << name << ": FAIL " << f << '\n';
    return failures.empty() ? 0 : 1;
}

// --profile: run `entry` observed, one rule application per step, and print
// where the time went per statement - a sequence application inclusive of its
// body, nested statements indented under it. Observing costs a little, so the
// plain generate() time of the same run is printed alongside.
static int profile_run(std::string const& source, std::string const& name,
                       ls::generator const& gen, int entry, uint64_t seed,
                       std::vector<std::pair<std::string, int>> const& params) {
    using clock = std::chrono::steady_clock;
    auto ms = [](clock::duration d) { return std::chrono::duration<double, std::milli>(d).count(); };

    auto t0 = clock::now();
    gen.generate(entry, seed, params);
    double plain_ms = ms(clock::now() - t0);

    // Per statement path (indices through nested sequences; iterations merged)
    struct stat { double ms{0}; long apps{0}, runs{0}; };
    std::map<std::vector<int>, stat> stats;
    double total_ms = 0;
    long   total_apps = 0;
    auto r = gen.run(entry, seed, ls::step_mode::application, ls::observe::on, params);
    r.stop_at_begin(true);
    for (;;) {
        // A step's work belongs to the statement it reports
        auto t = clock::now();
        if (!r.step()) break;
        double d = ms(clock::now() - t);
        total_ms += d;
        bool begin = r.at_statement_begin();
        bool app   = !begin && !r.at_statement_boundary();
        total_apps += app;
        std::vector<int> path;
        for (auto const& f : r.stmt_stack()) {
            path.push_back(f.index);
            auto& s = stats[path];
            s.ms += d;
            s.apps += app;
        }
        if (begin && !path.empty()) stats[path].runs++;
    }

    // Labels from the source: "line  mode target" / "line  op(...)"
    ls::diagnostics diags;
    ls::module_closure mods = ls::load_closure(source, name, fs_resolver(), diags);
    auto find_seq = [&](std::string const& n) -> ls::sequence_decl const* {
        for (auto const& sq : mods.merged.sequences)
            if (sq.name.text == n) return &sq;
        return nullptr;
    };
    auto label = [&](std::vector<int> const& path) -> std::string {
        auto const* sq = find_seq(gen.sequence_name(entry));
        ls::program_stmt const* st = nullptr;
        for (int i : path) {
            if (!sq || i < 0 || i >= (int)sq->stmts.size()) return "?";
            st = &sq->stmts[(size_t)i];
            sq = st->inline_rule ? nullptr : find_seq(st->rule_name.text);
        }
        if (!st) return "?";
        std::string where = st->loc.mod == mods.root ? std::to_string(st->loc.line)
            : mods.names[(size_t)st->loc.mod] + ":" + std::to_string(st->loc.line);
        if (st->what == ls::program_stmt::kind::op_call) return where + "  " + st->op_name + "(...)";
        if (st->what == ls::program_stmt::kind::reset) return where + "  reset";
        return where + "  " + ls::mode_name(st->mode)
             + (st->inline_rule ? std::string(" { ... }") : " " + st->rule_name.text);
    };

    std::printf("%s: entry %s, seed %llu\n", name.c_str(), gen.sequence_name(entry).c_str(),
                (unsigned long long)seed);
    std::printf("generate(): %.2f ms; observed: %.2f ms, %ld applications\n\n",
                plain_ms, total_ms, total_apps);
    std::printf("%10s %7s %8s %6s  %s\n", "ms", "%", "apps", "runs", "line  statement");
    for (auto const& [path, s] : stats) {
        std::printf("%10.2f %6.1f%% %8ld %6ld  %s%s\n", s.ms,
                    total_ms > 0 ? 100.0 * s.ms / total_ms : 0.0, s.apps, s.runs,
                    std::string(2 * (path.size() - 1), ' ').c_str(), label(path).c_str());
    }
    return 0;
}

// The folder this executable is in ("" if it cannot tell).
static std::filesystem::path exe_dir() {
    std::error_code ec;
#ifdef __APPLE__
    char buf[4096];
    uint32_t size = sizeof buf;
    if (_NSGetExecutablePath(buf, &size) != 0) return {};
    auto p = std::filesystem::canonical(buf, ec);
#elif defined(_WIN32)
    char buf[4096];
    DWORD n = GetModuleFileNameA(nullptr, buf, sizeof buf);
    if (n == 0 || n == sizeof buf) return {};
    std::filesystem::path p(buf);
#else
    auto p = std::filesystem::read_symlink("/proc/self/exe", ec);
#endif
    return ec ? std::filesystem::path{} : p.parent_path();
}

// The built-in tilesets for --png, as the debugger finds them: resources/tilesets
// in the current folder (the repo), else next to the executable.
static void load_builtin_tilesets() {
    std::filesystem::path rel = std::filesystem::path("resources") / "tilesets";
    std::error_code ec;
    for (auto const& dir : { rel, exe_dir() / rel })
        if (std::filesystem::exists(dir / "tilesets.json", ec)) {
            ls::project_config::load_builtin_tilesets(dir.string());
            return;
        }
}

int main(int argc, char* argv[]) {
    std::optional<uint64_t> seed;
    std::string path;
    std::string entry_name;   // "": the root file's @entry, else main (tool conventions)
    std::vector<std::pair<std::string, int>> params;
    bool inspect = false, check = false, profile = false, json = false;
    bool ast = false, spans = true;
    std::string png_path, gif_path;
    int png_scale = 1;
    ls::gif_options gif_opt;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--version") {
            std::cout << "levelscript " << LS_VERSION_STRING << '\n';
            return 0;
        } else if (arg == "--inspect") {
            inspect = true;
        } else if (arg == "--profile") {
            profile = true;
        } else if (arg == "--check") {
            check = true;
        } else if (arg == "--ast") {
            ast = true;
        } else if (arg == "--no-spans") {
            spans = false;
        } else if (arg == "--seed" && i + 1 < argc) {
            seed = parse_seed_arg(argv[++i]);
            if (!seed) {
                std::cerr << "Error: --seed takes a 64-bit number, decimal or hex, got '"
                          << argv[i] << "'\n";
                return 1;
            }
        } else if (arg == "--json") {
            json = true;
        } else if (arg == "--png" && i + 1 < argc) {
            png_path = argv[++i];
        } else if (arg == "--gif" && i + 1 < argc) {
            gif_path = argv[++i];
        } else if (arg == "--fps" && i + 1 < argc) {
            gif_opt.fps = std::stoi(argv[++i]);
            if (gif_opt.fps < 1 || gif_opt.fps > 50) {
                std::cerr << "Error: --fps takes 1 to 50, got " << gif_opt.fps << '\n';
                return 1;
            }
        } else if (arg == "--steady") {
            gif_opt.speedup = false;
        } else if (arg == "--end-hold" && i + 1 < argc) {
            gif_opt.end_hold = std::max(0, std::stoi(argv[++i]));
        } else if (arg == "--scale" && i + 1 < argc) {
            png_scale = std::stoi(argv[++i]);
        } else if (arg == "--entry" && i + 1 < argc) {
            entry_name = argv[++i];
        } else if (arg == "--param" && i + 1 < argc) {
            std::string kv = argv[++i];
            auto eq = kv.find('=');
            if (eq == std::string::npos) {
                std::cerr << "Error: --param expects name=value, got '" << kv << "'\n";
                return 1;
            }
            params.emplace_back(kv.substr(0, eq), std::stoi(kv.substr(eq + 1)));
        } else if (arg == "--help" || arg == "-h") {
            usage(argv[0]);
            return 0;
        } else if (!arg.empty() && arg[0] != '-') {
            path = arg;
        } else {
            std::cerr << "Unknown option: " << arg << '\n';
            usage(argv[0]);
            return 1;
        }
    }
    if (path.empty()) { usage(argv[0]); return 1; }

    std::string name = canonical_module_name(path);
    std::string source;
    if (!read_text_file(name, source)) {
        std::cerr << "Error: cannot open '" << path << "'\n";
        return 1;
    }

    if (ast) {   // this file only, as parsed; parse errors on stderr
        ls::diagnostics diags;
        std::cout << ls::dump_ast(source, name, spans, diags);
        std::cerr << diags.format_all();
        return diags.has_errors() ? 1 : 0;
    }

    if (inspect) {   // editor tooling: JSON report, exit 0 (diagnostics inside)
        std::cout << ls::inspect_json(source, name, fs_resolver()) << '\n';
        return 0;
    }

    if (check) return check_expectations(source, name, seed, params, entry_name);

    auto gen = ls::generator::compile(source, name, fs_resolver());
    if (!gen) {
        std::cerr << gen.error();
        return 1;
    }

    // No --entry: the root file's @entry directive, else main; no --seed: its
    // @seed, else the clock (Appendix B)
    auto dirs = ls::read_directives(source, name, fs_resolver());
    std::cerr << dirs.warnings.format_all();
    if (entry_name.empty()) entry_name = dirs.entry();
    int entry = gen.sequence(entry_name);
    if (entry < 0) {
        std::cerr << name << ": error: no sequence '" << entry_name << "' to run";
        if (gen.sequence_count() == 0) {
            std::cerr << " (the file declares no sequences)\n";
        } else {
            std::cerr << "; pick one with --entry or @entry:";
            for (int i = 0; i < gen.sequence_count(); ++i)
                std::cerr << (i ? ", " : " ") << gen.sequence_name(i);
            std::cerr << '\n';
        }
        return 1;
    }

    if (!seed) seed = dirs.seed();
    uint64_t s = seed.value_or((uint64_t)
        std::chrono::high_resolution_clock::now().time_since_epoch().count());
    if (profile) return profile_run(source, name, gen, entry, s, params);
    if (!gif_path.empty()) {
        load_builtin_tilesets();
        // the merged closure: the sequences the pacing walks through
        ls::diagnostics diags;
        ls::module_closure mods = ls::load_closure(source, name, fs_resolver(), diags);
        gif_opt.scale = png_scale;
        ls::gif_stats st;
        std::string err = ls::render_gif(gen, entry, s, params, name, dirs, mods.merged,
                                         gif_path, gif_opt, &st);
        if (!err.empty()) {
            std::cerr << name << ": error: " << err << '\n';
            return 1;
        }
        std::fprintf(stderr, "%s: %d frames, %.1f s\n", gif_path.c_str(), st.frames, st.seconds);
        return 0;
    }
    ls::level lv = gen.generate(entry, s, params);
    if (json) {
        print_json(lv, name, entry_name, s, std::cout);
        return 0;
    }
    if (!png_path.empty()) {
        load_builtin_tilesets();
        std::vector<std::pair<std::string, bool>> grids;
        for (int i = 0; i < lv.layer_count(); ++i)
            grids.emplace_back(lv.layer_name(i), lv.layer(i).is_number());
        std::string err = ls::render_png(lv, name, png_path, png_scale,
                                         ls::project_config::views_of(dirs, grids), dirs);
        if (!err.empty()) {
            std::cerr << name << ": error: " << err << '\n';
            return 1;
        }
        return 0;
    }
    print_level(lv, std::cout);
    return 0;
}
