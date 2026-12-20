#include "render_gif.hpp"
#include "playback.hpp"
#include "render_png.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <unordered_map>

namespace ls {

namespace {

// ── GIF89a writer ────────────────────────────────────────────────────────────
//
// Looping, one image per frame. Each frame stores only the rectangle that
// changed since the frame before, with its unchanged pixels transparent, over
// a frame left in place (disposal 1). Colors come from a local table per
// frame: exact while the rectangle has at most 255, else a 6x7x6 cube.

class gif_writer {
public:
    ~gif_writer() { if (f_) std::fclose(f_); }

    bool open(std::string const& path, int W, int H) {
        f_ = std::fopen(path.c_str(), "wb");
        if (!f_) return false;
        W_ = W; H_ = H;
        put("GIF89a", 6);
        u16(W); u16(H);
        byte(0x70);   // no global table, 8-bit color resolution
        byte(0); byte(0);
        // NETSCAPE2.0: loop forever
        byte(0x21); byte(0xFF); byte(11); put("NETSCAPE2.0", 11);
        byte(3); byte(1); u16(0); byte(0);
        return true;
    }

    // A W x H RGBA canvas shown for `cs` hundredths of a second. A frame the
    // same as the one before only lengthens it.
    void frame(std::vector<uint8_t> const& rgba, int cs) {
        if (has_pending_ && rgba == pending_) { pending_cs_ += cs; return; }
        flush_pending();
        pending_ = rgba;
        pending_cs_ = cs;
        has_pending_ = true;
    }

    // Writes the last frame and the trailer. False if a write failed.
    bool close() {
        flush_pending();
        byte(0x3B);
        bool ok = !std::ferror(f_);
        ok = std::fclose(f_) == 0 && ok;
        f_ = nullptr;
        return ok;
    }

    int frames() const { return frames_; }

private:
    std::FILE*           f_{nullptr};
    int                  W_{0}, H_{0};
    std::vector<uint8_t> shown_;     // the canvas as the last written frame left it
    std::vector<uint8_t> pending_;   // the frame waiting for its full delay
    long                 pending_cs_{0};
    bool                 has_pending_{false};
    int                  frames_{0};

    void put(void const* p, size_t n) { std::fwrite(p, 1, n, f_); }
    void byte(int b) { std::fputc(b & 0xFF, f_); }
    void u16(int v) { byte(v); byte(v >> 8); }

    static uint32_t px(std::vector<uint8_t> const& c, size_t i) {
        return (uint32_t)c[i * 4] | (uint32_t)c[i * 4 + 1] << 8 | (uint32_t)c[i * 4 + 2] << 16;
    }

    void flush_pending() {
        if (!has_pending_) return;
        has_pending_ = false;
        std::vector<uint8_t> const& cur = pending_;
        bool first = shown_.empty();

        // The rectangle that changed (the whole canvas for the first frame)
        int x0 = 0, y0 = 0, x1 = W_ - 1, y1 = H_ - 1;
        if (!first) {
            x0 = W_; y0 = H_; x1 = -1; y1 = -1;
            for (int y = 0; y < H_; ++y)
                for (int x = 0; x < W_; ++x) {
                    size_t i = (size_t)y * W_ + x;
                    if (px(cur, i) == px(shown_, i)) continue;
                    x0 = std::min(x0, x); x1 = std::max(x1, x);
                    y0 = std::min(y0, y); y1 = std::max(y1, y);
                }
            if (x1 < 0) { x0 = y0 = x1 = y1 = 0; }   // only a longer hold: one pixel
        }
        int w = x1 - x0 + 1, h = y1 - y0 + 1;

        // Colors: index 0 is transparent (unchanged pixels), then exact or the cube
        std::unordered_map<uint32_t, uint8_t> index;
        std::vector<uint32_t> table{0};
        bool exact = true;
        for (int y = y0; y <= y1 && exact; ++y)
            for (int x = x0; x <= x1; ++x) {
                size_t i = (size_t)y * W_ + x;
                uint32_t c = px(cur, i);
                if (!first && c == px(shown_, i)) continue;
                if (index.count(c)) continue;
                if (table.size() == 256) { exact = false; break; }
                index.emplace(c, (uint8_t)table.size());
                table.push_back(c);
            }
        if (!exact) {
            table.assign(1, 0);
            for (int r = 0; r < 6; ++r)
                for (int g = 0; g < 7; ++g)
                    for (int b = 0; b < 6; ++b)
                        table.push_back((uint32_t)(r * 255 / 5) | (uint32_t)(g * 255 / 6) << 8 |
                                        (uint32_t)(b * 255 / 5) << 16);
        }
        auto lookup = [&](uint32_t c) -> uint8_t {
            if (exact) return index.at(c);
            int r = (int)(c & 0xFF), g = (int)(c >> 8 & 0xFF), b = (int)(c >> 16 & 0xFF);
            return (uint8_t)(1 + ((r * 5 + 127) / 255) * 42 + ((g * 6 + 127) / 255) * 6 +
                             (b * 5 + 127) / 255);
        };

        std::vector<uint8_t> idx((size_t)w * h);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                size_t i = (size_t)(y0 + y) * W_ + (x0 + x);
                uint32_t c = px(cur, i);
                idx[(size_t)y * w + x] = !first && c == px(shown_, i) ? 0 : lookup(c);
            }

        int bits = 1;
        while ((1u << bits) < table.size()) ++bits;

        // Graphic control: leave in place, transparent index 0, the delay
        int cs = (int)std::clamp<long>(pending_cs_, 2, 65535);
        byte(0x21); byte(0xF9); byte(4);
        byte(0x04 | 0x01); u16(cs); byte(0); byte(0);
        // Image descriptor with its local table
        byte(0x2C); u16(x0); u16(y0); u16(w); u16(h);
        byte(0x80 | (bits - 1));
        for (size_t k = 0; k < (1u << bits); ++k) {
            uint32_t c = k < table.size() ? table[k] : 0;
            byte((int)(c & 0xFF)); byte((int)(c >> 8)); byte((int)(c >> 16));
        }
        lzw(idx, std::max(2, bits));

        shown_ = cur;
        ++frames_;
    }

    // The image data: LZW codes packed LSB first, in sub-blocks of 255 bytes.
    void lzw(std::vector<uint8_t> const& idx, int min_bits) {
        byte(min_bits);
        std::vector<uint8_t> block;
        uint32_t acc = 0;
        int      nacc = 0;
        auto emit = [&](int code, int size) {
            acc |= (uint32_t)code << nacc;
            nacc += size;
            while (nacc >= 8) {
                block.push_back((uint8_t)(acc & 0xFF));
                acc >>= 8;
                nacc -= 8;
                if (block.size() == 255) { byte(255); put(block.data(), 255); block.clear(); }
            }
        };
        int const clear = 1 << min_bits, eoi = clear + 1;
        int next = eoi + 1, size = min_bits + 1;
        std::unordered_map<uint32_t, int> dict;
        emit(clear, size);
        int prefix = idx[0];
        for (size_t i = 1; i < idx.size(); ++i) {
            uint32_t key = (uint32_t)prefix << 8 | idx[i];
            auto it = dict.find(key);
            if (it != dict.end()) { prefix = it->second; continue; }
            emit(prefix, size);
            if (next < 4095) {
                dict.emplace(key, next++);
                // the decoder, an entry behind, widens once it has made this one
                if (next == (1 << size) + 1 && size < 12) ++size;
            } else {
                emit(clear, size);
                dict.clear();
                next = eoi + 1;
                size = min_bits + 1;
            }
            prefix = idx[i];
        }
        emit(prefix, size);
        emit(eoi, size);
        if (nacc > 0) emit(0, 8 - nacc);
        if (!block.empty()) { byte((int)block.size()); put(block.data(), block.size()); }
        byte(0);
    }
};

}  // namespace

std::string render_gif(generator const& gen, int entry, uint64_t seed,
                       std::vector<std::pair<std::string, int>> const& params,
                       std::string const& ls_path, directive_set const& dirs,
                       ast_file const& ast, std::string const& out_path,
                       gif_options const& opt, gif_stats* stats) {
    std::string const entry_name = gen.sequence_name(entry);

    // ── the play-through, as the debugger's Play paces it ──
    // One shot per visible change, each with the tick it appears on.
    struct shot { level lv; long start; };
    std::vector<shot> shots;
    long now = 0;

    auto r = gen.run(entry, seed, step_mode::application, observe::on, params);
    r.stop_at_begin(true);
    bool done = false;
    int  hold = 0;                              // ticks the current shot is held (@hold)
    int  apps = 0;                              // applications of the leaf statement
    bool changed = false;                       // something visible since the last shot
    std::vector<stmt_frame> counted;            // the leaf statement `apps` counts
    std::vector<stmt_frame> entered, left;      // see debug_run::entered/left

    auto advance = [&] {
        if (!r.step()) { done = true; return false; }
        auto st    = r.stmt_stack();
        bool begin = r.at_statement_begin();
        bool end   = !begin && r.at_statement_boundary();
        bool app   = !begin && !end;
        if (begin) { left = std::move(entered); entered = st; }
        if (!(st.size() == counted.size() && same_frames(st, counted, st.size()))) {
            counted = st;
            apps = 0;
        }
        if (app) { ++apps; changed = true; }
        if (end && apps == 0) changed = true;   // an operation changes the grid at its end
        return true;
    };
    // After an advance: at a begin, the hold of the statements it ended
    auto held = [&] {
        if (r.at_statement_begin()) hold = play_hold(dirs, ast, entry_name, left, entered);
        return hold > 0;
    };
    auto shoot = [&] { shots.push_back({ r.snapshot(), now }); changed = false; };

    // Advance to the next visible change. False when the tick must end
    // there: the run is done, a finished statement's @hold starts, or - once
    // `cut` and something changed this tick - a statement with its own @speed
    // begins, which takes over from the next tick.
    auto one_change = [&](bool cut) {
        for (;;) {
            if (!advance() || held()) return false;
            if (r.at_statement_begin()) {
                size_t d = 0;
                if (cut && changed && speed_pace(dirs, ast, entry_name, r.stmt_stack(), d))
                    return false;
                continue;
            }
            if (r.at_statement_boundary() && apps > 0) continue;
            return true;
        }
    };

    long   waited = 0;   // ticks spent in @hold and @speed=-N waits: no speed-up for them
    double budget = 0;   // changes owed under the speed-up, carried between ticks
    shoot();
    while (!done) {
        if (hold > 0) { now += hold; waited += hold; hold = 0; continue; }
        size_t depth = 0;
        auto   st    = r.stmt_stack();
        auto   pace  = speed_pace(dirs, ast, entry_name, st, depth);
        if (pace && *pace >= 0) {
            // @speed=N: N steps this tick; @speed=0: the whole statement.
            // Stops early once the run leaves the statement that set the pace.
            for (int i = 0; *pace == 0 || i < *pace; ++i) {
                if (!advance() || held()) break;
                if (!same_frames(r.stmt_stack(), st, depth + 1)) break;
            }
            if (changed || done) { ++now; shoot(); }
        } else if (pace) {
            // @speed=-N: one visible change every N ticks. A statement's
            // begin, and the end of one that applied something, change nothing
            // on screen, so they pass with the next event.
            now += -*pace;
            waited += -*pace - 1;
            one_change(false);
            shoot();
        } else {
            // No @speed: one visible change per tick, as the debugger plays;
            // unless steady, more per tick the longer it plays, as the lab
            // does (docs/js/ls-view.js), so long runs still finish in seconds.
            long n = 1;
            if (opt.speedup) {
                double ms = (double)(now - waited) * 1000.0 / opt.fps;
                budget += 1.0 + std::floor(std::pow(ms / 700.0, 2.2));
                n = (long)std::floor(budget);
                budget -= (double)n;
            }
            ++now;
            for (long i = 0; i < n; ++i)
                if (!one_change(opt.speedup)) { budget = 0; break; }   // the rest isn't owed onward
            shoot();
        }
    }
    // The end: the finished level stays for --end-hold, or the @hold of the
    // statements the run ended in, whichever is longer (no begin follows them)
    long const end = now + std::max({ 1, opt.end_hold, play_hold(dirs, ast, entry_name, entered, {}) });

    // ── frames ──
    painter pt;
    if (auto err = pt.setup(shots.back().lv, ls_path, opt.scale,
                            [&] {
                                std::vector<std::pair<std::string, bool>> grids;
                                level const& lv = shots.back().lv;
                                for (int i = 0; i < lv.layer_count(); ++i)
                                    grids.emplace_back(lv.layer_name(i), lv.layer(i).is_number());
                                return project_config::views_of(dirs, grids);
                            }(), dirs);
        !err.empty())
        return err;
    // The canvas fits the largest the level gets (resize, pad and trim change
    // it); a smaller level sits in its middle, as in the debugger's grid pane,
    // so pad() grows it in place
    int cw = 0, ch = 0;
    for (auto const& s : shots) { cw = std::max(cw, s.lv.width()); ch = std::max(ch, s.lv.height()); }
    int W = cw * pt.cell_px(), H = ch * pt.cell_px();
    if (W == 0 || H == 0) return "the level is empty";
    if (W > 65535 || H > 65535) return "the level is too large for a GIF";

    gif_writer gw;
    if (!gw.open(out_path, W, H)) return "cannot write '" + out_path + "'";
    // Delays in whole hundredths, rounded from the running time so they don't drift
    auto cs_at = [&](long tick) { return (long)std::llround((double)tick * 100.0 / opt.fps); };
    std::vector<uint8_t> canvas;
    for (size_t k = 0; k < shots.size(); ++k) {
        long until = k + 1 < shots.size() ? shots[k + 1].start : end;
        long cs = cs_at(until) - cs_at(shots[k].start);
        int ox = (cw - shots[k].lv.width()) / 2 * pt.cell_px();
        int oy = (ch - shots[k].lv.height()) / 2 * pt.cell_px();
        pt.paint(shots[k].lv, canvas, W, H, ox, oy);
        gw.frame(canvas, (int)std::min<long>(cs, 1 << 30));
    }
    if (!gw.close()) return "cannot write '" + out_path + "'";

    if (stats) {
        stats->frames  = gw.frames();
        stats->ticks   = end;
        stats->seconds = (double)end / opt.fps;
    }
    return "";
}

}  // namespace ls
