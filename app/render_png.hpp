#pragma once
#include "ls.hpp"
#include "project_config.hpp"
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace ls {

// Composites levels the way the debugger does, from the script's sidecar
// (<ls_path>.json) and its grids' starting `views` (project_config::views_of):
// each layer by its mode, opacity and tileset, over grid_bg_color, in the
// spec's order (B.8: whole cells, then marks, each in script order). Tag
// cells take the user's sidecar colors, else the script's @color, else the
// debugger's palette; number cells the grid's @ramp, over the values it has
// held in the levels painted so far. The Tile, Color, Heatmap, Corner and
// Shape modes are drawn; Text needs a font, and Border is left out. Without a
// sidecar every tag layer is drawn in Color mode. Each cell is `scale` source
// pixels per tile pixel, or 8x8 pixels per cell for a layer without a
// tileset. Set up once, then paint any number of levels of the same script
// (the frames of a play-through), in order.
class painter {
public:
    painter();
    painter(painter&&) noexcept;
    painter& operator=(painter&&) noexcept;
    ~painter();

    // Loads the sidecar and tilesets for `lv`'s layers. "" on success, else an
    // error message.
    std::string setup(level const& lv, std::string const& ls_path, int scale,
                      std::vector<layer_view> const& views, directive_set const& dirs);
    // Pixels per cell side (after setup).
    int cell_px() const;
    // `lv` into `rgba` as a W x H RGBA canvas: the level's top-left corner at
    // pixel (ox, oy) over the background, cut off past the canvas.
    void paint(level const& lv, std::vector<uint8_t>& rgba, int W, int H,
               int ox = 0, int oy = 0) const;

private:
    struct impl;
    std::unique_ptr<impl> impl_;
};

// Render a generated level to a PNG with a painter. Returns "" on success,
// else an error message.
std::string render_png(level const& lv, std::string const& ls_path,
                       std::string const& out_path, int scale,
                       std::vector<layer_view> const& views, directive_set const& dirs);

}  // namespace ls
