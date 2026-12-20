#include "debug_ui_internal.hpp"
#include "ast_dump.hpp"
#include "phosphor_icons.hpp"

#include <SDL3/SDL.h>
#include <imgui_impl_sdlrenderer3.h>
#include <stb_image.h>

#include <algorithm>
#include <cfloat>
#include <cstdio>
#include <cmath>
#include <climits>
#include <cstdlib>
#include <filesystem>
#include <tuple>

namespace ls {

// ── palette ───────────────────────────────────────────────────────────────────

// Same 12-color cycle as the VS Code extension's decorations.ts, so a tag
// value painted in the editor and one drawn here read as the same color.
// Indexed as (value_id + tag_id * 12) % 12, matching tagColor() there.
// Ordered so neighbouring entries differ in hue: a tag's first few values
// stand apart.
static constexpr ImU32 k_palette_dark[12] = {
    IM_COL32( 67, 133,  50, 255), IM_COL32( 50,  91, 133, 255),
    IM_COL32(133,  91,  50, 255), IM_COL32( 91,  50, 133, 255),
    IM_COL32(133, 133,  50, 255), IM_COL32(133,  50,  50, 255),
    IM_COL32( 50, 133, 133, 255), IM_COL32(133,  50, 133, 255),
    IM_COL32( 50, 133,  91, 255), IM_COL32( 50,  50, 133, 255),
    IM_COL32(133,  50,  91, 255), IM_COL32(102,  77,  59, 255),
};
static constexpr ImU32 k_palette_light[12] = {
    IM_COL32(190, 255, 173, 255), IM_COL32(173, 214, 255, 255),
    IM_COL32(255, 214, 173, 255), IM_COL32(214, 173, 255, 255),
    IM_COL32(255, 255, 173, 255), IM_COL32(255, 173, 173, 255),
    IM_COL32(173, 255, 255, 255), IM_COL32(255, 173, 255, 255),
    IM_COL32(173, 255, 214, 255), IM_COL32(173, 173, 255, 255),
    IM_COL32(255, 173, 214, 255), IM_COL32(255, 209, 158, 255),
};

// The debugger has no theme flag threaded through the view code; read it back off
// the style, the same way the app already probes ImGuiCol_WindowBg for the
// title bar tint and clear color (debug_ui.cpp).
static bool is_dark_theme() {
    return ImGui::GetStyle().Colors[ImGuiCol_WindowBg].x < 0.5f;
}

// Black or white text, whichever reads better on `bg` - the light palette
// above is pale enough that white text (draw_pattern's old fixed color)
// loses most of its contrast.
static ImU32 contrast_text_color(ImU32 bg) {
    float r = ((bg >> IM_COL32_R_SHIFT) & 0xFF) / 255.f;
    float g = ((bg >> IM_COL32_G_SHIFT) & 0xFF) / 255.f;
    float b = ((bg >> IM_COL32_B_SHIFT) & 0xFF) / 255.f;
    float luma = 0.299f * r + 0.587f * g + 0.114f * b;
    return luma > 0.6f ? IM_COL32(25, 25, 25, 230) : IM_COL32(255, 255, 255, 220);
}

ImU32 tag_color(int tag_id, int value_id,
                std::unordered_map<int, uint32_t> const* colors,
                std::unordered_map<int, uint32_t> const* defaults) {
    for (auto const* m : {colors, defaults}) {
        if (!m) continue;
        auto it = m->find(value_id);
        if (it != m->end()) return it->second;
    }
    if (tag_id >= 0 && value_id >= 0) {
        auto const& pal = is_dark_theme() ? k_palette_dark : k_palette_light;
        return pal[(value_id + tag_id * 12) % 12];
    }
    // Number cells have no tagset and so no editor-side color to match: each
    // value gets a color of its own (spec B.8), stepped round the hue wheel by
    // the golden ratio so consecutive values are far apart and none repeats.
    if (value_id >= 0) {
        float hue = std::fmod((float)value_id * 0.618034f + 0.08f, 1.f);
        float sat = 0.50f + 0.17f * (float)(value_id % 3);
        float val = 0.84f - 0.10f * (float)((value_id / 3) % 2);
        float r, g, b;
        ImGui::ColorConvertHSVtoRGB(hue, sat, val, r, g, b);
        return IM_COL32((ImU8)(r * 255.f + 0.5f), (ImU8)(g * 255.f + 0.5f),
                        (ImU8)(b * 255.f + 0.5f), 255);
    }
    // Anything else (no value) keeps the hash-based fallback.
    uint32_t h = ((uint32_t)(tag_id + 1) * 2654435761u)
               ^ ((uint32_t)(value_id + 1) * 2246822519u);
    h ^= h >> 16;
    float hue = (float)(h & 0xFFFFu) / 65536.f;
    float sat = 0.5f + 0.2f * ((float)((h >> 16) & 0xFFu) / 255.f);
    float val = 0.65f + 0.2f * ((float)((h >> 24) & 0xFFu) / 255.f);
    float r, g, b;
    ImGui::ColorConvertHSVtoRGB(hue, sat, val, r, g, b);
    return IM_COL32((ImU8)(r * 255.f + 0.5f),
                    (ImU8)(g * 255.f + 0.5f),
                    (ImU8)(b * 255.f + 0.5f), 255);
}

ImU32 with_alpha(ImU32 col, float opacity) {
    return (col & 0x00FFFFFFu) | ((ImU32)(opacity * 255.f + 0.5f) << 24);
}

void col3_from_u32(uint32_t c, float out[3]) {
    out[0] = ((c >> 0) & 0xFF) / 255.f;
    out[1] = ((c >> 8) & 0xFF) / 255.f;
    out[2] = ((c >> 16) & 0xFF) / 255.f;
}

uint32_t u32_from_col3(float const c[3]) {
    return IM_COL32((ImU8)(c[0] * 255.f + 0.5f),
                    (ImU8)(c[1] * 255.f + 0.5f),
                    (ImU8)(c[2] * 255.f + 0.5f), 255);
}

palette layer_palette(compiled const& meta, project_config const& cfg, int grid_id) {
    palette p;
    if (grid_id >= 0 && grid_id < (int)meta.layers.size())
        p.tag_id = meta.layers[grid_id].tag_id;
    if (p.tag_id >= 0 && p.tag_id < (int)meta.tag_names.size()) {
        auto it = cfg.tag_color_slots.find(meta.tag_names[p.tag_id]);
        if (it != cfg.tag_color_slots.end()) p.colors = &it->second;
        auto df = cfg.tag_default_colors.find(meta.tag_names[p.tag_id]);
        if (df != cfg.tag_default_colors.end()) p.defaults = &df->second;
    }
    return p;
}

std::string cell_glyph(compiled const& meta, int tag_id, int v) {
    if (v < 0) return "\xc2\xb7";   // middle dot
    if (tag_id < 0 || tag_id >= (int)meta.tag_values.size())
        return std::to_string(v);
    auto const& vals = meta.tag_values[tag_id];
    if (v < (int)vals.size()) return vals[v].substr(0, 1);
    // named-mask slots follow the values (see mask_to_slot)
    int ui = v - (int)vals.size();
    if (tag_id < (int)meta.named_masks.size() && ui < (int)meta.named_masks[tag_id].size())
        return meta.named_masks[tag_id][ui].name.substr(0, 1);
    return "?";
}

// grid::at() returns a value MASK for a tag layer (bit 1..30 - a single bit
// for a normal cell), but tag_color()/cell_glyph() and the tag-color
// config's vmap all still key by the 0-based value id. Converts a mask back
// to that id (the lowest set value bit); -1 (the public API's empty/invalid
// sentinel) passes through unchanged.
static int mask_to_vid(int mask) {
    if (mask < 0) return mask;
    for (int b = 1; b <= 30; ++b)
        if (mask & (1 << b)) return b - 1;
    return -1;
}

// The display slot for a tag-layer mask - what tag_color(), cell_glyph() and
// the tag-color overrides key by. A mask that is exactly a named mask takes
// that named mask's slot, numbered after the tagset's values (the same numbering
// the VS Code extension's decorations use); anything else falls back to its
// lowest value bit.
static int mask_to_slot(compiled const& meta, int tag_id, int mask) {
    if (mask > 0 && tag_id >= 0 && tag_id < (int)meta.named_masks.size()) {
        auto const& us = meta.named_masks[tag_id];
        for (int i = 0; i < (int)us.size(); ++i)
            if (us[i].mask == mask)
                return (int)meta.tag_values[tag_id].size() + i;
    }
    return mask_to_vid(mask);
}

// Tooltip label for a tag-layer mask: the value's display name (@name, else
// its name), the named mask's name when the mask is exactly one, else the
// member names joined by '|'.
static std::string mask_label(script const& sc, int tag_id, int mask) {
    compiled const& meta = sc.meta;
    if (tag_id < 0 || tag_id >= (int)meta.tag_values.size()) return "?";
    int slot = mask_to_slot(meta, tag_id, mask);
    auto const& vals = meta.tag_values[tag_id];
    if (slot >= (int)vals.size())
        return meta.named_masks[tag_id][slot - (int)vals.size()].name;
    std::string out;
    for (int vi = 0; vi < (int)vals.size() && vi < 30; ++vi)
        if (mask & (1 << (vi + 1))) {
            if (!out.empty()) out += '|';
            out += sc.value_label(tag_id, vi);
        }
    return out.empty() ? "?" : out;
}

// A grid cell's glyph: like cell_glyph(), from the display name (@name)
// when the value has one. Pattern previews keep cell_glyph(): the source
// always uses the declared value.
static std::string cell_label(script const& sc, int tag_id, int slot) {
    if (tag_id >= 0 && slot >= 0 && slot < (int)sc.value_names[(size_t)tag_id].size()) {
        auto const& dn = sc.value_names[(size_t)tag_id][(size_t)slot];
        if (!dn.empty()) return dn.substr(0, 1);
    }
    return cell_glyph(sc.meta, tag_id, slot);
}

void draw_centered_text(ImDrawList* dl, ImVec2 p0, float box_px, ImU32 col,
                        char const* text) {
    ImVec2 ts = ImGui::CalcTextSize(text);
    dl->AddText({ p0.x + (box_px - ts.x) * 0.5f,
                  p0.y + (box_px - ImGui::GetTextLineHeight()) * 0.5f },
                col, text);
}

// ── tileset texture ───────────────────────────────────────────────────────────

bool tile_texture::sync(SDL_Renderer* renderer, std::string const& abs_path) {
    if (abs_path == loaded_path) return sdl_tex != nullptr;
    if (sdl_tex) { SDL_DestroyTexture(sdl_tex); sdl_tex = nullptr; }
    loaded_path.clear();
    if (abs_path.empty()) return false;
    int w, h, ch;
    unsigned char* px = stbi_load(abs_path.c_str(), &w, &h, &ch, 4);
    if (!px) return false;
    SDL_Surface* surf = SDL_CreateSurfaceFrom(w, h, SDL_PIXELFORMAT_RGBA32, px, w * 4);
    sdl_tex = SDL_CreateTextureFromSurface(renderer, surf);
    SDL_DestroySurface(surf);
    stbi_image_free(px);
    if (!sdl_tex) return false;
    // Point sampling, not SDL's default bilinear - most tilesets here are
    // pixel art, and linear filtering blurs it when the viewport upscales.
    SDL_SetTextureScaleMode(sdl_tex, SDL_SCALEMODE_NEAREST);
    width = w;
    height = h;
    loaded_path = abs_path;
    return true;
}

tile_texture::~tile_texture() {
    if (sdl_tex) SDL_DestroyTexture(sdl_tex);
}

std::string resolve_path(std::string const& ls_path, std::string const& rel) {
    if (rel.empty()) return {};
    if (std::filesystem::path(rel).is_absolute()) return rel;   // a built-in tileset
    size_t pos = ls_path.find_last_of("/\\");
    return (pos == std::string::npos) ? rel : ls_path.substr(0, pos + 1) + rel;
}

void sync_tilesets(SDL_Renderer* renderer, std::string const& ls_path,
                   project_config const& cfg,
                   std::unordered_map<std::string, tile_texture>& textures) {
    auto const& builtin = project_config::builtin_tilesets();
    for (auto const& ts : cfg.tilesets)
        textures[tile_texture_key(ts)].sync(renderer, resolve_path(ls_path, ts.path));
    for (auto const& ts : builtin)
        textures[tile_texture_key(ts)].sync(renderer, ts.path);
    auto keyed = [&](std::vector<tileset_config> const& list, std::string const& key) {
        return std::any_of(list.begin(), list.end(),
                           [&](tileset_config const& ts) { return tile_texture_key(ts) == key; });
    };
    for (auto it = textures.begin(); it != textures.end(); ) {
        if (keyed(cfg.tilesets, it->first) || keyed(builtin, it->first)) ++it;
        else it = textures.erase(it);
    }
}

std::string tile_texture_key(tileset_config const& ts) {
    return ts.builtin ? "\x01builtin:" + ts.name : ts.name;
}

// ── statement display ─────────────────────────────────────────────────────────
//
// Labels derive from the parsed AST (display metadata only). Operation names
// and argument shapes mirror the operation table in src/sema.cpp
// (op_table()) -- a new operation added there shows up here automatically
// as `name(arg, ...)`.

// A short label for an argument or count: a literal or a name as written,
// anything else elided.
static std::string expr_brief(expr const& e) {
    if (e.kind == expr_kind::int_lit) return std::to_string(e.int_val);
    if (e.kind == expr_kind::ident)   return e.ident;
    return "(...)";
}

static std::string op_arg_desc(op_arg const& a) {
    return (a.name.empty() ? "" : a.name + "=") + expr_brief(*a.value);
}

std::string stmt_desc(program_stmt const& s) {
    if (s.what == program_stmt::kind::op_call) {
        std::string d = s.op_name + "(";
        for (size_t i = 0; i < s.op_args.size(); ++i) {
            if (i) d += ", ";
            d += op_arg_desc(s.op_args[i]);
        }
        return d + ")";
    }
    if (s.what == program_stmt::kind::reset) {
        std::string d = "reset";
        if (s.count) d += "(" + expr_brief(*s.count) + ")";
        if (s.guard) d += "  when (...)";
        return d;
    }
    std::string p = mode_name(s.mode);
    if (s.count) {
        p += "(" + expr_brief(*s.count) + (s.count_percent ? "%)" : ")");
    }
    if (s.place_x && s.place_y)
        p += "(" + expr_brief(*s.place_x) + ", " + expr_brief(*s.place_y) + ")";
    p += s.inline_rule ? std::string(" { ... }") : " " + s.rule_name.text;
    if (s.guard) p += "  when (...)";
    return p;
}

char const* stmt_icon(program_stmt const& s, compiled_stmt const& cs) {
    if (s.what == program_stmt::kind::apply)
        return cs.seq_id >= 0 ? phosphor::PH_LIST_NUMBERS   // a sequence
             : s.mode == ls::apply_mode::place ? phosphor::PH_MAP_PIN   // a rule at one cell
                              : phosphor::PH_LIGHTNING;     // a rule
    if (s.what == program_stmt::kind::reset) return phosphor::PH_ARROW_COUNTER_CLOCKWISE;
    // Operation calls: icon per operation name.
    if (s.op_name == "resize")  return phosphor::PH_FRAME_CORNERS;
    if (s.op_name == "upscale") return phosphor::PH_MAGNIFYING_GLASS_PLUS;
    if (s.op_name == "trim")    return phosphor::PH_SCISSORS;
    if (s.op_name == "mirror")  return phosphor::PH_ARROWS_LEFT_RIGHT;
    if (s.op_name == "pad")     return phosphor::PH_ARROWS_OUT_SIMPLE;
    if (s.op_name == "path")    return phosphor::PH_PATH;
    if (s.op_name == "bsp")     return phosphor::PH_SQUARES_FOUR;
    if (s.op_name == "voronoi") return phosphor::PH_POLYGON;
    if (s.op_name == "noise")   return phosphor::PH_WAVES;
    if (s.op_name == "distance") return phosphor::PH_RULER;
    if (s.op_name == "clear")   return phosphor::PH_ERASER;
    return phosphor::PH_QUESTION;
}

// ── pattern mini-grid (Rule window) ──────────────────────────────────────────

static std::string pattern_grid_name(compiled const& meta, compiled_pattern const& pat) {
    if (pat.is_where || pat.grid_id == where_grid) return "where";
    if (pat.graph_id >= 0 && pat.graph_id < (int)meta.graphs.size())
        return meta.graphs[(size_t)pat.graph_id].name;
    if (pat.grid_id >= 0 && pat.grid_id < (int)meta.layers.size())
        return meta.layers[pat.grid_id].name;
    return "?";
}

struct cell_view {
    ImU32       bg;
    std::string glyph;
};

// A variable cell reads as its source: `?a` binds on the match side, and
// `(a)` writes the bound value on the write side.
static cell_view pattern_cell_view(compiled const& meta, compiled_pattern const& pat,
                                   compiled_cell const& cc, palette const& pal,
                                   std::vector<std::string> const& names, bool rhs) {
    switch (cc.what) {
        case compiled_cell::kind::wildcard:
            return { IM_COL32(50, 50, 50, 255), "*" };
        case compiled_cell::kind::expr:
            return { IM_COL32(70, 70, 95, 255), "()" };
        case compiled_cell::kind::variable: {
            std::string name = cc.var >= 0 && cc.var < (int)names.size() ? names[(size_t)cc.var] : "";
            return { IM_COL32(70, 95, 70, 255), rhs ? "(" + name + ")" : "?" + name };
        }
        case compiled_cell::kind::value:
            break;
    }
    if (pat.is_number || pat.is_where) {
        if (cc.ne) return { IM_COL32(80, 80, 80, 255), "!." };
        if (cc.val == num_empty) return { IM_COL32(80, 80, 80, 255), "." };
        return { tag_color(-1, (int)cc.val, nullptr), std::to_string(cc.val) };
    }
    // Tag mask: empty-only reads as '.'; a single value or an exact named
    // mask shows its glyph; all values but one reads as its complement
    // ('!W'); any other multi-value mask reads as '|'. A trailing '.' marks
    // a mask that also matches empty ('F.', '!W.').
    int  mask       = (int)cc.val;
    bool with_empty = (mask & tag_empty) != 0;
    int  vals       = mask & ~(int)tag_empty;
    std::string dot = with_empty ? "." : "";
    ImU32 grey      = IM_COL32(80, 80, 80, 255);
    if (vals == 0) return { grey, "." };
    int slot = mask_to_slot(meta, pal.tag_id, vals);
    if (slot < 0) return { grey, "?" };
    bool known  = pal.tag_id >= 0 && pal.tag_id < (int)meta.tag_values.size();
    int  n      = known ? (int)meta.tag_values[pal.tag_id].size() : 0;
    bool single = (vals & (vals - 1)) == 0;
    if (single || !known || slot >= n)
        return { tag_color(pal.tag_id, slot, pal.colors, pal.defaults),
                 cell_glyph(meta, pal.tag_id, slot) + dot };
    int all  = ((1 << n) - 1) << 1;
    int rest = all & ~vals;
    if (rest == 0) return { grey, with_empty ? "*" : "!." };
    if ((rest & (rest - 1)) == 0)
        return { grey, "!" + cell_glyph(meta, pal.tag_id, mask_to_vid(rest)) + dot };
    return { grey, "|" + dot };
}

static void draw_pattern(compiled const& meta, compiled_pattern const& pat,
                         float px, project_config const& cfg,
                         std::vector<std::string> const& names, bool rhs) {
    palette pal = layer_palette(meta, cfg, pat.grid_id);

    float stride   = px + 1.f;
    float rounding = std::min(px * 0.2f, 4.f);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 origin  = ImGui::GetCursorScreenPos();
    for (int r = 0; r < pat.rows; ++r) {
        for (int c = 0; c < pat.cols; ++c) {
            cell_view cv = pattern_cell_view(meta, pat, pat.at(r, c), pal, names, rhs);
            ImVec2 p0 = { origin.x + c * stride, origin.y + r * stride };
            dl->AddRectFilled(p0, { p0.x + px, p0.y + px }, cv.bg, rounding);
            draw_centered_text(dl, p0, px, contrast_text_color(cv.bg),
                               cv.glyph.c_str());
        }
    }
    ImGui::Dummy({ pat.cols * stride - 1.f, pat.rows * stride - 1.f });
}

// The label over a mini-grid: its grid's name, or `n.rooms` for a graph
// write, which writes its one cell over the node's region.
static std::string pattern_label(compiled const& meta, compiled_pair const& pair,
                                 compiled_pattern const& pat) {
    std::string name = pattern_grid_name(meta, pat);
    if (pat.extent >= 0 && pat.extent < (int)pair.var_names.size())
        return pair.var_names[(size_t)pat.extent] + "." + name + " =";
    return name;
}

// Total height (name label + mini-grid) that draw_pattern's group occupies.

static float pattern_group_height(compiled_pattern const& pat, float mini_px) {
    return ImGui::GetTextLineHeightWithSpacing() + pat.rows * (mini_px + 1.f) - 1.f;
}

static void draw_pattern_group(compiled const& meta, compiled_pattern const& pat,
                               std::string const& label, float mini_px,
                               project_config const& cfg,
                               std::vector<std::string> const& names, bool rhs) {
    ImGui::BeginGroup();
    ImGui::TextDisabled("%s", label.c_str());
    draw_pattern(meta, pat, mini_px, cfg, names, rhs);
    ImGui::EndGroup();
}

// "rot 90", "flip h", "rot 90 + flip v" - "" for the identity variant.
static std::string variant_label(compiled_pair const& pr) {
    using mirror = compiled_pair::mirror;
    std::string r = pr.rotation ? "rot " + std::to_string(pr.rotation) : "";
    std::string f = pr.flip == mirror::h    ? "flip h"
                  : pr.flip == mirror::v    ? "flip v"
                  : pr.flip == mirror::both ? "flip h+v" : "";
    return r.empty() ? f : f.empty() ? r : r + " + " + f;
}

// Width of draw_pattern_group: its label or the mini-grid.
static float pattern_group_width(compiled_pattern const& pat, std::string const& label,
                                 float mini_px) {
    float grid_w = pat.cols * (mini_px + 1.f) - 1.f;
    return std::max(grid_w, ImGui::CalcTextSize(label.c_str()).x);
}

// One variant as a flow of pieces - its match patterns and rule guards, the
// arrow, each write alternative (separated by an alternatives mark) - packed
// into lines that fit the panel, each line centred vertically. A small rule
// reads as one row; a big one wraps instead of running off the right edge.
// `guards` is the source text of each of the pair's rule guards, in order;
// `block` a graph pair's graph block, which stands in for its patterns.
static void draw_rule_variant(compiled const& meta, compiled_pair const& pair,
                              std::vector<std::string> const& guards,
                              std::string const& block,
                              float mini_px, project_config const& cfg) {
    std::vector<compiled_pattern const*> rhs_leaves;
    collect_write_leaves(pair.rhs, rhs_leaves);
    if (pair.lhs.empty() && block.empty() && rhs_leaves.empty()) return;

    enum class piece_kind { pattern, block, guard, arrow, alt };
    struct piece {
        piece_kind kind; compiled_pattern const* pat; float w, h, gap;
        std::string const* text{nullptr};   // block, guard
        std::string label{};                // pattern
        bool rhs{false};                    // pattern: a write leaf
    };
    std::vector<piece> pieces;
    float icon_w = ImGui::CalcTextSize(phosphor::PH_ARROW_RIGHT).x;
    float icon_h = ImGui::GetTextLineHeight();
    auto add_pat = [&](compiled_pattern const& p, float gap, bool rhs) {
        std::string label = pattern_label(meta, pair, p);
        pieces.push_back({piece_kind::pattern, &p, pattern_group_width(p, label, mini_px),
                          pattern_group_height(p, mini_px), gap, nullptr, std::move(label), rhs});
    };
    size_t gi = 0;
    if (!block.empty()) {
        pieces.push_back({piece_kind::block, nullptr, ImGui::CalcTextSize(block.c_str()).x,
                          icon_h, 0.f, &block});
        for (; gi < pair.guards.size() && pair.guards[gi].after == 0; ++gi)
            if (gi < guards.size())
                pieces.push_back({piece_kind::guard, nullptr,
                                  ImGui::CalcTextSize(guards[gi].c_str()).x, icon_h, dp(8.f),
                                  &guards[gi]});
    }
    for (size_t k = 0; k < pair.lhs.size(); ++k) {
        add_pat(pair.lhs[k], k ? dp(8.f) : 0.f, false);
        for (; gi < pair.guards.size() && pair.guards[gi].after == (int)k + 1; ++gi)
            if (gi < guards.size())
                pieces.push_back({piece_kind::guard, nullptr,
                                  ImGui::CalcTextSize(guards[gi].c_str()).x, icon_h, dp(8.f),
                                  &guards[gi]});
    }
    pieces.push_back({piece_kind::arrow, nullptr, icon_w, icon_h, dp(20.f)});
    for (size_t k = 0; k < rhs_leaves.size(); ++k) {
        if (k) pieces.push_back({piece_kind::alt, nullptr, icon_w, icon_h, dp(10.f)});
        add_pat(*rhs_leaves[k], k ? dp(10.f) : dp(20.f), true);
    }

    // pass 1: pack into lines
    float avail = std::max(ImGui::GetContentRegionAvail().x, 1.f);
    std::vector<std::pair<size_t, size_t>> lines;   // [begin, end)
    float x = 0.f;
    size_t begin = 0;
    for (size_t k = 0; k < pieces.size(); ++k) {
        float need = (k == begin ? 0.f : pieces[k].gap) + pieces[k].w;
        // a separator (arrow, alternatives mark) travels with the pattern
        // after it, so no line ends on one
        bool sep = pieces[k].kind == piece_kind::arrow || pieces[k].kind == piece_kind::alt;
        float with_next = need + (sep && k + 1 < pieces.size()
                                  ? pieces[k + 1].gap + pieces[k + 1].w : 0.f);
        if (k > begin && x + with_next > avail) {
            lines.push_back({begin, k});
            begin = k;
            x = pieces[k].w;
        } else {
            x += need;
        }
    }
    lines.push_back({begin, pieces.size()});

    // pass 2: draw, each line centred on its tallest piece
    ImVec4 arrow_col(0.40f, 0.68f, 0.98f, 1.f);
    ImVec4 guard_col(0.86f, 0.70f, 0.40f, 1.f);
    for (auto [b, e] : lines) {
        float line_h = 0.f;
        for (size_t k = b; k < e; ++k) line_h = std::max(line_h, pieces[k].h);
        for (size_t k = b; k < e; ++k) {
            auto const& pc = pieces[k];
            if (k > b) ImGui::SameLine(0.f, pc.gap);
            ImGui::BeginGroup();
            if (line_h > pc.h) ImGui::Dummy({0.f, (line_h - pc.h) * 0.5f});
            if (pc.kind == piece_kind::pattern) {
                draw_pattern_group(meta, *pc.pat, pc.label, mini_px, cfg, pair.var_names, pc.rhs);
            } else if (pc.kind == piece_kind::block) {
                ImGui::TextUnformatted(pc.text->c_str());
            } else if (pc.kind == piece_kind::guard) {
                ImGui::PushStyleColor(ImGuiCol_Text, guard_col);
                ImGui::TextUnformatted(pc.text->c_str());
                ImGui::PopStyleColor();
            } else if (pc.kind == piece_kind::arrow) {
                ImGui::PushStyleColor(ImGuiCol_Text, arrow_col);
                ImGui::TextUnformatted(phosphor::PH_ARROW_RIGHT);
                ImGui::PopStyleColor();
            } else {
                ImGui::TextDisabled("%s", phosphor::PH_ARROWS_LEFT_RIGHT);
            }
            ImGui::EndGroup();
        }
    }
}

// The leaf statement the last step worked on, followed down the statement
// stack through nested sequences. `trail` collects "in <sequence>
// (iteration k)" for each level - without the iteration for a frame that has
// none (-1). Null when there is no step yet, or the stack names no statement.
static std::pair<program_stmt const*, compiled_stmt const*>
leaf_at(script const& sc, std::vector<stmt_frame> const& frames, std::string& trail) {
    if (frames.empty()) return {nullptr, nullptr};
    if (sc.entry < 0 || sc.entry >= (int)sc.ast.sequences.size() ||
        sc.entry >= (int)sc.meta.sequences.size())
        return {nullptr, nullptr};
    auto const* ast_list  = &sc.ast.sequences[(size_t)sc.entry].stmts;
    auto const* meta_list = &sc.meta.sequences[(size_t)sc.entry].stmts;
    for (size_t k = 0; k < frames.size(); ++k) {
        int idx = frames[k].index;
        if (idx < 0 || idx >= (int)ast_list->size() || idx >= (int)meta_list->size())
            return {nullptr, nullptr};
        auto const& ps = (*ast_list)[(size_t)idx];
        auto const& cs = (*meta_list)[(size_t)idx];
        if (k + 1 == frames.size()) return {&ps, &cs};
        int sid = cs.seq_id;
        if (sid < 0 || sid >= (int)sc.meta.sequences.size() ||
            sid >= (int)sc.ast.sequences.size())
            return {nullptr, nullptr};
        if (!trail.empty()) trail += " > ";
        trail += sc.meta.sequences[(size_t)sid].name;
        if (frames[k + 1].iteration >= 0)
            trail += " (iteration " + std::to_string(frames[k + 1].iteration + 1) +
                     (frames[k + 1].attempt > 0
                          ? ", attempt " + std::to_string(frames[k + 1].attempt + 1) : "") + ")";
        ast_list  = &sc.ast.sequences[(size_t)sid].stmts;
        meta_list = &sc.meta.sequences[(size_t)sid].stmts;
    }
    return {nullptr, nullptr};
}

// The frames a dotted statement path ("2.0.1") names, without iterations.
static std::vector<stmt_frame> dotted_frames(std::string const& dotted) {
    std::vector<stmt_frame> frames;
    size_t i = 0;
    while (i < dotted.size()) {
        size_t e = dotted.find('.', i);
        if (e == std::string::npos) e = dotted.size();
        frames.push_back({std::atoi(dotted.c_str() + i), -1, -1});
        i = e + 1;
    }
    return frames;
}

void draw_rule_window(script const& sc, debug_run const& run, float mini_px,
                      project_config const& cfg) {
    // The statement picked in the Program window, else the run's.
    std::string trail;
    auto [leaf, cleaf] = leaf_at(sc, dotted_frames(sc.selected), trail);
    bool picked = leaf != nullptr;
    if (picked) {
        ImGui::TextColored(ImGui::GetStyleColorVec4(ImGuiCol_CheckMark),
                           "%s selected %s", phosphor::PH_CURSOR_CLICK, sc.selected.c_str());
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Picked in the Program window - the next step shows the "
                              "running statement again");
    } else {
        trail.clear();
        std::tie(leaf, cleaf) = leaf_at(sc, run.gen.stmt_stack(), trail);
    }
    if (!leaf) {
        ImGui::TextDisabled("(none yet)");
        return;
    }
    if (!trail.empty()) ImGui::TextDisabled("in %s", trail.c_str());
    auto const& stmt = *leaf;
    if (stmt.what != program_stmt::kind::apply || cleaf->seq_id >= 0) {   // an operation, a sequence
        ImGui::TextDisabled("%s", stmt_desc(stmt).c_str());
        return;
    }
    int rid = cleaf->rule_id;
    if (rid < 0 || rid >= (int)sc.meta.rules.size()) {
        ImGui::TextDisabled("?");
        return;
    }

    auto const& cr = sc.meta.rules[(size_t)rid];
    ImGui::TextUnformatted(cr.name.c_str());   // an inline rule's is its position
    rule_decl const* decl = stmt.inline_rule.get();
    for (auto const& rd : sc.ast.rules)
        if (!decl && rd.name == stmt.rule_name.text) decl = &rd;
    if (decl) {
        auto const& rd = *decl;
        std::string attrs;
        // on a graph rule, an explicit symmetry=none drops duplicate assignments
        bool graph_rule = !rd.pairs.empty() && rd.pairs[0].is_graph;
        if (rd.symmetry != "none" || (graph_rule && rd.symmetry_given)) attrs += " sym=" + rd.symmetry;
        if (!rd.rotation_angles.empty()) {
            attrs += " rot={";
            for (size_t i = 0; i < rd.rotation_angles.size(); ++i) {
                if (i) attrs += ",";
                attrs += std::to_string(rd.rotation_angles[i]);
            }
            attrs += "}";
        }
        if (rd.body == body_combinator::ordered) attrs += " ordered";
        if (!attrs.empty()) ImGui::TextDisabled("%s", attrs.c_str());
    }
    ImGui::Separator();
    if (cr.pairs.empty()) return;

    int n = (int)cr.pairs.size();
    for (int pi = 0; pi < n; ++pi) {
        ImGui::PushID(pi);
        // which sub-rule, and which rotation/flip of it, this is
        auto const& pr = cr.pairs[(size_t)pi];
        std::string tag;
        if (cr.body != body_combinator::none)
            tag += "sub-rule " + std::to_string(pr.sub_rule_idx + 1);
        std::string variant = variant_label(pr);
        if (!variant.empty()) tag += (tag.empty() ? "" : " · ") + variant;
        if (n > 1 || !tag.empty())
            ImGui::TextDisabled("%s %d / %d%s%s", phosphor::PH_STACK, pi + 1, n,
                                tag.empty() ? "" : "  ·  ", tag.c_str());
        // the rule guards' source text, from the declaring sub-rule
        std::vector<std::string> guards;
        std::string block;
        if (decl && pr.sub_rule_idx < (int)decl->pairs.size()) {
            auto const& dp = decl->pairs[(size_t)pr.sub_rule_idx];
            for (auto const& g : dp.guards)
                guards.push_back("when (" + expr_source(*g.expr) + ")");
            if (dp.is_graph) block = graph_block_source(dp.block);
        }
        draw_rule_variant(sc.meta, pr, guards, block, mini_px, cfg);
        if (pi + 1 < n) {
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();
        }
        ImGui::PopID();
    }
}

// ── program window ────────────────────────────────────────────────────────────

// A duration for the time column: "0.42 ms", "12.3 ms", "1.24 s".
static std::string fmt_ms(double ms) {
    char b[32];
    if (ms < 10.0)        std::snprintf(b, sizeof(b), "%.2f ms", ms);
    else if (ms < 1000.0) std::snprintf(b, sizeof(b), "%.1f ms", ms);
    else                  std::snprintf(b, sizeof(b), "%.2f s", ms / 1000.0);
    return b;
}

// One statement list - the entry's body, or a sequence's - as tree rows.
// Sequence applications are tree nodes unfolding into their bodies (the
// compiler rejects cycles, so the tree is finite). `cur` is the row the
// run is on in this list (-1: none); `all_past` dims a body whose applying
// statement already finished. `path` is the run's statement stack: the rows
// it names, level by level, are the ones being executed.
struct program_tree {
    script&                        sc;   // breakpoints are toggled here
    debug_run const&               run;  // per-statement costs
    std::vector<stmt_frame> const& path;
    bool                           follow;   // the step moved: open + reveal its path
    ImVec4                         accent;

    // `prefix`: the dotted path of the applying statements ("2.0."), so a row
    // reads as its full stmt_stack position - 2.0.1 = body item 1 of the
    // sequence at 2.0.
    void list(std::vector<program_stmt> const& ast_list,
              std::vector<compiled_stmt> const& meta_list,
              int depth, int cur, bool all_past, std::string const& prefix) {
        int n = (int)std::min(ast_list.size(), meta_list.size());
        for (int i = 0; i < n; ++i) {
            auto const& stmt = ast_list[(size_t)i];
            auto const& cs   = meta_list[(size_t)i];
            bool is_current = i == cur;
            bool is_past    = all_past || (cur >= 0 && i < cur);
            int  sid        = cs.what == compiled_stmt::kind::apply ? cs.seq_id : -1;
            bool is_seq     = sid >= 0 && sid < (int)sc.ast.sequences.size() &&
                              sid < (int)sc.meta.sequences.size() && depth < 64;
            // the run is inside this sequence: the stack reaches below this row
            bool inside = is_current && is_seq && (int)path.size() > depth + 1 &&
                          path[(size_t)depth].index == i;

            ImGui::TableNextRow();
            if (is_current)
                ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0,
                                       ImGui::GetColorU32(ImGuiCol_Header));
            ImGui::PushID(i);
            if (is_current)   ImGui::PushStyleColor(ImGuiCol_Text, accent);
            else if (is_past) ImGui::PushStyleColor(ImGuiCol_Text,
                                  ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));

            std::string num = prefix + std::to_string(i);

            // breakpoint gutter (VS Code): a red dot; a faint one on hover;
            // click toggles. Keyed by the dotted path, so a breakpoint in a
            // sequence body hits on every iteration.
            ImGui::TableNextColumn();
            {
                float h = ImGui::GetTextLineHeight();
                ImVec2 p0 = ImGui::GetCursorScreenPos();
                bool set = sc.breakpoints.count(num) != 0;
                if (ImGui::InvisibleButton("##bp", {h, h})) {
                    if (set) sc.breakpoints.erase(num); else sc.breakpoints.insert(num);
                    set = !set;
                }
                bool hover = ImGui::IsItemHovered();
                if (hover) ImGui::SetTooltip(set ? "Remove breakpoint" : "Add breakpoint");
                if (set || hover) {
                    ImU32 red = set ? IM_COL32(229, 20, 0, 255)    // #E51400
                                    : IM_COL32(229, 20, 0, 90);
                    ImGui::GetWindowDrawList()->AddCircleFilled(
                        {p0.x + h * 0.5f, p0.y + h * 0.5f}, h * 0.32f, red, 16);
                }
            }

            // dotted position: one stmt_stack frame index per level
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(num.c_str());

            ImGui::TableNextColumn();
            std::string label = std::string(stmt_icon(stmt, cs)) + "  " + stmt_desc(stmt);
            // Indent this cell only: a tree push would indent the whole row,
            // shifting the index column too. Children nest under PushID(i).
            ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_SpanAvailWidth |
                                       ImGuiTreeNodeFlags_NoTreePushOnOpen;
            if (is_seq) flags |= ImGuiTreeNodeFlags_DefaultOpen   // unfolded; the arrow folds,
                               | ImGuiTreeNodeFlags_OpenOnArrow;  // the label picks
            else        flags |= ImGuiTreeNodeFlags_Leaf;
            if (sc.selected == num) flags |= ImGuiTreeNodeFlags_Selected;
            float indent = depth * ImGui::GetStyle().IndentSpacing;
            if (indent > 0.f) ImGui::Indent(indent);
            if (is_seq && follow && inside) ImGui::SetNextItemOpen(true);
            bool open = ImGui::TreeNodeEx("##stmt", flags, "%s", label.c_str());
            // a click picks the row for the Rule window; again, back to the run
            if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen())
                sc.selected = sc.selected == num ? std::string{} : num;            if (inside) {   // which iteration of this sequence is running
                auto const& f = path[(size_t)depth + 1];
                int it = f.iteration + 1;
                ImGui::SameLine();
                if (f.iterations >= 0)
                    ImGui::TextDisabled("iteration %d / %d", it, f.iterations);
                else
                    ImGui::TextDisabled("iteration %d", it);
                if (f.attempt > 0) {   // resets have restarted this iteration
                    ImGui::SameLine();
                    ImGui::TextDisabled("attempt %d", f.attempt + 1);
                }
            }
            if (indent > 0.f) ImGui::Unindent(indent);

            // engine time so far, right-aligned; the application count on hover
            ImGui::TableNextColumn();
            if (auto it = run.costs.find(num); it != run.costs.end()) {
                std::string t = fmt_ms(it->second.ms);
                ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImGui::GetColumnWidth()
                                     - ImGui::CalcTextSize(t.c_str()).x);
                ImGui::TextUnformatted(t.c_str());
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("%s, %ld applications%s", t.c_str(), it->second.apps,
                                      depth > 0 || is_seq ? " (all iterations)" : "");
            }
            bool leaf_here = is_current && !inside;
            if (leaf_here && (ImGui::IsWindowAppearing() || (follow && !ImGui::IsItemVisible())))
                ImGui::SetScrollHereY(0.25f);

            if (is_current || is_past) ImGui::PopStyleColor();

            if (is_seq && open) {
                int child_cur = inside ? path[(size_t)depth + 1].index : -1;
                list(sc.ast.sequences[(size_t)sid].stmts, sc.meta.sequences[(size_t)sid].stmts,
                     depth + 1, child_cur, is_past, num + ".");
            }
            ImGui::PopID();
        }
    }
};

void draw_program_window(script& sc, debug_run const& run) {
    if (sc.entry < 0 || sc.entry >= (int)sc.ast.sequences.size() ||
        sc.entry >= (int)sc.meta.sequences.size() ||
        sc.ast.sequences[(size_t)sc.entry].stmts.empty()) {
        ImGui::TextDisabled("(empty entry)");
        return;
    }
    auto const& body      = sc.ast.sequences[(size_t)sc.entry].stmts;
    auto const& meta_body = sc.meta.sequences[(size_t)sc.entry].stmts;

    // Follow the run: when the step moves, open and reveal its path. Between
    // moves the user may fold anything, the running sequence included.
    std::vector<stmt_frame> path = run.started ? run.gen.stmt_stack()
                                               : std::vector<stmt_frame>{};
    static std::vector<stmt_frame> last_path;
    bool follow = path.size() != last_path.size();
    for (size_t k = 0; !follow && k < path.size(); ++k)
        follow = path[k].index != last_path[k].index ||
                 path[k].iteration != last_path[k].iteration ||
                 path[k].attempt != last_path[k].attempt;
    last_path = path;
    if (follow) sc.selected.clear();   // the run moved: the Rule window follows it again

    // Depth 0 keeps the run's own marker: a finished top-level statement
    // moves it to the next one; a step inside a sequence leaves it on the
    // statement that applied the sequence (debug_run::current_stmt).
    int current = run.current_stmt();
    if (!path.empty() && path[0].index != current) path.clear();   // a stale stack

    ImGui::BeginChild("##program_list", {0.f, 0.f}, ImGuiChildFlags_Borders);
    // A real table keeps the tree column aligned however wide the dotted
    // numbers get.
    if (ImGui::BeginTable("##program_table", 4, ImGuiTableFlags_SizingFixedFit)) {
        ImGui::TableSetupColumn("bp",   ImGuiTableColumnFlags_WidthFixed);
        ImGui::TableSetupColumn("#",    ImGuiTableColumnFlags_WidthFixed);
        ImGui::TableSetupColumn("stmt", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("time", ImGuiTableColumnFlags_WidthFixed,
                                ImGui::CalcTextSize("000.00 ms").x);
        program_tree tree{sc, run, path, follow, ImGui::GetStyleColorVec4(ImGuiCol_CheckMark)};
        tree.list(body, meta_body, 0, current, false, "");
        ImGui::EndTable();
    }
    ImGui::EndChild();
}

// ── params window ─────────────────────────────────────────────────────────────

bool draw_params_window(script& sc) {
    auto const& params = sc.ast.params;
    if (params.empty()) {
        ImGui::TextDisabled("(no params)");
        return false;
    }
    bool changed = false;
    if (ImGui::BeginTable("##params", 3, ImGuiTableFlags_SizingFixedFit |
                                         ImGuiTableFlags_RowBg)) {
        ImGui::TableSetupColumn("set",   ImGuiTableColumnFlags_WidthFixed);
        ImGui::TableSetupColumn("name",  ImGuiTableColumnFlags_WidthFixed);
        ImGui::TableSetupColumn("value", ImGuiTableColumnFlags_WidthStretch);
        for (size_t i = 0; i < params.size(); ++i) {
            auto const& p = params[i];
            std::string const& name = p.name.text;
            std::string def = p.value ? expr_brief(*p.value) : "?";
            ImGui::TableNextRow();
            ImGui::PushID((int)i);

            // derived params are computed, never supplied: shown, not edited
            if (p.is_derived) {
                ImGui::TableNextColumn();
                ImGui::TableNextColumn();
                ImGui::TextDisabled("%s", name.c_str());
                ImGui::TableNextColumn();
                ImGui::TextDisabled("= %s", def.c_str());
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Derived - computed at startup");
                ImGui::PopID();
                continue;
            }

            auto it  = sc.param_overrides.find(name);
            bool set = it != sc.param_overrides.end();
            ImGui::TableNextColumn();
            if (ImGui::Checkbox("##set", &set)) {
                if (set) {   // start from a literal default, else 0
                    int v = p.value && p.value->kind == expr_kind::int_lit
                          ? (int)p.value->int_val : 0;
                    sc.param_overrides[name] = v;
                } else {
                    sc.param_overrides.erase(name);
                }
                changed = true;
            }
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip(set ? "Use the declared default" : "Override the default");
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(name.c_str());
            ImGui::TableNextColumn();
            if (set) {
                int& v = sc.param_overrides[name];
                ImGui::SetNextItemWidth(-FLT_MIN);
                // a typed value applies on Enter or when the field loses focus;
                // the +/- buttons apply at once
                ImGui::InputInt("##v", &v);
                if (ImGui::IsItemDeactivatedAfterEdit() ||
                    (ImGui::IsItemEdited() && !ImGui::GetIO().WantTextInput))
                    changed = true;
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
                    ImGui::SetTooltip("Default: %s", def.c_str());
            } else {
                ImGui::TextDisabled("default %s", def.c_str());
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    ImGui::Spacing();
    ImGui::TextDisabled("Overrides re-run at once; they persist across Reset.");
    return changed;
}

// ── profiler window ───────────────────────────────────────────────────────────
//
// An icicle chart of debug_run::costs: row 0 is the entry's body, each
// statement a bar as wide as its engine time; a sequence application's body
// sits in the row below, inside its bar (a statement's cost includes the
// statements it applied, so children never outgrow the parent). Costs are
// summed over iterations, so bars run in body order, not timeline order.

namespace {

struct profile_seg {
    float       x0, x1;
    int         depth;
    std::string path;
    std::string label;
    double      ms;
    long        apps;
    bool        nested;   // a sequence body or a sequence: summed over iterations
};

struct profile_layout {
    script const&                    sc;
    debug_run const&                 run;
    float                            px_per_ms;
    std::vector<profile_seg>&        out;
    int                              color_counter{0};
    std::vector<int>                 color_index;   // parallel to out
    int                              max_depth{0};

    // Every statement takes a color index in tree order, costed or not, so
    // the colors stay put while the run fills the bars in.
    void list(std::vector<program_stmt> const& ast_list,
              std::vector<compiled_stmt> const& meta_list,
              int depth, float x, std::string const& prefix) {
        int n = (int)std::min(ast_list.size(), meta_list.size());
        for (int i = 0; i < n; ++i) {
            auto const& stmt = ast_list[(size_t)i];
            auto const& cs   = meta_list[(size_t)i];
            int  color = color_counter++;
            int  sid    = cs.what == compiled_stmt::kind::apply ? cs.seq_id : -1;
            bool is_seq = sid >= 0 && sid < (int)sc.ast.sequences.size() &&
                          sid < (int)sc.meta.sequences.size() && depth < 64;
            std::string num = prefix + std::to_string(i);
            auto it = run.costs.find(num);
            double ms = it == run.costs.end() ? 0.0 : it->second.ms;
            float  w  = (float)(ms * px_per_ms);
            if (it != run.costs.end()) {
                out.push_back({x, x + w, depth, num,
                               std::string(stmt_icon(stmt, cs)) + "  " + stmt_desc(stmt),
                               ms, it->second.apps, depth > 0 || is_seq});
                color_index.push_back(color);
                max_depth = std::max(max_depth, depth);
            }
            if (is_seq)   // recurse even when unrun: it keeps the color numbering
                list(sc.ast.sequences[(size_t)sid].stmts, sc.meta.sequences[(size_t)sid].stmts,
                     depth + 1, x, num + ".");
            x += w;
        }
    }
};

// Golden-ratio hue steps: neighbours always land far apart on the wheel.
ImU32 profile_color(int index, bool dark) {
    constexpr float k_golden = 0.618033988749895f;
    float h = std::fmod(0.12f + (float)index * k_golden, 1.f);
    float r, g, b;
    ImGui::ColorConvertHSVtoRGB(h, dark ? 0.55f : 0.45f, dark ? 0.72f : 0.93f, r, g, b);
    return ImGui::ColorConvertFloat4ToU32({r, g, b, 1.f});
}

}  // namespace

void draw_profiler_window(script& sc, debug_run const& run) {
    if (sc.entry < 0 || sc.entry >= (int)sc.ast.sequences.size() ||
        sc.entry >= (int)sc.meta.sequences.size()) {
        ImGui::TextDisabled("(empty entry)");
        return;
    }
    auto const& body      = sc.ast.sequences[(size_t)sc.entry].stmts;
    auto const& meta_body = sc.meta.sequences[(size_t)sc.entry].stmts;

    // the bars span the top-level statements' time
    double total = 0;
    for (size_t i = 0; i < body.size(); ++i)
        if (auto it = run.costs.find(std::to_string(i)); it != run.costs.end())
            total += it->second.ms;

    ImGui::Text("%s engine time, %ld applications", fmt_ms(run.run_ms).c_str(), run.total_apps);
    if (total <= 0.0) {
        ImGui::TextDisabled("Nothing has run yet - step or Continue to profile.");
        return;
    }

    float  row_h = ImGui::GetTextLineHeight() + dp(6.f);
    ImVec2 p0    = ImGui::GetCursorScreenPos();
    float  width = std::max(ImGui::GetContentRegionAvail().x, dp(50.f));

    std::vector<profile_seg> segs;
    profile_layout layout{sc, run, (float)(width / total), segs};
    layout.list(body, meta_body, 0, p0.x, "");

    float height = row_h * (float)(layout.max_depth + 1);
    ImGui::InvisibleButton("##profile", {width, height});
    bool   hovered = ImGui::IsItemHovered();
    bool   clicked = ImGui::IsItemClicked();
    ImVec2 mouse   = ImGui::GetIO().MousePos;

    ImDrawList* dl   = ImGui::GetWindowDrawList();
    bool        dark = is_dark_theme();
    int         hit  = -1;
    for (size_t k = 0; k < segs.size(); ++k) {
        auto const& s = segs[k];
        ImVec2 a{s.x0, p0.y + row_h * (float)s.depth};
        ImVec2 b{std::max(s.x1, s.x0 + 1.f), a.y + row_h - 1.f};   // 1px gap between rows
        ImU32  col = profile_color(layout.color_index[k], dark);
        dl->AddRectFilled(a, b, col, dp(2.f));
        if (s.x1 - s.x0 >= 3.f)   // a hairline between neighbours
            dl->AddLine({b.x - 0.5f, a.y}, {b.x - 0.5f, b.y},
                        ImGui::GetColorU32(ImGuiCol_WindowBg));
        if (sc.selected == s.path)
            dl->AddRect(a, b, ImGui::GetColorU32(ImGuiCol_Text), dp(2.f), 0, dp(2.f));
        float tw = s.x1 - s.x0 - dp(8.f);
        if (tw > dp(16.f)) {
            dl->PushClipRect(a, {b.x - dp(4.f), b.y}, true);
            dl->AddText({a.x + dp(4.f), a.y + dp(3.f)}, contrast_text_color(col), s.label.c_str());
            dl->PopClipRect();
        }
        if (hovered && mouse.x >= a.x && mouse.x < b.x && mouse.y >= a.y && mouse.y < b.y)
            hit = (int)k;
    }

    if (hit >= 0) {
        auto const& s = segs[(size_t)hit];
        dl->AddRect({s.x0, p0.y + row_h * (float)s.depth},
                    {std::max(s.x1, s.x0 + 1.f), p0.y + row_h * (float)(s.depth + 1) - 1.f},
                    ImGui::GetColorU32(ImGuiCol_Text, 0.6f), 2.f);
        ImGui::BeginTooltip();
        ImGui::Text("%s  %s", s.path.c_str(), s.label.c_str());
        ImGui::Separator();
        ImGui::Text("%s  (%.1f%%)", fmt_ms(s.ms).c_str(), 100.0 * s.ms / total);
        ImGui::Text("%ld applications%s", s.apps, s.nested ? " (all iterations)" : "");
        ImGui::TextDisabled("Click to show it in the Rule window");
        ImGui::EndTooltip();
        if (clicked) sc.selected = sc.selected == s.path ? std::string{} : s.path;
    }
}

// ── shapes ────────────────────────────────────────────────────────────────────

void draw_shape(ImDrawList* dl, ImVec2 c, float r, tag_shape shape, ImU32 col) {
    float const t = std::max(1.f, r * 0.3f);   // stroke for outline shapes
    switch (shape) {
        case tag_shape::none: break;
        case tag_shape::circle:  dl->AddCircleFilled(c, r, col, 20); break;
        case tag_shape::ring:    dl->AddCircle(c, r - t * 0.5f, col, 20, t); break;
        case tag_shape::square:
            dl->AddRectFilled({ c.x - r * 0.85f, c.y - r * 0.85f },
                              { c.x + r * 0.85f, c.y + r * 0.85f }, col);
            break;
        case tag_shape::diamond: dl->AddNgonFilled(c, r * 1.1f, col, 4); break;
        case tag_shape::hexagon: dl->AddNgonFilled(c, r, col, 6); break;
        case tag_shape::triangle:
            dl->AddTriangleFilled({ c.x, c.y - r },
                                  { c.x + r * 0.95f, c.y + r * 0.75f },
                                  { c.x - r * 0.95f, c.y + r * 0.75f }, col);
            break;
        case tag_shape::cross: {
            float d = r * 0.75f;
            dl->AddLine({ c.x - d, c.y - d }, { c.x + d, c.y + d }, col, t);
            dl->AddLine({ c.x - d, c.y + d }, { c.x + d, c.y - d }, col, t);
            break;
        }
        case tag_shape::star: {
            // Triangle fan from the center: fine for a concave outline.
            constexpr float k_pi = 3.14159265f;
            ImVec2 pts[10];
            for (int i = 0; i < 10; ++i) {
                float a  = -k_pi / 2 + i * k_pi / 5;
                float rr = (i % 2 == 0) ? r * 1.1f : r * 0.45f;
                pts[i] = { c.x + std::cos(a) * rr, c.y + std::sin(a) * rr };
            }
            for (int i = 0; i < 10; ++i)
                dl->AddTriangleFilled(c, pts[i], pts[(i + 1) % 10], col);
            break;
        }
    }
}

// The shape of a value with none chosen: the next in a cycle by its position,
// in the web tool's order, so a tag's values tell apart without setup.
static tag_shape default_shape(int slot) {
    static constexpr tag_shape k_cycle[] = {
        tag_shape::circle, tag_shape::square, tag_shape::diamond,
        tag_shape::triangle, tag_shape::ring, tag_shape::cross,
    };
    constexpr int n = (int)(sizeof(k_cycle) / sizeof(k_cycle[0]));
    return k_cycle[((slot % n) + n) % n];
}

// A small button showing the current shape (none: the default one, `def`);
// click opens a grid of all shapes.
static bool shape_picker(tag_shape& shape, tag_shape def, ImU32 col) {
    bool changed = false;
    float const box = ImGui::GetFrameHeight();
    if (ImGui::Button("##shape", { box * 1.4f, box })) ImGui::OpenPopup("##shape_pop");
    ImVec2 lo = ImGui::GetItemRectMin(), hi = ImGui::GetItemRectMax();
    ImVec2 mid = { (lo.x + hi.x) * 0.5f, (lo.y + hi.y) * 0.5f };
    ImDrawList* dl = ImGui::GetWindowDrawList();
    draw_shape(dl, mid, box * 0.32f, shape == tag_shape::none ? def : shape, col);
    if (ImGui::IsItemHovered()) {
        if (shape == tag_shape::none) ImGui::SetTooltip("Shape: %s (default)", shape_name(def));
        else                          ImGui::SetTooltip("Shape: %s", shape_name(shape));
    }

    if (ImGui::BeginPopup("##shape_pop")) {
        for (int i = 0; i < k_tag_shape_count; ++i) {
            ImGui::PushID(i);
            if (i % 5 != 0) ImGui::SameLine();
            bool sel = (int)shape == i;
            if (ImGui::Selectable("##s", sel, 0, { dp(26.f), dp(26.f) })) {
                shape   = (tag_shape)i;
                changed = true;
                ImGui::CloseCurrentPopup();
            }
            ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
            ImVec2 m = { (a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f };
            if (i == 0)
                ImGui::GetWindowDrawList()->AddLine({ m.x - dp(5.f), m.y }, { m.x + dp(5.f), m.y },
                    ImGui::GetColorU32(ImGuiCol_TextDisabled), dp(1.5f));
            else
                draw_shape(ImGui::GetWindowDrawList(), m, dp(8.f), (tag_shape)i, col);
            if (ImGui::IsItemHovered()) {
                if (i == 0) ImGui::SetTooltip("default (%s)", shape_name(def));
                else        ImGui::SetTooltip("%s", shape_name((tag_shape)i));
            }
            ImGui::PopID();
        }
        ImGui::EndPopup();
    }
    return changed;
}

// Set/clear an entry in the sparse shape map (none == absent).
static void set_shape(std::unordered_map<int, tag_shape>& m, int slot, tag_shape sh) {
    if (sh == tag_shape::none) m.erase(slot); else m[slot] = sh;
}

// ── tags window ───────────────────────────────────────────────────────────────

void draw_tags_window(script const& sc, project_config& cfg) {
    compiled const& meta = sc.meta;
    if (meta.tag_names.empty()) {
        ImGui::TextDisabled("(no tags)");
        return;
    }

    for (int ti = 0; ti < (int)meta.tag_names.size(); ++ti) {
        auto& names = cfg.tag_colors[meta.tag_names[(size_t)ti]];        // saved, by name
        auto& vmap  = cfg.tag_color_slots[meta.tag_names[(size_t)ti]];   // drawn, by slot
        auto& smap = cfg.tag_shapes[meta.tag_names[(size_t)ti]];
        auto  df   = cfg.tag_default_colors.find(meta.tag_names[(size_t)ti]);   // @color
        auto const* defaults = df == cfg.tag_default_colors.end() ? nullptr : &df->second;
        // Shape row helper: preview uses the value's current color.
        auto shape_cell = [&](int slot, ImU32 col) {
            tag_shape sh = smap.count(slot) ? smap.at(slot) : tag_shape::none;
            if (shape_picker(sh, default_shape(slot), col)) set_shape(smap, slot, sh);
            ImGui::SameLine();
        };

        ImGui::PushID(ti);
        bool open = ImGui::TreeNodeEx(meta.tag_names[(size_t)ti].c_str(),
                                      ImGuiTreeNodeFlags_DefaultOpen);
        if (open) {
            auto const& vals = meta.tag_values[(size_t)ti];
            for (int vi = 0; vi < (int)vals.size(); ++vi) {
                ImGui::PushID(vi);

                ImU32 cur = vmap.count(vi) ? vmap.at(vi) : tag_color(ti, vi, nullptr, defaults);
                float col[3];
                col3_from_u32(cur, col);
                if (ImGui::ColorEdit3("##vc", col,
                        ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoLabel))
                    names[vals[(size_t)vi]] = vmap[vi] = u32_from_col3(col);
                ImGui::SameLine();
                shape_cell(vi, cur);

                ImGui::TextUnformatted(vals[(size_t)vi].c_str());
                // its display name (@name)
                if (auto const& dn = sc.value_names[(size_t)ti][(size_t)vi]; !dn.empty()) {
                    ImGui::SameLine();
                    ImGui::TextDisabled("%s", dn.c_str());
                }

                ImGui::PopID();
            }
            // Named masks follow the values, in the palette slots after them
            // (mask_to_slot) - `D = F | W` gets its own editable swatch.
            if (ti < (int)meta.named_masks.size()) {
                auto const& us = meta.named_masks[(size_t)ti];
                for (int ui = 0; ui < (int)us.size(); ++ui) {
                    int slot = (int)vals.size() + ui;
                    ImGui::PushID(slot);

                    ImU32 cur = vmap.count(slot) ? vmap.at(slot) : tag_color(ti, slot, nullptr, defaults);
                    float col[3];
                    col3_from_u32(cur, col);
                    if (ImGui::ColorEdit3("##vc", col,
                            ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoLabel))
                        names[us[(size_t)ui].name] = vmap[slot] = u32_from_col3(col);
                    ImGui::SameLine();
                    shape_cell(slot, cur);

                    std::string members;
                    for (int vi = 0; vi < (int)vals.size() && vi < 30; ++vi)
                        if (us[(size_t)ui].mask & (int64_t(1) << (vi + 1))) {
                            if (!members.empty()) members += " | ";
                            members += vals[(size_t)vi];
                        }
                    ImGui::TextUnformatted(us[(size_t)ui].name.c_str());
                    ImGui::SameLine();
                    ImGui::TextDisabled("= %s", members.c_str());

                    ImGui::PopID();
                }
            }
            ImGui::TreePop();
        }
        ImGui::PopID();
    }
}

// ── layers window ─────────────────────────────────────────────────────────────

static void set_sampler_nearest(ImDrawList const*, ImDrawCmd const*);   // composite grid
static void draw_mode_combo(layer_mode& mode, bool numeric);              // layer controls
static void draw_tileset_combo(std::string& name, std::string const& base,
                               std::vector<tileset_config> const& tilesets);
static void draw_corner_size_combo(corner_size& size);
static void draw_ramp_combo(std::string& name, std::string const& base, project_config const& cfg);
static void set_sampler_linear(ImDrawList const*, ImDrawCmd const*);

layer_thumbs::~layer_thumbs() {
    for (auto* t : tex) if (t) SDL_DestroyTexture(t);
}

void layer_thumbs::reset(project_config& cfg) {
    if (solo >= 0)
        for (size_t k = 0; k < cfg.layers.size() && k < saved_visible.size(); ++k)
            cfg.layers[k].visible = saved_visible[k] != 0;
    for (auto* t : tex) if (t) SDL_DestroyTexture(t);
    tex.clear(); tw.clear(); th.clear();
    version = ~0ull;
    solo = -1;
    saved_visible.clear();
}

// Repaint every layer's texture from the snapshot: tag layers in the shared
// tag palette (named masks included, mask_to_slot), number layers on their
// gradient over the layer's own value range, empty cells in a neutral tone.
static void rebuild_thumbs(script const& sc, debug_run const& run,
                           project_config const& cfg, SDL_Renderer* renderer,
                           layer_thumbs& th) {
    level const& lv = run.snap;
    int w = lv.width(), h = lv.height(), n = lv.layer_count();
    for (int i = n; i < (int)th.tex.size(); ++i)
        if (th.tex[(size_t)i]) SDL_DestroyTexture(th.tex[(size_t)i]);
    th.tex.resize((size_t)n, nullptr);
    th.tw.resize((size_t)n, 0);
    th.th.resize((size_t)n, 0);
    if (w <= 0 || h <= 0) return;

    // Empty cells are the viewport's own background, so a thumbnail reads as a
    // small copy of that layer in the viewport.
    ImU32 empty = cfg.grid_bg_color | IM_COL32(0, 0, 0, 255);
    std::vector<ImU32> px((size_t)w * h);
    for (int li = 0; li < n; ++li) {
        grid g = lv.layer(li);
        palette pal = layer_palette(sc.meta, cfg, sc.meta.layer_id(lv.layer_name(li)));
        // How the viewport colours this layer: a number grid on its gradient
        // (layer_ramp; in Tile mode too, its tiles being numbers), over the
        // run's range so far, else its numbers are ids, colored from the
        // palette like tag values.
        layer_config lc{ lv.layer_name(li) };
        for (auto const& c : cfg.layers)
            if (c.name == lc.name) { lc = c; break; }
        ramp_config const* rp = g.is_number() ? cfg.layer_ramp(lc) : nullptr;
        value_range const* rr = run.range(lc.name);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                ImU32& c = px[(size_t)y * w + x];
                if (g.is_empty(x, y)) { c = empty; continue; }
                int v = g.at(x, y);
                if (rp)
                    c = (ImU32)rp->at(rr ? rr->t(v) : 0.f);
                else if (g.is_number())
                    c = tag_color(pal.tag_id, v, pal.colors, pal.defaults) | IM_COL32(0, 0, 0, 255);
                else
                    c = tag_color(pal.tag_id, mask_to_slot(sc.meta, pal.tag_id, v), pal.colors, pal.defaults) |
                        IM_COL32(0, 0, 0, 255);
            }
        SDL_Texture*& t = th.tex[(size_t)li];
        if (t && (th.tw[(size_t)li] != w || th.th[(size_t)li] != h)) { SDL_DestroyTexture(t); t = nullptr; }
        if (!t) {
            // ImU32 (IM_COL32) is R,G,B,A in memory - SDL's RGBA32
            t = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32,
                                  SDL_TEXTUREACCESS_STREAMING, w, h);
            if (!t) continue;
            SDL_SetTextureScaleMode(t, SDL_SCALEMODE_NEAREST);
            th.tw[(size_t)li] = w;
            th.th[(size_t)li] = h;
        }
        SDL_UpdateTexture(t, nullptr, px.data(), w * (int)sizeof(ImU32));
    }
}

// Solo `li` in the viewport (click again to restore the previous visibility).
static void toggle_solo(project_config& cfg, layer_thumbs& th, std::string const& name, int li) {
    if (th.solo == li) {
        for (size_t k = 0; k < cfg.layers.size() && k < th.saved_visible.size(); ++k)
            cfg.layers[k].visible = th.saved_visible[k] != 0;
        th.solo = -1;
        return;
    }
    if (th.solo < 0) {
        th.saved_visible.clear();
        for (auto const& lc : cfg.layers) th.saved_visible.push_back(lc.visible ? 1 : 0);
    }
    for (auto& lc : cfg.layers) lc.visible = lc.name == name;
    th.solo = li;
}

void draw_layers_window(script const& sc, debug_run const& run, project_config& cfg,
                        SDL_Renderer* renderer, layer_thumbs& th) {
    level const& lv = run.snap;
    if (lv.layer_count() == 0 || lv.width() <= 0 || lv.height() <= 0) {
        ImGui::TextDisabled(lv.layer_count() == 0 ? "(no layers)" : "(empty - nothing resized yet)");
        return;
    }
    // The thumbnails bake in theme colors (the tag palette) and the viewport's background,
    // so a theme change rebuilds them as a new run state does.
    uint64_t sig = 1469598103934665603ull;   // the layers' modes and ramps, as set in this pane
    for (auto const& lc : cfg.layers) {
        sig = (sig ^ (uint64_t)lc.mode) * 1099511628211ull;
        for (unsigned char ch : lc.ramp_name()) sig = (sig ^ ch) * 1099511628211ull;
        sig = (sig ^ 0xFFu) * 1099511628211ull;
    }
    if (th.version != run.version || th.dark != is_dark_theme() || th.bg != cfg.grid_bg_color ||
            th.sig != sig) {
        rebuild_thumbs(sc, run, cfg, renderer, th);
        th.version = run.version;
        th.dark    = is_dark_theme();
        th.bg      = cfg.grid_bg_color;
        th.sig     = sig;
    }

    int w = lv.width(), h = lv.height();
    ImVec4 accent = ImGui::GetStyleColorVec4(ImGuiCol_CheckMark);

    for (int li = 0; li < lv.layer_count() && li < (int)th.tex.size(); ++li) {
        std::string name = lv.layer_name(li);
        ImGui::PushID(li);
        // Each layer is its own rounded card: header (name; then visibility toggle +
        // view options), then the thumbnail.
        ImGui::BeginChild("##layer", { 0.f, 0.f },
                          ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysUseWindowPadding);
        // A few pixels per cell: as large as the card allows, 1..6 px.
        ImDrawList* dl = ImGui::GetWindowDrawList();   // the card's own draw list
        float avail = ImGui::GetContentRegionAvail().x;
        float scale = std::clamp(std::floor(avail / (float)w), 1.f, 6.f);
        layer_config* lc = nullptr;
        for (auto& c : cfg.layers) if (c.name == name) lc = &c;
        // Header: the name on its own line, then a row with the visibility
        // toggle followed by the view options.
        if (th.solo == li) ImGui::TextColored(accent, "%s  (solo)", name.c_str());
        else               ImGui::TextUnformatted(name.c_str());
        if (lc) {
            // Icon toggle: eye when shown, dimmed eye-slash when hidden. Latch the
            // state: the click flips lc->visible, and the push/pop must stay paired.
            const bool shown = lc->visible;
            if (!shown)
                ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
            const bool toggled = ImGui::Button(shown ? phosphor::PH_EYE : phosphor::PH_EYE_SLASH,
                                               { dp(28.f), 0.f });
            if (!shown) ImGui::PopStyleColor();
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip(shown ? "Hide this layer in the viewport"
                                        : "Show this layer in the viewport");
            if (toggled) lc->visible = !shown;

            int lid = sc.meta.layer_id(name);
            bool numeric = lid < 0 || sc.meta.layers[(size_t)lid].tag_id < 0;
            ImGui::SameLine();
            draw_mode_combo(lc->mode, numeric);
            if (lc->mode == layer_mode::tile) {
                ImGui::SameLine();
                draw_tileset_combo(lc->tileset, lc->base_tileset, cfg.tilesets);
            }
            if (lc->mode == layer_mode::corner) {
                ImGui::SameLine();
                draw_corner_size_combo(lc->corner);
            }
            // the gradient of a grid of number, in each mode that colours by value
            if (numeric && lc->mode != layer_mode::tile && lc->mode != layer_mode::border) {
                ImGui::SameLine();
                draw_ramp_combo(lc->ramp, lc->base_ramp, cfg);
            }
        }

        ImVec2 p0 = ImGui::GetCursorScreenPos();
        ImVec2 size = {scale * (float)w, scale * (float)h};
        dl->AddCallback(set_sampler_nearest, nullptr);
        ImGui::Image((ImTextureID)(intptr_t)th.tex[(size_t)li], size);
        dl->AddCallback(set_sampler_linear, nullptr);
        if (ImGui::IsItemClicked()) toggle_solo(cfg, th, name, li);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip(th.solo == li ? "Click to show all layers again"
                                            : "Click to solo this layer in the viewport");

        // the last step's written cells (observe channel)
        ImU32 hl = ImGui::GetColorU32(accent);
        for (auto const& c : run.hls) {
            if (c.layer != li || c.what != cell_highlight::kind::write) continue;
            ImVec2 a = {p0.x + c.x * scale, p0.y + c.y * scale};
            dl->AddRect(a, {a.x + scale, a.y + scale}, hl, 0.f, 0, scale >= 3.f ? 1.f : 0.5f);
        }
        ImGui::EndChild();
        ImGui::PopID();
    }

    // Graph layers: a card each, with the overlay toggle and the graph's size
    // in the current snapshot.
    for (auto const& gm : sc.meta.graphs) {
        ImGui::PushID(("graph:" + gm.name).c_str());
        ImGui::BeginChild("##graph", { 0.f, 0.f },
                          ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysUseWindowPadding);
        ImGui::TextUnformatted(gm.name.c_str());
        ImGui::SameLine();
        ImGui::TextDisabled("graph of %s", gm.source >= 0
            ? sc.meta.layers[(size_t)gm.source].name.c_str() : "?");
        bool shown = cfg.graph_shown(gm.name);
        if (!shown)
            ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
        bool toggled = ImGui::Button(shown ? phosphor::PH_EYE : phosphor::PH_EYE_SLASH, { dp(28.f), 0.f });
        if (!shown) ImGui::PopStyleColor();
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip(shown ? "Hide this graph's overlay in the viewport"
                                    : "Overlay this graph's nodes and edges in the viewport");
        if (toggled) {
            auto& v = cfg.shown_graphs;
            if (shown) v.erase(std::remove(v.begin(), v.end(), gm.name), v.end());
            else       v.push_back(gm.name);
        }
        graph g = lv.graph(gm.name);
        int edges = 0;
        for (int n = 0; n < g.node_count(); ++n) edges += (int)g.neighbors(n).size();
        ImGui::SameLine();
        ImGui::TextDisabled("%d nodes, %d edges", g.node_count(), edges / 2);
        ImGui::EndChild();
        ImGui::PopID();
    }
}

// ── graph overlay ─────────────────────────────────────────────────────────────

// One graph over the composite: each node's region tinted and outlined in its
// own color, a badge at the region's centre (with the node id when it fits),
// and a straight line between the badges of adjacent nodes.
static void draw_graph_overlay(ImDrawList* dl, graph const& g, ImVec2 origin, float cell_px,
                               int cols, int rows) {
    int n = g.node_count();
    if (n == 0) return;
    auto color = [](int id, int alpha) {
        ImU32 c = tag_color(-1, id * 7 + 3, nullptr);   // the number-layer hash colors
        return (c & 0x00FFFFFF) | ((ImU32)alpha << 24);
    };
    auto cell_centre = [&](float x, float y) {
        return ImVec2{ origin.x + (x + 0.5f) * cell_px, origin.y + (y + 0.5f) * cell_px };
    };

    // Per node: its centroid, in cells.
    std::vector<ImVec2> mean((size_t)n, {0.f, 0.f});
    for (int y = 0; y < rows; ++y)
        for (int x = 0; x < cols; ++x) {
            int id = g.node_at(x, y);
            if (id < 0) continue;
            mean[(size_t)id].x += (float)x;
            mean[(size_t)id].y += (float)y;
        }
    // The badge sits on the centroid unless that falls outside the region (an
    // L or a ring); then on the region's cell nearest to it.
    std::vector<ImVec2> centre((size_t)n);
    for (int id = 0; id < n; ++id) {
        float k  = 1.f / (float)std::max(1, g.node_size(id));
        float mx = mean[(size_t)id].x * k, my = mean[(size_t)id].y * k;
        if (g.node_at((int)std::lround(mx), (int)std::lround(my)) != id) {
            float best = FLT_MAX;
            for (int y = 0; y < rows; ++y)
                for (int x = 0; x < cols; ++x) {
                    if (g.node_at(x, y) != id) continue;
                    float d = (x - mx) * (x - mx) + (y - my) * (y - my);
                    if (d < best) { best = d; mean[(size_t)id] = {(float)x, (float)y}; }
                }
            mx = mean[(size_t)id].x;
            my = mean[(size_t)id].y;
        }
        centre[(size_t)id] = cell_centre(mx, my);
    }

    // Regions: a light tint, and an outline inset within each region's own
    // cells so neighbouring regions' outlines sit side by side, not on top of
    // each other. Concave corners get the small square the two strips miss.
    float t = std::clamp(cell_px * 0.12f, 1.f, 4.f);
    for (int y = 0; y < rows; ++y)
        for (int x = 0; x < cols; ++x) {
            int id = g.node_at(x, y);
            if (id < 0) continue;
            float x0 = origin.x + x * cell_px, y0 = origin.y + y * cell_px;
            float x1 = x0 + cell_px, y1 = y0 + cell_px;
            dl->AddRectFilled({x0, y0}, {x1, y1}, color(id, 45));
            ImU32 col = color(id, 230);
            bool l = g.node_at(x - 1, y) == id, r = g.node_at(x + 1, y) == id;
            bool u = g.node_at(x, y - 1) == id, d = g.node_at(x, y + 1) == id;
            if (!l) dl->AddRectFilled({x0, y0}, {x0 + t, y1}, col);
            if (!r) dl->AddRectFilled({x1 - t, y0}, {x1, y1}, col);
            if (!u) dl->AddRectFilled({x0, y0}, {x1, y0 + t}, col);
            if (!d) dl->AddRectFilled({x0, y1 - t}, {x1, y1}, col);
            if (l && u && g.node_at(x - 1, y - 1) != id) dl->AddRectFilled({x0, y0}, {x0 + t, y0 + t}, col);
            if (r && u && g.node_at(x + 1, y - 1) != id) dl->AddRectFilled({x1 - t, y0}, {x1, y0 + t}, col);
            if (l && d && g.node_at(x - 1, y + 1) != id) dl->AddRectFilled({x0, y1 - t}, {x0 + t, y1}, col);
            if (r && d && g.node_at(x + 1, y + 1) != id) dl->AddRectFilled({x1 - t, y1 - t}, {x1, y1}, col);
        }

    // Edges: light on a dark casing so they read over any tile.
    float line = std::clamp(cell_px * 0.12f, 1.5f, 4.f);
    for (int a = 0; a < n; ++a)
        for (int b : g.neighbors(a))
            if (a < b) dl->AddLine(centre[(size_t)a], centre[(size_t)b], IM_COL32(0, 0, 0, 150), line + 2.f);
    for (int a = 0; a < n; ++a)
        for (int b : g.neighbors(a))
            if (a < b) dl->AddLine(centre[(size_t)a], centre[(size_t)b], IM_COL32(255, 255, 255, 230), line);

    // Badges on top: a soft shadow, the node's color, a light ring, and the
    // id when it fits inside.
    float r = std::clamp(cell_px * 0.35f, 4.f, 14.f);
    for (int id = 0; id < n; ++id) {
        ImVec2 c  = centre[(size_t)id];
        ImU32 fill = color(id, 255);
        dl->AddCircleFilled({c.x + 1.f, c.y + 1.5f}, r + 1.5f, IM_COL32(0, 0, 0, 90));
        dl->AddCircleFilled(c, r, fill);
        dl->AddCircle(c, r, IM_COL32(255, 255, 255, 230), 0, std::max(1.f, r * 0.15f));
        std::string label = std::to_string(id);
        ImVec2 ts = ImGui::CalcTextSize(label.c_str());
        if (ts.x <= r * 1.8f && ts.y <= r * 2.6f)
            dl->AddText({std::floor(c.x - ts.x * 0.5f), std::floor(c.y - ts.y * 0.5f)},
                        contrast_text_color(fill), label.c_str());
    }
}

// ── composite grid ────────────────────────────────────────────────────────────

// tile_texture::sync() sets NEAREST on the SDL_Texture itself, but the
// SDL3 renderer backend (imgui_impl_sdlrenderer3.cpp) resets every texture
// it draws to a frame-wide sampler mode of its own (LINEAR by default) via
// ImGui_ImplSDLRenderer3_RenderState::CurrentScaleMode, stomping that
// per-texture setting for the whole frame. Bracketing the tile AddImage
// calls with these draw callbacks is the backend's documented way to
// override that mode for just those draw commands, so tilesets stay
// pixel-sharp instead of blurring back to LINEAR.
static void set_sampler_nearest(ImDrawList const*, ImDrawCmd const*) {
    if (auto* rs = ImGui_ImplSDLRenderer3_GetRenderState())
        rs->CurrentScaleMode = SDL_SCALEMODE_NEAREST;
}
static void set_sampler_linear(ImDrawList const*, ImDrawCmd const*) {
    if (auto* rs = ImGui_ImplSDLRenderer3_GetRenderState())
        rs->CurrentScaleMode = SDL_SCALEMODE_LINEAR;
}

void draw_grid_composite(script const& sc, debug_run const& run,
                         project_config const& cfg,
                         std::unordered_map<std::string, tile_texture> const& tile_textures,
                         float cell_px) {
    // The grid rendered is the public snapshot: committed statements plus the
    // current batch's applications so far (refreshed once per action).
    level const& lv = run.snap;
    int cols = lv.width(), rows = lv.height();
    if (cols == 0 || rows == 0) {
        ImGui::TextDisabled("(empty)");
        return;
    }

    float       total_w    = cols * cell_px;
    float       total_h    = rows * cell_px;
    // A grid smaller than the pane sits in its middle, not in the top-left corner.
    {
        ImVec2 avail = ImGui::GetContentRegionAvail();
        ImVec2 pos   = ImGui::GetCursorPos();
        ImGui::SetCursorPos({ pos.x + std::max(0.f, std::floor((avail.x - total_w) * 0.5f)),
                              pos.y + std::max(0.f, std::floor((avail.y - total_h) * 0.5f)) });
    }
    ImDrawList* dl     = ImGui::GetWindowDrawList();
    ImVec2      origin = ImGui::GetCursorScreenPos();
    bool        show_glyph = cell_px >= 10.f;

    // Flat panel background, all layers stacked directly on top of it.
    dl->AddRectFilled(origin, { origin.x + total_w, origin.y + total_h },
                      cfg.grid_bg_color);

    // Corner-mode layers each get their own tile corner (TL, TR, BR, BL, then
    // wrapping), assigned by position among ALL corner layers so toggling a
    // layer's visibility never moves the others.
    std::vector<int> corner_slot(cfg.layers.size(), 0);
    for (size_t li = 0, n = 0; li < cfg.layers.size(); ++li)
        if (cfg.layers[li].mode == layer_mode::corner) corner_slot[li] = (int)(n++ % 4);

    // Draw order (spec B.8): the views that colour whole cells, then the marks,
    // then the border lines, so a mark is never covered by a square; each
    // group in declaration order.
    auto rank = [](layer_mode m) {
        switch (m) {
            case layer_mode::color: case layer_mode::tile: return 0;
            case layer_mode::border: return 2;
            default: return 1;
        }
    };
    std::vector<size_t> order(cfg.layers.size());
    for (size_t li = 0; li < order.size(); ++li) order[li] = li;
    std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
        return rank(cfg.layers[a].mode) < rank(cfg.layers[b].mode);
    });
    // Border lines contrast with the grid background.
    ImU32 border_col = contrast_text_color(cfg.grid_bg_color);
    float border_w   = std::max(1.f, std::round(cell_px / 6.f));

    // ── per layer: content -> highlights, stacked in draw order ──────────────
    for (size_t li : order) {
        auto const& lc = cfg.layers[li];
        if (!lc.visible || lc.opacity <= 0.f) continue;

        grid    g   = lv[lc.name];
        int     lid = sc.meta.layer_id(lc.name);
        palette pal = layer_palette(sc.meta, cfg, lid);

        // Resolve this layer's own tileset (Tile mode only; other modes
        // never touch these). Hoisted out of the inner loop so all AddImage
        // calls for the layer use the same texture and can merge into one
        // draw command.
        tileset_config const* ts  = cfg.find_tileset(lc.tileset_name());
        auto                   it = ts ? tile_textures.find(tile_texture_key(*ts)) : tile_textures.end();
        tile_texture const*   tex = (it != tile_textures.end()) ? &it->second : nullptr;
        ImTextureID tile_id = (tex && tex->sdl_tex)
                              ? (ImTextureID)(intptr_t)tex->sdl_tex : (ImTextureID)0;
        // tiles are indexed row by row from the sheet's origin (ts->x, ts->y)
        int   tiles_per_row = (tile_id && ts)
                              ? std::max(1, (tex->width - ts->x) / ts->tile_w) : 1;
        float tile_uv_w     = (tile_id && ts)
                              ? (float)ts->tile_w / tex->width  : 0.f;
        float tile_uv_h     = (tile_id && ts)
                              ? (float)ts->tile_h / tex->height : 0.f;
        float tile_uv_x     = (tile_id && ts) ? (float)ts->x / tex->width  : 0.f;
        float tile_uv_y     = (tile_id && ts) ? (float)ts->y / tex->height : 0.f;

        // A grid of number on a gradient (spec B.8 @ramp), over the values it
        // has held so far in the run; else a colour per value, as tags have
        ramp_config const* rp = g.is_number() ? cfg.layer_ramp(lc) : nullptr;
        value_range const* rr = run.range(lc.name);
        auto value_color = [&](int v, int vid) -> ImU32 {
            ImU32 c = rp ? (ImU32)rp->at(rr ? rr->t(v) : 0.f)
                         : tag_color(pal.tag_id, vid, pal.colors, pal.defaults);
            return with_alpha(c, lc.opacity);
        };

        // Shape mode: this tag's per-value shapes (sparse; unset -> default_shape).
        std::unordered_map<int, tag_shape> const* shapes = nullptr;
        if (lc.mode == layer_mode::shape && pal.tag_id >= 0) {
            auto sit = cfg.tag_shapes.find(sc.meta.tag_names[(size_t)pal.tag_id]);
            if (sit != cfg.tag_shapes.end()) shapes = &sit->second;
        }

        bool tiling = (lc.mode == layer_mode::tile) && tile_id && ts;
        // A tile layer whose tileset is unknown or not loaded is drawn as fill (spec B.8).
        layer_mode mode = (lc.mode == layer_mode::tile && !tiling) ? layer_mode::color : lc.mode;
        // A tile larger than the cell (ts->cell set) is drawn at the sheet's
        // scale, bottom-centred on its cell, so it overlaps the cells above and
        // beside it; cells are drawn row by row, so a lower row covers the one
        // above. Clipped to the grid.
        float tile_dw = cell_px, tile_dh = cell_px;
        if (tiling && ts->cell > 0) {
            tile_dw = cell_px * (float)ts->tile_w / (float)ts->cell;
            tile_dh = cell_px * (float)ts->tile_h / (float)ts->cell;
        }
        if (tiling) {
            dl->AddCallback(set_sampler_nearest, nullptr);
            dl->PushClipRect(origin, { origin.x + total_w, origin.y + total_h }, true);
        }

        for (int y = 0; y < rows; ++y) {
            for (int x = 0; x < cols; ++x) {
                int v = g.at(x, y);
                if (lc.mode == layer_mode::border) {
                    // a line on each side shared with a cell of another value
                    // (empty counts as a value)
                    ImU32 col = with_alpha(border_col, lc.opacity);
                    float bx = origin.x + (x + 1) * cell_px, by = origin.y + (y + 1) * cell_px;
                    if (x + 1 < cols && g.at(x + 1, y) != v)
                        dl->AddLine({ bx, by - cell_px }, { bx, by }, col, border_w);
                    if (y + 1 < rows && g.at(x, y + 1) != v)
                        dl->AddLine({ bx - cell_px, by }, { bx, by }, col, border_w);
                    continue;
                }
                if (v == -1) continue;   // empty (public API sentinel)
                // tag_color()/cell_glyph() key by 0-based value id; v is a
                // mask for a tag layer but the real number as-is
                // for a numeric one (tile mode is numeric-only, so it keeps
                // using v directly).
                int vid = g.is_number() ? v : mask_to_slot(sc.meta, pal.tag_id, v);

                ImVec2 p0 = { origin.x + x * cell_px, origin.y + y * cell_px };
                ImVec2 p1 = { p0.x + cell_px,         p0.y + cell_px         };

                switch (mode) {

                    case layer_mode::tile: {
                        if (v < 0) break;   // a negative value draws nothing
                        int tx = v % tiles_per_row;
                        int ty = v / tiles_per_row;
                        if (ts->y + (ty + 1) * ts->tile_h > tex->height) break;   // past the sheet
                        ImVec2 uv0 = { tile_uv_x + tx * tile_uv_w,       tile_uv_y + ty * tile_uv_h       };
                        ImVec2 uv1 = { tile_uv_x + (tx + 1) * tile_uv_w, tile_uv_y + (ty + 1) * tile_uv_h };
                        ImVec2 d0  = { p0.x + (cell_px - tile_dw) * 0.5f, p1.y - tile_dh };
                        ImVec2 d1  = { d0.x + tile_dw, p1.y };
                        dl->AddImage(tile_id, d0, d1, uv0, uv1,
                            IM_COL32(255, 255, 255, (ImU8)(lc.opacity * 255.f + 0.5f)));
                        break;
                    }


                    case layer_mode::shape: {
                        tag_shape sh = default_shape(vid);
                        if (shapes) {
                            auto f = shapes->find(vid);
                            if (f != shapes->end()) sh = f->second;
                        }
                        draw_shape(dl, { (p0.x + p1.x) * 0.5f, (p0.y + p1.y) * 0.5f },
                                   cell_px * 0.36f, sh, value_color(v, vid));
                        break;
                    }

                    case layer_mode::corner: {
                        float  s   = cell_px * (lc.corner == corner_size::tiny  ? 0.18f
                                               : lc.corner == corner_size::small ? 0.28f
                                                                                 : 0.40f);
                        ImU32  col = value_color(v, vid);
                        switch (corner_slot[li]) {
                            case 0: dl->AddTriangleFilled(p0, { p0.x + s, p0.y },
                                                          { p0.x, p0.y + s }, col); break;
                            case 1: dl->AddTriangleFilled({ p1.x, p0.y }, { p1.x - s, p0.y },
                                                          { p1.x, p0.y + s }, col); break;
                            case 2: dl->AddTriangleFilled(p1, { p1.x - s, p1.y },
                                                          { p1.x, p1.y - s }, col); break;
                            default: dl->AddTriangleFilled({ p0.x, p1.y }, { p0.x + s, p1.y },
                                                           { p0.x, p1.y - s }, col); break;
                        }
                        break;
                    }

                    case layer_mode::color:
                        dl->AddRectFilled(p0, p1, value_color(v, vid));
                        break;

                    case layer_mode::text:
                    default:
                        if (show_glyph)
                            draw_centered_text(dl, p0, cell_px, value_color(v, vid),
                                cell_label(sc, pal.tag_id, vid).c_str());
                        break;
                }
            }
        }
        if (tiling) {
            dl->PopClipRect();
            dl->AddCallback(set_sampler_linear, nullptr);
        }

        // Highlights for this layer (last application's match/write cells).
        float border = std::max(1.5f, cell_px * 0.08f);
        for (auto const& h : run.hls) {
            if (h.layer != lid) continue;
            if (h.x < 0 || h.x >= cols || h.y < 0 || h.y >= rows) continue;
            ImVec2 p0 = { origin.x + h.x * cell_px, origin.y + h.y * cell_px };
            ImVec2 p1 = { p0.x + cell_px,           p0.y + cell_px           };
            ImU32 col = (h.what == cell_highlight::kind::match)
                        ? IM_COL32(240, 210,   0, 255)
                        : IM_COL32( 60, 230,  90, 255);
            dl->AddRect(p0, p1, col, 0.f, 0, border);
        }
    }

    // Graph overlays, over every layer.
    for (auto const& name : cfg.shown_graphs)
        if (sc.meta.graph_id(name) >= 0)
            draw_graph_overlay(dl, lv.graph(name), origin, cell_px, cols, rows);

    // Grid-line overlay, drawn last so cell boundaries stay legible over any layer.
    if (cell_px >= 3.f) {
        ImU32 grid_col = IM_COL32(255, 255, 255, 25);
        for (int y = 0; y <= rows; ++y)
            dl->AddLine({ origin.x, origin.y + y * cell_px },
                        { origin.x + total_w, origin.y + y * cell_px }, grid_col);
        for (int x = 0; x <= cols; ++x)
            dl->AddLine({ origin.x + x * cell_px, origin.y },
                        { origin.x + x * cell_px, origin.y + total_h }, grid_col);
    }

    ImGui::Dummy({ total_w, total_h });

    // Hover tooltip: cell coordinates and every layer's value (hidden layers
    // are listed too, dimmed).
    if (ImGui::IsItemHovered()) {
        ImVec2 mp = ImGui::GetMousePos();
        int hx = (int)((mp.x - origin.x) / cell_px);
        int hy = (int)((mp.y - origin.y) / cell_px);
        if (hx >= 0 && hx < cols && hy >= 0 && hy < rows) {
            ImGui::BeginTooltip();
            ImGui::TextDisabled("x %d  y %d", hx, hy);
            ImGui::Separator();
            for (auto const& lc : cfg.layers) {
                grid g = lv[lc.name];
                int  v = g.at(hx, hy);

                int lid = sc.meta.layer_id(lc.name);
                int tid = lid >= 0 ? sc.meta.layers[lid].tag_id : -1;
                std::string val_label;
                if (v == -1)               val_label = "\xc2\xb7";
                else if (g.is_number())    val_label = std::to_string(v);
                else                       val_label = mask_label(sc, tid, v);

                if (v != -1) {
                    palette pal = layer_palette(sc.meta, cfg, sc.meta.layer_id(lc.name));
                    int vid = g.is_number() ? v : mask_to_slot(sc.meta, pal.tag_id, v);
                    ImVec4 colf = ImGui::ColorConvertU32ToFloat4(
                        tag_color(pal.tag_id, vid, pal.colors, pal.defaults));
                    ImGui::ColorButton("##s", colf,
                        ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoPicker,
                        {dp(10.f), dp(10.f)});
                    ImGui::SameLine();
                }
                if (!lc.visible) ImGui::PushStyleColor(ImGuiCol_Text,
                                     ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
                ImGui::Text("%s: %s", lc.name.c_str(), val_label.c_str());
                if (!lc.visible) ImGui::PopStyleColor();
            }
            // every graph's node here (hidden overlays dimmed)
            if (!sc.meta.graphs.empty()) ImGui::Separator();
            for (auto const& gm : sc.meta.graphs) {
                graph g = lv.graph(gm.name);
                int id = g.node_at(hx, hy);
                bool shown = cfg.graph_shown(gm.name);
                if (!shown) ImGui::PushStyleColor(ImGuiCol_Text,
                                ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
                if (id < 0) {
                    ImGui::Text("%s: no node", gm.name.c_str());
                } else {
                    std::string nb;
                    for (int m : g.neighbors(id)) nb += (nb.empty() ? "" : ", ") + std::to_string(m);
                    ImGui::Text("%s: node %d, size %d, degree %d%s%s", gm.name.c_str(), id,
                                g.node_size(id), (int)g.neighbors(id).size(),
                                nb.empty() ? "" : " -> ", nb.c_str());
                }
                if (!shown) ImGui::PopStyleColor();
            }
            ImGui::EndTooltip();
        }
    }
}

// ── layer strip (a small container per layer, under the grid) ────────────────

// Viz-type combo -- mutually exclusive, so a dropdown rather than toggle
// buttons. Tile mode is only offered for numeric grids; a number grid's
// shapes and corners take each value's own colour, as its fill does.
static void draw_mode_combo(layer_mode& mode, bool numeric) {
    struct mode_item { layer_mode mode; char const* icon; char const* name; };
    static const mode_item k_items[] = {
        { layer_mode::text,    phosphor::PH_TEXT_AA,     "Text"    },
        { layer_mode::color,   phosphor::PH_PALETTE,     "Color"   },
        { layer_mode::tile,    phosphor::PH_IMAGE,       "Tile"    },
        { layer_mode::shape,   phosphor::PH_SHAPES,      "Shape"   },
        { layer_mode::corner,  phosphor::PH_CORNERS_OUT, "Corner"  },
        { layer_mode::border,  phosphor::PH_GRID_FOUR,   "Border"  },
    };
    if (!numeric && mode == layer_mode::tile)  mode = layer_mode::color;

    mode_item const* current = &k_items[0];
    for (auto const& mi : k_items)
        if (mi.mode == mode) { current = &mi; break; }

    ImGui::SameLine();
    ImGui::SetNextItemWidth(dp(44.f));
    bool open = ImGui::BeginCombo("##mode", current->icon);
    if (!open && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", current->name);
    if (open) {
        for (auto const& mi : k_items) {
            if (!numeric && mi.mode == layer_mode::tile)  continue;
            bool selected = (mi.mode == mode);
            if (ImGui::Selectable(mi.icon, selected)) mode = mi.mode;
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", mi.name);
            if (selected) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
}

// Which tileset (by name) a Tile-mode layer draws from: the user's pick, else
// the grid's @tileset (`base`). Lists the sidecar's tilesets, then the built-in
// ones it does not shadow. Only shown once a layer is actually in Tile mode -
// other modes never read this field.
static void draw_tileset_combo(std::string& name, std::string const& base,
                               std::vector<tileset_config> const& tilesets) {
    ImGui::SameLine();
    ImGui::SetNextItemWidth(dp(46.f));
    std::string const& shown = name.empty() ? base : name;
    // Compact preview (first 3 chars) until opened; the list shows full names.
    std::string preview = shown.empty() ? "--" : shown.substr(0, 3);
    ImGui::SetNextWindowSizeConstraints({ dp(150.f), 0.f }, { FLT_MAX, FLT_MAX });
    bool open = ImGui::BeginCombo("##tileset", preview.c_str());
    if (!open && ImGui::IsItemHovered())
        ImGui::SetTooltip("Tileset: %s%s", shown.empty() ? "(none)" : shown.c_str(),
                          name.empty() && !base.empty() ? " (@tileset)" : "");
    if (open) {
        std::string none = base.empty() ? "(none)" : "@tileset: " + base;
        if (ImGui::Selectable(none.c_str(), name.empty())) name.clear();
        auto item = [&](tileset_config const& ts) {
            bool selected = (ts.name == name);
            if (ImGui::Selectable(ts.name.c_str(), selected)) name = ts.name;
            if (selected) ImGui::SetItemDefaultFocus();
        };
        for (auto const& ts : tilesets) item(ts);
        bool first = true;
        for (auto const& ts : project_config::builtin_tilesets()) {
            bool shadowed = std::any_of(tilesets.begin(), tilesets.end(),
                [&](tileset_config const& t) { return t.name == ts.name; });
            if (shadowed) continue;
            if (first) { ImGui::SeparatorText("Built-in"); first = false; }
            item(ts);
        }
        ImGui::EndCombo();
    }
}

// The gradient (by name) a grid of number is coloured on: the user's pick,
// "none" for a colour per value, else the grid's @ramp (`base`). Lists the
// sidecar's gradients, then the built-in ones they do not shadow, each with a
// strip of its colours.
static void draw_ramp_combo(std::string& name, std::string const& base, project_config const& cfg) {
    ImGui::SameLine();
    ImGui::SetNextItemWidth(dp(46.f));
    // no pick and no @ramp: the default gradient (layer_ramp)
    std::string const shown = !name.empty() ? name : !base.empty() ? base : "heat";
    std::string preview = shown == "none" ? "--" : shown.substr(0, 3);
    ImGui::SetNextWindowSizeConstraints({ dp(170.f), 0.f }, { FLT_MAX, FLT_MAX });
    bool open = ImGui::BeginCombo("##ramp", preview.c_str());
    if (!open && ImGui::IsItemHovered())
        ImGui::SetTooltip("Ramp: %s%s",
                          shown == "none" ? "(a colour per value)" : shown.c_str(),
                          name.empty() && !base.empty() ? " (@ramp)" : "");
    if (open) {
        std::string def = base.empty() ? "(script: heat)" : "@ramp: " + base;
        if (ImGui::Selectable(def.c_str(), name.empty())) name.clear();
        if (ImGui::Selectable("(a colour per value)", name == "none")) name = "none";
        auto item = [&](ramp_config const& r) {
            bool selected = (r.name == name);
            ImVec2 at = ImGui::GetCursorScreenPos();
            if (ImGui::Selectable(r.name.c_str(), selected)) name = r.name;
            if (selected) ImGui::SetItemDefaultFocus();
            // a strip of the gradient at the row's right
            float h = ImGui::GetTextLineHeight(), sw = dp(64.f);
            float x0 = at.x + ImGui::GetContentRegionAvail().x - sw, y0 = at.y + h * 0.2f;
            ImDrawList* dl = ImGui::GetWindowDrawList();
            int const n = 16;
            for (int i = 0; i < n; ++i)
                dl->AddRectFilled({ x0 + sw * i / n, y0 }, { x0 + sw * (i + 1) / n, y0 + h * 0.6f },
                                  (ImU32)r.at((float)i / (n - 1)));
        };
        for (auto const& r : cfg.ramps) item(r);
        bool first = true;
        for (auto const& r : project_config::builtin_ramps()) {
            if (cfg.find_ramp(r.name) != &r) continue;   // shadowed by the sidecar's
            if (first) { ImGui::SeparatorText("Built-in"); first = false; }
            item(r);
        }
        ImGui::EndCombo();
    }
}

// Corner-triangle size: a compact combo (3 letters) like the tileset one.
static void draw_corner_size_combo(corner_size& size) {
    static char const* const k_short[] = { "Nrm", "Sml", "Tny" };
    static char const* const k_full[]  = { "Normal", "Small", "Tiny" };
    ImGui::SameLine();
    ImGui::SetNextItemWidth(dp(46.f));
    ImGui::SetNextWindowSizeConstraints({ dp(90.f), 0.f }, { FLT_MAX, FLT_MAX });
    bool open = ImGui::BeginCombo("##corner", k_short[(int)size]);
    if (!open && ImGui::IsItemHovered())
        ImGui::SetTooltip("Corner size: %s", k_full[(int)size]);
    if (open) {
        for (int i = 0; i < 3; ++i)
            if (ImGui::Selectable(k_full[i], (int)size == i)) size = (corner_size)i;
        ImGui::EndCombo();
    }
}

// ── settings window ───────────────────────────────────────────────────────────
// Things set once per project and rarely touched again while it's running.

void draw_settings_window(project_config& cfg,
                          std::unordered_map<std::string, tile_texture>& tile_textures,
                          SDL_Renderer* renderer, std::string const& ls_path) {
    // Fields stretch with the panel, leaving room for the longest label.
    float label_w = ImGui::GetStyle().ItemInnerSpacing.x;
    for (char const* l : { "Viewport Zoom", "Rule Cell Size", "Background" })
        label_w = std::max(label_w, ImGui::CalcTextSize(l).x + ImGui::GetStyle().ItemInnerSpacing.x);
    char zoom_fmt[48];
    std::snprintf(zoom_fmt, sizeof zoom_fmt, "%%.2fx  (%.0f px/cell)", cfg.cell_px());
    ImGui::SetNextItemWidth(-label_w);
    ImGui::DragFloat("Viewport Zoom", &cfg.cell_zoom, 0.05f, 0.25f, 8.f, zoom_fmt);

    ImGui::SetNextItemWidth(-label_w);
    ImGui::DragFloat("Rule Cell Size", &cfg.mini_px, 0.25f, 4.f, 48.f, "%.0f px");

    float col[3];
    col3_from_u32(cfg.grid_bg_color, col);
    if (ImGui::ColorEdit3("Background", col))
        cfg.grid_bg_color = u32_from_col3(col);

    ImGui::Separator();
    ImGui::TextUnformatted("Tilesets");

    int remove_index = -1;
    for (int i = 0; i < (int)cfg.tilesets.size(); ++i) {
        auto& ts = cfg.tilesets[(size_t)i];
        ImGui::PushID(i);
        // full panel width; the fields inside stretch with it
        ImGui::BeginChild("##ts_chip", { 0.f, 0.f },
                          ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY);

        std::string old_name = ts.name;
        char name_buf[128];
        size_t nn = ts.name.size() < sizeof(name_buf) - 1 ? ts.name.size()
                                                           : sizeof(name_buf) - 1;
        ts.name.copy(name_buf, nn);
        name_buf[nn] = '\0';
        ImGui::SetNextItemWidth(-(ImGui::GetFrameHeight() + ImGui::GetStyle().ItemSpacing.x));
        if (ImGui::InputText("##name", name_buf, sizeof(name_buf))) {
            ts.name = name_buf;
            // Layers reference a tileset by name (see project_config.hpp) --
            // keep their assignment pointing at the same tileset on rename.
            for (auto& lc : cfg.layers)
                if (lc.tileset == old_name) lc.tileset = ts.name;
        }
        ImGui::SameLine();
        if (ImGui::Button(phosphor::PH_X)) remove_index = i;

        char path_buf[512];
        size_t n = ts.path.size() < sizeof(path_buf) - 1 ? ts.path.size()
                                                         : sizeof(path_buf) - 1;
        ts.path.copy(path_buf, n);
        path_buf[n] = '\0';
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::InputText("##path", path_buf, sizeof(path_buf)))
            ts.path = path_buf;
        // step=0 disables the +/- buttons -- not used as integer UI anywhere else.
        float half = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f
                   - ImGui::CalcTextSize("W").x - ImGui::GetStyle().ItemInnerSpacing.x;
        ImGui::SetNextItemWidth(std::max(half, dp(30.f)));
        ImGui::InputInt("W##tw", &ts.tile_w, 0, 0);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(std::max(half, dp(30.f)));
        ImGui::InputInt("H##th", &ts.tile_h, 0, 0);
        // where tile 0 starts in the image (a region of a mixed atlas)
        ImGui::SetNextItemWidth(std::max(half, dp(30.f)));
        if (ImGui::InputInt("X##tx", &ts.x, 0, 0)) ts.x = std::max(0, ts.x);
        ImGui::SetItemTooltip("Left edge of tile 0 in the image, in pixels");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(std::max(half, dp(30.f)));
        if (ImGui::InputInt("Y##ty", &ts.y, 0, 0)) ts.y = std::max(0, ts.y);
        ImGui::SetItemTooltip("Top edge of tile 0 in the image, in pixels");
        // one grid cell in sheet pixels; larger tiles then draw at real size
        ImGui::SetNextItemWidth(std::max(half, dp(30.f)));
        if (ImGui::InputInt("Cell##tc", &ts.cell, 0, 0)) ts.cell = std::max(0, ts.cell);
        ImGui::SetItemTooltip("One grid cell in the image's pixels; 0: each tile fills its cell.\n"
                              "Tiles larger than this are drawn at that scale, bottom-centred.");

        std::string abs = resolve_path(ls_path, ts.path);
        tile_texture& tex = tile_textures[ts.name];
        bool loaded = tex.sync(renderer, abs);
        if (!ts.path.empty()) {
            if (loaded)
                ImGui::TextDisabled("Loaded %dx%d", tex.width, tex.height);
            else
                ImGui::TextColored({1.f, 0.4f, 0.4f, 1.f}, "Not found");
        }

        ImGui::EndChild();
        ImGui::PopID();
    }
    if (remove_index >= 0) {
        std::string removed = cfg.tilesets[(size_t)remove_index].name;
        cfg.tilesets.erase(cfg.tilesets.begin() + remove_index);
        tile_textures.erase(removed);
        for (auto& lc : cfg.layers)
            if (lc.tileset == removed) lc.tileset.clear();
    }

    if (ImGui::Button("Add Tileset")) {
        cfg.tilesets.push_back({
            "Tileset " + std::to_string(cfg.tilesets.size() + 1), "", 16, 16,
        });
    }

    // The tool's own tilesets: a @tileset of one of these names draws without
    // a sidecar entry; one above of the same name takes its place.
    auto const& builtin = project_config::builtin_tilesets();
    if (!builtin.empty()) {
        ImGui::Spacing();
        ImGui::TextDisabled("Built-in");
        for (auto const& ts : builtin) {
            auto it = tile_textures.find(tile_texture_key(ts));
            bool ok = it != tile_textures.end() && it->second.sdl_tex;
            if (ts.cell > 0)
                ImGui::TextDisabled("  %s  %dx%d on %d px cells%s", ts.name.c_str(),
                                    ts.tile_w, ts.tile_h, ts.cell, ok ? "" : "  (not found)");
            else
                ImGui::TextDisabled("  %s  %dx%d%s", ts.name.c_str(),
                                    ts.tile_w, ts.tile_h, ok ? "" : "  (not found)");
        }
    }
}

}  // namespace ls
