#include "debug_ui.hpp"
#include "debug_ui_internal.hpp"
#include "fs_resolver.hpp"
#include "modules.hpp"
#include "phosphor_icons.hpp"
#include "platform_titlebar.hpp"
#include "parser.hpp"
#include "version.hpp"
#include "diagnostic.hpp"

#include <SDL3/SDL.h>
#include <imgui.h>
#include <imgui_internal.h>   // DockBuilder (default layout)
#include <imgui_impl_sdl3.h>
#include <imgui_impl_sdlrenderer3.h>
#include <imgui_freetype.h>
#include <nlohmann/json.hpp>
#include <stb_image.h>
#include <stb_image_write.h>
#include <tinyfiledialogs.h>

#include <algorithm>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace ls {

// One shared flag set for the two pinned bars (control bar top, status bar
// bottom) -- they are chrome, not dockable windows.
static constexpr ImGuiWindowFlags k_bar_flags =
    ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoDocking
    | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar
    | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus;

// Corner radius of the docked panes: 3x the 5px of frames, popups and
// tooltips. Pushed only around the Begin() of the dock host (its tab bars and
// pane backgrounds) and of each pane, so nothing opened inside one inherits it.
static constexpr float k_pane_rounding = 5.f;

static void begin_pane(char const* name, ImGuiWindowFlags flags = 0) {
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, dp(k_pane_rounding));
    ImGui::Begin(name, nullptr, flags);
    ImGui::PopStyleVar();
}

// ── control bar helpers ───────────────────────────────────────────────────────
// The control bar sits on the frame (dock gap) color, and its controls come in
// rounded groups on the panes' own color, like small panes: the idea of the xs
// and bee editors' top bars, and close to a JetBrains IDE's main toolbar (flat
// icon buttons that light up on hover, thin dividers inside a group, the run
// configuration beside the run buttons, tools at the far right).

// The room around a group's controls, inside the group's panel.
static ImVec2 subpanel_padding() { return { dp(6.f), dp(4.f) }; }

// Starts a group: its panel is drawn behind the row at the end, once the size
// is known (a channel split puts the panel under the controls).
static void begin_subpanel() {
    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->ChannelsSplit(2);
    draw->ChannelsSetCurrent(1);
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + subpanel_padding().x);
    ImGui::BeginGroup();
}

// Ends a group and leaves the cursor after it, one gap on, on the same line.
static void end_subpanel(ImU32 panel_col) {
    ImGui::EndGroup();
    const ImVec2 pad = subpanel_padding();
    const ImVec2 min = ImGui::GetItemRectMin();
    const ImVec2 max = ImGui::GetItemRectMax();
    ImDrawList* draw = ImGui::GetWindowDrawList();
    draw->ChannelsSetCurrent(0);
    draw->AddRectFilled({ min.x - pad.x, min.y - pad.y }, { max.x + pad.x, max.y + pad.y },
                        panel_col, ImGui::GetStyle().ChildRounding);
    draw->ChannelsMerge();
    ImGui::SameLine(0.f, pad.x + ImGui::GetStyle().DockingSeparatorSize);
}

// A thin divider between clusters of buttons inside a group.
static void group_divider() {
    const float h = ImGui::GetFrameHeight();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float x = std::floor(p.x + dp(4.f));
    ImVec4 col = ImGui::GetStyleColorVec4(ImGuiCol_Text);
    col.w = 0.18f;
    ImGui::GetWindowDrawList()->AddLine({ x, p.y + h * 0.2f }, { x, p.y + h * 0.8f },
                                        ImGui::GetColorU32(col));
    ImGui::Dummy({ dp(9.f), h });
    ImGui::SameLine();
}

// ── window screenshots ────────────────────────────────────────────────────────

// Reads back what the renderer just drew (call after RenderDrawData, before
// Present) and writes it as a PNG, cropped to `crop` (physical pixels) when it
// has an area. Returns "" on success, else an error message.
static std::string save_screenshot(SDL_Renderer* renderer, std::string const& out_path,
                                   SDL_Rect crop) {
    SDL_Surface* raw = SDL_RenderReadPixels(renderer, nullptr);
    if (!raw) return SDL_GetError();
    SDL_Surface* surf = SDL_ConvertSurface(raw, SDL_PIXELFORMAT_RGBA32);
    SDL_DestroySurface(raw);
    if (!surf) return SDL_GetError();

    int x0 = 0, y0 = 0, x1 = surf->w, y1 = surf->h;
    if (crop.w > 0 && crop.h > 0) {
        x0 = std::clamp(crop.x, 0, surf->w);  x1 = std::clamp(crop.x + crop.w, 0, surf->w);
        y0 = std::clamp(crop.y, 0, surf->h);  y1 = std::clamp(crop.y + crop.h, 0, surf->h);
    }
    const int w = x1 - x0, h = y1 - y0;
    std::string err;
    if (w <= 0 || h <= 0) {
        err = "nothing to capture";
    } else {
        std::vector<unsigned char> px((size_t)w * h * 4);
        for (int y = 0; y < h; ++y) {
            auto const* src = (unsigned char const*)surf->pixels + (size_t)(y0 + y) * surf->pitch + (size_t)x0 * 4;
            unsigned char* dst = px.data() + (size_t)y * w * 4;
            std::copy(src, src + (size_t)w * 4, dst);
            for (int x = 0; x < w; ++x) dst[x * 4 + 3] = 255;   // a window is opaque
        }
        if (!stbi_write_png(out_path.c_str(), w, h, 4, px.data(), w * 4))
            err = "could not write " + out_path;
    }
    SDL_DestroySurface(surf);
    return err;
}

// ── script loading ────────────────────────────────────────────────────────────

// The script's @color directives as per-tag default colors (0xAABBGGRR), for
// project_config::tag_default_colors.
static std::unordered_map<std::string, std::unordered_map<int, uint32_t>> default_colors(script const& sc) {
    std::unordered_map<std::string, std::unordered_map<int, uint32_t>> out;
    for (auto const& d : sc.dirs.all) {
        if (d.key != "color" || d.target != directive_target::tag_value) continue;
        int t = sc.meta.tag_id(d.owner);
        int v = t < 0 ? -1 : sc.meta.value_id(t, d.name);
        if (v < 0) continue;
        uint32_t rgb = (uint32_t)d.number;
        out[d.owner][v] = 0xFF000000u | ((rgb & 0xFF) << 16) | (rgb & 0xFF00) | ((rgb >> 16) & 0xFF);
    }
    return out;
}

// Point the config's tag colors at this compile: the @color defaults, and the
// user's picks (saved by value name) resolved to display slots - each tag's
// values, then its named masks (see mask_to_slot).
static void apply_tag_colors(project_config& cfg, script const& sc) {
    cfg.tag_default_colors = default_colors(sc);
    std::unordered_map<std::string, std::vector<std::string>> slots;
    for (size_t t = 0; t < sc.meta.tag_names.size(); ++t) {
        auto& names = slots[sc.meta.tag_names[t]];
        names = sc.meta.tag_values[t];
        if (t < sc.meta.named_masks.size())
            for (auto const& m : sc.meta.named_masks[t]) names.push_back(m.name);
    }
    cfg.resolve_tag_colors(slots);
}

bool load_script(script& sc) {
    sc.loaded_at = std::chrono::steady_clock::now();
    std::string name = canonical_module_name(sc.path);
    std::string src;
    if (!read_text_file(name, src)) {
        sc.status     = "Cannot open: " + sc.path;
        sc.full_error = sc.status + "\n";
        sc.ok         = false;
        return false;
    }

    // Execution path: the public API compile. This generator is the only
    // thing that ever runs the script.
    auto t0 = std::chrono::steady_clock::now();
    generator gen = generator::compile(src, name, fs_resolver());
    sc.compile_ms = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - t0).count();
    if (!gen) {
        sc.full_error = gen.error();
        auto nl       = sc.full_error.find('\n');
        sc.status     = nl == std::string::npos ? sc.full_error
                                                : sc.full_error.substr(0, nl);
        sc.ok = false;
        return false;
    }

    // Display metadata only: a second parse+analyze over the same source
    // (statement labels, rule pattern previews, tag/layer tables). Read-only;
    // it never executes anything.
    diagnostics    diags;
    module_closure mods = load_closure(src, name, fs_resolver(), diags);
    compiled       meta;
    if (diags.has_errors() || !analyze(mods, meta, diags)) {
        // The public compile succeeded over the same source, so this is
        // effectively unreachable; degrade with a status line regardless.
        sc.full_error = diags.format_all();
        sc.status     = "Metadata analysis failed";
        sc.ok         = false;
        return false;
    }

    sc.dirs = read_directives(mods);
    sc.value_names.assign(meta.tag_values.size(), {});
    for (size_t t = 0; t < meta.tag_values.size(); ++t) {
        sc.value_names[t].assign(meta.tag_values[t].size(), "");
    }
    for (auto const& d : sc.dirs.all) {
        if (d.target != directive_target::tag_value) continue;
        int t = meta.tag_id(d.owner);
        int v = t < 0 ? -1 : meta.value_id(t, d.name);
        if (v < 0) continue;
        if (d.key == "name") sc.value_names[(size_t)t][(size_t)v] = d.value;
    }
    sc.full_error = sc.dirs.warnings.format_all();
    if (!sc.params_seeded) {   // later reloads keep the user's overrides
        for (auto const& [n, v] : sc.dirs.params()) sc.param_overrides[n] = v;
        sc.params_seeded = true;
    }

    sc.gen    = std::move(gen);
    sc.ast    = std::move(mods.merged);
    sc.meta   = std::move(meta);
    sc.entry  = sc.gen.sequence(sc.entry_name);
    if (sc.entry < 0 && sc.gen.sequence_count() > 0) {
        sc.entry      = 0;
        sc.entry_name = sc.gen.sequence_name(0);
    }
    size_t nw = sc.dirs.warnings.all.size();
    char took[32];
    std::snprintf(took, sizeof(took), " in %.1f ms", sc.compile_ms);
    sc.status = std::string("Compiled") + took
              + (nw == 0 ? "" : " - " + std::to_string(nw) + " directive warning" + (nw > 1 ? "s" : ""));
    sc.ok     = true;
    return true;
}

// ── resources ─────────────────────────────────────────────────────────────────

// Look next to the current directory first (repo layout), then next to the
// executable. "" when not found -- callers fall back gracefully.
static std::string find_resource(char const* rel) {
    if (std::ifstream(rel).good()) return rel;
    char const* base = SDL_GetBasePath();   // SDL3: owned by SDL, do not free
    if (base) {
        std::string p = std::string(base) + rel;
        if (std::ifstream(p).good()) return p;
    }
    return {};
}

// The application icon (resources/icon, from tools/levelscript_icon.py). macOS
// gets a variant with Apple's icon margin, so it matches the other Dock icons.
#ifdef __APPLE__
static char const* const k_app_icon = "resources/icon/levelscript-macos.png";
#else
static char const* const k_app_icon = "resources/icon/levelscript.png";
#endif

// The window icon for the title bar and taskbar. Optional: without the
// resource the window keeps the platform default.
static void set_window_icon(SDL_Window* window) {
    std::string path = find_resource(k_app_icon);
    if (path.empty()) return;
    int w, h, ch;
    unsigned char* px = stbi_load(path.c_str(), &w, &h, &ch, 4);
    if (!px) return;
    if (SDL_Surface* icon = SDL_CreateSurfaceFrom(w, h, SDL_PIXELFORMAT_RGBA32, px, w * 4)) {
        SDL_SetWindowIcon(window, icon);   // SDL copies the pixels
        SDL_DestroySurface(icon);
    }
    stbi_image_free(px);
}

// The logo at the left of the control bar. Windows already draws the window
// icon in the caption right above it, so there the bar goes without; macOS
// title bars never show one, and most Linux desktops (GNOME) don't either.
#ifdef _WIN32
static constexpr bool k_logo_in_bar = false;
#else
static constexpr bool k_logo_in_bar = true;
#endif

// The logo as a texture (the unpadded icon, so it fills its square).
// nullptr when the resource is missing - the bar then just starts with its buttons.
static SDL_Texture* load_logo(SDL_Renderer* renderer) {
    std::string path = find_resource("resources/icon/levelscript.png");
    if (path.empty()) return nullptr;
    int w, h, ch;
    unsigned char* px = stbi_load(path.c_str(), &w, &h, &ch, 4);
    if (!px) return nullptr;
    SDL_Texture* tex = nullptr;
    if (SDL_Surface* surf = SDL_CreateSurfaceFrom(w, h, SDL_PIXELFORMAT_RGBA32, px, w * 4)) {
        tex = SDL_CreateTextureFromSurface(renderer, surf);
        SDL_DestroySurface(surf);
    }
    stbi_image_free(px);
    return tex;
}

// ── themes (defined below run_debug_ui) ──────────────────────────────────────

// Color of the gaps between docked panes (the dock host's background).
static ImVec4 g_dock_gap;

// The LevelScript accent: the brand green (#3FC46E, the site's --ls-green and
// the icon's middle stop) on dark, a deeper shade on light so text and thin
// marks keep their contrast.
static ImVec4 brand_green(bool dark, float alpha = 1.f) {
    return dark ? ImVec4(0.247f, 0.769f, 0.431f, alpha)     // #3FC46E
                : ImVec4(0.137f, 0.620f, 0.329f, alpha);    // #239E54
}
// Toolbar icon colors, one per group of controls: blue stepping, dark red
// reset/restart, purple animation (run/continue keep the brand green). Each
// lighter on dark so the thin icons keep their contrast.
static ImVec4 tool_blue(bool dark) {
    return dark ? ImVec4(0.341f, 0.639f, 0.910f, 1.f)       // #57A3E8
                : ImVec4(0.122f, 0.435f, 0.761f, 1.f);      // #1F6FC2
}
static ImVec4 tool_red(bool dark) {
    return dark ? ImVec4(0.851f, 0.392f, 0.392f, 1.f)       // #D96464
                : ImVec4(0.659f, 0.157f, 0.157f, 1.f);      // #A82828
}
static ImVec4 tool_purple(bool dark) {
    return dark ? ImVec4(0.706f, 0.549f, 0.941f, 1.f)       // #B48CF0
                : ImVec4(0.482f, 0.310f, 0.788f, 1.f);      // #7B4FC9
}
static void set_style_metrics();
static void set_light_theme();
static void set_dark_theme();

// ── @speed pacing ─────────────────────────────────────────────────────────────

// The @speed pace at the run's position (spec B.5): the innermost statement on
// the stack with one - a sequence application's covers its body. `depth` is
// that statement's frame. Empty: none; the fps timer paces. Negative: -N, one
// visible change every N play ticks.
static std::optional<int> speed_pace(script const& sc, std::vector<stmt_frame> const& st,
                                    size_t& depth) {
    std::string seq = sc.entry_name;   // the sequence frame k is in
    std::optional<int> pace;
    for (size_t k = 0; k < st.size(); ++k) {
        if (auto d = sc.dirs.find("speed", directive_target::statement, seq, "", st[k].index)) {
            pace  = d->negative ? -(int)d->number : (int)d->number;
            depth = k;
        }
        auto const* sq = lookup(sc.ast.sequences, seq);
        if (!sq || st[k].index < 0 || st[k].index >= (int)sq->stmts.size()) break;
        seq = sq->stmts[(size_t)st[k].index].rule_name.text;
    }
    return pace;
}

// Whether two statement stacks agree on their first `n` frames.
static bool same_frames(std::vector<stmt_frame> const& a, std::vector<stmt_frame> const& b,
                        size_t n) {
    if (a.size() < n || b.size() < n) return false;
    for (size_t k = 0; k < n; ++k)
        if (a[k].index != b[k].index || a[k].iteration != b[k].iteration ||
            a[k].attempt != b[k].attempt)
            return false;
    return true;
}

// The @hold at a statement's begin (spec B.6): the largest of the statements
// that finished since the last begin - those of `left` that `entered` is not
// in. 0: none.
static int play_hold(script const& sc, std::vector<stmt_frame> const& left,
                     std::vector<stmt_frame> const& entered) {
    std::string seq = sc.entry_name;   // the sequence frame k is in
    uint64_t hold = 0;
    for (size_t k = 0; k < left.size(); ++k) {
        if (!same_frames(left, entered, k + 1))
            if (auto d = sc.dirs.find("hold", directive_target::statement, seq, "", left[k].index))
                hold = std::max(hold, d->number);
        auto const* sq = lookup(sc.ast.sequences, seq);
        if (!sq || left[k].index < 0 || left[k].index >= (int)sq->stmts.size()) break;
        seq = sq->stmts[(size_t)left[k].index].rule_name.text;
    }
    return (int)std::min<uint64_t>(hold, INT_MAX);
}

// Each grid's starting view (spec B.8), from the script's @view directives.
static std::vector<layer_view> layer_views(script const& sc) {
    std::vector<std::pair<std::string, bool>> grids;
    for (auto const& l : sc.meta.layers) grids.emplace_back(l.name, l.tag_id < 0);
    return project_config::views_of(sc.dirs, grids);
}

// The graph layers by name, for their starting overlays (spec B.10).
static std::vector<std::string> graph_names(script const& sc) {
    std::vector<std::string> out;
    for (auto const& g : sc.meta.graphs) out.push_back(g.name);
    return out;
}

// ── entry point ───────────────────────────────────────────────────────────────

// The sidecar keeps param overrides as a diff against the script's @param
// directives, so an edited @param still takes effect where it wasn't changed.
static void apply_params(project_config const& cfg, script& sc) {
    for (auto const& [n, v] : cfg.params) {
        if (v) sc.param_overrides[n] = *v;
        else   sc.param_overrides.erase(n);
    }
}
static void store_params(project_config& cfg, script const& sc) {
    cfg.params.clear();
    auto const seeded = sc.dirs.params();
    for (auto const& [n, v] : sc.param_overrides) {
        auto it = std::find_if(seeded.begin(), seeded.end(),
                               [&](auto const& s) { return s.first == n; });
        if (it == seeded.end() || it->second != v) cfg.params[n] = v;
    }
    for (auto const& [n, v] : seeded)
        if (!sc.param_overrides.count(n)) cfg.params[n] = std::nullopt;
}

int run_debug_ui(std::string const& start_path, std::optional<uint64_t> fixed_seed,
                 std::string const& entry, debug_options const& opts) {
    // The open script; empty until one is opened. Open (button, Ctrl/Cmd+O,
    // a dropped file) replaces it in place.
    std::string path = start_path;
    script sc;
    sc.path = path;
    sc.entry_name = entry;
    if (!path.empty() && !load_script(sc)) {
        std::fprintf(stderr, "%s", sc.full_error.c_str());
        return 1;
    }

    project_config cfg = path.empty() ? project_config{}
                                      : project_config::load(path, sc.layer_names());
    cfg.apply_views(layer_views(sc));
    cfg.apply_graph_views(sc.dirs, graph_names(sc));
    apply_tag_colors(cfg, sc);
    apply_params(cfg, sc);
    auto window_title = [&] {
        return std::string("LevelScript");   // the open script's name is in the control bar
    };

    // ── prefs (theme + window geometry + seed) -- SDL's per-user location ────
    // The app id is what Wayland/GNOME matches to levelscript.desktop for the dock icon.
    SDL_SetAppMetadata("LevelScript", nullptr, "levelscript");
    SDL_Init(SDL_INIT_VIDEO);
    platform::set_app_icon(find_resource(k_app_icon).c_str());   // before the Dock tile shows
    char* pref_raw = SDL_GetPrefPath("levelscript", "debugger");
    std::string pref_dir = pref_raw ? pref_raw : "";
    if (pref_raw) SDL_free(pref_raw);
    std::string ini_path   = pref_dir + "layout.ini";
    std::string prefs_path = pref_dir + "prefs.json";
    // The tool was called `lsd`: carry its layout and prefs over once.
    if (!pref_dir.empty()) {
        namespace fs = std::filesystem;
        std::error_code ec;
        fs::path old_dir = fs::path(pref_dir).parent_path().parent_path() / "lsd";
        auto carry = [&](char const* from, std::string const& to) {
            if (!fs::exists(to, ec) && fs::exists(old_dir / from, ec))
                fs::copy_file(old_dir / from, to, ec);
        };
        carry("lsd.ini", ini_path);
        carry("lsd_prefs.json", prefs_path);
    }

    int win_w = 1600, win_h = 960;
    std::optional<int> win_x, win_y;
    const bool scripted = !opts.screenshot.empty();   // a screenshot run: prefs stay as they were
    std::string theme_str        = "light";
    float       pref_play_fps    = 30.f;
    uint64_t    pref_seed        = 0;
    bool        pref_seed_locked = false;
    std::vector<std::string> recent;   // recently opened scripts, newest first
    {
        std::ifstream f(prefs_path);
        if (f) {
            auto j = nlohmann::json::parse(f, nullptr, /*allow_exceptions=*/false);
            if (j.is_object()) {
                auto gets = [&](char const* k, std::string def) {
                    auto it = j.find(k);
                    return (it != j.end() && it->is_string()) ? (std::string)*it : def;
                };
                auto getn = [&](char const* k, double def) {
                    auto it = j.find(k);
                    return (it != j.end() && it->is_number()) ? (double)*it : def;
                };
                if (auto it = j.find("recent"); it != j.end() && it->is_array())
                    for (auto const& r : *it)
                        if (r.is_string() && recent.size() < 10) recent.push_back(r);
                theme_str     = gets("theme", "light");
                win_w         = (int)getn("win_w", 1600);
                win_h         = (int)getn("win_h", 960);
                pref_play_fps = (float)getn("play_fps", 30.0);
                pref_seed     = (uint64_t)getn("seed", 0.0);
                if (auto it = j.find("seed_locked"); it != j.end() && it->is_boolean())
                    pref_seed_locked = *it;
                if (j.contains("win_x") && j.contains("win_y")) {
                    win_x = (int)getn("win_x", 0.0);
                    win_y = (int)getn("win_y", 0.0);
                }
            }
        }
    }

    auto make_seed = [&]() -> uint64_t {
        if (fixed_seed) return *fixed_seed;
        if (auto s = sc.dirs.seed()) return *s;   // the file's @seed (Appendix B)
        // 32 bits is already plenty of variation for regenerating a level,
        // and keeps the seed field a tidy 8 hex digits in the UI.
        return (uint64_t)(uint32_t)
            std::chrono::high_resolution_clock::now().time_since_epoch().count();
    };
    // An explicit --seed always wins; otherwise restore a locked seed from
    // the last session, or roll a fresh one.
    if (!opts.theme.empty()) theme_str = opts.theme;
    if (opts.width > 0 && opts.height > 0) { win_w = opts.width; win_h = opts.height; }
    if (scripted) { win_x.reset(); win_y.reset(); }
    uint64_t seed        = (!fixed_seed && pref_seed_locked) ? pref_seed : make_seed();
    bool     seed_locked = pref_seed_locked;

    // The one in-flight run. Every step/snapshot/highlight below goes through
    // this public-API run; Reset constructs a fresh one via generator::run().
    debug_run run;
    run.restart(sc.gen, sc.entry, seed, sc.run_params());

    // ── SDL3 window ───────────────────────────────────────────────────────────
    SDL_Window* window = SDL_CreateWindow(
        window_title().c_str(), win_w, win_h,
        SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (win_x && win_y) SDL_SetWindowPosition(window, *win_x, *win_y);
    set_window_icon(window);

    SDL_Renderer* renderer = SDL_CreateRenderer(window, nullptr);
    SDL_SetRenderVSync(renderer, 1);
    SDL_Texture* logo = k_logo_in_bar ? load_logo(renderer) : nullptr;

    // The built-in tilesets (samples/tiles/, copied to resources/tilesets/)
    {
        std::string cat = find_resource("resources/tilesets/tilesets.json");
        project_config::load_builtin_tilesets(
            cat.empty() ? std::string{} : std::filesystem::path(cat).parent_path().string());
    }
    std::unordered_map<std::string, tile_texture> tile_textures;
    sync_tilesets(renderer, path, cfg, tile_textures);

    // ── ImGui ─────────────────────────────────────────────────────────────────
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard
                    | ImGuiConfigFlags_DockingEnable;
    // Fonts follow the monitor's DPI (style.FontScaleDpi, per viewport). Sizes
    // and padding do NOT: apply_theme() scales those by g_ui_scale.
    io.ConfigDpiScaleFonts = true;
    // IniFilename is a raw pointer -- ini_path must outlive the ImGui context.
    io.IniFilename = ini_path.c_str();
    // FreeType backend -- crisper rendering, especially at HiDPI.
    io.Fonts->SetFontLoader(ImGuiFreeType::GetFontLoader());
    // UI text is Latin only (.lvs scripts are ASCII), so ImGui's default glyph
    // range suffices. UI icons come from the merged Phosphor font. Missing
    // font files degrade to ImGui's built-in font rather than failing.
    std::string text_font = find_resource("resources/Roboto-Regular.ttf");
    std::string icon_font = find_resource("resources/Phosphor-Bold.woff");
    if (!text_font.empty())
        io.Fonts->AddFontFromFileTTF(text_font.c_str(), 15.0f, nullptr, nullptr);
    else
        io.Fonts->AddFontDefault();
    if (!icon_font.empty()) {
        ImFontConfig icon_cfg;
        icon_cfg.MergeMode     = true;
        icon_cfg.GlyphOffset.y = 2.0f;
        static const ImWchar phosphor_ranges[] = {
            (ImWchar)phosphor::PH_RANGE_BEGIN, (ImWchar)phosphor::PH_RANGE_END, 0
        };
        io.Fonts->AddFontFromFileTTF(icon_font.c_str(), 14.0f, &icon_cfg,
                                     phosphor_ranges);
    }
    // Docked tab labels use their own face/size (nullptr -> fall back to the UI font).
    // Must come AFTER the icon merge above: MergeMode merges into the last font added.
    constexpr float k_tab_font_size = 16.0f;
    std::string tab_font_path = find_resource("resources/Roboto-Bold.ttf");
    ImFont* tab_font = tab_font_path.empty() ? nullptr
        : io.Fonts->AddFontFromFileTTF(tab_font_path.c_str(), k_tab_font_size, nullptr, nullptr);
    // Style metrics are scaled by g_ui_scale in apply_theme(). That is the
    // display's content scale, the same factor ImGui scales the fonts by: 1 on
    // macOS, where SDL_SetRenderScale already maps points to Retina pixels, and
    // the OS scale (1.5 at 150%) on Windows/Linux, where SDL gives us pixels.
    auto update_ui_scale = [&] {
        float s = SDL_GetDisplayContentScale(SDL_GetDisplayForWindow(window));
        if (s <= 0.f) s = 1.f;
        bool changed = s != g_ui_scale;
        g_ui_scale = s;
        return changed;
    };
    update_ui_scale();
    ImGui_ImplSDL3_InitForSDLRenderer(window, renderer);
    ImGui_ImplSDLRenderer3_Init(renderer);

    // ── theme ─────────────────────────────────────────────────────────────────
    enum class theme_mode { system, light, dark };
    theme_mode cur_theme_mode = theme_mode::light;
    if      (theme_str == "light") cur_theme_mode = theme_mode::light;
    else if (theme_str == "dark")  cur_theme_mode = theme_mode::dark;
    else if (theme_str == "system") cur_theme_mode = theme_mode::system;
    bool dark_theme = false;

    auto apply_theme = [&] {
        // From a fresh style each time: ScaleAllSizes is lossy and cumulative.
        // (FontScaleDpi is refreshed by ImGui every frame from the viewport.)
        ImGui::GetStyle() = ImGuiStyle();
        set_style_metrics();
        ImGui::GetStyle().ScaleAllSizes(g_ui_scale);
        if (dark_theme) set_dark_theme(); else set_light_theme();
        // Tint the OS title bar / window border to blend with the app. The debugger has
        // no menu bar, so match the dominant window background surface.
        ls::platform::set_titlebar(window, g_dock_gap.x, g_dock_gap.y, g_dock_gap.z, dark_theme);
    };

    auto resolve_theme = [&] {
        switch (cur_theme_mode) {
            case theme_mode::light: dark_theme = false; break;
            case theme_mode::dark:  dark_theme = true;  break;
            case theme_mode::system: {
                SDL_SystemTheme t = SDL_GetSystemTheme();
                if (t != SDL_SYSTEM_THEME_UNKNOWN)
                    dark_theme = (t == SDL_SYSTEM_THEME_DARK);
                break;
            }
        }
    };

    float play_fps = pref_play_fps;
    layer_thumbs thumbs;   // the Layers panel's textures

    // Captures live window geometry at save time, so it's current whether
    // called right after a theme toggle or at shutdown.
    auto save_prefs = [&] {
        nlohmann::json j;
        char const* mode = "system";
        if      (cur_theme_mode == theme_mode::light) mode = "light";
        else if (cur_theme_mode == theme_mode::dark)  mode = "dark";
        j["theme"]       = mode;
        j["play_fps"]    = play_fps;
        j["seed"]        = seed;
        j["seed_locked"] = seed_locked;
        j["recent"]      = recent;
        int w, h, x, y;
        SDL_GetWindowSize(window, &w, &h);
        SDL_GetWindowPosition(window, &x, &y);
        j["win_w"] = w; j["win_h"] = h;
        j["win_x"] = x; j["win_y"] = y;
        std::ofstream f(prefs_path);
        if (f) f << j.dump(2);
    };

    resolve_theme();
    apply_theme();

    // ── actions ───────────────────────────────────────────────────────────────
    // VS Code's debug toolbar: Continue / Pause, Step Over, Step Into, Step
    // Out, Restart - plus Reset, which restarts without running. Multi-event
    // commands run time-sliced in the main loop (debug_run::tick) and stop at
    // the next breakpoint.
    auto action_continue  = [&] { run.begin(debug_run::command::cont); };
    auto action_pause     = [&] { run.pause(); };
    auto action_step_over = [&] { run.begin(debug_run::command::step_over); };
    auto action_step_into = [&] { run.step_into(); };
    auto action_step_out  = [&] { run.begin(debug_run::command::step_out); };
    auto action_reset     = [&] {
        if (path.empty()) return;
        // Reload from disk so edits made in an external editor are picked up;
        // on failure the previous compile stays live and the status bar shows
        // the first diagnostic.
        if (load_script(sc)) {   // an edited @view resets that grid's view
            cfg.sync_layers(sc.layer_names());
            cfg.apply_views(layer_views(sc));
            cfg.apply_graph_views(sc.dirs, graph_names(sc));
            apply_tag_colors(cfg, sc);
        }
        if (!seed_locked) seed = make_seed();   // after the reload: an edited @seed
        run.restart(sc.gen, sc.entry, seed, sc.run_params());
    };
    // Reset, then run to the first breakpoint (VS Code's Restart).
    auto action_restart   = [&] {
        if (path.empty()) return;
        action_reset();
        if (sc.gen && !run.done) action_continue();
    };

    // ── main loop ─────────────────────────────────────────────────────────────
#ifdef LS_ENABLE_IMGUI_DEMO
    bool show_demo = false;
    bool show_style = false;
#endif
    bool running = true;
    bool playing = false;
    int  hold_ticks = 0;   // play ticks left showing a finished statement (@hold)
    int  slow_ticks = 0;   // play ticks since the last change, for @speed=-N
    using clock = std::chrono::steady_clock;
    auto last_advance = clock::now();

    // Switch this window to another script. A file that fails to compile
    // still opens: the status bar and the Viewport show its errors, and
    // Restart reloads it once it is fixed.
    // Puts a script first in the recent list (an absolute path, once, at most ten).
    auto remember_recent = [&](std::string const& p) {
        std::error_code ec;
        std::string abs = std::filesystem::absolute(p, ec).string();
        if (ec || abs.empty()) return;
        recent.erase(std::remove(recent.begin(), recent.end(), abs), recent.end());
        recent.insert(recent.begin(), abs);
        if (recent.size() > 10) recent.resize(10);
    };
    if (!scripted && !path.empty()) remember_recent(path);
    auto open_script = [&](std::string const& next) {
        thumbs.reset(cfg);                 // ends a solo before the save below
        store_params(cfg, sc);
        if (!path.empty()) cfg.save(path);
        path = next;
        remember_recent(path);
        sc = script{};
        sc.path = path;
        sc.entry_name = entry;
        load_script(sc);
        cfg = project_config::load(path, sc.layer_names());
        cfg.apply_views(layer_views(sc));
        cfg.apply_graph_views(sc.dirs, graph_names(sc));
        apply_tag_colors(cfg, sc);
        apply_params(cfg, sc);
        if (!seed_locked) seed = make_seed();
        run.restart(sc.gen, sc.entry, seed, sc.run_params());
        playing = false;
        SDL_SetWindowTitle(window, window_title().c_str());
    };
    // The Open dialog starts in the open script's folder, else the working one.
    auto browse_script = [&] {
        namespace fs = std::filesystem;
        std::error_code ec;
        fs::path dir = path.empty() ? fs::current_path(ec) : fs::path(path).parent_path();
        std::string start = (dir / "").string();
        char const* filters[] = { "*.lvs" };
        char const* picked = tinyfd_openFileDialog("Open LevelScript", start.c_str(),
                                                   1, filters, "LevelScript files (*.lvs)", 0);
        if (picked) open_script(picked);
    };
    // Requests from events and widgets, served between frames (the dialog
    // blocks, and a switch mid-frame would hand half the views the old script).
    bool                       want_browse = false;
    // Screenshots: the bar asks (want_shot); the file dialog runs between
    // frames; then, a few frames later so the dialog and menu are gone, the
    // renderer's output is read back at the end of a frame. --screenshot (see
    // debug_options) takes a whole-window one after the first frames and quits.
    enum class shot_kind { none, window, viewport };
    shot_kind   want_shot = shot_kind::none;      // asked for, no file picked yet
    shot_kind   shot_todo = shot_kind::none;      // file picked, waiting for its frame
    int         shot_wait = 0;                    // frames left before it
    bool        shot_then_quit = false;
    std::string shot_path;
    std::string shot_result;                      // the bar's tooltip once saved
    clock::time_point shot_done_at = clock::now() - std::chrono::hours(1);
    std::string open_popup = opts.popup;          // a scripted run keeps this popup open
                                                  // (reopened if a focus change closes it)
    ImVec4      viewport_rect = {};               // the Viewport pane, logical px: x, y, w, h
    if (scripted) {
        shot_path = opts.screenshot;
        shot_todo = shot_kind::window;
        shot_wait = 8;
        shot_then_quit = true;
        for (int i = 0; i < opts.steps; ++i) run.step_into();
        if (opts.continue_run) action_continue();
    }
    std::optional<std::string> want_open;
    int                        want_theme = -1;   // a theme_mode picked in the bar

    // Event-driven redraw: block in SDL_WaitEvent when idle so an untouched
    // window consumes ~0 CPU/GPU. Keep pumping frames while playback runs or
    // during a short cooldown after the last event (ImGui needs a few frames
    // to settle hovers/animations). Seed the cooldown so the first frames paint.
    constexpr int k_cooldown_frames = 3;
    int redraw_frames = k_cooldown_frames;

    auto handle_event = [&](const SDL_Event& ev) {
        ImGui_ImplSDL3_ProcessEvent(&ev);
        if (ev.type == SDL_EVENT_QUIT) running = false;
        // Moved to a display with another scale, or the OS setting changed.
        if ((ev.type == SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED ||
             ev.type == SDL_EVENT_WINDOW_DISPLAY_CHANGED ||
             ev.type == SDL_EVENT_DISPLAY_CONTENT_SCALE_CHANGED) && update_ui_scale())
            apply_theme();
        if (ev.type == SDL_EVENT_SYSTEM_THEME_CHANGED &&
                cur_theme_mode == theme_mode::system) {
            SDL_SystemTheme t = SDL_GetSystemTheme();
            if (t != SDL_SYSTEM_THEME_UNKNOWN) {
                dark_theme = (t == SDL_SYSTEM_THEME_DARK);
                apply_theme();
            }
        }
        if (ev.type == SDL_EVENT_DROP_FILE && ev.drop.data &&
                std::filesystem::path(ev.drop.data).extension() == ".lvs")
            want_open = ev.drop.data;
        if (ev.type == SDL_EVENT_KEY_DOWN && !io.WantCaptureKeyboard) {
            bool shift = (ev.key.mod & SDL_KMOD_SHIFT) != 0;
            bool cmd   = (ev.key.mod & (SDL_KMOD_CTRL | SDL_KMOD_GUI)) != 0;
            switch (ev.key.scancode) {   // VS Code's debug keys
                case SDL_SCANCODE_F5:
                    if (cmd && shift)      action_restart();
                    else if (!run.busy())  action_continue();
                    break;
                case SDL_SCANCODE_F6:  action_pause();     break;
                case SDL_SCANCODE_F10: action_step_over(); break;
                case SDL_SCANCODE_F11:
                    if (shift) action_step_out(); else action_step_into();
                    break;
                case SDL_SCANCODE_O:   if (cmd) want_browse = true; break;
                case SDL_SCANCODE_R:
                    if (shift) action_restart(); else action_reset();
                    break;
                case SDL_SCANCODE_Q:   running = false;    break;
                case SDL_SCANCODE_SPACE:
                    playing = !playing;
                    hold_ticks = slow_ticks = 0;
                    last_advance = clock::now();
                    break;
                default: break;
            }
        }
    };

    while (running) {
        // While playback runs or we're mid-cooldown, poll without blocking so
        // the loop keeps ticking (vsync caps it at the display rate).
        // Otherwise block until the next event.
        bool had_event = false;
        SDL_Event ev;
        if (playing || run.busy() || redraw_frames > 0) {
            while (SDL_PollEvent(&ev)) { handle_event(ev); had_event = true; }
        } else if (SDL_WaitEvent(&ev)) {
            handle_event(ev);
            had_event = true;
            while (SDL_PollEvent(&ev)) handle_event(ev);
        }
        if (had_event) redraw_frames = k_cooldown_frames;
        else if (redraw_frames > 0) redraw_frames--;

        if (want_browse) { want_browse = false; browse_script(); }
        if (want_theme >= 0) {
            cur_theme_mode = (theme_mode)want_theme;
            want_theme = -1;
            resolve_theme();
            apply_theme();
            save_prefs();
            redraw_frames = k_cooldown_frames;
        }
        if (want_shot != shot_kind::none) {
            namespace fs = std::filesystem;
            std::string stem = path.empty() ? "levelscript" : fs::path(path).stem().string();
            if (want_shot == shot_kind::viewport) stem += "-viewport";
            std::error_code ec;
            fs::path dir = path.empty() ? fs::current_path(ec) : fs::path(path).parent_path();
            std::string start = (dir / (stem + ".png")).string();
            char const* filters[] = { "*.png" };
            char const* picked = tinyfd_saveFileDialog("Save screenshot", start.c_str(),
                                                       1, filters, "PNG image (*.png)");
            if (picked) {
                shot_path = picked;
                if (fs::path(shot_path).extension().empty()) shot_path += ".png";
                shot_todo = want_shot;
                shot_wait = 3;
            }
            want_shot = shot_kind::none;
        }
        if (shot_todo != shot_kind::none) redraw_frames = k_cooldown_frames;
        if (want_open)   { open_script(*want_open); want_open.reset(); }

        // A running debug command: a few ms of events per frame, so the
        // viewport updates live and Pause (F6) can interrupt.
        if (run.busy()) {
            run.tick(sc.breakpoints, 8.0);
            redraw_frames = k_cooldown_frames;
        }

        // Timed playback -- advance one application per tick at play_fps,
        // or at the statement's @speed pace; a breakpoint stops it like any
        // other command. A finished statement's @hold keeps its result for
        // that many ticks first.
        if (playing && run.done) playing = false;
        if (!playing) hold_ticks = slow_ticks = 0;
        // After an advance: at a begin, the hold of the statements it ended.
        auto held = [&] {
            if (run.gen.at_statement_begin())
                hold_ticks = play_hold(sc, run.left, run.entered);
            return hold_ticks > 0;
        };
        // Whether a play_fps tick is due. Ticks keep to their own grid rather
        // than to the frame that noticed them: restarting from `now` would
        // round every period up to whole vsync frames (30 fps on a 60 Hz
        // display came out at ~24). After a stall, restart instead of catching up.
        auto tick_due = [&] {
            auto now    = clock::now();
            auto period = std::chrono::duration_cast<clock::duration>(
                std::chrono::duration<float>(1.f / play_fps));
            if (now - last_advance < period) return false;
            last_advance += period;
            if (now - last_advance >= period) last_advance = now;
            return true;
        };
        size_t pace_depth = 0;
        auto   pace_stack = run.gen.stmt_stack();
        auto   pace = playing ? speed_pace(sc, pace_stack, pace_depth) : std::nullopt;
        if (playing && !run.busy() && hold_ticks > 0) {
            if (tick_due()) hold_ticks--;
        } else if (playing && !run.busy() && pace && *pace >= 0) {
            // @speed=N: N steps this frame; @speed=0: the whole statement (in
            // slices of a few frames' time, so the window stays live). Stops
            // early once the run leaves the statement that set the pace.
            auto t0 = clock::now();
            for (int i = 0; *pace == 0 || i < *pace; ++i) {
                run.advance_cmd(sc.breakpoints);
                if (run.done || !run.paused_at.empty()) break;
                if (held()) break;
                if (!same_frames(run.gen.stmt_stack(), pace_stack, pace_depth + 1)) break;
                if (std::chrono::duration<float>(clock::now() - t0).count() > 0.05f) break;
            }
            run.refresh();
            if (!run.paused_at.empty()) playing = false;
            last_advance = clock::now();
        } else if (playing && !run.busy() && tick_due() && ++slow_ticks >= (pace ? -*pace : 1)) {
            // One visible change per tick, or per N ticks under @speed=-N. A statement's begin, and the end
            // of one that applied something, change nothing on screen, so they
            // pass with the next event instead of taking ticks of their own
            // (a `once` would otherwise spend three ticks on one application).
            // An end with no applications still takes a tick: an operation
            // (resize, ...) changes the grid only there.
            slow_ticks = 0;
            for (;;) {
                run.advance_cmd(sc.breakpoints);
                if (run.done || !run.paused_at.empty()) break;
                if (held()) break;
                if (run.gen.at_statement_begin()) continue;
                if (run.gen.at_statement_boundary() && run.apps_in_stmt > 0) continue;
                break;
            }
            run.refresh();
            if (!run.paused_at.empty()) playing = false;
        }

        // Sync tileset textures if a path changed via UI.
        sync_tilesets(renderer, path, cfg, tile_textures);

        ImGui_ImplSDLRenderer3_NewFrame();
        ImGui_ImplSDL3_NewFrame();
        ImGui::NewFrame();

        ImGuiViewport* viewport = ImGui::GetMainViewport();
        // A fixed-height, no-scrollbar window clips its content unless the
        // height also covers ImGui's own window padding (top + bottom).
        const float status_pad_y = dp(5.f);   // slimmer than the control bar
        float statusbar_h  = ImGui::GetTextLineHeight() + status_pad_y * 2.f;
        // The groups' panels keep one gap from the window's edges, like the panes.
        // Its controls are a little taller than the panes' own, as a toolbar's are.
        const float bar_frame_h = std::round(ImGui::GetFontSize() + dp(14.f));
        // One gap above the groups; below them the dock area's own inset is the gap,
        // so the groups and the panes are as far apart as the panes are.
        float controlbar_h = bar_frame_h + subpanel_padding().y * 2.f
                           + ImGui::GetStyle().DockingSeparatorSize;
        viewport->WorkPos.y  += controlbar_h;   // reserve a top strip for the control bar
        viewport->WorkSize.y -= controlbar_h + statusbar_h;   // + a bottom strip for the status bar
        {
            // Inset the dock area by one gap on every side so the separator also
            // frames the outer edges of the panes (the cleared backdrop shows through).
            const float gap = ImGui::GetStyle().DockingSeparatorSize;
            viewport->WorkPos.x  += gap;
            viewport->WorkPos.y  += gap;
            viewport->WorkSize.x -= gap * 2.f;
            viewport->WorkSize.y -= gap * 2.f;
        }
        {
            // Same as ImGui::DockSpaceOverViewport (same window label and ids, so saved
            // layouts still load) but with NoBackground, so the gaps between panes and
            // the inset frame show the g_dock_gap clear color. (The Passthru dock flag
            // is no good here: it paints a WindowBg fill over the whole dockspace.)
            char label[32];
            std::snprintf(label, sizeof label, "WindowOverViewport_%08X", viewport->ID);
            ImGui::SetNextWindowPos(viewport->WorkPos);
            ImGui::SetNextWindowSize(viewport->WorkSize);
            ImGui::SetNextWindowViewport(viewport->ID);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, dp(k_pane_rounding));   // no background; rounds the panes' tab bars
            ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.f);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, { 0.f, 0.f });
            ImGui::Begin(label, nullptr,
                ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse
                | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove
                | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoBringToFrontOnFocus
                | ImGuiWindowFlags_NoNavFocus | ImGuiWindowFlags_NoBackground);
            ImGui::PopStyleVar(3);
            // Fonts are a global stack, so this applies to the tab bars the dock
            // host draws here, while pane contents (separate windows) keep the UI font.
            if (tab_font) ImGui::PushFont(tab_font, k_tab_font_size);
            const ImGuiID dock_id = ImGui::GetID("DockSpace");
            // No saved layout (first run, or layout.ini deleted): dock every pane
            // in a sensible default instead of letting them stack on top of each other.
            if (!ImGui::DockBuilderGetNode(dock_id)) {
                ImGui::DockBuilderRemoveNode(dock_id);
                ImGui::DockBuilderAddNode(dock_id, ImGuiDockNodeFlags_DockSpace);
                ImGui::DockBuilderSetNodeSize(dock_id, viewport->WorkSize);
                ImGuiID center = dock_id, left, right, left_bottom, right_bottom;
                left  = ImGui::DockBuilderSplitNode(center, ImGuiDir_Left,  0.22f, nullptr, &center);
                right = ImGui::DockBuilderSplitNode(center, ImGuiDir_Right, 0.30f, nullptr, &center);
                ImGui::DockBuilderSplitNode(left,  ImGuiDir_Down, 0.40f, &left_bottom,  &left);
                ImGui::DockBuilderSplitNode(right, ImGuiDir_Down, 0.45f, &right_bottom, &right);
                ImGuiID bottom = ImGui::DockBuilderSplitNode(center, ImGuiDir_Down, 0.18f, nullptr, &center);
                // Names must use the "###ID" part of each begin_pane() title --
                // that's what the window ID hashes, not the visible label.
                ImGui::DockBuilderDockWindow("###PROGRAM",  left);
                ImGui::DockBuilderDockWindow("###LAYERS",   left_bottom);
                ImGui::DockBuilderDockWindow("###VIEWPORT", center);
                ImGui::DockBuilderDockWindow("###RULE",     right);
                ImGui::DockBuilderDockWindow("###TAGS",     right_bottom);
                ImGui::DockBuilderDockWindow("###SETTINGS", right_bottom);
                ImGui::DockBuilderDockWindow("###PARAMS",   right_bottom);
                ImGui::DockBuilderDockWindow("###PROFILER", bottom);
                ImGui::DockBuilderFinish(dock_id);
            }
            // Docking draws its splitters in Border; paint them the gap color so they
            // blend into the backdrop, while popups keep the theme's visible Border.
            ImGui::PushStyleColor(ImGuiCol_Border, g_dock_gap);
            ImGui::DockSpace(dock_id, { 0.f, 0.f });
            ImGui::PopStyleColor();
            if (tab_font) ImGui::PopFont();
            ImGui::End();
        }

        // ── control bar (pinned to the top, like the status bar at the bottom) ──
        // Groups on panels, see control bar helpers.
        {
            const float gap = ImGui::GetStyle().DockingSeparatorSize;
            ImGui::SetNextWindowPos(viewport->Pos);
            ImGui::SetNextWindowSize({ viewport->Size.x, controlbar_h });
            ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.f);   // pinned chrome stays square
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, { gap, gap + subpanel_padding().y });
            ImGui::PushStyleColor(ImGuiCol_WindowBg, g_dock_gap);     // top band = frame color
            ImGui::Begin("##ControlBar", nullptr, k_bar_flags);
            ImGui::PopStyleColor();
            ImGui::PopStyleVar(2);
            // Inside the window the style is back to normal, except what makes
            // the buttons flat and the groups' rows tight.
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.f, 0.f, 0.f, 0.f));
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, { dp(2.f), ImGui::GetStyle().ItemSpacing.y });
            ImGui::PushStyleVar(ImGuiStyleVar_DisabledAlpha, 0.7f);   // dimmed, still readable
            // Every frame in the bar (buttons, combo, fields) is bar_frame_h tall.
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,
                                { ImGui::GetStyle().FramePadding.x,
                                  (bar_frame_h - ImGui::GetFontSize()) * 0.5f });
            const ImU32 panel_col = ImGui::GetColorU32(ImGui::GetStyleColorVec4(ImGuiCol_WindowBg));
            bool loaded = (bool)sc.gen;   // compiled at least once; else nothing to run

            // Flat icon button, as tall as it is wide, with a hover tooltip
            // carrying the full label and shortcut. When `active` is true it
            // renders held down (a "stays pressed" toggle) by borrowing the
            // button's active color. An optional icon color tints the button
            // only, not its tooltip.
            const float btn = ImGui::GetFrameHeight();
            auto toolbtn = [&](char const* icon, char const* tip, bool active = false,
                               ImVec4 const* icon_col = nullptr, float width = 0.f) {
                if (active) {
                    const ImVec4 held = ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive);
                    ImGui::PushStyleColor(ImGuiCol_Button, held);
                    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, held);
                }
                if (icon_col) ImGui::PushStyleColor(ImGuiCol_Text, *icon_col);
                // The icon is centered by the glyph's own box: the font's line
                // metrics leave most icons a pixel or two low.
                // Icons a size up. PushFont takes the UNSCALED size: GetFontSize()
                // already includes the DPI scale and would apply it twice.
                ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * 1.2f);
                ImGui::PushID(tip);
                bool clicked = ImGui::Button("", { width > 0.f ? width : btn, btn });
                ImGui::PopID();
                const ImVec2 lo = ImGui::GetItemRectMin(), hi = ImGui::GetItemRectMax();
                unsigned int cp = 0;
                ImTextCharFromUtf8(&cp, icon, nullptr);
                const ImFontGlyph* g = ImGui::GetFontBaked()->FindGlyph((ImWchar)cp);
                ImVec2 at = { lo.x + (hi.x - lo.x - ImGui::CalcTextSize(icon).x) * 0.5f,
                              lo.y + (hi.y - lo.y - ImGui::GetFontSize()) * 0.5f };
                if (g) at = { std::round((lo.x + hi.x - (g->X0 + g->X1)) * 0.5f),
                              std::round((lo.y + hi.y - (g->Y0 + g->Y1)) * 0.5f) };
                ImGui::GetWindowDrawList()->AddText(at, ImGui::GetColorU32(ImGuiCol_Text), icon);
                ImGui::PopFont();
                if (icon_col) ImGui::PopStyleColor();
                if (active) ImGui::PopStyleColor(2);
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip)) ImGui::SetTooltip("%s", tip);
                return clicked;
            };

            // The logo stands on its own, as tall as the groups' panels. Drawn at
            // the window's edge rather than as a layout item, so the groups keep
            // the row's own position.
            if (logo) {
                const float  side = bar_frame_h + subpanel_padding().y * 2.f;
                const ImVec2 min  = { ImGui::GetWindowPos().x + gap, ImGui::GetWindowPos().y + gap };
                ImGui::GetWindowDrawList()->AddImage((ImTextureID)(intptr_t)logo, min,
                                                     { min.x + side, min.y + side });
                if (ImGui::IsMouseHoveringRect(min, { min.x + side, min.y + side }) &&
                        ImGui::IsWindowHovered() && GImGui->HoveredIdTimer >= 0.f)
                    ImGui::SetTooltip("LevelScript " LS_VERSION_STRING);
                ImGui::SetCursorPosX(ImGui::GetCursorPosX() + side + gap);
            }

            // File: the menu (what doesn't need a button of its own: recent
            // scripts, screenshots, theme), and Open.
            begin_subpanel();
#ifdef __APPLE__
            char const* open_shortcut = "Cmd+O";
#else
            char const* open_shortcut = "Ctrl+O";
#endif
            {
                const bool shot_just_saved =
                    std::chrono::duration<float>(clock::now() - shot_done_at).count() < 2.5f;
                if (shot_just_saved) redraw_frames = k_cooldown_frames;
                ImVec4 ok_col = brand_green(dark_theme);
                if (toolbtn(shot_just_saved ? phosphor::PH_CHECK : phosphor::PH_LIST,
                            shot_just_saved ? shot_result.c_str() : "Menu",
                            false, shot_just_saved ? &ok_col : nullptr))
                    ImGui::OpenPopup("##menu");
            }
            if (open_popup == "menu" && !ImGui::IsPopupOpen("##menu")) {
                ImGui::OpenPopup("##menu");
                ImGui::SetNextWindowPos({ ImGui::GetItemRectMin().x, ImGui::GetItemRectMax().y + dp(4.f) });
            }
            if (ImGui::BeginPopup("##menu")) {
                namespace fs = std::filesystem;
                if (ImGui::MenuItem("Open...", open_shortcut)) want_browse = true;
                if (ImGui::BeginMenu("Open Recent")) {
                    bool any = false;
                    for (auto const& r : recent) {
                        std::error_code ec;
                        if (!fs::exists(r, ec)) continue;
                        any = true;
                        if (ImGui::MenuItem((fs::path(r).filename().string() + "##" + r).c_str()))
                            want_open = r;
                        if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip)) ImGui::SetTooltip("%s", r.c_str());
                    }
                    if (!any) ImGui::TextDisabled("(none yet)");
                    ImGui::EndMenu();
                }
                ImGui::Separator();
                if (ImGui::BeginMenu("Save Screenshot")) {
                    if (ImGui::MenuItem("Whole window...")) want_shot = shot_kind::window;
                    if (ImGui::MenuItem("Viewport only...", nullptr, false, loaded))
                        want_shot = shot_kind::viewport;
                    ImGui::EndMenu();
                }
                if (ImGui::BeginMenu("Theme")) {
                    // Order matches enum theme_mode { system, light, dark }.
                    static char const* k_theme_names[] = { "System", "Light", "Dark" };
                    for (int i = 0; i < 3; ++i)
                        // Applied between frames: this runs inside style pushes,
                        // and their pops would put the old theme's colors back.
                        if (ImGui::MenuItem(k_theme_names[i], nullptr, i == (int)cur_theme_mode))
                            want_theme = i;
                    ImGui::EndMenu();
                }
                ImGui::Separator();
                ImGui::TextDisabled("LevelScript " LS_VERSION_STRING);
                ImGui::EndPopup();
            }
            ImGui::SameLine(0.f, 0.f);
            if (toolbtn(phosphor::PH_FOLDER_OPEN,
                        (std::string("Open a .lvs file (") + open_shortcut + ")").c_str()))
                want_browse = true;
            end_subpanel(panel_col);

            // Run: VS Code's debug toolbar - same order, names and keys - with
            // JetBrains' grouping: run and step, then reset and restart.
            // Green run/continue, blue stepping, dark red reset/restart.
            begin_subpanel();
            ImVec4 dbg_run     = brand_green(dark_theme);
            ImVec4 dbg_step    = tool_blue(dark_theme);
            ImVec4 dbg_restart = tool_red(dark_theme);
            auto dbgbtn = [&](char const* icon, char const* tip, ImVec4 col, bool enabled) {
                ImGui::BeginDisabled(!enabled);
                bool clicked = toolbtn(icon, tip, false, &col);
                ImGui::EndDisabled();
                ImGui::SameLine();
                return clicked;
            };
            bool can_step = loaded && !run.done && !run.busy();
            if (run.busy()) {
                if (dbgbtn(phosphor::PH_PAUSE, "Pause (F6)", dbg_run, true)) action_pause();
            } else {
                if (dbgbtn(phosphor::PH_PLAY,
                           run.started ? "Continue (F5) - run to the next breakpoint"
                                       : "Run (F5) - run to the first breakpoint",
                           dbg_run, loaded && !run.done))
                    action_continue();
            }
            if (dbgbtn(phosphor::PH_ARROW_ARC_RIGHT,
                       "Step Over (F10) - finish the statement, sequences included",
                       dbg_step, can_step))
                action_step_over();
            if (dbgbtn(phosphor::PH_ARROW_LINE_DOWN,
                       "Step Into (F11) - one rule application", dbg_step, can_step))
                action_step_into();
            if (dbgbtn(phosphor::PH_ARROW_LINE_UP,
                       "Step Out (Shift+F11) - finish the current sequence",
                       dbg_step, can_step))
                action_step_out();
            group_divider();
            if (dbgbtn(phosphor::PH_SKIP_BACK,
                       "Reset (R) - reload and stop at the start",
                       dbg_restart, !path.empty()))
                action_reset();
            if (dbgbtn(phosphor::PH_ARROW_CLOCKWISE,
                       "Restart (Ctrl+Shift+F5, Shift+R) - reload and run to the first breakpoint",
                       dbg_restart, !path.empty()))
                action_restart();
            end_subpanel(panel_col);

            // Run configuration, as JetBrains has it beside the run buttons:
            // the script, the entry sequence, and the seed a run starts from.
            begin_subpanel();
            {
                // Just the file's name (the full path in the tooltip), cut with an
                // ellipsis when long. The window's title stays "LevelScript".
                std::string name = path.empty() ? std::string("No script")
                                                : std::filesystem::path(path).filename().string();
                const float max_w = dp(220.f);
                std::string shown = name;
                while (shown.size() > 4 && ImGui::CalcTextSize(shown.c_str()).x > max_w)
                    shown.resize(shown.size() - 1), shown.back() = '.';
                if (shown != name) shown += "..";
                ImGui::AlignTextToFramePadding();
                ImGui::TextDisabled("%s", phosphor::PH_FILE_CODE);
                ImGui::SameLine(0.f, dp(6.f));
                if (path.empty()) ImGui::TextDisabled("%s", shown.c_str());
                else              ImGui::TextUnformatted(shown.c_str());
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip) && !path.empty())
                    ImGui::SetTooltip("%s", path.c_str());
                ImGui::SameLine(0.f, dp(4.f));
                group_divider();
            }
            ImGui::BeginDisabled(!loaded);
            ImGui::SetNextItemWidth(dp(140.f));
            if (ImGui::BeginCombo("##entry", sc.entry_name.c_str())) {
                for (int i = 0; i < sc.gen.sequence_count(); ++i) {
                    bool sel = i == sc.entry;
                    if (ImGui::Selectable(sc.gen.sequence_name(i).c_str(), sel) && !sel) {
                        sc.entry      = i;
                        sc.entry_name = sc.gen.sequence_name(i);
                        run.restart(sc.gen, sc.entry, seed, sc.run_params());
                    }
                    if (sel) ImGui::SetItemDefaultFocus();
                }
                ImGui::EndCombo();
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
                ImGui::SetTooltip("Entry - the sequence a run applies");
            ImGui::EndDisabled();
            ImGui::SameLine(0.f, dp(4.f));
            group_divider();
            // The seed: a dice for what it is, the value, then the lock.
            ImGui::AlignTextToFramePadding();
            ImGui::TextDisabled("%s", phosphor::PH_DICE_FIVE);
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
                ImGui::SetTooltip("Seed - the random start of a run");
            ImGui::SameLine(0.f, dp(6.f));
            ImGui::SetNextItemWidth(ImGui::CalcTextSize("DDDDDDDD").x
                                    + ImGui::GetStyle().FramePadding.x * 2.f + dp(4.f));
            ImGui::InputScalar("##seed", ImGuiDataType_U64, &seed, nullptr, nullptr,
                               "%08llX", ImGuiInputTextFlags_CharsHexadecimal
                                       | ImGuiInputTextFlags_CharsUppercase);
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
                ImGui::SetTooltip("Seed, hex (used on the next Reset)");
            ImGui::SameLine();
            if (toolbtn(seed_locked ? phosphor::PH_LOCK : phosphor::PH_LOCK_OPEN,
                        seed_locked ? "Seed locked - Reset reuses it"
                                    : "Seed unlocked - Reset picks a new one",
                        seed_locked)) {
                seed_locked = !seed_locked;
            }
            end_subpanel(panel_col);

            // Animate: one application per tick, at the chosen pace.
            begin_subpanel();
            ImVec4 anim_col = tool_purple(dark_theme);
            ImGui::BeginDisabled(!loaded);
            if (toolbtn(playing ? phosphor::PH_PAUSE_CIRCLE : phosphor::PH_PLAY_CIRCLE,
                        playing ? "Stop animating (Space)"
                                : "Animate (Space) - one application per tick", playing,
                        &anim_col)) {
                playing = !playing;
                hold_ticks = slow_ticks = 0;
                last_advance = clock::now();
            }
            ImGui::SameLine();
            ImGui::SetNextItemWidth(dp(84.f));
            ImGui::DragFloat("##fps", &play_fps, 0.1f, 0.5f, 30.f, "%.1f fps",
                             ImGuiSliderFlags_AlwaysClamp);
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
                ImGui::SetTooltip("Animation speed - drag, or double-click to type");
#ifdef LS_ENABLE_IMGUI_DEMO
            ImGui::SameLine();
            ImGui::Checkbox("Demo", &show_demo);
            ImGui::SameLine();
            ImGui::Checkbox("Style", &show_style);
#endif
            ImGui::EndDisabled();
            end_subpanel(panel_col);

            ImGui::PopStyleVar(3);
            ImGui::PopStyleColor();
            ImGui::End();
        }

        // ── grid (layer strip + canvas) ─────────────────────────────────────
        // Title case; "###ID" keeps each window's id - and its saved dock
        // position in layout.ini - independent of the title.
        bool loaded = (bool)sc.gen;
        begin_pane("Viewport###VIEWPORT");
        viewport_rect = { ImGui::GetWindowPos().x, ImGui::GetWindowPos().y,
                          ImGui::GetWindowSize().x, ImGui::GetWindowSize().y };
        if (loaded) {
            ImGui::BeginChild("##grid", {0.f, 0.f}, false, ImGuiWindowFlags_HorizontalScrollbar);
            draw_grid_composite(sc, run, cfg, tile_textures, cfg.cell_px());
            ImGui::EndChild();
        } else if (path.empty()) {
            // Nothing open: one centered call to action.
            char const* label = "  Open a .lvs file...  ";
            char const* hint  = "or drop one on this window";
            ImVec2 avail = ImGui::GetContentRegionAvail();
            ImVec2 btn   = { ImGui::CalcTextSize(label).x + dp(24.f), ImGui::GetFrameHeight() * 1.4f };
            float  hint_w = ImGui::CalcTextSize(hint).x;
            float  y = std::max(0.f, (avail.y - btn.y) * 0.45f);
            ImGui::SetCursorPos({ ImGui::GetCursorPosX() + std::max(0.f, (avail.x - btn.x) * 0.5f),
                                  ImGui::GetCursorPosY() + y });
            std::string text = std::string(phosphor::PH_FOLDER_OPEN) + label;
            if (ImGui::Button(text.c_str(), btn)) want_browse = true;
            ImGui::SetCursorPosX(std::max(0.f, (ImGui::GetWindowWidth() - hint_w) * 0.5f));
            ImGui::TextDisabled("%s", hint);
        } else {
            // Opened but never compiled: its errors, in full.
            ImGui::TextUnformatted(path.c_str());
            ImGui::TextDisabled("did not compile - fix it and Restart (R) to reload");
            ImGui::Separator();
            ImGui::TextWrapped("%s", sc.full_error.c_str());
        }
        ImGui::End();

#ifdef LS_ENABLE_IMGUI_DEMO
        if (show_demo) ImGui::ShowDemoWindow(&show_demo);
        if (show_style) {
            if (ImGui::Begin("Style Editor", &show_style)) {
                ImGui::ColorEdit4("Dock gap", &g_dock_gap.x);
                ImGui::ShowStyleEditor();
            }
            ImGui::End();
        }
#endif

        // The other panes say what they will hold until a script has compiled.
        begin_pane("Tags###TAGS");
        if (loaded) draw_tags_window(sc, cfg);
        else ImGui::TextDisabled("%s", "The script's tags appear here.");
        ImGui::End();

        begin_pane("Rule###RULE", ImGuiWindowFlags_HorizontalScrollbar);
        if (loaded) draw_rule_window(sc, run, dp(cfg.mini_px), cfg);
        else ImGui::TextDisabled("%s", "The rule being applied appears here.");
        ImGui::End();

        begin_pane("Program###PROGRAM");
        if (loaded) draw_program_window(sc, run);
        else ImGui::TextDisabled("%s", "The script's statements appear here.");
        ImGui::End();

        ImGui::SetNextWindowSize({dp(260.f), dp(420.f)}, ImGuiCond_FirstUseEver);
        begin_pane("Layers###LAYERS");
        if (loaded) draw_layers_window(sc, run, cfg, renderer, thumbs);
        else ImGui::TextDisabled("%s", "The grid's layers appear here.");
        ImGui::End();

        // An edited param re-runs at once, to the first breakpoint (Restart
        // without the reload), so the viewport follows the value.
        begin_pane("Params###PARAMS");
        if (!loaded) ImGui::TextDisabled("%s", "The script's @param values appear here.");
        if (loaded && draw_params_window(sc)) {
            // saved at once; a copy, so a layer solo stays live but isn't saved
            store_params(cfg, sc);
            if (!path.empty()) {
                project_config out = cfg;
                if (thumbs.solo >= 0)
                    for (size_t k = 0; k < out.layers.size() && k < thumbs.saved_visible.size(); ++k)
                        out.layers[k].visible = thumbs.saved_visible[k] != 0;
                out.save(path);
            }
            run.restart(sc.gen, sc.entry, seed, sc.run_params());
            if (!run.done) action_continue();
        }
        ImGui::End();

        begin_pane("Profiler###PROFILER");
        if (loaded) draw_profiler_window(sc, run);
        else ImGui::TextDisabled("%s", "Timings appear here after a run.");
        ImGui::End();

        begin_pane("Settings###SETTINGS");
        if (loaded) draw_settings_window(cfg, tile_textures, renderer, path);
        else ImGui::TextDisabled("%s", "Settings appear once a script is open.");
        ImGui::End();

        // ── status bar ──────────────────────────────────────────────────────
        {
            ImGui::SetNextWindowPos({ viewport->Pos.x,
                                      viewport->Pos.y + viewport->Size.y - statusbar_h });
            ImGui::SetNextWindowSize({ viewport->Size.x, statusbar_h });

            // Calm while the script is healthy - the frame's own color, quiet text,
            // only the load-status chip in the brand green - so that a failed
            // (re)load, which turns the whole bar a saturated red with white
            // text and a darker chip, is the one thing that cannot be missed.
            const bool   bar_ok   = sc.ok || path.empty();   // nothing open is not an error
            const bool   dark     = dark_theme;
            ImVec4 bar_col  = bar_ok ? g_dock_gap
                                     : (dark ? ImVec4(0.740f, 0.150f, 0.150f, 1.f)
                                             : ImVec4(0.780f, 0.150f, 0.150f, 1.f));
            ImVec4 chip_col = sc.ok ? brand_green(dark, 0.f)                 // no fill at rest
                                    : ImVec4(0.470f, 0.060f, 0.060f, 1.f);
            // A (re)load blinks the chip twice, fading, so it confirms the
            // compile even when the status text reads the same as before. A
            // failed one pulses the whole bar.
            {
                constexpr float k_blink_s = 0.9f;
                float t = std::chrono::duration<float>(clock::now() - sc.loaded_at).count();
                if (t < k_blink_s) {
                    float pulse = 0.5f * (1.f - std::cos(t / k_blink_s * 4.f * 3.14159265f))
                                * (1.f - t / k_blink_s);
                    if (sc.ok) {
                        chip_col = brand_green(dark, 0.30f * pulse);
                    } else {
                        const ImVec4 lit = { 0.949f, 0.373f, 0.373f, 1.f };   // #F25F5F
                        for (ImVec4* c : { &bar_col, &chip_col })
                            *c = { c->x + (lit.x - c->x) * pulse, c->y + (lit.y - c->y) * pulse,
                                   c->z + (lit.z - c->z) * pulse, 1.f };
                    }
                    redraw_frames = k_cooldown_frames;   // keep drawing until it settles
                }
            }
            ImVec4 base = ImGui::GetStyleColorVec4(ImGuiCol_Text);
            const ImVec4 text_col = bar_ok ? (sc.ok && !path.empty() ? brand_green(dark)
                                                                      : ImVec4(base.x, base.y, base.z, 0.75f))
                                           : ImVec4(1.f, 1.f, 1.f, 1.f);
            const ImVec4 dim_col  = bar_ok ? ImVec4(base.x, base.y, base.z, 0.75f)
                                           : ImVec4(1.f, 1.f, 1.f, 0.85f);
            ImGui::PushStyleColor(ImGuiCol_WindowBg, bar_col);
            ImGui::PushStyleColor(ImGuiCol_Text, dim_col);
            ImGui::PushStyleColor(ImGuiCol_TextDisabled, dim_col);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                                { ImGui::GetStyle().WindowPadding.x, status_pad_y });
            // Tooltips are deferred until the bar's style overrides are popped,
            // so they keep the normal popup colors instead of white-on-white.
            std::string bar_tip;
            ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.f);
            ImGui::Begin("##StatusBar", nullptr, k_bar_flags);
            ImGui::PopStyleVar();

            // Each item gets a fixed-width slot sized from a worst-case sample,
            // so changing numbers never shift their neighbours. A value wider
            // than its sample widens its slot rather than overlapping.
            const float slot_gap = dp(14.f);
            auto slot = [&](char const* widest, std::string const& text) {
                float x0 = ImGui::GetCursorPosX();
                ImGui::TextUnformatted(text.c_str());
                bool hovered = ImGui::IsItemHovered();
                float w = std::max(ImGui::CalcTextSize(widest).x,
                                   ImGui::CalcTextSize(text.c_str()).x);
                ImGui::SameLine(x0 + w + slot_gap);
                return hovered;
            };
            auto icon = [](char const* ic, std::string const& s) {
                return std::string(ic) + " " + s;
            };

            // What runs: the seed, then the grid it fills.
            char seed_hex[24];
            std::snprintf(seed_hex, sizeof(seed_hex), "%08llX",
                          (unsigned long long)seed);
            if (slot(icon(phosphor::PH_DICE_FIVE, "DDDDDDDD").c_str(),
                     icon(phosphor::PH_DICE_FIVE, seed_hex)))
                bar_tip = "Seed - click to copy";
            if (ImGui::IsItemClicked()) ImGui::SetClipboardText(seed_hex);

            char grid_size[32];
            std::snprintf(grid_size, sizeof(grid_size), "%d x %d",
                          run.snap.width(), run.snap.height());
            if (slot(icon(phosphor::PH_GRID_FOUR, "00 x 00").c_str(),
                     icon(phosphor::PH_GRID_FOUR, grid_size)))
                bar_tip = "Grid size (columns x rows)";

            // How far it got: the statement, then the cost so far.
            if (path.empty()) {
                slot("", "No script open");
            } else {
                std::string progress = "stmt " + std::to_string(run.current_stmt()) + "/"
                                     + std::to_string(run.stmt_count);
                if (run.started && run.apps_in_stmt > 0)
                    progress += " (" + std::to_string(run.apps_in_stmt) + " apps)";
                if (slot(icon(phosphor::PH_STEPS, "stmt 00/00 (0000 apps)").c_str(),
                         icon(phosphor::PH_STEPS, progress)))
                    bar_tip = "Entry statement in progress (applications in the\n"
                              "statement being worked on)";

                char cost[48] = "";
                if (run.started)
                    std::snprintf(cost, sizeof(cost), "%.2f ms, %ld apps",
                                  run.run_ms, run.total_apps);
                if (slot(icon(phosphor::PH_TIMER, "00.00 ms, 00000 apps").c_str(),
                         run.started ? icon(phosphor::PH_TIMER, cost) : std::string()))
                    bar_tip = "Engine time and rule applications since the start.\n"
                              "Excludes drawing and pauses; observing adds a little\n"
                              "(the Program window breaks it down per statement).";
            }

            // The run's state: last, as the one item that comes and goes.
            if (!run.paused_at.empty()) {
                ImGui::Text("%s Paused on %s", phosphor::PH_CIRCLE, run.paused_at.c_str());
                ImGui::SameLine();
            } else if (run.done) {
                ImGui::Text("%s Done", phosphor::PH_CHECK);
                ImGui::SameLine();
            }

            // Right side: the version, then the load-status chip flush
            // against the edge.
            const float chip_pad = 12.f;
            ImVec2 wpos  = ImGui::GetWindowPos();
            ImVec2 wsize = ImGui::GetWindowSize();
            std::string msg = sc.status.empty() ? std::string()
                : std::string(sc.ok ? phosphor::PH_CHECK_CIRCLE : phosphor::PH_WARNING_CIRCLE)
                + "  " + sc.status;
            float chip_w = msg.empty() ? 0.f
                : std::min(ImGui::CalcTextSize(msg.c_str()).x + chip_pad * 2.f, wsize.x * 0.6f);
            {
                char const* ver = "LevelScript " LS_VERSION_STRING;
                float x = wsize.x - chip_w - slot_gap - ImGui::CalcTextSize(ver).x;
                if (x > ImGui::GetCursorPosX() + slot_gap) {   // only when there is room
                    ImGui::SameLine(x);
                    ImGui::TextDisabled("%s", ver);
                    if (ImGui::IsItemHovered()) bar_tip = "LevelScript version";
                }
            }
            if (!msg.empty()) {
                ImVec2 c0 = { wpos.x + wsize.x - chip_w, wpos.y };
                ImVec2 c1 = { wpos.x + wsize.x,          wpos.y + wsize.y };
                ImDrawList* dl = ImGui::GetWindowDrawList();
                dl->AddRectFilled(c0, c1, ImGui::GetColorU32(chip_col));
                dl->PushClipRect(c0, c1, true);
                dl->AddText({ c0.x + chip_pad, wpos.y + status_pad_y },
                            ImGui::GetColorU32(text_col), msg.c_str());
                dl->PopClipRect();
                if (ImGui::IsMouseHoveringRect(c0, c1))
                    bar_tip = !sc.full_error.empty() ? sc.full_error
                            : sc.ok ? "The last (re)load: the script's compile time, without\n"
                                      "the debugger's display metadata."
                                    : "";
            }
            ImGui::End();
            ImGui::PopStyleVar();
            ImGui::PopStyleColor(3);
            if (!bar_tip.empty()) ImGui::SetTooltip("%s", bar_tip.c_str());
        }

        // ── render ────────────────────────────────────────────────────────────
        ImGui::Render();
        SDL_SetRenderScale(renderer, io.DisplayFramebufferScale.x,
                           io.DisplayFramebufferScale.y);
        const auto& bg = g_dock_gap;   // backdrop = gap color, so it frames the dock area
        SDL_SetRenderDrawColor(renderer,
            (Uint8)(bg.x * 255), (Uint8)(bg.y * 255), (Uint8)(bg.z * 255), 255);
        SDL_RenderClear(renderer);
        ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), renderer);
        if (shot_todo != shot_kind::none && --shot_wait <= 0) {
            SDL_Rect crop = {};   // empty: the whole window
            if (shot_todo == shot_kind::viewport) {
                const ImVec2 k = io.DisplayFramebufferScale;
                crop = { (int)(viewport_rect.x * k.x), (int)(viewport_rect.y * k.y),
                         (int)(viewport_rect.z * k.x), (int)(viewport_rect.w * k.y) };
            }
            std::string err = save_screenshot(renderer, shot_path, crop);
            shot_result = err.empty() ? "Saved " + shot_path : "Screenshot failed: " + err;
            if (!err.empty()) std::fprintf(stderr, "%s\n", shot_result.c_str());
            shot_done_at = clock::now();
            shot_todo = shot_kind::none;
            if (shot_then_quit) running = false;
        }
        SDL_RenderPresent(renderer);
    }

    // ── save config + cleanup ─────────────────────────────────────────────────
    thumbs.reset(cfg);   // a solo's hidden layers are not saved as hidden
    store_params(cfg, sc);
    if (!path.empty()) cfg.save(path);
    if (!scripted) save_prefs();

    ImGui_ImplSDLRenderer3_Shutdown();
    ImGui_ImplSDL3_Shutdown();
    ImGui::DestroyContext();
    if (logo) SDL_DestroyTexture(logo);
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return 0;
}

// ── style metrics (shared by every theme) ─────────────────────────────────────

static void set_style_metrics() {
    auto& style = ImGui::GetStyle();
    style.FrameRounding = 5.0f;
    style.ChildRounding = 5.0f;
    style.PopupRounding = 5.0f;
    style.WindowRounding = 5.0f;   // tooltips use this, not PopupRounding
    style.GrabRounding  = 5.0f;
    style.DockingSeparatorSize = 6.0f;   // visible gap between docked panes
    style.HoverDelayNormal     = 0.5f;   // tooltips wait, like an IDE's, instead of
    style.HoverStationaryDelay = 0.15f;  // flickering as the mouse crosses a toolbar

    // No borders: panes are separated by the dock gap instead. Popups and
    // tooltips keep a thin one so they read against any background.
    style.WindowBorderSize = 0.0f;
    style.ChildBorderSize  = 0.0f;
    style.PopupBorderSize  = 1.0f;
    style.FrameBorderSize  = 0.0f;
    style.TabBorderSize    = 0.0f;
    style.WindowMenuButtonPosition = ImGuiDir_None;   // no dropdown button on docked tab bars
    style.TabRounding      = 0.0f;
    style.TabBarOverlineSize = 0.0f;
}

// ── theme palettes (colors only) ──────────────────────────────────────────────

static void set_light_theme() {
    g_dock_gap = ImVec4(0xE5 / 255.f, 0xE5 / 255.f, 0xE5 / 255.f, 1.00f);   // #E5E5E5

    ImVec4* colors = ImGui::GetStyle().Colors;
    colors[ImGuiCol_Text]                   = ImVec4(0.15f, 0.15f, 0.15f, 1.00f);
    colors[ImGuiCol_TextDisabled]           = ImVec4(0.50f, 0.50f, 0.50f, 1.00f);
    colors[ImGuiCol_WindowBg]               = ImVec4(0.96f, 0.96f, 0.96f, 1.00f);
    colors[ImGuiCol_ChildBg]                = ImVec4(0.00f, 0.00f, 0.00f, 0.03f);
    colors[ImGuiCol_PopupBg]                = ImVec4(0.95f, 0.95f, 0.96f, 0.98f);
    colors[ImGuiCol_Border]                 = ImVec4(0.75f, 0.75f, 0.77f, 1.00f);
    colors[ImGuiCol_BorderShadow]           = ImVec4(0.00f, 0.00f, 0.00f, 0.00f);
    colors[ImGuiCol_FrameBg]                = ImVec4(0.87f, 0.87f, 0.88f, 1.00f);
    colors[ImGuiCol_FrameBgHovered]         = ImVec4(0.75f, 0.75f, 0.77f, 1.00f);
    colors[ImGuiCol_FrameBgActive]          = ImVec4(0.68f, 0.68f, 0.70f, 1.00f);
    colors[ImGuiCol_TitleBg]                = ImVec4(0.96f, 0.96f, 0.96f, 1.00f);
    colors[ImGuiCol_TitleBgActive]          = ImVec4(0.96f, 0.96f, 0.96f, 1.00f);
    colors[ImGuiCol_TitleBgCollapsed]       = ImVec4(0.95f, 0.95f, 0.96f, 0.75f);
    colors[ImGuiCol_MenuBarBg]              = ImVec4(0.91f, 0.91f, 0.92f, 1.00f);
    colors[ImGuiCol_ScrollbarBg]            = ImVec4(0.91f, 0.91f, 0.92f, 0.00f);
    colors[ImGuiCol_ScrollbarGrab]          = ImVec4(0.70f, 0.70f, 0.72f, 1.00f);
    colors[ImGuiCol_ScrollbarGrabHovered]   = ImVec4(0.60f, 0.60f, 0.62f, 1.00f);
    colors[ImGuiCol_ScrollbarGrabActive]    = ImVec4(0.50f, 0.50f, 0.52f, 1.00f);
    colors[ImGuiCol_CheckMark]              = brand_green(false);   // also the views' accent
    colors[ImGuiCol_CheckboxSelectedBg]     = ImVec4(0.83f, 0.83f, 0.85f, 0.42f);
    colors[ImGuiCol_SliderGrab]             = ImVec4(0.55f, 0.55f, 0.57f, 1.00f);
    colors[ImGuiCol_SliderGrabActive]       = ImVec4(0.45f, 0.45f, 0.47f, 1.00f);
    colors[ImGuiCol_Button]                 = ImVec4(0.83f, 0.83f, 0.85f, 1.00f);
    colors[ImGuiCol_ButtonHovered]          = ImVec4(0.70f, 0.70f, 0.72f, 1.00f);
    colors[ImGuiCol_ButtonActive]           = ImVec4(0.62f, 0.62f, 0.64f, 1.00f);
    colors[ImGuiCol_Header]                 = ImVec4(0.53f, 0.53f, 0.53f, 0.25f);
    colors[ImGuiCol_HeaderHovered]          = ImVec4(0.53f, 0.53f, 0.53f, 0.25f);
    colors[ImGuiCol_HeaderActive]           = ImVec4(0.53f, 0.53f, 0.53f, 0.38f);
    colors[ImGuiCol_Separator]              = ImVec4(0.70f, 0.70f, 0.72f, 0.50f);
    colors[ImGuiCol_SeparatorHovered]       = brand_green(false, 0.60f);
    colors[ImGuiCol_SeparatorActive]        = brand_green(false, 0.80f);
    colors[ImGuiCol_ResizeGrip]             = brand_green(false, 0.20f);
    colors[ImGuiCol_ResizeGripHovered]      = brand_green(false, 0.50f);
    colors[ImGuiCol_ResizeGripActive]       = brand_green(false, 0.80f);
    colors[ImGuiCol_InputTextCursor]        = ImVec4(1.00f, 1.00f, 1.00f, 1.00f);
    colors[ImGuiCol_TabHovered]             = ImVec4(0.53f, 0.53f, 0.53f, 0.32f);
    colors[ImGuiCol_Tab]                    = ImVec4(0.78f, 0.78f, 0.80f, 0.00f);
    colors[ImGuiCol_TabSelected]            = ImVec4(0.70f, 0.70f, 0.72f, 0.00f);
    colors[ImGuiCol_TabSelectedOverline]    = brand_green(false, 0.00f);
    colors[ImGuiCol_TabDimmed]              = ImVec4(0.78f, 0.78f, 0.80f, 0.00f);
    colors[ImGuiCol_TabDimmedSelected]      = ImVec4(0.78f, 0.78f, 0.80f, 0.00f);
    colors[ImGuiCol_TabDimmedSelectedOverline]  = ImVec4(0.50f, 0.50f, 0.50f, 0.00f);
    colors[ImGuiCol_DockingPreview]         = ImVec4(0.38f, 0.38f, 0.38f, 0.70f);
    colors[ImGuiCol_DockingEmptyBg]         = ImVec4(0.20f, 0.20f, 0.20f, 1.00f);
    colors[ImGuiCol_PlotLines]              = ImVec4(0.39f, 0.39f, 0.39f, 1.00f);
    colors[ImGuiCol_PlotLinesHovered]       = ImVec4(1.00f, 0.43f, 0.35f, 1.00f);
    colors[ImGuiCol_PlotHistogram]          = ImVec4(0.90f, 0.70f, 0.00f, 1.00f);
    colors[ImGuiCol_PlotHistogramHovered]   = ImVec4(1.00f, 0.60f, 0.00f, 1.00f);
    colors[ImGuiCol_TableHeaderBg]          = ImVec4(0.78f, 0.78f, 0.80f, 1.00f);
    colors[ImGuiCol_TableBorderStrong]      = ImVec4(0.70f, 0.70f, 0.72f, 1.00f);
    colors[ImGuiCol_TableBorderLight]       = ImVec4(0.78f, 0.78f, 0.80f, 1.00f);
    colors[ImGuiCol_TableRowBg]             = ImVec4(0.00f, 0.00f, 0.00f, 0.00f);
    colors[ImGuiCol_TableRowBgAlt]          = ImVec4(0.00f, 0.00f, 0.00f, 0.04f);
    colors[ImGuiCol_TextLink]               = brand_green(false);
    colors[ImGuiCol_TextSelectedBg]         = brand_green(false, 0.25f);
    colors[ImGuiCol_TreeLines]              = ImVec4(0.43f, 0.43f, 0.50f, 0.50f);
    colors[ImGuiCol_DragDropTarget]         = ImVec4(1.00f, 1.00f, 0.00f, 0.90f);
    colors[ImGuiCol_DragDropTargetBg]       = ImVec4(0.00f, 0.00f, 0.00f, 0.00f);
    colors[ImGuiCol_UnsavedMarker]          = ImVec4(1.00f, 1.00f, 1.00f, 1.00f);
    colors[ImGuiCol_NavCursor]              = brand_green(false);
    colors[ImGuiCol_NavWindowingHighlight]  = ImVec4(1.00f, 1.00f, 1.00f, 0.70f);
    colors[ImGuiCol_NavWindowingDimBg]      = ImVec4(0.80f, 0.80f, 0.80f, 0.20f);
    colors[ImGuiCol_ModalWindowDimBg]       = ImVec4(0.20f, 0.20f, 0.20f, 0.35f);
}

static void set_dark_theme() {
    g_dock_gap = ImVec4(0.10f, 0.10f, 0.11f, 1.00f);
    ImVec4* c = ImGui::GetStyle().Colors;
    c[ImGuiCol_Text]                 = ImVec4(0.85f, 0.85f, 0.85f, 1.00f);
    c[ImGuiCol_TextDisabled]         = ImVec4(0.50f, 0.50f, 0.50f, 1.00f);
    c[ImGuiCol_WindowBg]             = ImVec4(0.16f, 0.16f, 0.17f, 1.00f);
    c[ImGuiCol_ChildBg]              = ImVec4(0.00f, 0.00f, 0.00f, 0.15f);
    c[ImGuiCol_PopupBg]              = ImVec4(0.12f, 0.12f, 0.13f, 0.96f);
    // Popup/tooltip outline. Dock splitters also use Border, but the dockspace
    // overrides it with g_dock_gap so they blend into the backdrop.
    c[ImGuiCol_Border]              = ImVec4(0.30f, 0.30f, 0.33f, 1.00f);
    c[ImGuiCol_BorderShadow]         = ImVec4(0.00f, 0.00f, 0.00f, 0.00f);
    c[ImGuiCol_FrameBg]              = ImVec4(0.22f, 0.22f, 0.23f, 1.00f);
    c[ImGuiCol_FrameBgHovered]       = ImVec4(0.28f, 0.28f, 0.30f, 1.00f);
    c[ImGuiCol_FrameBgActive]        = ImVec4(0.34f, 0.34f, 0.36f, 1.00f);
    // Title bar = pane background (as in light): a docked pane's tab bar is
    // drawn with these, so the pane reads as one rounded card over the gap.
    c[ImGuiCol_TitleBg]              = ImVec4(0.16f, 0.16f, 0.17f, 1.00f);
    c[ImGuiCol_TitleBgActive]        = ImVec4(0.16f, 0.16f, 0.17f, 1.00f);
    c[ImGuiCol_TitleBgCollapsed]     = ImVec4(0.16f, 0.16f, 0.17f, 0.75f);
    c[ImGuiCol_MenuBarBg]            = ImVec4(0.14f, 0.14f, 0.15f, 1.00f);
    c[ImGuiCol_ScrollbarBg]          = ImVec4(0.14f, 0.14f, 0.15f, 1.00f);
    c[ImGuiCol_ScrollbarGrab]        = ImVec4(0.28f, 0.28f, 0.30f, 1.00f);
    c[ImGuiCol_ScrollbarGrabHovered] = ImVec4(0.34f, 0.34f, 0.36f, 1.00f);
    c[ImGuiCol_ScrollbarGrabActive]  = ImVec4(0.40f, 0.40f, 0.42f, 1.00f);
    c[ImGuiCol_CheckMark]            = brand_green(true);   // also the views' accent
    c[ImGuiCol_CheckboxSelectedBg]   = ImVec4(0.22f, 0.22f, 0.23f, 0.42f);
    c[ImGuiCol_SliderGrab]           = ImVec4(0.38f, 0.39f, 0.40f, 1.00f);
    c[ImGuiCol_SliderGrabActive]     = ImVec4(0.48f, 0.49f, 0.50f, 1.00f);
    c[ImGuiCol_Button]               = ImVec4(0.22f, 0.22f, 0.23f, 1.00f);
    c[ImGuiCol_ButtonHovered]        = ImVec4(0.28f, 0.28f, 0.30f, 1.00f);
    c[ImGuiCol_ButtonActive]         = ImVec4(0.34f, 0.34f, 0.36f, 1.00f);
    c[ImGuiCol_Header]               = brand_green(true, 0.25f);
    c[ImGuiCol_HeaderHovered]        = brand_green(true, 0.45f);
    c[ImGuiCol_HeaderActive]         = brand_green(true, 0.60f);
    c[ImGuiCol_Separator]            = ImVec4(0.35f, 0.35f, 0.38f, 0.50f);
    c[ImGuiCol_SeparatorHovered]     = brand_green(true, 0.60f);
    c[ImGuiCol_SeparatorActive]      = brand_green(true, 0.80f);
    c[ImGuiCol_ResizeGrip]           = brand_green(true, 0.20f);
    c[ImGuiCol_ResizeGripHovered]    = brand_green(true, 0.50f);
    c[ImGuiCol_ResizeGripActive]     = brand_green(true, 0.80f);
    c[ImGuiCol_InputTextCursor]      = ImVec4(0.85f, 0.85f, 0.85f, 1.00f);
    // Tabs are see-through (as in light), only hover shows.
    c[ImGuiCol_TabHovered]           = ImVec4(0.53f, 0.53f, 0.53f, 0.32f);
    c[ImGuiCol_Tab]                  = ImVec4(0.22f, 0.22f, 0.23f, 0.00f);
    c[ImGuiCol_TabSelected]          = ImVec4(0.28f, 0.28f, 0.30f, 0.00f);
    c[ImGuiCol_TabSelectedOverline]  = brand_green(true, 0.00f);
    c[ImGuiCol_TabDimmed]            = ImVec4(0.22f, 0.22f, 0.23f, 0.00f);
    c[ImGuiCol_TabDimmedSelected]    = ImVec4(0.22f, 0.22f, 0.23f, 0.00f);
    c[ImGuiCol_TabDimmedSelectedOverline] = ImVec4(0.50f, 0.50f, 0.50f, 0.00f);
    c[ImGuiCol_DockingPreview]       = ImVec4(0.62f, 0.62f, 0.62f, 0.70f);
    c[ImGuiCol_DockingEmptyBg]       = ImVec4(0.10f, 0.10f, 0.11f, 1.00f);
    c[ImGuiCol_PlotLines]            = ImVec4(0.61f, 0.61f, 0.61f, 1.00f);
    c[ImGuiCol_PlotLinesHovered]     = ImVec4(1.00f, 0.43f, 0.35f, 1.00f);
    c[ImGuiCol_PlotHistogram]        = ImVec4(0.90f, 0.70f, 0.00f, 1.00f);
    c[ImGuiCol_PlotHistogramHovered] = ImVec4(1.00f, 0.60f, 0.00f, 1.00f);
    c[ImGuiCol_TableHeaderBg]        = ImVec4(0.19f, 0.19f, 0.20f, 1.00f);
    c[ImGuiCol_TableBorderStrong]    = ImVec4(0.31f, 0.31f, 0.35f, 1.00f);
    c[ImGuiCol_TableBorderLight]     = ImVec4(0.23f, 0.23f, 0.25f, 1.00f);
    c[ImGuiCol_TableRowBg]           = ImVec4(0.00f, 0.00f, 0.00f, 0.00f);
    c[ImGuiCol_TableRowBgAlt]        = ImVec4(1.00f, 1.00f, 1.00f, 0.04f);
    c[ImGuiCol_TextLink]             = brand_green(true);
    c[ImGuiCol_TextSelectedBg]       = brand_green(true, 0.25f);
    c[ImGuiCol_TreeLines]            = ImVec4(0.43f, 0.43f, 0.50f, 0.50f);
    c[ImGuiCol_DragDropTarget]       = ImVec4(1.00f, 1.00f, 0.00f, 0.90f);
    c[ImGuiCol_DragDropTargetBg]     = ImVec4(0.00f, 0.00f, 0.00f, 0.00f);
    c[ImGuiCol_UnsavedMarker]        = ImVec4(1.00f, 1.00f, 1.00f, 1.00f);
    c[ImGuiCol_NavCursor]            = brand_green(true);
    c[ImGuiCol_NavWindowingHighlight]= ImVec4(1.00f, 1.00f, 1.00f, 0.70f);
    c[ImGuiCol_NavWindowingDimBg]    = ImVec4(0.80f, 0.80f, 0.80f, 0.20f);
    c[ImGuiCol_ModalWindowDimBg]     = ImVec4(0.80f, 0.80f, 0.80f, 0.35f);
}

}  // namespace ls
