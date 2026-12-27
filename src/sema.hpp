#pragma once
#include "ast.hpp"
#include "diagnostic.hpp"
#include <cstdint>
#include <functional>
#include <string_view>
#include <vector>

namespace ls {

// ── name lookup ───────────────────────────────────────────────────────────────
//
// Every table the compiler resolves by name is a short sequence searched
// linearly: `index_of` finds a position (-1 = none), `lookup` a row keyed by
// its `name` member (null = none).

template <class Range, class Key, class Proj = std::identity>
int index_of(Range const& range, Key const& key, Proj proj = {}) {
    int i = 0;
    for (auto const& x : range) {
        if (std::invoke(proj, x) == key) return i;
        ++i;
    }
    return -1;
}

template <class Table, class Key>
auto lookup(Table const& table, Key const& key) -> decltype(&*std::begin(table)) {
    for (auto const& row : table)
        if (row.name == key) return &row;
    return nullptr;
}

// ── cell encoding ─────────────────────────────────────────────────────────────
//
// Tag grid cells store a 32-bit mask: bit 0 = empty, value i on bit i+1;
// matching is any-overlap `(stored & mask) != 0`. Number grid
// cells store the integer directly with a dedicated empty sentinel.
constexpr int64_t tag_empty = 0x1;
constexpr int64_t num_empty = INT64_MIN;

inline int64_t tag_bit(int value_id) { return int64_t{1} << (value_id + 1); }

// The where pseudo-layer has no real grid id.
constexpr int where_grid = -2;

// ── compiled expressions ─────────────────────────────────────────────────────
//
// Nodes live in one flat arena (`compiled::exprs`), referenced by index — no
// pointer ownership, trivially copyable, and variant transforms share nodes
// by index (same-position reads make expressions position-independent).

enum class ce_kind {
    int_lit,       // val = integer (also the number-empty sentinel)
    mask_lit,      // val = tag mask constant
    grid_read,     // ref = grid id, read at the current position
    param_read,    // ref = param id
    pos_x, pos_y, width, height,
    neg, not_,
    add, sub, mul, div_,
    lt, le, gt, ge, eq, ne,
    and_, or_, bit_or,
    is_,           // mask match: (a & b) != 0
    compl_,        // tag complement: val (the tagset's bit 0 and value bits) & ~a
    // built-ins: if is eager — both branches always evaluate
    if_, min_, max_, abs_, clamp_, mod_,
    random_,       // the one impure built-in: one PRNG draw per evaluation
    // emptiness tests (read the cell raw, bypassing number→0 coercion)
    is_empty, is_not_empty,   // ref = grid id; val = 1 when a number grid
    has,           // ref = tag grid id, val = mask: the cell overlaps it (a bare-tag pred)
    var_read,      // ref = the pair's variable slot; a node variable reads its node id
    arg_read,      // ref = a value parameter's slot in the current call frame (section 5.14)
    // node attributes `n.degree`, `n.size`, `n.value`: ref = graph id, a = the node
    degree_, size_, value_,
    // `map.size` at a cell: the attribute (val: 0 degree, 1 size, 2 value) of
    // the node of graph ref covering (x, y); an uncovered cell reads 0, or
    // empty for value
    cell_attr_,
    // a region read in a comparison, `n.g op b`: true iff it holds at every
    // cell of node a's region (graph ref) in grid c2; val = region_op | flags
    region_,
    // global queries: count(s) (val = selector id), nodes(g) / edges(g) (ref = graph)
    gcount_, gnodes_, gedges_,
    // graph functions: ref = graph id, a = the node; the targeted ones take
    // a selector (val = selector id) or a node (b = its expr; val = -1)
    distance_,     // unreachable is graph_unreachable
    neighbors_,
    adjacent_,     // neighbors > 0
    reachable_,    // distance < graph_unreachable
    contact_,      // how much joins two adjacent nodes; b is always a node
    // quantifiers: val = selector id, tested against the node's own cells
    count_,        // cells of the region the selector matches
    some_,         // count > 0
    // farthest(n, t, u): t as for distance; u a selector (c2 = its id), a
    // node (c = its expr), or omitted (c2 = farthest_every_node)
    farthest_,
};

// What `distance` gives when no target node is reachable: 2^30, larger than
// every real distance (section 5.12).
constexpr long long graph_unreachable = 1ll << 30;

// farthest's c2 when u is omitted: u is every node of the graph.
constexpr int farthest_every_node = -2;

// A region read's comparison, the region on the left (`3 < n.g` is stored as
// `n.g > 3`), and its flags.
enum region_op : long long { region_is, region_eq, region_ne, region_lt, region_le,
                             region_gt, region_ge };
constexpr long long region_op_bits   = 0xf;
constexpr long long region_complement = 1 << 4;   // `!n.g`: complement each cell's read
constexpr long long region_raw        = 1 << 5;   // `n.g == .` on a number grid: compare raw

struct compiled_expr {
    ce_kind   kind{ce_kind::int_lit};
    long long val{0};
    int       ref{-1};            // grid_read / param_read / is_empty / var_read
    int       a{-1}, b{-1}, c{-1};   // child indices into the arena
    int       c2{-1};             // farthest_: u's selector id, or farthest_every_node
};

// ── compiled program ──────────────────────────────────────────────────────────
//
// `compiled` is self-contained: sema copies every name and table the runtime
// and the public API need, and the AST dies after analysis. It is immutable
// after analyze() and shared (const) by generators, runs, and levels.

struct compiled_cell {
    enum class kind { wildcard, value, expr, variable } what{kind::value};
    int64_t val{0};    // kind::value — mask (tag grid) or number
    int     expr{-1};  // kind::expr — arena index (matches/writes computed);
                       // kind::value on the match side — a bare cell holding a
                       // parameter: a pure expression of the call's arguments,
                       // tested in phase 1 like a literal (-1 = the literal `val`)
    int     var{-1};   // kind::variable — the pair's variable slot:
                       // binds on the match side, writes its value on the write side
    bool    ne{false}; // kind::value in a number grid: matches any value but `val`
                       // (`!.` = not the empty sentinel)
};

// One cell the matcher tests, at its offset from the anchor.
struct match_probe {
    int     r{0}, c{0};
    int64_t val{0};    // bare: the value to test against
    int     expr{-1};  // computed: arena index; bare: a parameter cell's value, or -1
};

struct compiled_pattern {
    int  grid_id{-1};        // layer index (a graph's source), or where_grid
    int  graph_id{-1};       // a graph pattern: the graph it tests
    bool is_number{false};
    bool is_where{false};
    int  rows{0}, cols{0};
    std::vector<compiled_cell> cells;   // flat, row-major
    // A graph write `n.g = c` (graph pairs' writes only): the slot of the
    // node whose region its one cell covers; -1 = an ordinary pattern.
    int  extent{-1};

    // Match side only, filled per variant: the cells of each matching phase
    // in row-major order, wildcards dropped.
    std::vector<match_probe> bare;       // value cells
    std::vector<match_probe> bare_ne;    // number grids: cells that must differ from val (`!.`)
    std::vector<match_probe> computed;   // expression and `where` cells

    compiled_cell const& at(int r, int c) const { return cells[r * cols + c]; }
};

// Compiled recursive write term. The runtime resolves a tree to
// its applied leaves per application ({ all } = every item, { any } = one
// weighted draw per node); footprints/conflicts use every leaf, conservative
// across { any } branches.
struct compiled_write_term {
    enum class kind { leaf, all, any } what{kind::leaf};
    int                              weight{1};
    compiled_pattern                 pattern;   // leaf
    std::vector<compiled_write_term> items;     // all / any
};

// Collect the leaf patterns of a write tree: every leaf (the conservative
// write footprint used by the conflict mask), or with `certain` only the
// leaves every resolution writes ({ any } branches skipped).
inline void collect_write_leaves(compiled_write_term const& t,
                                 std::vector<compiled_pattern const*>& out,
                                 bool certain = false) {
    if (t.what == compiled_write_term::kind::leaf) { out.push_back(&t.pattern); return; }
    if (certain && t.what == compiled_write_term::kind::any) return;
    for (auto const& it : t.items) collect_write_leaves(it, out, certain);
}

// One match-write pair, post-expansion: LHS patterns conjoined at one anchor,
// a write tree, and the declaring sub-rule's index (the `ordered` priority
// key, step 3).
struct compiled_pair {
    std::vector<compiled_pattern> lhs;
    // Rule guards: boolean expressions evaluated once per candidate, in phase 2
    // after the expression cells of the first `after` patterns. Variant
    // transforms leave them unchanged and share their arena indices.
    struct guard { int expr{-1}; int after{1}; };
    std::vector<guard>            guards;
    compiled_write_term           rhs;
    int                           sub_rule_idx{0};
    std::vector<std::string>      var_names;   // by slot, without the '?'
    // Filled per variant: each variable's first binding cell (its site, which
    // also supplies its value) and every other binding cell, which must
    // equal the site. Offsets are from the anchor.
    // A site in a graph pattern (graph >= 0) binds the node covering it;
    // `grid` is then the graph's source.
    struct var_site  { int grid{-1}; int r{0}, c{0}; int graph{-1}; };
    struct var_check { int slot{0}; var_site at; };
    std::vector<var_site>         var_sites;    // by slot
    std::vector<var_check>        var_checks;
    // Which transform of the declared sub-rule this variant is, as the
    // attributes produced it: rotation= then symmetry=. Identity is 0 / none.
    // Display and tooling only; the runtime never reads them.
    enum class mirror : uint8_t { none, h, v, both };
    int16_t                       rotation{0};   // 0, 90, 180, 270
    mirror                        flip{mirror::none};

    // A graph pair (graph >= 0) has no patterns and no anchor: a candidate
    // assigns one distinct node of `graph` to each variable slot, in
    // lexicographic node-id order over the slots (declaration order), such
    // that every edge line holds. Its write leaves are graph writes.
    int                           graph{-1};
    struct node_edge { int a{0}, b{0}; };   // `?a -- ?b`: slots of adjacent nodes
    std::vector<node_edge>        node_edges;
    // Under `symmetry=none`: the permutations of the slots, other than the
    // identity, that map the pair onto itself (section 5.13). A matching
    // assignment is dropped when one of them maps it onto an earlier one.
    std::vector<std::vector<int>> symmetries;
};

struct compiled_rule {
    std::string                name;      // an inline rule's is its source position, "inline@L:C"
    bool                       is_inline{false};   // written in a statement
    body_combinator            body{body_combinator::none};   // `ordered` matters at runtime
    std::vector<compiled_pair> pairs;   // all symmetry/rotation variants, deduped
    std::vector<int>           sub_weights;   // by sub_rule_idx; read only under an `any` body
    // An `any` sub-rule of weight 0 is never tested, as if absent.
    bool tested(int sub_rule) const {
        return body != body_combinator::any || sub_weights[(size_t)sub_rule] > 0;
    }
};

// ── operations ───────────────────────────────────────────────────────────────

enum class op_kind { resize, upscale, trim, mirror, pad, path, bsp, voronoi, noise, distance, clear };

struct compiled_op {
    op_kind kind{op_kind::trim};
    // The `int` arguments (resize w/h, upscale n/m, pad sides): statement-scope
    // expressions, in written order - the order they evaluate
    // in when the statement is reached. `param` is the parameter's index.
    struct int_arg { int param{0}; int expr{-1}; };
    // `param`s (table positions) the executors read
    static constexpr int path_connectivity = 6;
    static constexpr int distance_connectivity = 3;
    static constexpr int bsp_min = 1, bsp_max = 2, bsp_split = 3;
    static constexpr int noise_lo = 1, noise_hi = 2, noise_scale = 3,
                         noise_octaves = 4, noise_persistence = 5;
    std::vector<int_arg> int_args;
    int w{0};   // mirror axis: 1 = horizontal; noise normalize: 1 = rank, 0 = range;
                // voronoi metric: 0 = euclidean, else the step adjacency (4 or 8);
                // pad: 1 = one margin for every side, 4 = top, right, bottom, left
    bool has_max{false};   // bsp: `max` supplied
    // path, voronoi, distance
    // `pred` arguments: boolean expressions per cell (a bare tag compiles to `has`)
    int            from{-1}, to{-1};
    int            passable{-1};    // -1 → default: non-empty in any layer
    int            sites{-1};       // voronoi
    int            within{-1};      // voronoi; -1 → every cell
    int            into_grid{-1};
    int            write{-1};       // expr arena index, typed by into_grid
    int            over_graph{-1};  // path: route over this graph's nodes; -1 → grid cells
    int            cost{-1};        // expr arena index; -1 → constant 1 (BFS)
};

// ── program ───────────────────────────────────────────────────────────────────

// One value argument of a call (section 5.14): `expr` evaluated into `slot`
// of the new frame. `callee`: a default, which reads the new frame's earlier
// slots; else an argument, which reads the caller's frame.
struct arg_eval {
    int  slot{0};
    int  expr{-1};
    bool callee{false};
};

struct compiled_stmt {
    // reset: restart the enclosing sequence's iteration when `guard` holds,
    // at most `count` times per iteration (-1 = unbounded); section 6.10
    enum class kind { op_call, apply, reset } what{kind::apply};
    source_loc  loc;
    compiled_op op;                       // op_call
    apply_mode  mode{apply_mode::everywhere};   // how many applications, and what each sees
    int         count{-1};        // count expr arena index; -1 = none: once = 1,
                                  // everywhere = all, grow/settle = fixpoint
    bool        percent{false};   // scatter(P%): the count is P
    int         place_x{-1}, place_y{-1};   // place(x, y): the anchor's expr arena indices
    int         rule_id{-1};   // apply over a rule (an instance, for grid parameters)
    int         seq_id{-1};    // apply over a sequence: once or settle (its declaration)
    int         seq_inst{-1};  // the instance of `seq_id` it applies; -1 = sequences[seq_id]
    int         guard{-1};   // `when` expr arena index; -1 = unguarded
    // A call to a named rule or sequence opens a frame of `nslots` value
    // parameters, filled from `args` in order after the count; an inline
    // rule reads its sequence's frame (new_frame false).
    bool                  new_frame{false};
    int                   nslots{0};
    std::vector<arg_eval> args;
};

// A named statement list, applied by name like a rule; one run of
// the body is an iteration.
struct compiled_sequence {
    std::string                name;
    source_loc                 loc;   // its declaration, for warnings
    std::vector<compiled_stmt> stmts;
    // Its body holds a `reset`: every iteration keeps its start state to
    // restore (section 10.7).
    bool                       has_reset{false};
    // As an entry: its parameters' defaults, in signature order (section
    // 5.14). A parameter without a default makes it an invalid entry.
    int                        nslots{0};
    std::vector<arg_eval>      entry_args;
    std::string                entry_error;   // "" = a valid entry
};

struct compiled_layer {
    std::string name;
    int         tag_id{-1};   // index into tag_names/tag_values; -1 = number grid
};

// A graph layer: a read-only view of its source grid, extracted on every
// read. Node cells are the source's non-empty cells overlapping `nodes`
// (every non-empty cell of a number grid); connector cells overlap `edges`.
struct compiled_graph {
    std::string name;
    int         source{-1};   // grid id
    int64_t     nodes{0};     // value bits; tag sources only
    int64_t     edges{0};     // value bits; 0 = no connectors
};

// The argument of `distance` and `neighbors`: a one-cell pattern on a grid.
// It selects a node when one of the node's cells matches.
struct compiled_selector {
    int     grid{-1};
    int64_t val{0};     // a mask (tag grid) or a number
    bool    ne{false};  // number grid: matches any value but `val` (`!.`)
    int     expr{-1};   // a cell holding a parameter: its value, evaluated per read; -1 = `val`
};

struct compiled {
    std::vector<std::string>              tag_names;
    std::vector<std::vector<std::string>> tag_values;   // [tag_id][value_id]
    // named masks per tagset, in declaration order
    struct named_mask {
        std::string name;
        int64_t     mask{0};          // resolved; may include bit 0 (empty)
        bool        complement{false};   // has a '!', itself or through a name
        bool        dot{false};          // has a '.', itself or through a name
        // a legal write-side mask: no '!', and '.' only on its own (section 3)
        bool writable() const { return !complement && (mask == 1 || (mask & 1) == 0); }
    };
    std::vector<std::vector<named_mask>> named_masks;
    std::vector<compiled_layer>           layers;
    std::vector<compiled_graph>           graphs;   // not in the layer order
    std::vector<compiled_selector>        selectors;
    std::vector<compiled_rule>            rules;
    std::vector<compiled_sequence>        sequences;   // canonical order = API ids
    // instances of sequences with grid parameters, one per grid binding a
    // call makes (section 5.14); a statement names one with `seq_inst`
    std::vector<compiled_sequence>        seq_instances;
    std::vector<std::string>              modules;     // canonical names, canonical order
    std::vector<std::string>              module_labels;   // by module id: names in diagnostics
    std::vector<compiled_expr>            exprs;   // the expression arena

    // params: startup_exprs run once, in declaration order, when the
    // inputs bind — a default only when its param was not supplied.
    std::vector<std::string> param_names;
    struct startup_expr { int param; int expr; bool is_default; };
    std::vector<startup_expr> startup_exprs;

    int param_id(std::string_view name) const { return index_of(param_names, name); }
    // A name's mask within a tagset: a value's bit or a named mask's mask;
    // 0 = unknown.
    int64_t mask_of(int tag, std::string_view name) const {
        int vid = value_id(tag, name);
        if (vid >= 0) return tag_bit(vid);
        auto u = named(tag, name);
        return u ? u->mask : 0;
    }
    // A tagset's named mask, or null.
    named_mask const* named(int tag, std::string_view name) const {
        int u = named_mask_id(tag, name);
        return u >= 0 ? &named_masks[(size_t)tag][(size_t)u] : nullptr;
    }

    int layer_id(std::string_view name) const { return index_of(layers, name, &compiled_layer::name); }
    int graph_id(std::string_view name) const { return index_of(graphs, name, &compiled_graph::name); }
    int tag_id(std::string_view name) const   { return index_of(tag_names, name); }
    int value_id(int tag, std::string_view name) const {
        if (tag < 0 || tag >= (int)tag_values.size()) return -1;
        return index_of(tag_values[(size_t)tag], name);
    }
    int named_mask_id(int tag, std::string_view name) const {
        if (tag < 0 || tag >= (int)named_masks.size()) return -1;
        return index_of(named_masks[(size_t)tag], name, &named_mask::name);
    }
};

struct module_closure;

// Analyze a loaded module closure into a self-contained compiled
// artifact. Returns false (with diagnostics) on any error. `best_effort`
// keeps going through later phases despite errors — editor tooling wants
// every table the closure still supports (plus the extra diagnostics), not a
// first-phase bail.
bool analyze(module_closure const& mods, compiled& out, diagnostics& diags,
             bool best_effort = false);

}  // namespace ls
