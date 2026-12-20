#pragma once
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ls {

struct directive_set;

enum class layer_mode { text, color, tile, shape, corner, border };

// Marker shape a tag value can be given (used by the shape layer mode).
// Persisted by name, so the enum can grow without breaking old sidecars.
enum class tag_shape { none, circle, ring, square, diamond, triangle, cross, star, hexagon };
constexpr int k_tag_shape_count = 9;
char const* shape_name(tag_shape s);
tag_shape   shape_from_name(std::string const& s);

// Corner-triangle leg length as a fraction of the cell.
enum class corner_size { normal, small, tiny };

struct layer_config {
    std::string name;
    bool        visible{true};
    float       opacity{1.0f};
    layer_mode  mode{layer_mode::text};
    // Name of the tileset_config this layer's Tile mode draws from ("" =
    // none / falls back to the gray placeholder). Keyed by name like
    // tag_colors below, so renaming a tileset in Settings breaks the
    // reference - re-pick it there if that happens.
    std::string tileset;
    // The grid's @tileset (spec B.8), set from the script on each load and
    // never saved: what Tile mode draws from while `tileset` is "".
    std::string base_tileset;
    std::string const& tileset_name() const { return tileset.empty() ? base_tileset : tileset; }
    corner_size corner{corner_size::normal};   // Corner mode only
    // The gradient (ramp_config) a grid of number is coloured on, by name: the
    // user's pick, "none" for a colour per value, "" for the grid's @ramp
    // (spec B.8), which `base_ramp` holds, set from the script on each load
    // and never saved.
    std::string ramp;
    std::string base_ramp;
    std::string const& ramp_name() const { return ramp.empty() ? base_ramp : ramp; }
    // The grid's @view (spec B.8) that mode and visible were chosen under ("":
    // none); nullopt until known. When the script's @view changes, mode and
    // visible go back to what it gives (apply_views).
    std::optional<std::string> view;
    // The mode and visibility the script's @view gives; only what differs is saved.
    layer_mode  base_mode{layer_mode::text};
    bool        base_visible{true};
};

// A grid's starting view, from its @view or the default (spec B.8).
struct layer_view {
    std::string name;
    std::string view;      // the @view as written; "": none
    layer_mode  mode{layer_mode::text};
    bool        visible{true};
    std::string tileset;   // the @tileset; "": none
    std::string ramp;      // the @ramp; "": none
};

// A gradient a grid of number is coloured on (spec B.8 @ramp): colours
// (0xAABBGGRR) spaced evenly from the lowest value to the highest.
struct ramp_config {
    std::string           name;
    std::vector<uint32_t> stops;
    bool                  builtin{false};   // the tool's own; never saved
    // The colour at t in [0, 1], opaque
    uint32_t at(float t) const;
};

// The lowest and highest value a grid of number has held so far in a run:
// a ramp's range only widens (spec B.8).
struct value_range {
    int lo{0}, hi{-1};   // empty while hi < lo
    void widen(int v) {
        if (hi < lo) { lo = hi = v; return; }
        if (v < lo) lo = v;
        if (v > hi) hi = v;
    }
    float t(int v) const { return hi > lo ? (float)(v - lo) / (float)(hi - lo) : 0.f; }
};

struct tileset_config {
    std::string name{"Tileset"};
    std::string path;   // relative to the .lvs file; absolute for a built-in one
    int         tile_w{16};
    int         tile_h{16};
    // One grid cell in this sheet's pixels; 0: each tile fills its cell. A tile
    // larger than that (a sheet of characters for a sheet of terrain) is drawn
    // at the same scale, bottom-centred on its cell, over its neighbours.
    int         cell{0};
    // Where the tile grid starts in the image, in its pixels: tile 0's top-left
    // corner. A region partway down a mixed atlas (8x16 trees under 8x8 props)
    // is then a tileset of its own; tiles left or above it are not indexed.
    int         x{0};
    int         y{0};
    bool        builtin{false};   // from the tool's catalog, not the sidecar; never saved
};

// Per-project debugger settings, persisted in a sidecar JSON next to the
// script (<file>.lvs.json). Keyed by names only, so it survives recompiles
// and needs no internal compiler types.
struct project_config {
    // 1.0 = one screen pixel per source pixel at base_cell_px - a natural
    // "1x" for point-sampled pixel art (section on tile_texture::sync()).
    static constexpr float        base_cell_px{16.f};
    float                         cell_zoom{1.f};
    float                         cell_px() const { return cell_zoom * base_cell_px; }
    float                         mini_px{24.f};
    uint32_t                      grid_bg_color{0xFF282828};   // 0xAABBGGRR
    std::vector<tileset_config>   tilesets;
    std::vector<ramp_config>      ramps;    // the sidecar's own gradients
    std::vector<layer_config>     layers;   // composite order: index 0 = bottom
    // Graph layers overlaid on the viewport, by name; each starts as its @view
    // gives (spec B.10: hidden without one). Only a choice that differs is
    // saved, with the @view it was made under in graph_views ("": none), and it
    // applies only while the script keeps that @view (apply_graph_views).
    std::vector<std::string>      shown_graphs;
    std::map<std::string, std::string> graph_views;
    struct graph_base { std::string view; bool shown{false}; };
    std::map<std::string, graph_base> graph_bases;   // set from the script on each load, never saved
    bool graph_shown(std::string const& name) const {
        for (auto const& g : shown_graphs) if (g == name) return true;
        return false;
    }
    // tag_name -> value or named-mask name -> 0xAABBGGRR: the user's picks, saved
    // by name so they follow a value when the tag's values are reordered. Old
    // sidecars keyed by slot index ("0", "1", ...) load as-is and are renamed by
    // resolve_tag_colors.
    std::unordered_map<std::string, std::unordered_map<std::string, uint32_t>> tag_colors;
    // tag_name -> display slot (value id, then named masks) -> 0xAABBGGRR: tag_colors
    // resolved against the compiled script for drawing; rebuilt on each load, never saved.
    std::unordered_map<std::string, std::unordered_map<int, uint32_t>> tag_color_slots;
    // tag_name -> value_id -> 0xAABBGGRR: the script's @color directives. Defaults
    // under tag_colors (the user's own picks); set by the tool on each load, never saved.
    std::unordered_map<std::string, std::unordered_map<int, uint32_t>> tag_default_colors;
    // tag_name -> value_id -> shape; absent means tag_shape::none
    std::unordered_map<std::string, std::unordered_map<int, tag_shape>> tag_shapes;

    // Input param overrides that differ from the script's @param directives:
    // a value, or nullopt for "use the declared default" (a @param unset).
    std::map<std::string, std::optional<int>> params;

    // Load from <ls_path>.json; builds defaults from layer_names if absent.
    static project_config load(std::string const& ls_path,
                               std::vector<std::string> const& layer_names);
    void save(std::string const& ls_path) const;

    // Rebuild the layer list in the script's declared order, preserving
    // per-layer settings by name; dropped layers vanish, new ones default.
    void sync_layers(std::vector<std::string> const& layer_names);

    // Record each layer's starting view; a layer whose mode and visibility
    // were chosen under another @view (or never) takes it.
    void apply_views(std::vector<layer_view> const& views);
    // The same for the graphs, by name, from their @view directives.
    void apply_graph_views(directive_set const& dirs, std::vector<std::string> const& graphs);

    // Rebuild tag_color_slots from tag_colors. slot_names: tag_name -> the name of
    // each display slot in order. A legacy index key ("3") is renamed to the name
    // that slot has now; keys matching no slot are kept for when the name returns.
    void resolve_tag_colors(
        std::unordered_map<std::string, std::vector<std::string>> const& slot_names);

    // Each grid's starting view from the script's directives: its @view, else
    // fill for the first grid and shape for the rest. `grids`: name and
    // whether it is a grid of number, in script order.
    static std::vector<layer_view> views_of(directive_set const& dirs,
        std::vector<std::pair<std::string, bool>> const& grids);

    // The sidecar's tileset of that name, else the built-in one (the name in
    // any case, as the site matches @tileset); nullptr if neither has it.
    tileset_config const* find_tileset(std::string const& name) const;

    // The tool's own tilesets (samples/tiles/tilesets.json, copied next to the
    // executable as resources/tilesets/), for a program whose @tileset no
    // sidecar defines. Loaded once from `dir`; empty if it has no catalog.
    static void load_builtin_tilesets(std::string const& dir);
    static std::vector<tileset_config> const& builtin_tilesets();

    // The sidecar's gradient of that name, else the built-in one (any case);
    // nullptr if neither has it.
    ramp_config const* find_ramp(std::string const& name) const;
    static std::vector<ramp_config> const& builtin_ramps();
    // The gradient a grid of number is coloured on (spec B.8), in every mode:
    // its ramp, else heat ("none" or an unknown name: nullptr, a colour per
    // value).
    ramp_config const* layer_ramp(layer_config const& lc) const;

    static std::string json_path(std::string const& ls_path);
};

}  // namespace ls
