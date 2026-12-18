#pragma once
#include "ast.hpp"
#include "directives.hpp"
#include "ls.hpp"
#include <optional>
#include <string>
#include <vector>

// Play pacing (spec B.5 @speed, B.6 @hold), shared by the debugger's Play and
// `levelscript --gif`. Both walk a run's statement stack from the entry
// sequence down through the sequences it applies.

namespace ls {

// Whether two statement stacks agree on their first `n` frames.
bool same_frames(std::vector<stmt_frame> const& a, std::vector<stmt_frame> const& b, size_t n);

// The @speed pace at the run's position (spec B.5): the innermost statement on
// the stack with one - a sequence application's covers its body. `depth` is
// that statement's frame. Empty: none; the tool's default pacing. Negative:
// -N, one visible change every N play ticks.
std::optional<int> speed_pace(directive_set const& dirs, ast_file const& ast,
                              std::string const& entry, std::vector<stmt_frame> const& st,
                              size_t& depth);

// The @hold at a statement's begin (spec B.6): the largest of the statements
// that finished since the last begin - those of `left` that `entered` is not
// in. 0: none.
int play_hold(directive_set const& dirs, ast_file const& ast, std::string const& entry,
              std::vector<stmt_frame> const& left, std::vector<stmt_frame> const& entered);

}  // namespace ls
