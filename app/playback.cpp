#include "playback.hpp"
#include "sema.hpp"
#include <algorithm>
#include <climits>
#include <cstdint>

namespace ls {

bool same_frames(std::vector<stmt_frame> const& a, std::vector<stmt_frame> const& b, size_t n) {
    if (a.size() < n || b.size() < n) return false;
    for (size_t k = 0; k < n; ++k)
        if (a[k].index != b[k].index || a[k].iteration != b[k].iteration ||
            a[k].attempt != b[k].attempt)
            return false;
    return true;
}

std::optional<int> speed_pace(directive_set const& dirs, ast_file const& ast,
                              std::string const& entry, std::vector<stmt_frame> const& st,
                              size_t& depth) {
    std::string seq = entry;   // the sequence frame k is in
    std::optional<int> pace;
    for (size_t k = 0; k < st.size(); ++k) {
        if (auto d = dirs.find("speed", directive_target::statement, seq, "", st[k].index)) {
            pace  = d->negative ? -(int)d->number : (int)d->number;
            depth = k;
        }
        auto const* sq = lookup(ast.sequences, seq);
        if (!sq || st[k].index < 0 || st[k].index >= (int)sq->stmts.size()) break;
        seq = sq->stmts[(size_t)st[k].index].rule_name.text;
    }
    return pace;
}

int play_hold(directive_set const& dirs, ast_file const& ast, std::string const& entry,
              std::vector<stmt_frame> const& left, std::vector<stmt_frame> const& entered) {
    std::string seq = entry;   // the sequence frame k is in
    uint64_t hold = 0;
    for (size_t k = 0; k < left.size(); ++k) {
        if (!same_frames(left, entered, k + 1))
            if (auto d = dirs.find("hold", directive_target::statement, seq, "", left[k].index))
                hold = std::max(hold, d->number);
        auto const* sq = lookup(ast.sequences, seq);
        if (!sq || left[k].index < 0 || left[k].index >= (int)sq->stmts.size()) break;
        seq = sq->stmts[(size_t)left[k].index].rule_name.text;
    }
    return (int)std::min<uint64_t>(hold, INT_MAX);
}

}  // namespace ls
