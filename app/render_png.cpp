#include "render_png.hpp"
#include "project_config.hpp"
#include <stb_image.h>
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <vector>

namespace ls {

namespace {

struct rgba { uint8_t r, g, b, a; };

// The debugger's dark-theme cycle (debug_ui_views.cpp), indexed by value id.
constexpr rgba k_palette[12] = {
    { 67, 133,  50, 255}, { 50,  91, 133, 255}, {133,  91,  50, 255}, { 91,  50, 133, 255},
    {133, 133,  50, 255}, {133,  50,  50, 255}, { 50, 133, 133, 255}, {133,  50, 133, 255},
    { 50, 133,  91, 255}, { 50,  50, 133, 255}, {133,  50,  91, 255}, {102,  77,  59, 255},
};

rgba from_abgr(uint32_t c) {
    return { (uint8_t)(c & 0xFF), (uint8_t)((c >> 8) & 0xFF),
             (uint8_t)((c >> 16) & 0xFF), (uint8_t)((c >> 24) & 0xFF) };
}

// tag_color()'s number-layer fallback: the same hash and HSV mapping.
rgba number_color(int v) {
    uint32_t h = (uint32_t)(v + 1) * 2246822519u;   // tag_id -1 zeroes the other term
    h ^= h >> 16;
    float hue = (float)(h & 0xFFFFu) / 65536.f;
    float sat = 0.5f + 0.2f * ((float)((h >> 16) & 0xFFu) / 255.f);
    float val = 0.65f + 0.2f * ((float)((h >> 24) & 0xFFu) / 255.f);
    float f = hue * 6.f;
    int   i = (int)f % 6;
    float t = f - std::floor(f);
    float p = val * (1 - sat), q = val * (1 - sat * t), u = val * (1 - sat * (1 - t));
    float r, g, b;
    switch (i) {
        case 0:  r = val; g = u;   b = p;   break;
        case 1:  r = q;   g = val; b = p;   break;
        case 2:  r = p;   g = val; b = u;   break;
        case 3:  r = p;   g = q;   b = val; break;
        case 4:  r = u;   g = p;   b = val; break;
        default: r = val; g = p;   b = q;   break;
    }
    return { (uint8_t)(r * 255.f + 0.5f), (uint8_t)(g * 255.f + 0.5f),
             (uint8_t)(b * 255.f + 0.5f), 255 };
}

// A tag cell's lowest value bit as its 0-based value id. Named masks take
// their own palette slot in the debugger; the public API can't see them, so a
// multi-value cell takes its first member's color here.
int mask_to_vid(int mask) {
    for (int b = 1; b <= 30; ++b)
        if (mask & (1 << b)) return b - 1;
    return -1;
}

struct sheet {
    int w{0}, h{0};
    std::unique_ptr<uint8_t, void (*)(void*)> px{nullptr, stbi_image_free};
};

}  // namespace

struct painter::impl {
    project_config             cfg;
    std::map<std::string, sheet> sheets;
    int                        cell{8};
};

painter::painter() = default;
painter::painter(painter&&) noexcept = default;
painter& painter::operator=(painter&&) noexcept = default;
painter::~painter() = default;

std::string painter::setup(level const& lv, std::string const& ls_path, int scale,
                           std::vector<layer_view> const& views) {
    auto p = std::make_unique<impl>();
    std::vector<std::string> names;
    for (int i = 0; i < lv.layer_count(); ++i) names.push_back(lv.layer_name(i));

    bool has_sidecar = std::filesystem::exists(project_config::json_path(ls_path));
    project_config& cfg = p->cfg;
    cfg = project_config::load(ls_path, names);
    cfg.apply_views(views);
    if (!has_sidecar)
        for (auto& lc : cfg.layers)
            if (!lv[lc.name].is_number()) lc.mode = layer_mode::color;
    // @view=tiles with no tileset, or one this tool does not know: drawn as
    // fill (spec B.8), the unknown name noted
    for (auto& lc : cfg.layers) {
        if (lc.mode != layer_mode::tile) continue;
        std::string const& name = lc.tileset_name();
        if (!name.empty() && !cfg.find_tileset(name))
            std::fprintf(stderr, "%s: note: no tileset '%s' for grid '%s'; drawn as fill\n",
                         ls_path.c_str(), name.c_str(), lc.name.c_str());
        if (!cfg.find_tileset(name)) lc.mode = layer_mode::color;
    }

    // Tilesets the visible tile layers use, loaded once, relative to the script
    auto dir = std::filesystem::path(ls_path).parent_path();
    int tile_px = 0;
    for (auto const& lc : cfg.layers) {
        if (!lc.visible || lc.mode != layer_mode::tile) continue;
        tileset_config const* ts = cfg.find_tileset(lc.tileset_name());
        // a cell is as many pixels as the sheet's cell, or its tile
        tile_px = std::max(tile_px, ts->cell > 0 ? ts->cell : std::max(ts->tile_w, ts->tile_h));
        if (p->sheets.count(ts->name)) continue;
        std::string path = (dir / ts->path).string();
        sheet s;
        int n = 0;
        s.px.reset(stbi_load(path.c_str(), &s.w, &s.h, &n, 4));
        if (!s.px) return "cannot load tileset '" + path + "': " + stbi_failure_reason();
        p->sheets.emplace(ts->name, std::move(s));
    }
    if (tile_px == 0) tile_px = 8;
    p->cell = tile_px * std::max(1, scale);
    impl_ = std::move(p);
    return "";
}

int painter::cell_px() const { return impl_ ? impl_->cell : 0; }

void painter::paint(level const& lv, std::vector<uint8_t>& out, int W, int H,
                    int ox_px, int oy_px) const {
    project_config const& cfg = impl_->cfg;
    int const cell = impl_->cell;
    out.resize((size_t)W * H * 4);
    rgba* img = reinterpret_cast<rgba*>(out.data());
    std::fill(img, img + (size_t)W * H, from_abgr(cfg.grid_bg_color));

    auto blend = [&](int x, int y, rgba c, float opacity) {
        rgba& d = img[(size_t)y * W + x];
        float a = c.a / 255.f * opacity;
        d.r = (uint8_t)(c.r * a + d.r * (1 - a) + 0.5f);
        d.g = (uint8_t)(c.g * a + d.g * (1 - a) + 0.5f);
        d.b = (uint8_t)(c.b * a + d.b * (1 - a) + 0.5f);
    };

    for (auto const& lc : cfg.layers) {
        if (!lc.visible || lc.opacity <= 0.f) continue;
        if (lc.mode != layer_mode::tile && lc.mode != layer_mode::color) continue;
        grid g = lv[lc.name];
        tileset_config const* ts = lc.mode == layer_mode::tile ? cfg.find_tileset(lc.tileset_name()) : nullptr;
        sheet const* sh = ts ? &impl_->sheets.at(ts->name) : nullptr;
        int per_row = sh ? std::max(1, (sh->w - ts->x) / ts->tile_w) : 1;   // from the origin
        // A tile larger than the cell (ts->cell set) keeps the sheet's scale,
        // bottom-centred on its cell, over the neighbours; else it fills the cell.
        int dw = cell, dh = cell;
        if (ts && ts->cell > 0) { dw = cell * ts->tile_w / ts->cell; dh = cell * ts->tile_h / ts->cell; }

        for (int cy = 0; cy < lv.height(); ++cy)
            for (int cx = 0; cx < lv.width(); ++cx) {
                if (g.is_empty(cx, cy)) continue;
                int v = g.at(cx, cy);
                int x0 = ox_px + cx * cell, y0 = oy_px + cy * cell;
                if (sh) {
                    if (v < 0) continue;
                    int tx = ts->x + (v % per_row) * ts->tile_w, ty = ts->y + (v / per_row) * ts->tile_h;
                    if (ty + ts->tile_h > sh->h) continue;   // past the sheet
                    int ox = x0 + (cell - dw) / 2, oy = y0 + cell - dh;
                    for (int y = 0; y < dh; ++y)
                        for (int x = 0; x < dw; ++x) {
                            if (ox + x < 0 || ox + x >= W || oy + y < 0 || oy + y >= H) continue;
                            int sx = tx + x * ts->tile_w / dw, sy = ty + y * ts->tile_h / dh;
                            uint8_t const* p = sh->px.get() + ((size_t)sy * sh->w + sx) * 4;
                            blend(ox + x, oy + y, { p[0], p[1], p[2], p[3] }, lc.opacity);
                        }
                } else {
                    rgba c;
                    if (g.is_number()) {
                        c = number_color(v);
                    } else {
                        int vid = mask_to_vid(v);
                        if (vid < 0) continue;
                        c = k_palette[vid % 12];
                    }
                    for (int y = std::max(0, -y0); y < cell && y0 + y < H; ++y)
                        for (int x = std::max(0, -x0); x < cell && x0 + x < W; ++x)
                            blend(x0 + x, y0 + y, c, lc.opacity);
                }
            }
    }
}

std::string render_png(level const& lv, std::string const& ls_path,
                       std::string const& out_path, int scale,
                       std::vector<layer_view> const& views) {
    painter pt;
    if (auto err = pt.setup(lv, ls_path, scale, views); !err.empty()) return err;
    int W = lv.width() * pt.cell_px(), H = lv.height() * pt.cell_px();
    if (W == 0 || H == 0) return "the level is empty";
    std::vector<uint8_t> img;
    pt.paint(lv, img, W, H);
    if (!stbi_write_png(out_path.c_str(), W, H, 4, img.data(), W * 4))
        return "cannot write '" + out_path + "'";
    return "";
}

}  // namespace ls
