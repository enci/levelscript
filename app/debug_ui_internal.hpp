#pragma once
// Shared internals of levelscript-debugger, split across debug_ui.cpp (app state,
// main loop, controls) and debug_ui_views.cpp (grid composite, pattern
// previews, inspector windows).
//
// Execution boundary: everything that RUNS a script goes through the public
// API in ls.hpp (ls::generator / ls::run / ls::level). The internal
// headers (parser.hpp / sema.hpp) are included for DISPLAY METADATA ONLY --
// statement descriptions, rule pattern previews, tag value names. That data
// is read-only and never executes anything.

#include "ls.hpp"           // execution: compile/run/step/snapshot/highlights
#include "ast.hpp"          // metadata: statement + rule attribute display
#include "sema.hpp"         // metadata: compiled patterns / tag + layer tables
#include "directives.hpp"   // metadata: tool directives (@seed, @name, @speed, @hold, ...)
#include "project_config.hpp"

#include <imgui.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

struct SDL_Renderer;
struct SDL_Texture;

namespace ls {

// ── UI scale ──────────────────────────────────────────────────────────────────
// The display's content scale (125%, 150%, ... in the OS settings). On Windows
// and Linux SDL hands ImGui physical pixels, so ImGui scales the fonts by this
// (io.ConfigDpiScaleFonts) while every metric in pixels stays at 1x unless we
// scale it too. On macOS it is 1: window coordinates are points and the render
// scale maps them to the Retina pixels. Set from the window's display, updated
// when the window moves to a display with another scale.
inline float g_ui_scale = 1.f;

// A length in density-independent pixels (the 1x design size) -> ImGui pixels.
// Wrap every hand-placed size, gap and width in it; sizes derived from the
// font or the style (GetFrameHeight, ItemSpacing, ...) are scaled already.
inline float dp(float v) { return v * g_ui_scale; }

// ── palette helpers ───────────────────────────────────────────────────────────

// Color for a tag value, stable for a given (tag_id, value_id) pair and
// matched to the same 12-color cycle the VS Code extension's decorations.ts
// paints that value with in the editor (light/dark chosen from the current
// ImGui style). Falls back to a hash-based color for non-tag cells (number
// grids, tag_id < 0). A color from the script's @color (`defaults`) replaces
// the palette, and an explicit user color from the sidecar config (`colors`)
// wins over both when present.
ImU32 tag_color(int tag_id, int value_id,
                std::unordered_map<int, uint32_t> const* colors = nullptr,
                std::unordered_map<int, uint32_t> const* defaults = nullptr);
ImU32 with_alpha(ImU32 col, float opacity);

// The one ImU32 <-> float[3] conversion (color editors + config round trips).
void     col3_from_u32(uint32_t c, float out[3]);
uint32_t u32_from_col3(float const c[3]);

// A layer's display palette: its tagset id (-1 = number layer), the user
// color overrides for that tagset, if any, and the script's @color defaults.
struct palette {
    int                                      tag_id{-1};
    std::unordered_map<int, uint32_t> const* colors{nullptr};
    std::unordered_map<int, uint32_t> const* defaults{nullptr};
};
palette layer_palette(compiled const& meta, project_config const& cfg, int grid_id);

// Glyph for a display value: middle dot when empty, tag initial, or number.
std::string cell_glyph(compiled const& meta, int tag_id, int v);

// Text centered in a box_px square anchored at p0 (grid cells, pattern cells).
void draw_centered_text(ImDrawList* dl, ImVec2 p0, float box_px, ImU32 col,
                        char const* text);

// Filled marker centered on `c`, fitting a circle of radius `r`.
void draw_shape(ImDrawList* dl, ImVec2 c, float r, tag_shape shape, ImU32 col);

// ── script: one loaded .lvs file ───────────────────────────────────────────────

struct script {
    std::string path;
    generator   gen;    // execution factory -- the public API surface
    ast_file    ast;    // display metadata only: the closure, merged
    compiled    meta;   // display metadata only
    // The entry sequence a run applies. The name survives reloads; the
    // id is re-resolved on each, falling back to the first sequence.
    // entry_auto: no --entry and no pick from the Entry box, so each load
    // takes the root file's @entry, else main (Appendix B).
    std::string entry_name{"main"};
    bool        entry_auto{true};
    int         entry{-1};
    // Breakpoints, by dotted statement path within the entry ("2.0.1"). They
    // survive Reset and reloads; a path that no longer exists never hits.
    std::set<std::string> breakpoints;
    // The statement picked in the Program window ("2.0.1"), which the Rule
    // window shows until the run moves; empty: it follows the run.
    std::string selected;
    std::string status;       // one-line load status for the status bar
    std::string full_error;   // full diagnostics of a failed load; directive warnings else
    bool        ok{false};
    // Input param overrides, by name (the Params window). They survive Reset
    // and reloads; a name the script no longer declares is ignored. The
    // first load seeds them from the root file's @param directives.
    std::map<std::string, int> param_overrides;
    bool                       params_seeded{false};
    std::vector<std::pair<std::string, int>> run_params() const {
        return { param_overrides.begin(), param_overrides.end() };
    }
    std::chrono::steady_clock::time_point loaded_at{};   // the last (re)load: the status chip blinks
    double      compile_ms{0};   // the last load's generator::compile

    // Tool directives (spec Appendix B), and lookups of them by id
    directive_set                         dirs;
    std::vector<std::vector<std::string>> value_names;   // [tag][value]: @name, "" none

    // A value's display name: its @name, else its declared name.
    std::string const& value_label(int tag_id, int value_id) const {
        auto const& n = value_names[(size_t)tag_id][(size_t)value_id];
        return n.empty() ? meta.tag_values[(size_t)tag_id][(size_t)value_id] : n;
    }

    std::vector<std::string> layer_names() const {
        std::vector<std::string> names;
        for (auto const& l : meta.layers) names.push_back(l.name);
        return names;
    }
};

// (Re)load from disk: public compile for execution, plus one parse+analyze
// for the display metadata. On failure the old gen/ast/meta stay in place.
bool load_script(script& sc);

// ── debug_run: one in-flight progressive run ─────────────────────────────────
//
// A thin stepper over ls::run, started at application granularity with
// the observe channel on. This is the ONLY stepping mechanism: one pulled
// event is one rule application or one statement boundary, mid-batch grids
// come from snapshot(), highlights from highlights(), restart is a new
// run(). The snapshot/highlight copies are cached and refreshed once per
// action rather than per frame.

struct debug_run {
    run                          gen;
    level                       snap;
    std::vector<cell_highlight> hls;
    int  stmt_count{0};
    bool started{false};
    bool done{false};
    int  apps_in_stmt{0};    // applications of the statement being worked on
    int  counted_stmt{-1};
    std::vector<stmt_frame> counted_stack;   // leaf position apps_in_stmt counts for
    // The statement stack at the last statement begin, and the one before it:
    // at a begin, the statements of `left` that `entered` is not in finished.
    std::vector<stmt_frame> entered, left;
    double run_ms{0};        // time spent inside the run's steps - engine only, no UI
    long   total_apps{0};    // applications since the start
    // Engine time and applications per statement, by dotted path ("2.0.1"):
    // a body statement over all its iterations, a sequence application with
    // its body.
    struct stmt_cost { double ms{0}; long apps{0}; };
    std::unordered_map<std::string, stmt_cost> costs;

    void restart(generator const& g, int entry, uint64_t seed,
                 std::vector<std::pair<std::string, int>> const& params = {}) {
        gen = g.run(entry, seed, step_mode::application, observe::on, params);
        gen.stop_at_begin(true);   // stop before statements, not only after
        stmt_count = g.statement_count(entry);
        started = false;
        done = false;
        cmd = command::none;
        paused_at.clear();
        apps_in_stmt = 0;
        counted_stmt = -1;
        entered.clear();
        left.clear();
        run_ms = 0;
        total_apps = 0;
        costs.clear();
        ranges.clear();
        refresh();
    }

    uint64_t version{0};   // bumps whenever snap/hls change (texture caches key off it)

    // Each grid of number's values so far in this run, by name: the range a
    // ramp spans, which only widens (spec B.8)
    std::unordered_map<std::string, value_range> ranges;
    value_range const* range(std::string const& layer) const {
        auto it = ranges.find(layer);
        return it == ranges.end() ? nullptr : &it->second;
    }

    void refresh() {
        snap = gen.snapshot();
        hls  = gen.highlights();
        if (done) hls.clear();   // a finished run shows just the level
        for (int i = 0; i < snap.layer_count(); ++i) {
            grid g = snap.layer(i);
            if (!g.is_number()) continue;
            value_range& r = ranges[snap.layer_name(i)];
            for (int y = 0; y < snap.height(); ++y)
                for (int x = 0; x < snap.width(); ++x)
                    if (!g.is_empty(x, y)) r.widen(g.at(x, y));
        }
        ++version;
    }

    // Pull one event; false when the run is finished.
    bool advance() {
        if (done) return false;
        auto t0 = std::chrono::steady_clock::now();
        bool stepped = gen.step();
        double ms = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - t0).count();
        run_ms += ms;
        if (!stepped) { done = true; return false; }
        started = true;
        int s = gen.statement_index();
        auto st = gen.stmt_stack();
        bool app = !gen.at_statement_boundary() && !gen.at_statement_begin();
        // the step's cost, to its statement and every one applying it
        std::string key;
        for (size_t k = 0; k < st.size(); ++k) {
            if (k) key += '.';
            key += std::to_string(st[k].index);
            auto& c = costs[key];
            c.ms += ms;
            if (app) c.apps++;
        }
        // a new leaf statement - at top level or inside a sequence
        bool same = s == counted_stmt && st.size() == counted_stack.size();
        for (size_t k = 0; same && k < st.size(); ++k)
            same = st[k].index == counted_stack[k].index &&
                   st[k].iteration == counted_stack[k].iteration &&
                   st[k].attempt == counted_stack[k].attempt;
        if (gen.at_statement_begin()) { left = std::move(entered); entered = st; }
        if (!same) { counted_stmt = s; counted_stack = std::move(st); apps_in_stmt = 0; }
        if (app) {
            apps_in_stmt++;
            total_apps++;
        }
        return true;
    }

    // ── VS Code-style stepping ────────────────────────────────────────────
    //
    // The run is a coroutine: it cannot go back, but with stop_at_begin it
    // stops *before* each statement as well as after each application and
    // each finished statement. Commands pull events until their condition
    // holds, a breakpoint's statement is about to run, or the run ends. Long
    // commands are time-sliced by the caller (tick()) so the UI stays live
    // and Pause can interrupt.

    enum class command { none, step_over, step_out, cont };
    command     cmd{command::none};
    size_t      cmd_depth{0};    // statement-stack depth the command started at
    std::string paused_at;       // "breakpoint 2.0.1" when one stopped the run

    bool busy() const { return cmd != command::none; }

    // Dotted statement path of the first `n` frames: "2.0.1".
    static std::string dotted(std::vector<stmt_frame> const& st, size_t n) {
        std::string p;
        for (size_t k = 0; k < n && k < st.size(); ++k) {
            if (k) p += '.';
            p += std::to_string(st[k].index);
        }
        return p;
    }

    // Pull one event and decide whether the active command stops on it.
    // Every stop is a statement's begin: nothing of it has run yet.
    bool advance_cmd(std::set<std::string> const& bps) {
        if (!advance()) { cmd = command::none; return false; }
        if (!gen.at_statement_begin()) return true;
        auto st = gen.stmt_stack();
        std::string key = dotted(st, st.size());
        if (bps.count(key)) {   // every iteration re-begins a body statement
            paused_at = "breakpoint " + key;
            cmd = command::none;
            return true;
        }
        size_t d = st.size();
        if ((cmd == command::step_over && d <= cmd_depth) ||   // the next statement here
            (cmd == command::step_out  && d <  cmd_depth))     // back in the enclosing list
            cmd = command::none;
        return true;
    }

    void begin(command c) {
        if (done) return;
        paused_at.clear();
        cmd = c;
        cmd_depth = std::max<size_t>(gen.stmt_stack().size(), 1);
        if (c == command::step_out && cmd_depth <= 1) cmd = command::cont;   // out of the entry = run on
    }

    // Step Into (F11): exactly one event - a statement's begin, one rule
    // application, or a statement finishing.
    void step_into() {
        if (done) return;
        paused_at.clear();
        advance();
        refresh();
    }
    // Pause (F6): stop whatever command is running.
    void pause() { cmd = command::none; refresh(); }

    // Run the active command for up to `budget_ms`; refresh once at the end.
    void tick(std::set<std::string> const& bps, double budget_ms) {
        if (!busy()) return;
        auto t0 = std::chrono::steady_clock::now();
        while (busy()) {
            advance_cmd(bps);
            double ms = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - t0).count();
            if (ms >= budget_ms) break;
        }
        refresh();
    }

    // Statement the last event worked on (the Rule window's subject).
    int shown_stmt() const { return gen.statement_index(); }
    // Statement in progress / about to run (the Program window's marker).
    int current_stmt() const {
        if (!started) return 0;
        if (done) return stmt_count;
        int last = gen.statement_index();
        // only a top-level boundary finishes a program statement; a leaf
        // inside a sequence leaves the marker on the applying statement
        bool top_done = gen.at_statement_boundary() && gen.stmt_stack().size() <= 1;
        return top_done ? last + 1 : last;
    }
};

// ── statement display ─────────────────────────────────────────────────────────

std::string stmt_desc(program_stmt const& s);
char const* stmt_icon(program_stmt const& s, compiled_stmt const& cs);

// ── tileset texture ───────────────────────────────────────────────────────────

struct tile_texture {
    SDL_Texture* sdl_tex{nullptr};
    int          width{0};
    int          height{0};
    std::string  loaded_path;

    // Reload only when path has changed. Returns true if texture is ready.
    bool sync(SDL_Renderer* renderer, std::string const& abs_path);

    tile_texture() = default;
    tile_texture(tile_texture const&)            = delete;
    tile_texture& operator=(tile_texture const&) = delete;
    ~tile_texture();
};

// Resolve a path relative to the .lvs file's directory.
std::string resolve_path(std::string const& ls_path, std::string const& rel);

// The key of a tileset's texture in the map below: its name, marked for a
// built-in one, so a sidecar tileset of the same name keeps its own texture.
std::string tile_texture_key(tileset_config const& ts);

// (Re)load every tileset in cfg.tilesets and every built-in one into
// `textures` (keyed by tile_texture_key, sync()'d in place so an unchanged
// path is a no-op), and drop entries for tilesets no longer configured,
// freeing their GPU texture.
void sync_tilesets(SDL_Renderer* renderer, std::string const& ls_path,
                   project_config const& cfg,
                   std::unordered_map<std::string, tile_texture>& textures);

// ── views (debug_ui_views.cpp) ────────────────────────────────────────────────

void draw_rule_window(script const& sc, debug_run const& run, float mini_px,
                      project_config const& cfg);
void draw_program_window(script& sc, debug_run const& run);
void draw_tags_window(script const& sc, project_config& cfg);
// Input params with their overrides; true when an override changed (the
// caller restarts the run with the new values).
bool draw_params_window(script& sc);
// Engine time per statement as nested bars, each body inside the bar of the
// statement that applied it, widths proportional to time.
void draw_profiler_window(script& sc, debug_run const& run);
void draw_grid_composite(script const& sc, debug_run const& run,
                         project_config const& cfg,
                         std::unordered_map<std::string, tile_texture> const& tile_textures,
                         float cell_px);
// Returns the height it occupied, so the caller can size the grid above it.

// ── layers window: every layer drawn small, side by side ─────────────────────

// One streaming texture per layer, rebuilt only when the run moves.
struct layer_thumbs {
    std::vector<SDL_Texture*> tex;
    std::vector<int>          tw, th;
    uint64_t                  version{~0ull};
    bool                      dark{false};         // the theme they were drawn for
    uint64_t                  sig{0};              // hash of the layers' modes
    uint32_t                  bg{0};               // the viewport background they were drawn on
    int                       solo{-1};            // layer soloed in the viewport
    std::vector<char>         saved_visible;       // visibility to restore
    layer_thumbs() = default;
    layer_thumbs(layer_thumbs const&)            = delete;
    layer_thumbs& operator=(layer_thumbs const&) = delete;
    ~layer_thumbs();
    // Before another script replaces this one: drop the textures and end any
    // solo, giving `cfg` back the layer visibility the solo hid.
    void reset(project_config& cfg);
};
void draw_layers_window(script const& sc, debug_run const& run, project_config& cfg,
                        SDL_Renderer* renderer, layer_thumbs& thumbs);
void draw_settings_window(project_config& cfg,
                          std::unordered_map<std::string, tile_texture>& tile_textures,
                          SDL_Renderer* renderer, std::string const& ls_path);

}  // namespace ls
