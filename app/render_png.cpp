#include "render_png.hpp"
#include "project_config.hpp"
#include "directives.hpp"
#include <stb_image.h>
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>
#include <algorithm>
#include <array>
#include <climits>
#include <unordered_map>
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

// debug_ui_views.cpp's default_shape(): a value with no shape chosen takes
// the next in this cycle by its position.
tag_shape default_shape(int slot) {
    static constexpr tag_shape k_cycle[] = {
        tag_shape::circle, tag_shape::square, tag_shape::diamond,
        tag_shape::triangle, tag_shape::ring, tag_shape::cross,
    };
    constexpr int n = (int)(sizeof(k_cycle) / sizeof(k_cycle[0]));
    return k_cycle[((slot % n) + n) % n];
}

struct pt2 { float x, y; };

bool in_polygon(pt2 p, pt2 const* v, int n) {
    bool in = false;
    for (int i = 0, j = n - 1; i < n; j = i++)
        if ((v[i].y > p.y) != (v[j].y > p.y) &&
            p.x < (v[j].x - v[i].x) * (p.y - v[i].y) / (v[j].y - v[i].y) + v[i].x)
            in = !in;
    return in;
}

float seg_dist(pt2 p, pt2 a, pt2 b) {
    float dx = b.x - a.x, dy = b.y - a.y;
    float t = std::clamp(((p.x - a.x) * dx + (p.y - a.y) * dy) / (dx * dx + dy * dy), 0.f, 1.f);
    float ex = a.x + t * dx - p.x, ey = a.y + t * dy - p.y;
    return std::sqrt(ex * ex + ey * ey);
}

// Whether `d`, a point relative to a marker's centre, is inside the marker:
// debug_ui_views.cpp's draw_shape() geometry, radius r.
bool in_shape(tag_shape shape, pt2 d, float r) {
    constexpr float k_pi = 3.14159265f;
    float const t = std::max(1.f, r * 0.3f);   // stroke for outline shapes
    auto ngon = [&](float rad, int n) {        // ImGui's AddNgonFilled: a vertex at angle 0
        pt2 v[6];
        for (int i = 0; i < n; ++i)
            v[i] = { std::cos(2 * k_pi * i / n) * rad, std::sin(2 * k_pi * i / n) * rad };
        return in_polygon(d, v, n);
    };
    switch (shape) {
        case tag_shape::none:    return false;
        case tag_shape::circle:  return d.x * d.x + d.y * d.y <= r * r;
        case tag_shape::ring:    return std::fabs(std::sqrt(d.x * d.x + d.y * d.y) - (r - t * 0.5f)) <= t * 0.5f;
        case tag_shape::square:  return std::fabs(d.x) <= r * 0.85f && std::fabs(d.y) <= r * 0.85f;
        case tag_shape::diamond: return ngon(r * 1.1f, 4);
        case tag_shape::hexagon: return ngon(r, 6);
        case tag_shape::triangle: {
            pt2 v[3] = { { 0, -r }, { r * 0.95f, r * 0.75f }, { -r * 0.95f, r * 0.75f } };
            return in_polygon(d, v, 3);
        }
        case tag_shape::cross: {
            float k = r * 0.75f;
            return seg_dist(d, { -k, -k }, { k, k }) <= t * 0.5f ||
                   seg_dist(d, { -k, k }, { k, -k }) <= t * 0.5f;
        }
        case tag_shape::star: {
            pt2 v[10];
            for (int i = 0; i < 10; ++i) {
                float a = -k_pi / 2 + i * k_pi / 5, rr = (i % 2 == 0) ? r * 1.1f : r * 0.45f;
                v[i] = { std::cos(a) * rr, std::sin(a) * rr };
            }
            return in_polygon(d, v, 10);
        }
    }
    return false;
}

struct sheet {
    int w{0}, h{0};
    std::unique_ptr<uint8_t, void (*)(void*)> px{nullptr, stbi_image_free};
};

}  // namespace

// The 30 value ids a tag cell can hold (bits 1..30)
constexpr int k_values = 30;

struct painter::impl {
    project_config             cfg;
    std::map<std::string, sheet> sheets;
    // tag layer -> value id -> its fill color, as the debugger picks it
    std::map<std::string, std::array<rgba, k_values>> fills;
    // grid of number -> the values it has held in the levels painted so far:
    // a ramp's range only widens over a run (spec B.8)
    mutable std::map<std::string, value_range> ranges;
    int                        cell{8};
};

painter::painter() = default;
painter::painter(painter&&) noexcept = default;
painter& painter::operator=(painter&&) noexcept = default;
painter::~painter() = default;

std::string painter::setup(level const& lv, std::string const& ls_path, int scale,
                           std::vector<layer_view> const& views, directive_set const& dirs) {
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

    // a @ramp this tool does not know: a colour per value (spec B.8), noted
    for (auto const& lc : cfg.layers) {
        std::string const& name = lc.ramp_name();
        if (!name.empty() && name != "none" && !cfg.find_ramp(name))
            std::fprintf(stderr, "%s: note: no ramp '%s' for grid '%s'; a colour per value\n",
                         ls_path.c_str(), name.c_str(), lc.name.c_str());
    }

    // Each tag layer's fill colors, by value id, as the debugger's tag_color()
    // picks them: the user's color from the sidecar (saved by value name, or
    // by slot index in old sidecars), else the script's @color, else the
    // dark-theme palette
    for (int i = 0; i < lv.layer_count(); ++i) {
        grid g = lv.layer(i);
        std::string tag = g.tagName();
        if (tag.empty()) continue;
        auto saved = cfg.tag_colors.find(tag);
        auto& fill = p->fills[lv.layer_name(i)];
        for (int vid = 0; vid < k_values; ++vid) {
            fill[vid] = k_palette[vid % 12];
            std::string value = g.valueName(1 << (vid + 1));
            if (value.empty()) continue;
            if (auto d = dirs.find("color", directive_target::tag_value, tag, value)) {
                uint32_t rgb = (uint32_t)d->number;
                fill[vid] = { (uint8_t)(rgb >> 16), (uint8_t)(rgb >> 8), (uint8_t)rgb, 255 };
            }
            if (saved != cfg.tag_colors.end()) {
                auto it = saved->second.find(value);
                if (it == saved->second.end()) it = saved->second.find(std::to_string(vid));
                if (it != saved->second.end()) fill[vid] = from_abgr(it->second);
            }
        }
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

    // The values of each grid of number so far, this level included
    for (int i = 0; i < lv.layer_count(); ++i) {
        grid g = lv.layer(i);
        if (!g.is_number()) continue;
        value_range& r = impl_->ranges[lv.layer_name(i)];
        for (int cy = 0; cy < lv.height(); ++cy)
            for (int cx = 0; cx < lv.width(); ++cx)
                if (!g.is_empty(cx, cy)) r.widen(g.at(cx, cy));
    }

    // Draw order (spec B.8): the views that colour whole cells, then the
    // marks, each group in declaration order. Each corner grid takes the next
    // corner, as in the debugger.
    auto rank = [](layer_mode m) {
        switch (m) {
            case layer_mode::color: case layer_mode::tile: return 0;
            case layer_mode::border: return 2;
            default: return 1;
        }
    };
    std::vector<size_t> order(cfg.layers.size());
    std::vector<int> corner_slot(cfg.layers.size(), 0);
    for (size_t li = 0, n = 0; li < cfg.layers.size(); ++li) {
        order[li] = li;
        if (cfg.layers[li].mode == layer_mode::corner) corner_slot[li] = (int)(n++ % 4);
    }
    std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
        return rank(cfg.layers[a].mode) < rank(cfg.layers[b].mode);
    });

    for (size_t li : order) {
        auto const& lc = cfg.layers[li];
        if (!lc.visible || lc.opacity <= 0.f) continue;
        layer_mode const mode = lc.mode;
        if (mode != layer_mode::tile && mode != layer_mode::color &&
            mode != layer_mode::corner && mode != layer_mode::shape)
            continue;   // text needs a font; border is not drawn here
        grid g = lv[lc.name];
        tileset_config const* ts = mode == layer_mode::tile ? cfg.find_tileset(lc.tileset_name()) : nullptr;
        sheet const* sh = ts ? &impl_->sheets.at(ts->name) : nullptr;
        int per_row = sh ? std::max(1, (sh->w - ts->x) / ts->tile_w) : 1;   // from the origin
        // A tile larger than the cell (ts->cell set) keeps the sheet's scale,
        // bottom-centred on its cell, over the neighbours; else it fills the cell.
        int dw = cell, dh = cell;
        if (ts && ts->cell > 0) { dw = cell * ts->tile_w / ts->cell; dh = cell * ts->tile_h / ts->cell; }

        // A grid of number on its gradient (spec B.8 @ramp), else a colour per value
        ramp_config const* rp = g.is_number() ? cfg.layer_ramp(lc) : nullptr;
        value_range const& rr = impl_->ranges[lc.name];
        auto fill = impl_->fills.find(lc.name);
        // a tag layer's shapes, by value id
        std::unordered_map<int, tag_shape> const* shapes = nullptr;
        if (mode == layer_mode::shape && !g.is_number()) {
            auto it = cfg.tag_shapes.find(g.tagName());
            if (it != cfg.tag_shapes.end()) shapes = &it->second;
        }
        // corner leg and marker radius, in pixels
        float const leg = cell * (lc.corner == corner_size::tiny  ? 0.18f
                                : lc.corner == corner_size::small ? 0.28f : 0.40f);
        float const rad = cell * 0.36f;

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
                    continue;
                }
                // the value's colour and id (a tag cell's first value)
                int vid = g.is_number() ? v : mask_to_vid(v);
                if (vid < 0 && !g.is_number()) continue;
                rgba c = rp            ? from_abgr(rp->at(rr.t(v)))
                       : g.is_number() ? number_color(v)
                       : fill != impl_->fills.end() ? fill->second[vid % k_values]
                                                    : k_palette[vid % 12];
                // which pixels of the cell it covers
                tag_shape shape = tag_shape::none;
                if (mode == layer_mode::shape) {
                    shape = default_shape(vid);
                    if (shapes)
                        if (auto f = shapes->find(vid); f != shapes->end()) shape = f->second;
                }
                int const slot = corner_slot[li];
                auto covers = [&](int x, int y) {
                    float px = x + 0.5f, py = y + 0.5f;   // the pixel's centre in the cell
                    switch (mode) {
                        case layer_mode::corner: {
                            float ux = (slot == 1 || slot == 2) ? cell - px : px;
                            float uy = (slot >= 2) ? cell - py : py;
                            return ux + uy <= leg;
                        }
                        case layer_mode::shape:
                            return in_shape(shape, { px - cell * 0.5f, py - cell * 0.5f }, rad);
                        default:
                            return true;
                    }
                };
                for (int y = std::max(0, -y0); y < cell && y0 + y < H; ++y)
                    for (int x = std::max(0, -x0); x < cell && x0 + x < W; ++x)
                        if (covers(x, y)) blend(x0 + x, y0 + y, c, lc.opacity);
            }
    }
}

std::string render_png(level const& lv, std::string const& ls_path,
                       std::string const& out_path, int scale,
                       std::vector<layer_view> const& views, directive_set const& dirs) {
    painter pt;
    if (auto err = pt.setup(lv, ls_path, scale, views, dirs); !err.empty()) return err;
    int W = lv.width() * pt.cell_px(), H = lv.height() * pt.cell_px();
    if (W == 0 || H == 0) return "the level is empty";
    std::vector<uint8_t> img;
    pt.paint(lv, img, W, H);
    if (!stbi_write_png(out_path.c_str(), W, H, 4, img.data(), W * 4))
        return "cannot write '" + out_path + "'";
    return "";
}

}  // namespace ls
