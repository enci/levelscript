#include "machine.hpp"
#include <algorithm>
#include <limits>
#include <queue>
#include <set>
#include <tuple>

namespace ls::internal {

machine::machine(std::shared_ptr<compiled const> prog, uint64_t seed, int entry,
                 std::function<void(std::string const&)> warn)
    : prog_(std::move(prog)), entry_(entry), warn_(std::move(warn)), rng_(seed) {
    grids_.resize(prog_->layers.size());
    for (int i = 0; i < (int)grids_.size(); ++i)
        grids_[i].is_number = prog_->layers[i].tag_id < 0;
    params_.assign(prog_->param_names.size(), 0);
    param_supplied_.assign(prog_->param_names.size(), 0);
    graphs_.resize(prog_->graphs.size());
    selections_.resize(prog_->selectors.size());
    counts_.resize(prog_->selectors.size());
}

void machine::warn(std::string msg) const {
    if (!warn_) return;
    auto const& labels = prog_->module_labels;
    std::string file = stmt_loc_.mod >= 0 && stmt_loc_.mod < (int)labels.size()
                     ? labels[(size_t)stmt_loc_.mod] : "";
    warn_(diagnostic{false, file, stmt_loc_.line, stmt_loc_.col,
                     stmt_loc_.end_line, stmt_loc_.end_col, std::move(msg)}.format());
}

void machine::set_param(std::string const& name, long long value) {
    int id = prog_->param_id(name);
    if (id < 0) return;   // unknown names are ignored
    params_[id] = value;
    param_supplied_[id] = 1;
}

void machine::bind_params() {
    for (auto const& se : prog_->startup_exprs) {
        if (se.is_default && param_supplied_[se.param]) continue;
        params_[se.param] = eval(se.expr, 0, 0);
    }
}

// The pure operators (neg .. mod_) over already-evaluated operands; unused
// operands are 0.
static long long ce_pure(ce_kind k, long long a, long long b, long long c) {
    // Arithmetic saturates to 32 bits. Operands are 32-bit numbers or the
    // empty sentinel, which counts as 0, so no 64-bit step can overflow.
    auto sat = [](long long v) { return std::clamp<long long>(v, INT32_MIN, INT32_MAX); };
    auto n   = [](long long v) { return v == num_empty ? 0 : v; };
    switch (k) {
    case ce_kind::neg:    return sat(-n(a));
    case ce_kind::not_:   return a == 0;
    case ce_kind::add:    return sat(n(a) + n(b));
    case ce_kind::sub:    return sat(n(a) - n(b));
    case ce_kind::mul:    return sat(n(a) * n(b));
    case ce_kind::div_:   return b == 0 ? 0 : sat(n(a) / n(b));   // n / 0 == 0
    case ce_kind::lt:     return a <  b;
    case ce_kind::le:     return a <= b;
    case ce_kind::gt:     return a >  b;
    case ce_kind::ge:     return a >= b;
    case ce_kind::eq:     return a == b;
    case ce_kind::ne:     return a != b;
    case ce_kind::and_:   return a != 0 && b != 0;
    case ce_kind::or_:    return a != 0 || b != 0;
    case ce_kind::bit_or: return a | b;
    case ce_kind::is_:    return (a & b) != 0;
    case ce_kind::if_:    return a != 0 ? b : c;
    case ce_kind::min_:   return a < b ? a : b;
    case ce_kind::max_:   return a > b ? a : b;
    case ce_kind::abs_:   return sat(n(a) < 0 ? -n(a) : n(a));
    case ce_kind::clamp_: return std::max(b, std::min(a, c));
    case ce_kind::mod_: {  // floored: the result takes the divisor's sign; n mod 0 == 0
        if (b == 0) return 0;
        long long r = a % b;   // 32-bit operands, so INT_MIN % -1 is safe here
        return r != 0 && (r < 0) != (b < 0) ? r + b : r;
    }
    default:              return 0;   // leaves and random_: not pure operators
    }
}

// ── expression evaluation — total, deterministic per seed ────────────────────

long long machine::eval(int idx, int x, int y) {
    auto const& e = prog_->exprs[idx];
    auto w32 = [](long long v) { return (long long)(int32_t)v; };

    switch (e.kind) {
    case ce_kind::int_lit:
    case ce_kind::mask_lit: return e.val;
    case ce_kind::pos_x:    return x;
    case ce_kind::pos_y:    return y;
    case ce_kind::width:    return cols_;
    case ce_kind::height:   return rows_;
    case ce_kind::param_read:
        return e.ref >= 0 && e.ref < (int)params_.size() ? params_[e.ref] : 0;
    case ce_kind::grid_read: {
        if (e.ref < 0 || e.ref >= (int)grids_.size()) return 0;
        grid_state const& g = grids_[e.ref];
        if (y < 0 || y >= g.rows || x < 0 || x >= g.cols) return 0;
        int64_t raw = g.get(y, x);   // the snapshot (front buffer)
        if (g.is_number && raw == num_empty) return 0;   // empty number reads as 0
        return raw;
    }
    case ce_kind::var_read:
        return cur_pair_ ? var_value(*cur_pair_, e.ref, anchor_row_, anchor_col_) : 0;
    case ce_kind::arg_read:
        return args_ && e.ref >= 0 && e.ref < (int)args_->size() ? (*args_)[(size_t)e.ref] : 0;
    case ce_kind::is_empty:
    case ce_kind::is_not_empty: {
        bool empty = true;
        if (e.ref >= 0 && e.ref < (int)grids_.size()) {
            grid_state const& g = grids_[e.ref];
            if (y >= 0 && y < g.rows && x >= 0 && x < g.cols) {
                int64_t raw = g.get(y, x);   // raw — no number→0 coercion
                empty = e.val ? (raw == num_empty) : ((raw & 0x1) != 0);
            }
        }
        return (e.kind == ce_kind::is_empty) == empty ? 1 : 0;
    }
    case ce_kind::has: {
        if (e.ref < 0 || e.ref >= (int)grids_.size()) return 0;
        grid_state const& g = grids_[e.ref];
        if (y < 0 || y >= g.rows || x < 0 || x >= g.cols) return 0;
        return (g.get(y, x) & e.val) != 0;
    }
    case ce_kind::degree_:
    case ce_kind::size_:
    case ce_kind::distance_:
    case ce_kind::neighbors_:
    case ce_kind::adjacent_:
    case ce_kind::reachable_:
    case ce_kind::contact_:
    case ce_kind::value_:
    case ce_kind::count_:
    case ce_kind::some_:
    case ce_kind::farthest_:
        return eval_graph(e, x, y);
    case ce_kind::cell_attr_: return eval_cell_attr(e, x, y);
    case ce_kind::region_:    return eval_region(e, x, y);
    case ce_kind::gcount_:    return eval_count((int)e.val);
    case ce_kind::gnodes_:    return graph(e.ref).node_count();
    case ce_kind::gedges_: {   // the adjacency sets hold each edge twice
        graph_data const& g = graph(e.ref);
        long long ends = 0;
        for (auto const& a : g.adj) ends += (long long)a.size();
        return ends / 2;
    }
    case ce_kind::and_: return eval(e.a, x, y) != 0 && eval(e.b, x, y) != 0;   // lazy
    case ce_kind::or_:  return eval(e.a, x, y) != 0 || eval(e.b, x, y) != 0;
    case ce_kind::compl_: return e.val & ~eval(e.a, x, y);
    case ce_kind::random_: {   // inclusive [lo, hi]; exactly one draw per call
        auto lo = eval(e.a, x, y), hi = eval(e.b, x, y);
        // an empty range still draws once (uniform(1)) and yields lo
        uint64_t range = hi < lo ? 1 : (uint64_t)(hi - lo) + 1;
        return w32(lo + (long long)uniform(range));
    }
    default: {   // the pure operators; operands left to right (an eager `if`
                 // evaluates both branches)
        long long a = e.a >= 0 ? eval(e.a, x, y) : 0;
        long long b = e.b >= 0 ? eval(e.b, x, y) : 0;
        long long c = e.c >= 0 ? eval(e.c, x, y) : 0;
        return ce_pure(e.kind, a, b, c);
    }
    }
}

// ── graphs: extracted from the snapshot, cached until their inputs change ────

graph_data const& machine::graph(int id) {
    auto& c = graphs_[(size_t)id];
    auto const& g = prog_->graphs[(size_t)id];
    grid_state const& src = grids_[(size_t)g.source];
    if (c.version != src.version) {
        c.data = extract_graph(g, src.is_number, src.front, src.cols, src.rows);
        c.version = src.version;
        c.dist_to.clear();
        c.farthest.clear();
    }
    return c.data;
}

std::vector<int> const& machine::selection(int id, int sel, per_node what) {
    auto& c = selections_[(size_t)sel];
    auto const& s = prog_->selectors[(size_t)sel];
    grid_state const& src = grids_[(size_t)prog_->graphs[(size_t)id].source];
    grid_state const& sg  = grids_[(size_t)s.grid];
    int64_t val = selector_val(s);
    if (c.source_version == src.version && c.grid_version == sg.version && c.val == val)
        return c.per_node;
    c.source_version = src.version;
    c.grid_version   = sg.version;
    c.val            = val;

    graph_data const& g = graph(id);
    // per node: how many of its cells the selector matches; selected iff any
    std::vector<int> cells((size_t)g.node_count(), 0);
    for (size_t i = 0; i < g.node_of.size() && i < sg.front.size(); ++i) {
        int node = g.node_of[i];
        if (node < 0) continue;
        int64_t v = sg.front[i];
        if (sg.is_number ? (v == val) != s.ne : (v & val) != 0) ++cells[(size_t)node];
    }
    if (what == per_node::cells) {
        c.per_node = std::move(cells);
        return c.per_node;
    }
    auto picked = [&](int n) { return cells[(size_t)n] > 0; };
    bool distance = what == per_node::distance;
    c.per_node.assign((size_t)g.node_count(), distance ? -1 : 0);
    if (distance) {   // one breadth-first search from every selected node
        std::queue<int> q;
        for (int n = 0; n < g.node_count(); ++n)
            if (picked(n)) { c.per_node[(size_t)n] = 0; q.push(n); }
        while (!q.empty()) {
            int n = q.front();
            q.pop();
            for (int m : g.adj[(size_t)n])
                if (c.per_node[(size_t)m] < 0) {
                    c.per_node[(size_t)m] = c.per_node[(size_t)n] + 1;
                    q.push(m);
                }
        }
    } else {
        for (int n = 0; n < g.node_count(); ++n)
            for (int m : g.adj[(size_t)n]) c.per_node[(size_t)n] += picked(m);
    }
    return c.per_node;
}

// The distance from every node of graph `id` to node `from` (-1 =
// unreachable): one breadth-first search, cached until the graph changes.
// Adjacency is symmetric, so it is also the distance from `from`.
std::vector<int> const& machine::distances_to(int id, int from) {
    graph_data const& g = graph(id);
    auto& c = graphs_[(size_t)id];
    if (c.dist_to.size() != (size_t)g.node_count()) c.dist_to.assign((size_t)g.node_count(), {});
    auto& d = c.dist_to[(size_t)from];
    if (!d.empty()) return d;
    d.assign((size_t)g.node_count(), -1);
    std::queue<int> q;
    d[(size_t)from] = 0;
    q.push(from);
    while (!q.empty()) {
        int n = q.front();
        q.pop();
        for (int m : g.adj[(size_t)n])
            if (d[(size_t)m] < 0) {
                d[(size_t)m] = d[(size_t)n] + 1;
                q.push(m);
            }
    }
    return d;
}

int machine::farthest_from(int id, long long t_key, long long u_key) {
    graph_data const& g = graph(id);
    // a selector target goes stale with its grid as well as with the graph
    auto grid_version = [&](long long key) {
        return key >= 0 || key == every_node_key
                   ? 0 : grids_[(size_t)prog_->selectors[(size_t)~key].grid].version;
    };
    // a selector holding a parameter may select differently on each call
    auto param_sel = [&](long long key) {
        return key < 0 && key != every_node_key && prog_->selectors[(size_t)~key].expr >= 0;
    };
    auto& entry = graphs_[(size_t)id].farthest[{t_key, u_key}];
    uint64_t tv = grid_version(t_key), uv = grid_version(u_key);
    if (param_sel(t_key) || param_sel(u_key)) tv = uv = ~0ull;   // never cached
    else if (entry.t_version == tv && entry.u_version == uv) return entry.max;
    std::vector<int> dist = t_key >= 0 ? distances_to(id, (int)t_key)
                                       : selection(id, (int)~t_key, per_node::distance);
    std::vector<char> in_u((size_t)g.node_count(), 0);
    if (u_key == every_node_key) std::fill(in_u.begin(), in_u.end(), 1);
    else if (u_key >= 0) in_u[(size_t)u_key] = 1;
    else {
        auto const& cells = selection(id, (int)~u_key, per_node::cells);
        for (size_t m = 0; m < in_u.size(); ++m) in_u[m] = cells[m] > 0;
    }
    int max = -1;   // the whole graph, unreachable nodes of u left out
    for (size_t m = 0; m < in_u.size(); ++m)
        if (in_u[m] && dist[m] > max) max = dist[m];
    entry = {tv, uv, max};
    return max;
}

// A graph function: about its node argument, and its target (a node or a
// selector) where it takes one. Bound nodes always exist; an id out of range
// (a failed compile's stand-in) reads as 0.
long long machine::eval_graph(compiled_expr const& e, int x, int y) {
    graph_data const& g = graph(e.ref);
    long long node = eval(e.a, x, y);
    if (node < 0 || node >= g.node_count()) return 0;
    auto n = (size_t)node;
    long long target = -1;   // a node target
    if (e.b >= 0) {
        target = eval(e.b, x, y);
        if (target < 0 || target >= g.node_count()) return 0;
    }
    if (e.kind == ce_kind::farthest_) {
        bool every = e.c2 == farthest_every_node;
        long long set = every ? every_node_key
                      : e.c2 >= 0 ? ~(long long)e.c2 : e.c >= 0 ? eval(e.c, x, y) : -1;
        if (set >= g.node_count() || (target < 0 && e.val < 0) ||
            (set < 0 && e.c2 < 0 && !every))
            return 0;   // a failed compile's stand-in
        long long t_key = target >= 0 ? target : ~e.val;
        int max = farthest_from(e.ref, t_key, set);
        if (max < 0) return 0;   // t or u empty, or no node of u reachable
        bool in_u = every || (set >= 0 ? set == node
                                       : selection(e.ref, e.c2, per_node::cells)[n] > 0);
        int d = target >= 0 ? distances_to(e.ref, (int)target)[n]
                            : selection(e.ref, (int)e.val, per_node::distance)[n];
        return in_u && d == max;
    }
    switch (e.kind) {
    case ce_kind::degree_: return (long long)g.adj[n].size();
    case ce_kind::size_:   return g.sizes[n];
    case ce_kind::value_:  return g.values[n];
    case ce_kind::count_:
    case ce_kind::some_: {
        if (e.val < 0) return 0;   // a failed compile's stand-in
        int k = selection(e.ref, (int)e.val, per_node::cells)[n];
        return e.kind == ce_kind::count_ ? k : k > 0;
    }
    case ce_kind::neighbors_:
    case ce_kind::adjacent_: {
        long long k = 0;
        if (target >= 0)   // the adjacency sets are ascending
            k = std::binary_search(g.adj[n].begin(), g.adj[n].end(), (int)target);
        else if (e.val >= 0)
            k = selection(e.ref, (int)e.val, per_node::neighbors)[n];
        return e.kind == ce_kind::adjacent_ ? k > 0 : k;
    }
    case ce_kind::contact_: {   // 0 for the node itself and for nodes not adjacent
        auto const& adj = g.adj[n];
        auto it = std::lower_bound(adj.begin(), adj.end(), (int)target);
        if (target < 0 || it == adj.end() || *it != (int)target) return 0;
        return g.contact[n][(size_t)(it - adj.begin())];
    }
    default: {   // distance, reachable: unreachable is graph_unreachable
        int d = target >= 0 ? distances_to(e.ref, (int)target)[n]
              : e.val >= 0  ? selection(e.ref, (int)e.val, per_node::distance)[n] : -1;
        long long dist = d >= 0 ? d : graph_unreachable;
        return e.kind == ce_kind::reachable_ ? dist < graph_unreachable : dist;
    }
    }
}

// `map.size` at a cell: the node covering (x, y), or for an uncovered cell
// 0 (degree, size) or empty (value).
long long machine::eval_cell_attr(compiled_expr const& e, int x, int y) {
    graph_data const& g = graph(e.ref);
    int n = g.node_at(x, y);
    if (n < 0) {
        if (e.val != 2) return 0;
        return grids_[(size_t)prog_->graphs[(size_t)e.ref].source].is_number ? num_empty : tag_empty;
    }
    switch (e.val) {
    case 0:  return (long long)g.adj[(size_t)n].size();
    case 1:  return g.sizes[(size_t)n];
    default: return g.values[(size_t)n];
    }
}

// `n.g op b`: true iff the comparison holds at every cell of n's region in
// grid g. The other operand reads no region, so it is evaluated once.
long long machine::eval_region(compiled_expr const& e, int x, int y) {
    graph_data const& g = graph(e.ref);
    long long node = eval(e.a, x, y);
    if (node < 0 || node >= g.node_count() || e.c2 < 0) return 0;
    long long other = eval(e.b, x, y);
    grid_state const& grid = grids_[(size_t)e.c2];
    long long op = e.val & region_op_bits;
    bool complement = (e.val & region_complement) != 0;
    bool raw = (e.val & region_raw) != 0;
    int64_t universe = 0;
    if (complement) {
        int tag = prog_->layers[(size_t)e.c2].tag_id;
        universe = tag_empty;
        for (int i = 0; i < (int)prog_->tag_values[(size_t)tag].size(); ++i) universe |= tag_bit(i);
    }
    for (int const* c = g.region_begin((int)node); c != g.region_end((int)node); ++c) {
        long long v = grid.front[(size_t)*c];
        if (grid.is_number && v == num_empty && !raw) v = 0;   // empty reads as 0
        if (complement) v = universe & ~v;
        bool holds;
        switch (op) {
        case region_is: holds = (v & other) != 0; break;
        case region_eq: holds = v == other; break;
        case region_ne: holds = v != other; break;
        case region_lt: holds = v <  other; break;
        case region_le: holds = v <= other; break;
        case region_gt: holds = v >  other; break;
        default:        holds = v >= other; break;
        }
        if (!holds) return 0;
    }
    return 1;
}

// count(s): the cells of s's grid that match s, cached until the grid changes.
long long machine::eval_count(int sel) {
    if (sel < 0) return 0;   // a failed compile's stand-in
    auto const& s = prog_->selectors[(size_t)sel];
    grid_state const& g = grids_[(size_t)s.grid];
    auto& c = counts_[(size_t)sel];
    int64_t val = selector_val(s);
    if (c.version == g.version && c.val == val) return c.count;
    long long n = 0;
    for (int64_t v : g.front)
        n += g.is_number ? (v == val) != s.ne : (v & val) != 0;
    c = {g.version, val, n};
    return n;
}

// The one execution core. Statements run top to bottom; the mode algebra lives
// here and only here — batch generate(), progressive stepping, and observation
// all pull this coroutine.
//
//   scatter, everywhere — one frozen pass: collect, seeded-shuffle (+ `ordered`
//                 priority sort), apply non-conflicting matches to the back
//                 buffer under the write mask, swap. `P%` first sizes the
//                 applied set a full pass would make and keeps its prefix.
//   once, grow  — re-collect each application; each sees all prior writes.
//                 No mask. `grow` without a count runs to the fixpoint.
//   settle      — iterated batch sweeps until one changes nothing; the
//                 count unit is a sweep.
//
// Yields after every application and every completed statement — pullers
// filter to their granularity.
// A run binds the params, then applies the entry exactly as `once S` to the
// empty stack: one iteration of its body - no guard, no draw, no
// stability check. Its body statements are frame 0 of the statement stack.
sequence<step_event> machine::run() {
    if (entry_ < 0 || entry_ >= (int)prog_->sequences.size()) co_return;
    auto const& entry = prog_->sequences[(size_t)entry_];
    if (!entry.entry_error.empty()) {   // a parameter without a default
        stmt_loc_ = entry.loc;
        warn(entry.entry_error);
        co_return;
    }
    bind_params();   // defaults + derived, in canonical order — first draws

    // the entry's own parameters take their defaults, right after the params
    std::vector<long long> entry_frame((size_t)entry.nslots, 0);
    args_ = &entry_frame;
    for (auto const& a : entry.entry_args) entry_frame[(size_t)a.slot] = eval(a.expr, 0, 0);

    // A reset in the entry's body restarts the run from the empty stack.
    stack_state start;
    if (entry.has_reset) start = capture();
    auto sub = run_iteration(entry.stmts, 0, 0, 1, -1, &entry_frame,
                             entry.has_reset ? &start : nullptr);
    while (sub.next()) co_yield sub.value();
}

sequence<step_event> machine::run_iteration(std::vector<compiled_stmt> const& body, size_t depth,
                                            int it, int cap, int top,
                                            std::vector<long long> const* mine,
                                            stack_state const* start) {
    std::vector<int> fired(body.size(), 0);   // per reset; per iteration, not per attempt
    int attempt = 0;
    for (int j = 0; j < (int)body.size(); ++j) {
        auto const& bs = body[(size_t)j];
        int t = top < 0 ? j : top;
        frames_.resize(depth);
        frames_.push_back(frame{j, it, cap, attempt});

        if (bs.what == compiled_stmt::kind::reset) {
            // A false guard passes the reset; it is a step only when it fires.
            if (bs.guard >= 0 && eval(bs.guard, 0, 0) == 0) {
                co_yield step_event{step_event::kind::statement, t};
                continue;
            }
            int n = eval_count(bs);   // after the guard, like any count; -1 = unbounded
            if (n >= 0 && fired[(size_t)j] >= n) {
                warn("reset(" + std::to_string(n) + ") has used its " + std::to_string(n) +
                     (n == 1 ? " retry" : " retries") + " in this iteration and its guard "
                     "still holds; continuing with the last attempt");
                co_yield step_event{step_event::kind::statement, t};
                continue;
            }
            co_yield begin_event(t);
            ++fired[(size_t)j];
            ++attempt;
            if (start) restore(*start);   // the PRNG runs on, so the next attempt differs
            args_ = mine;
            frames_.back().attempt = attempt;
            co_yield step_event{step_event::kind::statement, t};
            j = -1;   // the body again, from its first statement
            continue;
        }

        bool seq = bs.what == compiled_stmt::kind::apply && bs.seq_id >= 0;
        // A false `when` guard skips the statement in full. A skipped
        // leaf still yields its boundary so progress advances; applying a
        // sequence is never a step of its own.
        if (bs.guard >= 0 && eval(bs.guard, 0, 0) == 0) {   // once per attempt
            if (!seq) co_yield step_event{step_event::kind::statement, t};
            continue;
        }
        int n = eval_count(bs);   // after the guard
        std::vector<long long> frame = eval_frame(bs);   // then the arguments
        co_yield begin_event(t);
        if (bs.new_frame) args_ = &frame;
        if (seq) {
            auto sub = run_sequence(bs, t, n);
            while (sub.next()) co_yield sub.value();
            args_ = mine;
            continue;
        }
        auto sub = run_leaf(bs, t, n);
        while (sub.next()) co_yield sub.value();
        args_ = mine;
        co_yield step_event{step_event::kind::statement, t};
    }
}

std::vector<long long> machine::eval_frame(compiled_stmt const& st) {
    std::vector<long long> frame;
    if (!st.new_frame) return frame;
    frame.assign((size_t)st.nslots, 0);
    auto const* caller = args_;
    for (auto const& a : st.args) {
        args_ = a.callee ? &frame : caller;   // a default reads the slots before it
        frame[(size_t)a.slot] = eval(a.expr, 0, 0);
    }
    args_ = caller;
    return frame;
}

int machine::eval_count(compiled_stmt const& st) {
    stmt_loc_ = st.loc;
    if (st.mode == apply_mode::place && st.place_x >= 0) {   // where a count is, x first
        place_x_ = eval(st.place_x, 0, 0);
        place_y_ = eval(st.place_y, 0, 0);
    }
    if (st.count < 0) return -1;
    long long v = eval(st.count, 0, 0);
    char const* pct = st.percent ? "%" : "";
    if (v < 0) {
        warn("a count of " + std::to_string(v) + std::string(pct) + " is below 0; treating it as 0");
        v = 0;
    }
    if (st.percent && v > 100) {
        warn("a percentage of " + std::to_string(v) + "% is above 100; treating it as 100%");
        v = 100;
    }
    return (int)v;
}

sequence<step_event> machine::run_leaf(compiled_stmt const& st, int top, int count) {
    stmt_loc_ = st.loc;
    if (st.what == compiled_stmt::kind::op_call) {
        exec_op(st.op);
    } else if (count == 0) {
        // a computed count of 0 (or 0%) applies nothing - and draws nothing
    } else if (is_step_mode(st.mode)) {
        auto const& rule = prog_->rules[st.rule_id];
        bool place = st.mode == apply_mode::place;
        int only_row = -1, only_col = -1;
        if (place) {   // one step at one anchor (section 6.7)
            if (place_x_ < 0 || place_y_ < 0 || place_x_ >= cols_ || place_y_ >= rows_) {
                warn("place(" + std::to_string(place_x_) + ", " + std::to_string(place_y_) +
                     ") is outside the " + std::to_string(cols_) + "x" + std::to_string(rows_) +
                     " grid; applying nothing");
                co_return;
            }
            only_row = (int)place_y_;
            only_col = (int)place_x_;
        }
        int cap = st.mode == apply_mode::grow ? count : 1;   // -1 = fixpoint
        int applied = 0;
        while (cap < 0 || applied < cap) {
            auto ms = collect(rule, only_row, only_col);
            if (ms.empty()) break;
            match m = pick_candidate(rule, ms);
            auto const& pair = rule.pairs[m.pair];
            for (auto& g : grids_) g.back = g.front;
            std::unordered_set<uint64_t> written;
            record_highlights(pair, m);
            apply(pair, m, written);
            commit_writes();
            ++applied;
            co_yield step_event{step_event::kind::application, top};
        }
    } else {
        // Batch modes = one sweep; settle = sweeps to a fixpoint (or the
        // sweep cap).
        auto const& rule = prog_->rules[st.rule_id];
        bool stab = st.mode == apply_mode::settle;
        int sweep_cap = stab ? count : 1;
        int cap = st.mode == apply_mode::scatter && !st.percent ? count : -1;
        int sweeps = 0;
        while (sweep_cap < 0 || sweeps < sweep_cap) {
            auto ms = collect(rule);
            order_candidates(rule, ms);
            if (st.percent)
                ms = applicable_prefix(rule, ms, count);

            for (auto& g : grids_) g.back = g.front;
            std::unordered_set<uint64_t> written;
            int applied = 0;
            in_batch_ = true;
            for (auto const& m : ms) {
                if (cap >= 0 && applied >= cap) break;
                auto const& pair = rule.pairs[m.pair];
                if (conflicts(pair, m, written)) continue;
                record_highlights(pair, m);
                apply(pair, m, written);
                ++applied;
                co_yield step_event{step_event::kind::application, top};
            }
            in_batch_ = false;
            bool changed = grids_differ();
            commit_writes();
            ++sweeps;
            if (!stab || !changed) break;
        }
    }

}

// A sequence application: `once` = 1 iteration; `settle(N)` = up to N, stopping after a
// stable one; `settle` = until one is stable. Body statements run exactly as in
// the program; the frames record where each step happened.
sequence<step_event> machine::run_sequence(compiled_stmt const& st, int top, int count) {
    auto const& seq = applied(st);
    auto const* mine = args_;   // this application's frame, which its body reads
    int cap = st.mode == apply_mode::once ? 1 : count;   // -1 = fixpoint
    size_t depth = frames_.size();
    for (int it = 0; cap < 0 || it < cap; ++it) {
        bool check = cap != 1;   // `once S` never needs the comparison
        // The iteration's start state: what stability compares against and
        // what a reset restores - one copy serves both (section 10.7).
        stack_state start;
        if (check || seq.has_reset) start = capture();
        auto sub = run_iteration(seq.stmts, depth, it, cap, top, mine,
                                 seq.has_reset ? &start : nullptr);
        while (sub.next()) co_yield sub.value();
        frames_.resize(depth);
        // only the attempt that ran the body through is judged
        if (check && unchanged_since(start)) break;
    }
}

machine::stack_state machine::capture() const {
    stack_state s{rows_, cols_, {}};
    s.cells.reserve(grids_.size());
    for (auto const& g : grids_) s.cells.push_back(g.front);
    return s;
}

void machine::restore(stack_state const& s) {
    rows_ = s.rows;
    cols_ = s.cols;
    for (size_t i = 0; i < grids_.size(); ++i) {
        auto& g = grids_[i];
        g.rows = s.rows;
        g.cols = s.cols;
        g.front = s.cells[i];
        g.back.assign(g.front.size(), g.empty_raw());
        g.written = false;
        ++g.version;   // graph, selection and count caches re-derive
    }
}

// Stability compares states, not writes: dimensions plus every cell of every
// layer. A cell written back to its old value is no change.
bool machine::unchanged_since(stack_state const& s) const {
    if (s.rows != rows_ || s.cols != cols_) return false;
    for (size_t i = 0; i < grids_.size(); ++i)
        if (grids_[i].front != s.cells[i]) return false;
    return true;
}

// The group a weighted draw lands in: `r = uniform(W)` over the live groups'
// weights, in order, as a weighted `{ any }` does. `live` lists the group ids.
static size_t weighted_group(uint64_t r, std::vector<int> const& weights,
                             std::vector<int> const& live) {
    uint64_t acc = 0;
    for (size_t i = 0; i < live.size(); ++i) {
        acc += (uint64_t)weights[(size_t)live[i]];
        if (r < acc) return i;
    }
    return live.size() - 1;
}

void machine::order_candidates(compiled_rule const& rule, std::vector<match>& ms) {
    if (rule.body == body_combinator::any) {   // the weighted shuffle (spec 10.6)
        size_t n = rule.sub_weights.size();
        std::vector<std::vector<match>> groups(n);
        for (auto const& m : ms) groups[(size_t)rule.pairs[m.pair].sub_rule_idx].push_back(m);
        for (auto& g : groups) shuffle(g);   // in declaration order
        std::vector<size_t> next(n, 0);
        std::vector<match> out;
        out.reserve(ms.size());
        for (size_t placed = 0; placed < ms.size(); ++placed) {
            std::vector<int> live;
            uint64_t total = 0;
            for (size_t g = 0; g < n; ++g)
                if (next[g] < groups[g].size()) {
                    live.push_back((int)g);
                    total += (uint64_t)rule.sub_weights[g];
                }
            size_t pick = weighted_group(uniform(total), rule.sub_weights, live);
            size_t g = (size_t)live[pick];
            out.push_back(groups[g][next[g]++]);
        }
        ms = std::move(out);
        return;
    }
    shuffle(ms);
    if (rule.body == body_combinator::ordered)
        std::stable_sort(ms.begin(), ms.end(), [&rule](match const& a, match const& b) {
            return rule.pairs[a.pair].sub_rule_idx < rule.pairs[b.pair].sub_rule_idx;
        });
}

machine::match machine::pick_candidate(compiled_rule const& rule,
                                       std::vector<match> const& ms) {
    if (rule.body == body_combinator::any) {   // the weighted pick (spec 10.6): two draws
        size_t n = rule.sub_weights.size();
        std::vector<std::vector<match const*>> groups(n);
        for (auto const& m : ms) groups[(size_t)rule.pairs[m.pair].sub_rule_idx].push_back(&m);
        std::vector<int> live;
        uint64_t total = 0;
        for (size_t g = 0; g < n; ++g)
            if (!groups[g].empty()) {
                live.push_back((int)g);
                total += (uint64_t)rule.sub_weights[g];
            }
        size_t g = (size_t)live[weighted_group(uniform(total), rule.sub_weights, live)];
        return *groups[g][(size_t)uniform(groups[g].size())];
    }
    if (rule.body == body_combinator::ordered) {
        int best = rule.pairs[ms[0].pair].sub_rule_idx;
        for (auto const& m : ms)
            best = std::min(best, rule.pairs[m.pair].sub_rule_idx);
        std::vector<match> pool;
        for (auto const& m : ms)
            if (rule.pairs[m.pair].sub_rule_idx == best) pool.push_back(m);
        return pool[(size_t)uniform(pool.size())];
    }
    return ms[(size_t)uniform(ms.size())];
}

std::vector<machine::match> machine::applicable_prefix(
        compiled_rule const& rule, std::vector<match> const& ordered_ms,
        int pct) {
    std::vector<match> app;
    std::unordered_set<uint64_t> sim;
    for (auto const& m : ordered_ms) {
        auto const& pair = rule.pairs[m.pair];
        if (conflicts(pair, m, sim)) continue;
        app.push_back(m);
        add_write_footprint(pair, m, sim);
    }
    int want = (int)((long long)pct * (long long)app.size() / 100);
    if ((int)app.size() > want) app.resize(want);
    return app;
}

void machine::add_write_footprint(compiled_pair const& pair, match const& m,
                                  std::unordered_set<uint64_t>& out) {
    for_write_cells(pair, m, [&](int grid, int flat) {
        out.insert(mask_key(grid, flat));
        return false;
    });
}

void machine::commit_writes() {
    for (auto& g : grids_) {
        std::swap(g.front, g.back);
        if (g.written) ++g.version;
        g.written = false;
    }
}

bool machine::grids_differ() const {
    for (auto const& g : grids_)
        if (g.front != g.back) return true;
    return false;
}

// Matched cells (full LHS rects) + possible write cells (all leaves).
void machine::record_highlights(compiled_pair const& pair, match const& m) {
    if (!observe_) return;
    highlights_.clear();
    bindings_.clear();
    for (int s = 0; s < (int)pair.var_names.size(); ++s) {
        binding b;
        b.name = pair.var_names[(size_t)s];
        if (pair.graph >= 0) {
            b.grid = prog_->graphs[(size_t)pair.graph].source;
            b.graph = prog_->graphs[(size_t)pair.graph].name;
            b.node = assigned_[(size_t)(m.nodes + s)];
        } else {
            auto const& site = pair.var_sites[(size_t)s];
            b.grid = site.grid; b.row = m.row + site.r; b.col = m.col + site.c;
            if (site.graph >= 0) { b.graph = prog_->graphs[(size_t)site.graph].name; b.node = (int)site_value(site, m.row, m.col); }
        }
        bindings_.push_back(std::move(b));
    }
    if (pair.graph >= 0) {   // assigned regions in the source, and every cell the extents may write
        graph_data const& g = graph(pair.graph);
        int src = prog_->graphs[(size_t)pair.graph].source;
        for (int s = 0; s < (int)pair.var_names.size(); ++s) {
            int n = assigned_[(size_t)(m.nodes + s)];
            for (int const* c = g.region_begin(n); c != g.region_end(n); ++c)
                highlights_.push_back({src, *c / cols_, *c % cols_, false});
        }
        for_write_cells(pair, m, [&](int grid, int flat) {
            highlights_.push_back({grid, flat / cols_, flat % cols_, true});
            return false;
        });
        return;
    }
    for (auto const& pat : pair.lhs) {
        if (pat.grid_id < 0) continue;
        for (int r = 0; r < pat.rows; ++r)
            for (int c = 0; c < pat.cols; ++c)
                highlights_.push_back({pat.grid_id, m.row + r, m.col + c, false});
    }
    std::vector<compiled_pattern const*> leaves;
    collect_write_leaves(pair.rhs, leaves);
    for (auto const* pp : leaves) {
        if (pp->grid_id < 0) continue;
        for (int r = 0; r < pp->rows; ++r)
            for (int c = 0; c < pp->cols; ++c)
                highlights_.push_back({pp->grid_id, m.row + r, m.col + c, true});
    }
}

// Rebuild one grid to nr x nc, each new cell from src(r, c) — the shared
// skeleton of every geometric operation, so each op is just a coordinate
// mapping.
template <class F>
static void rebuild(grid_state& g, int nr, int nc, F&& src) {
    std::vector<int64_t> nf((size_t)nr * nc, g.empty_raw());
    for (int r = 0; r < nr; ++r)
        for (int c = 0; c < nc; ++c)
            nf[r * nc + c] = src(r, c);
    g.rows = nr;
    g.cols = nc;
    g.front = std::move(nf);
    g.back.assign((size_t)nr * nc, g.empty_raw());
    ++g.version;
}

void machine::exec_op(compiled_op const& op) {
    // `int` arguments evaluate now, after the guard, in written order;
    // out-of-range values are handled below.
    long long arg[8] = {};   // by the parameter's position in the operation table
    for (auto const& ia : op.int_args) arg[ia.param] = eval(ia.expr, 0, 0);

    switch (op.kind) {

    case op_kind::resize: { // content-preserving, top-left anchored
        if (arg[0] < 1 || arg[1] < 1) {
            warn("resize(" + std::to_string(arg[0]) + ", " + std::to_string(arg[1]) + ") has a dimension below 1; leaving grids unchanged");
            return;
        }
        int w = (int)arg[0], h = (int)arg[1];
        rows_ = h;
        cols_ = w;
        for (auto& g : grids_)
            rebuild(g, h, w, [&g](int r, int c) {
                return r < g.rows && c < g.cols ? g.get(r, c) : g.empty_raw();
            });
        return;
    }

    case op_kind::upscale: { // duplicate every cell into an n x m block
        if (arg[0] < 1 || arg[1] < 1)
            warn("upscale(" + std::to_string(arg[0]) + ", " + std::to_string(arg[1]) + ") has a factor below 1; treating it as 1");
        int n = arg[0] < 1 ? 1 : (int)arg[0], m = arg[1] < 1 ? 1 : (int)arg[1];
        rows_ *= m;
        cols_ *= n;
        for (auto& g : grids_)
            rebuild(g, g.rows * m, g.cols * n, [&g, n, m](int r, int c) {
                return g.get(r / m, c / n);
            });
        return;
    }

    case op_kind::pad: {    // empty border: uniform, or top/right/bottom/left
        bool four = op.w == 4;
        long long side[4] = {arg[0], four ? arg[1] : arg[0],
                             four ? arg[2] : arg[0], four ? arg[3] : arg[0]};
        if (side[0] < 0 || side[1] < 0 || side[2] < 0 || side[3] < 0) {
            std::string call = "pad(" + std::to_string(arg[0]);
            if (four)
                for (int i = 1; i < 4; ++i) call += ", " + std::to_string(arg[i]);
            warn(call + ") has a margin below 0; treating it as 0");
        }
        for (auto& v : side) if (v < 0) v = 0;
        int t = (int)side[0], rt = (int)side[1], b = (int)side[2], l = (int)side[3];
        if (t + rt + b + l == 0) return;
        rows_ += t + b;
        cols_ += l + rt;
        for (auto& g : grids_)
            rebuild(g, g.rows + t + b, g.cols + l + rt, [&g, t, l](int r, int c) {
                return r >= t && r < g.rows + t && c >= l && c < g.cols + l
                     ? g.get(r - t, c - l) : g.empty_raw();
            });
        return;
    }

    case op_kind::trim: {   // crop all layers to the union content box
        bool found = false;
        int min_r = 0, min_c = 0, max_r = 0, max_c = 0;
        for (auto const& g : grids_)
            for (int r = 0; r < g.rows; ++r)
                for (int c = 0; c < g.cols; ++c) {
                    if (g.get(r, c) == g.empty_raw()) continue;
                    if (!found) { min_r = max_r = r; min_c = max_c = c; found = true; }
                    else {
                        min_r = std::min(min_r, r); max_r = std::max(max_r, r);
                        min_c = std::min(min_c, c); max_c = std::max(max_c, c);
                    }
                }
        if (!found) {
            warn("trim() on an entirely empty stack; leaving grids unchanged");
            return;
        }
        rows_ = max_r - min_r + 1;
        cols_ = max_c - min_c + 1;
        for (auto& g : grids_)
            rebuild(g, max_r - min_r + 1, max_c - min_c + 1,
                    [&g, min_r, min_c](int r, int c) {
                        return g.get(min_r + r, min_c + c);
                    });
        return;
    }

    case op_kind::mirror:   // fold the origin-side half onto the far side
        for (auto& g : grids_) {
            if (op.w == 1) {   // horizontal: left half onto the right, reflected
                for (int r = 0; r < g.rows; ++r)
                    for (int c = 0; c < g.cols / 2; ++c)
                        g.front[r * g.cols + (g.cols - 1 - c)] = g.get(r, c);
            } else {           // vertical: top half onto the bottom
                for (int r = 0; r < g.rows / 2; ++r)
                    for (int c = 0; c < g.cols; ++c)
                        g.front[(g.rows - 1 - r) * g.cols + c] = g.get(r, c);
            }
            g.back = g.front;
            ++g.version;
        }
        return;

    case op_kind::path: {
        long long conn = arg[compiled_op::path_connectivity];
        if (conn != 4 && conn != 8)
            warn("path() connectivity " + std::to_string(conn) + " is not 4 or 8; treating it as 4");
        run_path(op, conn == 8 ? 8 : 4);
        return;
    }

    case op_kind::bsp: {
        long long min = arg[compiled_op::bsp_min], split = arg[compiled_op::bsp_split];
        if (min < 1) {
            warn("bsp() min " + std::to_string(min) + " is below 1; treating it as 1");
            min = 1;
        }
        if (split < 0 || split > 100) {
            warn("bsp() split " + std::to_string(split) + " is outside 0-100; clamping it");
            split = std::clamp(split, 0LL, 100LL);
        }
        run_bsp(op, min, arg[compiled_op::bsp_max], split);
        return;
    }

    case op_kind::voronoi:
        run_voronoi(op);
        return;

    case op_kind::clear: {   // every cell of one grid empty; draws nothing
        grid_state const& g = grids_[(size_t)op.into_grid];
        write_field(op.into_grid, std::vector<int64_t>(g.front.size(), g.empty_raw()));
        return;
    }

    case op_kind::distance: {
        long long conn = arg[compiled_op::distance_connectivity];
        if (conn != 4 && conn != 8)
            warn("distance() connectivity " + std::to_string(conn) +
                 " is not 4 or 8; treating it as 4");
        run_distance(op, conn == 8 ? 8 : 4);
        return;
    }

    case op_kind::noise: {
        long long scale = arg[compiled_op::noise_scale], octaves = arg[compiled_op::noise_octaves];
        long long persistence = arg[compiled_op::noise_persistence];
        if (scale < 1) {
            warn("noise() scale " + std::to_string(scale) + " is below 1; treating it as 1");
            scale = 1;
        }
        if (octaves < 1) {
            warn("noise() octaves " + std::to_string(octaves) + " is below 1; treating it as 1");
            octaves = 1;
        }
        long long fit = 0;   // octaves whose spacing scale >> k is at least 1
        while (fit < 63 && (scale >> fit) >= 1) ++fit;
        if (octaves > fit) {
            warn("noise() octaves " + std::to_string(octaves) + " exceeds the " +
                 std::to_string(fit) + " that scale " + std::to_string(scale) +
                 " allows; dropping the rest");
            octaves = fit;
        }
        if (persistence < 0 || persistence > 100) {
            warn("noise() persistence " + std::to_string(persistence) +
                 " is outside 0-100; clamping it");
            persistence = std::clamp(persistence, 0LL, 100LL);
        }
        run_noise(op, arg[compiled_op::noise_lo], arg[compiled_op::noise_hi], scale, octaves,
                  persistence);
        return;
    }
    }
}

void machine::write_field(int id, std::vector<int64_t> const& cells) {
    grid_state& g = grids_[(size_t)id];
    g.front = cells;
    g.back = g.front;
    ++g.version;
}

// bsp(...): recursively split the stack into rectangular leaves.
//
// Draw contract: nodes in pre-order (first child's subtree first), each
// drawing - in this order, and only where the rule leaves a choice - the
// split decision, the side, the cut. So the draws depend on the stack size
// and the arguments alone, never on grid content.
void machine::run_bsp(compiled_op const& op, long long min, long long max, long long split) {
    if (grids_.empty() || grids_[0].rows <= 0 || op.into_grid < 0) {
        warn("bsp() before any resize; leaving grids unchanged");
        return;
    }
    int W = grids_[0].cols, H = grids_[0].rows;
    struct rect { int x, y, w, h; };
    std::vector<rect> leaves, stack{{0, 0, W, H}};
    while (!stack.empty()) {
        rect n = stack.back();
        stack.pop_back();
        long long s = std::max(n.w, n.h);
        bool splits = false;
        if (s >= 2 * min) {
            bool forced = op.has_max && (n.w > max || n.h > max);
            splits = forced || split >= 100 || (split > 0 && (long long)uniform(100) < split);
        }
        if (!splits) {
            leaves.push_back(n);
            continue;
        }
        bool cut_width = n.w > n.h || (n.w == n.h && uniform(2) == 0);
        long long range = s - 2 * min + 1;
        int c = (int)(min + (range > 1 ? (long long)uniform((uint64_t)range) : 0));
        rect a = n, b = n;
        if (cut_width) { a.w = c; b.x += c; b.w -= c; }
        else           { a.h = c; b.y += c; b.h -= c; }
        stack.push_back(b);   // popped after a's whole subtree: pre-order
        stack.push_back(a);
    }

    // ids: row-major order of top-left cells - graph node order
    std::sort(leaves.begin(), leaves.end(), [](rect const& p, rect const& q) {
        return p.y != q.y ? p.y < q.y : p.x < q.x;
    });
    std::vector<int64_t> cells((size_t)W * H);
    for (size_t id = 0; id < leaves.size(); ++id) {
        auto const& l = leaves[id];
        for (int y = l.y; y < l.y + l.h; ++y)
            for (int x = l.x; x < l.x + l.w; ++x)
                cells[(size_t)y * W + x] = (int64_t)id;
    }
    write_field(op.into_grid, cells);
}

// voronoi's neighbour offsets: the first 4 orthogonal, all 8 for chebyshev.
static const int vdx[] = {1, -1, 0, 0, 1, 1, -1, -1};
static const int vdy[] = {0, 0, 1, -1, 1, -1, 1, -1};

// voronoi(...): partition the cells by nearest site, through `within`.
//
// Draw contract: `sites` then `within` row-major, per-cell `cost` under a
// step metric, then ONE raw draw; a site's tie key is uniform_hash(d, site
// index), so two sites resolve every tie between them alike. Either metric's
// claims are a pure function, so the search order is unobservable.
void machine::run_voronoi(compiled_op const& op) {
    if (grids_.empty() || grids_[0].rows <= 0 || op.into_grid < 0) {
        warn("voronoi() before any resize; leaving grids unchanged");
        return;
    }
    int W = grids_[0].cols, H = grids_[0].rows;
    size_t n = (size_t)W * H;

    std::vector<char> is_site(n), within(n);
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x)
            is_site[(size_t)y * W + x] = eval(op.sites, x, y) != 0;
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x) {
            size_t i = (size_t)y * W + x;
            within[i] = op.within < 0 || eval(op.within, x, y) != 0 || is_site[i];
        }

    std::vector<long long> costv(n, 1);
    if (op.cost >= 0)   // step metrics only
        for (int y = 0; y < H; ++y)
            for (int x = 0; x < W; ++x) {
                size_t i = (size_t)y * W + x;
                if (!within[i]) continue;
                long long cv = eval(op.cost, x, y);
                costv[i] = cv < 1 ? 1 : cv;
            }

    uint64_t d = rng_();

    // sites: 4-connected site regions, indexed in row-major order of their first cell
    std::vector<int> site_of(n, -1);
    int nsites = 0;
    for (size_t i = 0; i < n; ++i) {
        if (!is_site[i] || site_of[i] >= 0) continue;
        std::vector<size_t> stack{i};
        site_of[i] = nsites;
        while (!stack.empty()) {
            size_t c = stack.back();
            stack.pop_back();
            int x = (int)(c % W), y = (int)(c / W);
            for (int k = 0; k < 4; ++k) {
                int nx = x + vdx[k], ny = y + vdy[k];
                if (nx < 0 || nx >= W || ny < 0 || ny >= H) continue;
                size_t j = (size_t)ny * W + nx;
                if (is_site[j] && site_of[j] < 0) { site_of[j] = nsites; stack.push_back(j); }
            }
        }
        ++nsites;
    }
    if (nsites == 0) {
        warn("voronoi() found no site cell; writing every cell empty");
        write_field(op.into_grid, std::vector<int64_t>(n, num_empty));
        return;
    }

    std::vector<int> claim(n, -1);
    for (size_t i = 0; i < n; ++i)
        if (site_of[i] >= 0) claim[i] = site_of[i];
    if (op.w == 0) grow_euclidean(W, H, d, nsites, site_of, within, claim);
    else           grow_steps(W, H, d, op.w, site_of, within, costv, claim);

    // zone ids: row-major order of each zone's first cell - graph node order
    std::vector<int64_t> zone_of(nsites, -1), cells(n, num_empty);
    int64_t nzones = 0;
    for (size_t i = 0; i < n; ++i) {
        if (claim[i] < 0) continue;
        int64_t& z = zone_of[(size_t)claim[i]];
        if (z < 0) z = nzones++;
        cells[i] = z;
    }
    write_field(op.into_grid, cells);
}

// metric=euclidean: zones grow 4-adjacently, each claim the least (squared
// distance to the claiming site's nearest cell, site key, cell) pair - so
// zones are 4-connected, and on open ground the cell-sampled Euclidean
// Voronoi diagram. A queued pair's priority never changes.
void machine::grow_euclidean(int W, int H, uint64_t d, int nsites, std::vector<int> const& site_of,
                             std::vector<char> const& within, std::vector<int>& claim) {
    size_t n = (size_t)W * H;
    // a site's nearest cell to any outside cell has a non-site 4-neighbour
    // (a step from it toward that cell is closer), so only those are measured
    std::vector<std::vector<std::pair<int, int>>> rim((size_t)nsites);
    for (size_t i = 0; i < n; ++i) {
        if (site_of[i] < 0) continue;
        int x = (int)(i % W), y = (int)(i / W);
        for (int k = 0; k < 4; ++k) {
            int nx = x + vdx[k], ny = y + vdy[k];
            if (nx < 0 || nx >= W || ny < 0 || ny >= H) continue;
            if (site_of[(size_t)ny * W + nx] != site_of[i]) {
                rim[(size_t)site_of[i]].push_back({x, y});
                break;
            }
        }
    }
    auto dist2 = [&](int s, int x, int y) {
        long long best = std::numeric_limits<long long>::max();
        for (auto [px, py] : rim[(size_t)s]) {
            long long ddx = x - px, ddy = y - py;
            best = std::min(best, ddx * ddx + ddy * ddy);
        }
        return best;
    };
    std::vector<uint64_t> key((size_t)nsites);
    for (int s = 0; s < nsites; ++s) key[(size_t)s] = uniform_hash(d, (uint64_t)s);

    using entry = std::tuple<long long, uint64_t, int, int>;   // D, key, cell, site
    std::priority_queue<entry, std::vector<entry>, std::greater<entry>> pq;
    auto offer = [&](int c, int s) {   // the unclaimed within neighbours of c, for s
        int x = c % W, y = c / W;
        for (int k = 0; k < 4; ++k) {
            int nx = x + vdx[k], ny = y + vdy[k];
            if (nx < 0 || nx >= W || ny < 0 || ny >= H) continue;
            int j = ny * W + nx;
            if (within[(size_t)j] && claim[(size_t)j] < 0)
                pq.push({dist2(s, nx, ny), key[(size_t)s], j, s});
        }
    };
    for (size_t i = 0; i < n; ++i)
        if (site_of[i] >= 0) offer((int)i, site_of[i]);
    while (!pq.empty()) {
        auto [dd, kk, c, s] = pq.top();
        pq.pop();
        if (claim[(size_t)c] >= 0) continue;   // claimed by a smaller pair
        claim[(size_t)c] = s;
        offer(c, s);
    }
}

// metric=manhattan / chebyshev: multi-source Dijkstra over (distance, key) -
// keys are per site, so the lexicographic minimum propagates along routes and
// one search gives every cell its claim.
void machine::grow_steps(int W, int H, uint64_t d, int ndirs, std::vector<int> const& site_of,
                         std::vector<char> const& within, std::vector<long long> const& costv,
                         std::vector<int>& claim) {
    size_t n = (size_t)W * H;
    const long long inf = std::numeric_limits<long long>::max();
    std::vector<long long> dist(n, inf);
    std::vector<uint64_t>  key(n, 0);
    using entry = std::tuple<long long, uint64_t, int>;
    std::priority_queue<entry, std::vector<entry>, std::greater<entry>> pq;
    for (size_t i = 0; i < n; ++i)
        if (site_of[i] >= 0) {
            dist[i] = 0;
            key[i] = uniform_hash(d, (uint64_t)site_of[i]);
            pq.push({0, key[i], (int)i});
        }
    while (!pq.empty()) {
        auto [dd, kk, i] = pq.top();
        pq.pop();
        if (dd != dist[i] || kk != key[i]) continue;   // stale
        int x = i % W, y = i / W;
        for (int k = 0; k < ndirs; ++k) {
            int nx = x + vdx[k], ny = y + vdy[k];
            if (nx < 0 || nx >= W || ny < 0 || ny >= H) continue;
            int j = ny * W + nx;
            if (!within[j]) continue;
            long long nd = dd + costv[j];
            if (nd < dist[j] || (nd == dist[j] && kk < key[j])) {
                dist[j] = nd;
                key[j] = kk;
                claim[j] = claim[i];
                pq.push({nd, kk, j});
            }
        }
    }
}

// noise(...): fixed-point gradient noise (section 6.13), every step in
// signed 64-bit integers so the output is identical on every platform.
//
// Draw contract: ONE raw draw; every gradient (and rank tie key) is a hash of it.
void machine::run_noise(compiled_op const& op, long long lo, long long hi, long long scale,
                        long long octaves, long long persistence) {
    if (grids_.empty() || grids_[0].rows <= 0 || op.into_grid < 0) {
        warn("noise() before any resize; leaving grids unchanged");
        return;
    }
    int W = grids_[0].cols, H = grids_[0].rows;
    size_t n = (size_t)W * H;
    uint64_t d = rng_();

    if (hi < lo) {
        warn("noise() hi " + std::to_string(hi) + " is below lo " + std::to_string(lo) +
             "; writing lo everywhere");
        write_field(op.into_grid, std::vector<int64_t>(n, lo));
        return;
    }

    static const int64_t grad[8][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1},
                                       {1, 1}, {-1, 1}, {1, -1}, {-1, -1}};
    auto fade = [](int64_t t) {
        int64_t q = ((t * (6 * t - 983040)) >> 16) + 655360;
        return (((((t * t) >> 16) * t) >> 16) * q) >> 16;
    };
    auto lerp = [](int64_t a, int64_t b, int64_t f) { return a + (((b - a) * f) >> 16); };

    std::vector<int64_t> raw(n, 0);
    int64_t amp = 65536;
    for (long long k = 0; k < octaves; ++k) {
        int64_t s = scale >> k;
        uint64_t dk = uniform_hash(d, (uint64_t)k);
        auto g = [&](int64_t i, int64_t j) {
            return grad[uniform_hash(dk, (uint64_t)i | ((uint64_t)j << 32)) & 7];
        };
        for (int y = 0; y < H; ++y) {
            int64_t fy = ((2 * (int64_t)y + 1) * 65536) / (2 * s);
            int64_t iy = fy >> 16, ty = fy & 65535;
            for (int x = 0; x < W; ++x) {
                int64_t fx = ((2 * (int64_t)x + 1) * 65536) / (2 * s);
                int64_t ix = fx >> 16, tx = fx & 65535;
                auto corner = [&](int64_t cx, int64_t cy) {
                    auto const& gr = g(ix + cx, iy + cy);
                    return gr[0] * (tx - 65536 * cx) + gr[1] * (ty - 65536 * cy);
                };
                int64_t u = fade(tx);
                int64_t v = lerp(lerp(corner(0, 0), corner(1, 0), u),
                                 lerp(corner(0, 1), corner(1, 1), u), fade(ty));
                raw[(size_t)y * W + x] += (v * amp) >> 16;
            }
        }
        amp = amp * persistence / 100;
    }

    std::vector<int64_t> cells(n);
    uint64_t R = (uint64_t)(hi - lo) + 1;
    if (op.w == 1) {   // rank: order by (raw, uniform_hash(d, i), i); position r gets lo + r*R/N
        std::vector<int> order(n);
        for (size_t i = 0; i < n; ++i) order[i] = (int)i;
        std::sort(order.begin(), order.end(), [&](int a, int b) {
            if (raw[a] != raw[b]) return raw[a] < raw[b];
            uint64_t ka = uniform_hash(d, (uint64_t)a), kb = uniform_hash(d, (uint64_t)b);
            return ka != kb ? ka < kb : a < b;
        });
        for (size_t r = 0; r < n; ++r)
            cells[(size_t)order[r]] = lo + (int64_t)mul_div(r, R, n);
    } else {           // range: the field's extremes map to lo and hi
        auto [mn, mx] = std::minmax_element(raw.begin(), raw.end());
        int64_t lo_raw = *mn, span = *mx - *mn;
        for (size_t i = 0; i < n; ++i)
            cells[i] = span == 0 ? lo
                     : lo + (int64_t)mul_div((uint64_t)(raw[i] - lo_raw), R - 1, (uint64_t)span);
    }
    write_field(op.into_grid, cells);
}

// path(...): stamp a minimum-cost route from any `from` cell to the
// nearest `to` cell over the traversable cells, endpoints included.
//
// Draw contract (the algorithm-unobservable design): predicate passes and
// per-cell costs evaluate row-major over fixed extents; tie-breaking uses ONE
// stream draw hashed per cell (never per discovery); the route is derived
// from the distance field alone — walk from the goal through the min-key
// optimal predecessor — so any correct shortest-path search yields the same
// output, and a future A* is a pure optimization.
void machine::run_path(compiled_op const& op, int ndirs) {
    if (grids_.empty() || grids_[0].rows <= 0 || op.into_grid < 0) {
        warn("path() before any resize; leaving grids unchanged");
        return;
    }
    int W = grids_[0].cols, H = grids_[0].rows;
    size_t n = (size_t)W * H;

    auto pred_at = [&](int expr, int x, int y) { return expr >= 0 && eval(expr, x, y) != 0; };
    auto default_passable = [&](int x, int y) -> bool {
        for (auto const& g : grids_)   // non-empty in at least one layer
            if (g.get(y, x) != g.empty_raw()) return true;
        return false;
    };

    // predicate sets: one row-major pass each, in from / to / passable order
    std::vector<char> is_from(n), is_to(n), pass(n);
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x)
            is_from[y * W + x] = pred_at(op.from, x, y);
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x)
            is_to[y * W + x] = pred_at(op.to, x, y);
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x) {
            size_t i = (size_t)y * W + x;
            bool p = op.passable >= 0 ? pred_at(op.passable, x, y)
                                       : default_passable(x, y);
            pass[i] = p || is_from[i] || is_to[i];   // endpoints always traversable
        }

    if (op.over_graph >= 0) {   // route over the graph's nodes instead (no cost pass)
        run_graph_path(op, is_from, is_to, pass);
        return;
    }

    // per-cell entry cost: row-major over traversable cells, clamped >= 1
    std::vector<long long> costv(n, 1);
    if (op.cost >= 0)
        for (int y = 0; y < H; ++y)
            for (int x = 0; x < W; ++x) {
                size_t i = (size_t)y * W + x;
                if (!pass[i]) continue;
                long long cv = eval(op.cost, x, y);
                costv[i] = cv < 1 ? 1 : cv;
            }

    // ONE stream draw; every tie key is a stateless hash of it and the cell
    uint64_t tie_seed = rng_();
    auto key = [tie_seed](int i) { return uniform_hash(tie_seed, (uint64_t)i); };

    // multi-source Dijkstra → the distance field (unique; the search is a
    // black box, nothing downstream observes its expansion order)
    const long long inf = std::numeric_limits<long long>::max();
    std::vector<long long> dist(n, inf);
    using entry = std::pair<long long, int>;
    std::priority_queue<entry, std::vector<entry>, std::greater<entry>> pq;
    for (size_t i = 0; i < n; ++i)
        if (is_from[i]) { dist[i] = 0; pq.push({0, (int)i}); }

    static const int dx[] = {1, -1, 0, 0, 1, 1, -1, -1};
    static const int dy[] = {0, 0, 1, -1, 1, -1, 1, -1};

    while (!pq.empty()) {
        auto [d, i] = pq.top();
        pq.pop();
        if (d != dist[i]) continue;   // stale
        int x = i % W, y = i / W;
        for (int k = 0; k < ndirs; ++k) {
            int nx = x + dx[k], ny = y + dy[k];
            if (nx < 0 || nx >= W || ny < 0 || ny >= H) continue;
            int j = ny * W + nx;
            if (!pass[j]) continue;
            long long nd = d + costv[j];
            if (nd < dist[j]) { dist[j] = nd; pq.push({nd, j}); }
        }
    }

    // nearest reachable goal: min (dist, key)
    int goal = -1;
    for (size_t i = 0; i < n; ++i) {
        if (!is_to[i] || dist[i] == inf) continue;
        if (goal < 0 || dist[i] < dist[goal] ||
            (dist[i] == dist[goal] && key((int)i) < key(goal)))
            goal = (int)i;
    }
    if (goal < 0) {
        warn("path() found no route from 'from' to 'to'; leaving grids unchanged");
        return;
    }

    // route: walk goal -> start via the min-key optimal predecessor — a pure
    // function of the distance field and the keys
    std::vector<int> route{goal};
    int c = goal;
    while (!is_from[c] || dist[c] != 0) {
        int x = c % W, y = c / W, best = -1;
        for (int k = 0; k < ndirs; ++k) {
            int nx = x + dx[k], ny = y + dy[k];
            if (nx < 0 || nx >= W || ny < 0 || ny >= H) continue;
            int j = ny * W + nx;
            if (!pass[j] || dist[j] == inf) continue;
            if (dist[j] + costv[c] != dist[c]) continue;   // not an optimal predecessor
            if (best < 0 || key(j) < key(best)) best = j;
        }
        if (best < 0) break;   // unreachable in a well-formed field
        route.push_back(best);
        c = best;
    }
    std::reverse(route.begin(), route.end());   // stamp start -> goal

    grid_state& g = grids_[op.into_grid];
    for (int i : route) {
        long long v = eval(op.write, i % W, i / W);
        g.front[i] = v;
    }
    g.back = g.front;
    ++g.version;
}

// distance(...): path's distance field, written into a number grid.
//
// Draw contract: `from` then `passable` row-major, then per-cell `cost` over
// passable cells; no draw of its own - each distance is unique, so the
// search order is unobservable. Unreachable and impassable cells are empty.
void machine::run_distance(compiled_op const& op, int ndirs) {
    if (grids_.empty() || grids_[0].rows <= 0 || op.into_grid < 0) {
        warn("distance() before any resize; leaving grids unchanged");
        return;
    }
    int W = grids_[0].cols, H = grids_[0].rows;
    size_t n = (size_t)W * H;

    std::vector<char> is_from(n), pass(n);
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x)
            is_from[(size_t)y * W + x] = eval(op.from, x, y) != 0;
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x) {
            size_t i = (size_t)y * W + x;
            bool p;
            if (op.passable >= 0) {
                p = eval(op.passable, x, y) != 0;
            } else {   // path's default: non-empty in at least one layer
                p = false;
                for (auto const& g : grids_)
                    if (g.get(y, x) != g.empty_raw()) { p = true; break; }
            }
            pass[i] = p || is_from[i];   // sources always passable
        }

    std::vector<long long> costv(n, 1);
    if (op.cost >= 0)
        for (int y = 0; y < H; ++y)
            for (int x = 0; x < W; ++x) {
                size_t i = (size_t)y * W + x;
                if (!pass[i]) continue;
                long long cv = eval(op.cost, x, y);
                costv[i] = cv < 1 ? 1 : cv;
            }

    if (std::find(is_from.begin(), is_from.end(), 1) == is_from.end()) {
        warn("distance() found no 'from' cell; writing every cell empty");
        write_field(op.into_grid, std::vector<int64_t>(n, num_empty));
        return;
    }

    // multi-source Dijkstra; costs are >= 1 and at most 2^31 each, so the
    // 64-bit sum cannot overflow before it saturates on write
    const long long inf = std::numeric_limits<long long>::max();
    std::vector<long long> dist(n, inf);
    using entry = std::pair<long long, int>;
    std::priority_queue<entry, std::vector<entry>, std::greater<entry>> pq;
    for (size_t i = 0; i < n; ++i)
        if (is_from[i]) { dist[i] = 0; pq.push({0, (int)i}); }
    while (!pq.empty()) {
        auto [d, i] = pq.top();
        pq.pop();
        if (d != dist[i]) continue;   // stale
        int x = i % W, y = i / W;
        for (int k = 0; k < ndirs; ++k) {
            int nx = x + vdx[k], ny = y + vdy[k];
            if (nx < 0 || nx >= W || ny < 0 || ny >= H) continue;
            int j = ny * W + nx;
            if (!pass[j]) continue;
            long long nd = d + costv[j];
            if (nd < dist[j]) { dist[j] = nd; pq.push({nd, j}); }
        }
    }

    std::vector<int64_t> cells(n, num_empty);
    for (size_t i = 0; i < n; ++i)
        if (dist[i] != inf) cells[i] = std::min<long long>(dist[i], INT32_MAX);
    write_field(op.into_grid, cells);
}

// path(over=g): the same contract with nodes in place of cells. The cell
// predicate sets lift to nodes (a node qualifies iff any of its cells does);
// every edge costs 1, so the distance field is one BFS from the `from` nodes
// over the cached adjacency. No cost pass; ONE draw keys node ids; the route
// walks back from the min-(dist, key) goal via min-key predecessors and stamps
// each route node's region, start to goal, row-major within a region.
void machine::run_graph_path(compiled_op const& op, std::vector<char> const& cell_from,
                             std::vector<char> const& cell_to, std::vector<char> const& cell_pass) {
    graph_data const& gd = graph(op.over_graph);
    int N = gd.node_count();
    std::vector<char> is_from((size_t)N), is_to((size_t)N), pass((size_t)N);
    for (size_t i = 0; i < gd.node_of.size() && i < cell_from.size(); ++i) {
        int nd = gd.node_of[i];
        if (nd < 0) continue;
        is_from[(size_t)nd] |= cell_from[i];
        is_to[(size_t)nd]   |= cell_to[i];
        pass[(size_t)nd]    |= cell_pass[i];   // includes from / to cells
    }

    uint64_t tie_seed = rng_();
    auto key = [tie_seed](int i) { return uniform_hash(tie_seed, (uint64_t)i); };

    const int inf = std::numeric_limits<int>::max();
    std::vector<int> dist((size_t)N, inf);
    std::vector<int> queue;
    for (int i = 0; i < N; ++i)
        if (is_from[(size_t)i]) { dist[(size_t)i] = 0; queue.push_back(i); }
    for (size_t h = 0; h < queue.size(); ++h) {
        int c = queue[h];
        for (int j : gd.adj[(size_t)c])
            if (pass[(size_t)j] && dist[(size_t)j] == inf) {
                dist[(size_t)j] = dist[(size_t)c] + 1;
                queue.push_back(j);
            }
    }

    int goal = -1;
    for (int i = 0; i < N; ++i) {
        if (!is_to[(size_t)i] || dist[(size_t)i] == inf) continue;
        if (goal < 0 || dist[(size_t)i] < dist[(size_t)goal] ||
            (dist[(size_t)i] == dist[(size_t)goal] && key(i) < key(goal)))
            goal = i;
    }
    if (goal < 0) {
        warn("path() found no route from 'from' to 'to' over graph '" +
             prog_->graphs[(size_t)op.over_graph].name + "'; leaving grids unchanged");
        return;
    }

    std::vector<int> route{goal};
    for (int c = goal; dist[(size_t)c] != 0;) {
        int best = -1;
        for (int j : gd.adj[(size_t)c])
            if (pass[(size_t)j] && dist[(size_t)j] != inf && dist[(size_t)j] + 1 == dist[(size_t)c] &&
                (best < 0 || key(j) < key(best)))
                best = j;
        if (best < 0) break;   // unreachable in a well-formed field
        route.push_back(best);
        c = best;
    }
    std::reverse(route.begin(), route.end());   // stamp start -> goal

    int W = gd.width;
    grid_state& g = grids_[op.into_grid];
    for (int nd : route)
        for (int const* it = gd.region_begin(nd); it != gd.region_end(nd); ++it)
            g.front[(size_t)*it] = eval(op.write, *it % W, *it / W);
    g.back = g.front;
    ++g.version;
}

// Candidates in the pinned collection order: anchors row-major, and at each
// anchor every variant whose pattern fits there, in declaration order.
// Match-side `random` draws fire in exactly this order.
std::vector<machine::match> machine::collect(compiled_rule const& rule, int only_row,
                                             int only_col) {
    std::vector<match> out;
    assigned_.clear();
    if (rows_ <= 0 || cols_ <= 0) return out;
    if (!rule.pairs.empty() && rule.pairs[0].graph >= 0) {   // a body is all one kind
        collect_assignments(rule, out);
        return out;
    }
    int r0 = only_row >= 0 ? only_row : 0, r1 = only_row >= 0 ? only_row + 1 : rows_;
    int c0 = only_col >= 0 ? only_col : 0, c1 = only_col >= 0 ? only_col + 1 : cols_;
    for (int r = r0; r < r1; ++r)
        for (int c = c0; c < c1; ++c)
            for (int pi = 0; pi < (int)rule.pairs.size(); ++pi) {
                auto const& pair = rule.pairs[pi];
                if (pair.lhs.empty() || !rule.tested(pair.sub_rule_idx)) continue;
                if (r + pair.lhs[0].rows > rows_ || c + pair.lhs[0].cols > cols_) continue;
                if (match_at(pair, r, c)) out.push_back({pi, r, c});
            }
    return out;
}

// Depth-first over the slots, each trying nodes in ascending id order, so
// full assignments come out lexicographically - the pinned order in which
// rule guards draw. Test and edge lines are phase 1: pure, checked as soon as
// their slots are assigned. A slot joined to an earlier one ranges over that
// node's adjacency set, ascending too, so the order is unchanged.
void machine::collect_assignments(compiled_rule const& rule, std::vector<match>& out) {
    for (int pi = 0; pi < (int)rule.pairs.size(); ++pi) {
        auto const& pair = rule.pairs[pi];
        if (pair.graph < 0 || !rule.tested(pair.sub_rule_idx)) continue;
        graph_data const& g = graph(pair.graph);
        int k = (int)pair.var_names.size();
        if (k == 0 || g.node_count() < k) continue;
        std::vector<std::vector<int>> joined(k);   // per slot: the earlier slots it is adjacent to
        for (auto const& e : pair.node_edges) {
            int lo = std::min(e.a, e.b), hi = std::max(e.a, e.b);
            joined[(size_t)hi].push_back(lo);
        }
        std::vector<int> nodes(k, -1);
        auto fits = [&](int s, int n) {
            for (int i = 0; i < s; ++i)
                if (nodes[(size_t)i] == n) return false;   // distinct variables, distinct nodes
            for (int j : joined[(size_t)s]) {
                auto const& adj = g.adj[(size_t)n];
                if (!std::binary_search(adj.begin(), adj.end(), nodes[(size_t)j])) return false;
            }
            return true;
        };
        // Under symmetry=none, the matching assignments so far: one that a
        // symmetry of the pair maps onto one of them is its duplicate.
        std::set<std::vector<int>> kept;
        std::vector<int> image(k);
        // Phase 2 on a full assignment: rule guards, in written order. A
        // duplicate is dropped after them, so the guards draw as without it.
        auto accept = [&] {
            int at = (int)assigned_.size();
            assigned_.insert(assigned_.end(), nodes.begin(), nodes.end());
            cur_pair_  = &pair;
            cur_nodes_ = at;
            for (auto const& gd : pair.guards)
                if (eval(gd.expr, 0, 0) == 0) { assigned_.resize((size_t)at); return; }   // reads no x/y
            if (!pair.symmetries.empty()) {
                for (auto const& perm : pair.symmetries) {   // image[perm[s]] = nodes[s]
                    for (int s = 0; s < k; ++s) image[(size_t)perm[(size_t)s]] = nodes[(size_t)s];
                    if (kept.count(image)) { assigned_.resize((size_t)at); return; }
                }
                kept.insert(nodes);
            }
            out.push_back({pi, 0, 0, at});
        };
        auto assign = [&](auto& self, int s) -> void {
            if (s == k) { accept(); return; }
            auto take = [&](int n) {
                if (!fits(s, n)) return;
                nodes[(size_t)s] = n;
                self(self, s + 1);
            };
            if (!joined[(size_t)s].empty())
                for (int n : g.adj[(size_t)nodes[(size_t)joined[(size_t)s][0]]]) take(n);
            else
                for (int n = 0; n < g.node_count(); ++n) take(n);
            nodes[(size_t)s] = -1;
        };
        assign(assign, 0);
    }
}

// Two phases: every bare and binding cell of every pattern first - pure,
// so their order is unobservable - then expression and `where` cells and
// rule guards in match-side order, cells row-major. Only phase 2 can draw,
// so a candidate its bare cells reject consumes no draws.
bool machine::match_at(compiled_pair const& pair, int row, int col) {
    cur_pair_ = &pair;
    anchor_row_ = row;
    anchor_col_ = col;
    for (auto const& pat : pair.lhs) {
        if (pat.is_where) continue;
        if (pat.grid_id < 0) return false;
        grid_state const& g = grids_[pat.grid_id];
        if (row + pat.rows > g.rows || col + pat.cols > g.cols) return false;
        // a bare cell holding a parameter is a pure expression of the
        // call's arguments: it draws nothing, so it is tested here too
        auto want = [&](match_probe const& p) -> int64_t {
            return p.expr >= 0 ? (int64_t)eval(p.expr, col + p.c, row + p.r) : p.val;
        };
        if (pat.is_number) {
            for (auto const& p : pat.bare)   // by value
                if (g.get(row + p.r, col + p.c) != want(p)) return false;
            for (auto const& p : pat.bare_ne)   // `!.`: any stored number
                if (g.get(row + p.r, col + p.c) == p.val) return false;
        } else {
            for (auto const& p : pat.bare)   // mask overlap
                if ((g.get(row + p.r, col + p.c) & want(p)) == 0) return false;
        }
    }
    // Binding cells: each site is non-empty (in a graph pattern: a node
    // covers it), every other binding cell equals its site exactly. Their
    // patterns' bounds were checked above.
    for (auto const& s : pair.var_sites) {
        if (s.graph >= 0) {
            if (site_value(s, row, col) < 0) return false;
            continue;
        }
        grid_state const& g = grids_[(size_t)s.grid];
        int64_t v = g.get(row + s.r, col + s.c);
        if (g.is_number ? v == num_empty : (v & tag_empty) != 0) return false;
    }
    for (auto const& k : pair.var_checks)
        if (site_value(k.at, row, col) != var_value(pair, k.slot, row, col)) return false;
    // Item by item in match-side order: each pattern's expression cells, then
    // the rule guards written after it.
    size_t gi = 0;
    for (size_t pi = 0; pi < pair.lhs.size(); ++pi) {
        if (!match_computed(pair.lhs[pi], row, col)) return false;
        for (; gi < pair.guards.size() && pair.guards[gi].after == (int)pi + 1; ++gi)
            if (eval(pair.guards[gi].expr, col, row) == 0) return false;   // reads no x/y
    }
    return true;
}

bool machine::match_computed(compiled_pattern const& pat, int row, int col) {
    if (pat.is_where) {   // every cell's boolean must hold
        for (auto const& p : pat.computed)
            if (eval(p.expr, col + p.c, row + p.r) == 0) return false;
        return true;
    }
    if (pat.computed.empty()) return true;
    grid_state const& g = grids_[pat.grid_id];
    for (auto const& p : pat.computed) {
        int64_t stored = g.get(row + p.r, col + p.c);
        long long want = eval(p.expr, col + p.c, row + p.r);
        if (pat.is_number ? stored != want : (stored & want) == 0) return false;
    }
    return true;
}

// The write footprint is every non-wildcard cell of every write-tree leaf —
// conservative across { any } branches; the mask is (grid, cell)-keyed and
// write-only.
bool machine::conflicts(compiled_pair const& pair, match const& m,
                        std::unordered_set<uint64_t> const& written) {
    if (written.empty()) return false;
    return for_write_cells(pair, m, [&](int grid, int flat) {
        return written.count(mask_key(grid, flat)) != 0;
    });
}

template <class F>
bool machine::for_write_cells(compiled_pair const& pair, match const& m, F&& f) {
    std::vector<compiled_pattern const*> leaves;
    collect_write_leaves(pair.rhs, leaves);
    for (auto const* pp : leaves) {
        auto const& pat = *pp;
        if (pat.grid_id < 0) continue;
        if (pat.extent >= 0) {   // a node extent: its node's region, whatever its cell
            if (pat.cells.empty() || pat.cells[0].what == compiled_cell::kind::wildcard) continue;
            graph_data const& g = graph(pair.graph);
            int n = assigned_[(size_t)(m.nodes + pat.extent)];
            for (int const* c = g.region_begin(n); c != g.region_end(n); ++c)
                if (f(pat.grid_id, *c)) return true;
            continue;
        }
        int cols = grids_[pat.grid_id].cols;
        for (int r = 0; r < pat.rows; ++r)
            for (int c = 0; c < pat.cols; ++c) {
                if (pat.at(r, c).what == compiled_cell::kind::wildcard) continue;
                if (f(pat.grid_id, (m.row + r) * cols + (m.col + c))) return true;
            }
    }
    return false;
}

void machine::resolve_write(compiled_write_term const& t,
                            std::vector<compiled_pattern const*>& out) {
    switch (t.what) {
    case compiled_write_term::kind::leaf:
        out.push_back(&t.pattern);
        return;
    case compiled_write_term::kind::all:
        for (auto const& it : t.items) resolve_write(it, out);
        return;
    case compiled_write_term::kind::any: {
        if (t.items.empty()) return;
        int total = 0;
        for (auto const& it : t.items) total += it.weight;
        int chosen = 0;
        if (total > 0) {
            int roll = (int)uniform((uint64_t)total);
            int acc = 0;   // the node's one draw, before recursing (outer-first)
            for (int i = 0; i < (int)t.items.size(); ++i) {
                acc += t.items[i].weight;
                if (roll < acc) { chosen = i; break; }
            }
        }
        resolve_write(t.items[chosen], out);
        return;
    }
    }
}

void machine::apply(compiled_pair const& pair, match const& m,
                    std::unordered_set<uint64_t>& written) {
    cur_pair_ = &pair;
    anchor_row_ = m.row;
    anchor_col_ = m.col;
    cur_nodes_ = m.nodes;
    std::vector<compiled_pattern const*> writes;
    resolve_write(pair.rhs, writes);
    for (auto const* pp : writes) {
        auto const& pat = *pp;
        if (pat.grid_id < 0) continue;
        grid_state& g = grids_[pat.grid_id];
        g.written = true;
        if (pat.extent >= 0) {   // one cell over the node's region, row-major
            if (pat.cells.empty()) continue;
            auto const& cell = pat.cells[0];
            if (cell.what == compiled_cell::kind::wildcard) continue;
            graph_data const& gd = graph(pair.graph);
            int n = assigned_[(size_t)(m.nodes + pat.extent)];
            for (int const* c = gd.region_begin(n); c != gd.region_end(n); ++c) {
                g.back[(size_t)*c] = cell.what == compiled_cell::kind::expr
                                   ? eval(cell.expr, *c % g.cols, *c / g.cols)
                                   : cell.val;
                written.insert(mask_key(pat.grid_id, *c));
            }
            continue;
        }
        for (int r = 0; r < pat.rows; ++r)
            for (int c = 0; c < pat.cols; ++c) {
                auto const& cell = pat.at(r, c);
                if (cell.what == compiled_cell::kind::wildcard) continue;   // '*': preserve
                int flat = (m.row + r) * g.cols + (m.col + c);
                g.back[flat] = cell.what == compiled_cell::kind::expr
                             ? eval(cell.expr, m.col + c, m.row + r)
                             : cell.what == compiled_cell::kind::variable
                             ? var_value(pair, cell.var, m.row, m.col)
                             : cell.val;
                written.insert(mask_key(pat.grid_id, flat));
            }
    }
}

std::shared_ptr<level_data const> machine::snapshot() const {
    auto d = std::make_shared<level_data>();
    d->info = prog_;
    d->width  = cols_;
    d->height = rows_;
    // Mid-batch the back buffer is the visible state: committed statements
    // plus this batch's applications so far.
    for (int i = 0; i < (int)grids_.size(); ++i)
        d->layers.push_back({prog_->layers[i].tag_id,
                             in_batch_ ? grids_[i].back : grids_[i].front});
    return d;
}

}  // namespace ls::internal
