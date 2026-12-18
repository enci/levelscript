#pragma once
#include "ast.hpp"
#include "directives.hpp"
#include "ls.hpp"
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace ls {

struct gif_options {
    int fps{30};        // ticks per second of the playback clock @hold counts in
    int scale{1};       // as render_png's
    int end_hold{60};   // ticks the finished level stays before the loop restarts
    bool speedup{true}; // statements with no @speed speed up as they play, as in
                        // the lab; false: one change per tick, as in the debugger
};

struct gif_stats {
    int    frames{0};    // frames written, after merging identical ones
    long   ticks{0};     // the play-through's length in clock ticks
    double seconds{0};
};

// Record a play-through of `entry` as an animated GIF, paced as the tools play
// it: one visible change per tick of the playback clock (more and more per
// tick under opt.speedup, as the lab does), or as the statements' @speed says
// (spec B.5), each finished statement's result kept for its @hold ticks (B.6). Frames are composited like render_png's.
// `ast` is the script's merged closure (for the sequences the pacing walks),
// `dirs` its directives (pacing and the grids' starting @views).
// Returns "" on success, else an error message.
std::string render_gif(generator const& gen, int entry, uint64_t seed,
                       std::vector<std::pair<std::string, int>> const& params,
                       std::string const& ls_path, directive_set const& dirs,
                       ast_file const& ast, std::string const& out_path,
                       gif_options const& opt, gif_stats* stats = nullptr);

}  // namespace ls
