#include "sema.hpp"
#include "lexer.hpp"
#include "modules.hpp"
#include <algorithm>
#include <cassert>
#include <map>
#include <optional>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace ls {

namespace {

// ── pattern transforms ───────────────────────────────────────────────────────
//
// Applied at compile time to expand symmetry/rotation variants. The both-axis
// flip IS the 180° rotation, so flip_both doubles as rot180; the per-sub-rule
// dedup below collapses the coincidence.

enum class transform { identity, flip_h, flip_v, flip_both, rot90, rot270 };

compiled_pattern transform_pattern(transform k, compiled_pattern const& p) {
    compiled_pattern out = p;
    bool swaps = (k == transform::rot90 || k == transform::rot270);
    out.rows = swaps ? p.cols : p.rows;
    out.cols = swaps ? p.rows : p.cols;
    for (int r = 0; r < out.rows; ++r)
        for (int c = 0; c < out.cols; ++c) {
            int sr = r, sc = c;
            switch (k) {
            case transform::identity:                                     break;
            case transform::flip_h:    sc = p.cols - 1 - c;               break;
            case transform::flip_v:    sr = p.rows - 1 - r;               break;
            case transform::flip_both: sr = p.rows - 1 - r;
                                       sc = p.cols - 1 - c;               break;
            case transform::rot90:     sr = p.rows - 1 - c; sc = r;       break;   // cw
            case transform::rot270:    sr = c; sc = p.cols - 1 - r;       break;   // ccw
            }
            out.cells[r * out.cols + c] = p.cells[sr * p.cols + sc];
        }
    return out;
}

// Split a match-side pattern's cells into the matcher's two phases, in the
// variant's row-major order.
void index_probes(compiled_pattern& p) {
    p.bare.clear();
    p.bare_ne.clear();
    p.computed.clear();
    for (int r = 0; r < p.rows; ++r)
        for (int c = 0; c < p.cols; ++c) {
            auto const& cell = p.at(r, c);
            if (cell.what == compiled_cell::kind::value && !p.is_where)
                (cell.ne ? p.bare_ne : p.bare).push_back({r, c, cell.val, cell.expr});
            else if (cell.expr >= 0)
                p.computed.push_back({r, c, 0, cell.expr});
        }
}

// Index a variant for the matcher: per-pattern phase lists, then the
// variables' sites and the equality checks of their other binding cells.
void index_pair(compiled_pair& pair) {
    pair.var_sites.assign(pair.var_names.size(), {});
    pair.var_checks.clear();
    for (auto& pat : pair.lhs) {
        index_probes(pat);
        if (pat.is_where || pat.grid_id < 0) continue;
        for (int r = 0; r < pat.rows; ++r)
            for (int c = 0; c < pat.cols; ++c) {
                auto const& cell = pat.at(r, c);
                if (cell.what != compiled_cell::kind::variable) continue;
                compiled_pair::var_site at{pat.grid_id, r, c, pat.graph_id};
                auto& site = pair.var_sites[(size_t)cell.var];
                if (site.grid < 0) site = at;
                else pair.var_checks.push_back({cell.var, at});
            }
    }
}

compiled_write_term transform_write_term(transform k, compiled_write_term const& t) {
    compiled_write_term out;
    out.what   = t.what;
    out.weight = t.weight;
    if (t.what == compiled_write_term::kind::leaf)
        out.pattern = transform_pattern(k, t.pattern);
    else
        for (auto const& it : t.items)
            out.items.push_back(transform_write_term(k, it));
    return out;
}

compiled_pair transform_pair(transform k, compiled_pair const& pair) {
    compiled_pair out;
    out.sub_rule_idx = pair.sub_rule_idx;
    out.var_names = pair.var_names;
    out.guards = pair.guards;
    for (auto const& pat : pair.lhs)
        out.lhs.push_back(transform_pattern(k, pat));
    out.rhs = transform_write_term(k, pair.rhs);
    return out;
}

bool patterns_equal(compiled_pattern const& a, compiled_pattern const& b) {
    if (a.grid_id != b.grid_id || a.graph_id != b.graph_id || a.rows != b.rows ||
        a.cols != b.cols) return false;
    for (int i = 0; i < (int)a.cells.size(); ++i)
        if (a.cells[i].what != b.cells[i].what || a.cells[i].val != b.cells[i].val ||
            a.cells[i].expr != b.cells[i].expr ||  // transforms share arena indices
            a.cells[i].var != b.cells[i].var ||    // and variable slots, i.e. names
            a.cells[i].ne != b.cells[i].ne)
            return false;
    return true;
}

// Structural write-tree equality: same combinator nesting, same item order,
// same weights, cell-identical leaves.
bool write_terms_equal(compiled_write_term const& a, compiled_write_term const& b) {
    if (a.what != b.what || a.weight != b.weight) return false;
    if (a.what == compiled_write_term::kind::leaf)
        return patterns_equal(a.pattern, b.pattern);
    if (a.items.size() != b.items.size()) return false;
    for (int i = 0; i < (int)a.items.size(); ++i)
        if (!write_terms_equal(a.items[i], b.items[i])) return false;
    return true;
}

// Variant dedup key: two variants are duplicates iff both the
// match side (rule guards included) and the write tree are structurally
// equal. A same-LHS variant with different writes survives as its own
// candidate.
bool pairs_equal(compiled_pair const& a, compiled_pair const& b) {
    if (a.lhs.size() != b.lhs.size() || a.guards.size() != b.guards.size()) return false;
    for (int i = 0; i < (int)a.lhs.size(); ++i)
        if (!patterns_equal(a.lhs[i], b.lhs[i])) return false;
    for (int i = 0; i < (int)a.guards.size(); ++i)   // shared arena indices, as cells
        if (a.guards[i].expr != b.guards[i].expr || a.guards[i].after != b.guards[i].after)
            return false;
    return write_terms_equal(a.rhs, b.rhs);
}

// The kinds of value an expression can have.
enum class val_type { num, mask, boolean, node };

// ── name tables ───────────────────────────────────────────────────────────────
//
// Every closed set the language resolves by name (built-ins, operations,
// attribute values, enum words) is a table of rows keyed by `name`; one
// lookup serves them all, and diagnostics list the allowed keys from the
// same rows.


inline std::string key_text(char const* k) { return k; }
inline std::string key_text(long long k)   { return std::to_string(k); }

template <class Table>
std::string allowed_keys(Table const& table) {
    std::string out;
    for (auto const& row : table) out += (out.empty() ? "" : ", ") + key_text(row.name);
    return out;
}

// Rule attributes: the variants each `symmetry` value adds, and each
// `rotation` angle's transform. symmetry=all is four variants: identity + H +
// V + both-axis; the both-axis flip IS the 180° rotation, and the
// per-sub-rule dedup collapses the coincidence.
using mirror = compiled_pair::mirror;
struct symmetry_row {
    char const* name;
    std::vector<std::pair<transform, mirror>> variants;
};
static const symmetry_row symmetries[] = {
    {"none",       {{transform::identity, mirror::none}}},
    {"horizontal", {{transform::identity, mirror::none}, {transform::flip_h, mirror::h}}},
    {"vertical",   {{transform::identity, mirror::none}, {transform::flip_v, mirror::v}}},
    {"all",        {{transform::identity, mirror::none}, {transform::flip_h, mirror::h},
                    {transform::flip_v, mirror::v}, {transform::flip_both, mirror::both}}},
};
struct rotation_row { long long name; transform k; };
static const rotation_row rotations[] = {
    {90, transform::rot90}, {180, transform::flip_both}, {270, transform::rot270},
};

// The unary and binary operators, with their operand and result types. A
// `same_kind` operator takes two numbers or two tag values.
struct operator_row {
    expr_kind   name;
    ce_kind     code;
    val_type    operand;
    bool        same_kind;
    val_type    result;
    char const* message;
};
static constexpr char const* arith = "arithmetic operator requires numeric operands";
static constexpr char const* rel   = "relational operator requires numeric operands";
static constexpr char const* logic = "'&&' / '||' require boolean operands";
static constexpr char const* equal = "'==' / '!=' require two numbers, two tag values, or two nodes";
static const operator_row operators[] = {
    {expr_kind::neg,    ce_kind::neg,    val_type::num,     false, val_type::num,     "unary '-' requires a number"},
    {expr_kind::add,    ce_kind::add,    val_type::num,     false, val_type::num,     arith},
    {expr_kind::sub,    ce_kind::sub,    val_type::num,     false, val_type::num,     arith},
    {expr_kind::mul,    ce_kind::mul,    val_type::num,     false, val_type::num,     arith},
    {expr_kind::div_,   ce_kind::div_,   val_type::num,     false, val_type::num,     arith},
    {expr_kind::lt,     ce_kind::lt,     val_type::num,     false, val_type::boolean, rel},
    {expr_kind::le,     ce_kind::le,     val_type::num,     false, val_type::boolean, rel},
    {expr_kind::gt,     ce_kind::gt,     val_type::num,     false, val_type::boolean, rel},
    {expr_kind::ge,     ce_kind::ge,     val_type::num,     false, val_type::boolean, rel},
    {expr_kind::eq,     ce_kind::eq,     val_type::num,     true,  val_type::boolean, equal},
    {expr_kind::ne,     ce_kind::ne,     val_type::num,     true,  val_type::boolean, equal},
    {expr_kind::and_,   ce_kind::and_,   val_type::boolean, false, val_type::boolean, logic},
    {expr_kind::or_,    ce_kind::or_,    val_type::boolean, false, val_type::boolean, logic},
    {expr_kind::bit_or, ce_kind::bit_or, val_type::mask,    false, val_type::mask,
     "'|' (tag union) requires tag-valued operands"},
};

// The `mirror` operation's axis: 1 = horizontal.
struct axis_row { char const* name; int w; };
static const axis_row mirror_axes[] = {{"horizontal", 1}, {"vertical", 0}};
// The `voronoi` operation's metric: 0 = euclidean, else the step adjacency.
static const axis_row voronoi_metrics[] = {{"euclidean", 0}, {"manhattan", 4}, {"chebyshev", 8}};
// The `noise` operation's normalization: 1 = rank.
static const axis_row noise_normalizations[] = {{"rank", 1}, {"range", 0}};

// Identifier scope for the position being compiled. Cell/where exprs are
// permissive; statement exprs and param exprs are restricted.
struct scope {
    bool allow_grids{true};
    bool allow_pos{true};      // x / y, and attributes at a cell (`map.size`)
    int  param_limit{-1};      // -1 = any param; else only ids < limit
    bool allow_dims{true};     // width / height
    bool allow_global{true};   // global queries: count(s), nodes(g), edges(g)
};
// Statement scope (guards, counts, `int` arguments): params, width/height,
// and global queries - a statement has no cell to read grids or positions
// from, but the stack has the dimensions it starts from.
constexpr scope stmt_scope{false, false, -1, true, true};
// Candidate scope (rule guards): the same reads plus the pair's pattern
// variables, which resolve through the bound pair - no cell, and the anchor
// is a different pattern cell in each variant, so still no x/y.
constexpr scope cand_scope{false, false, -1, true, true};
// The node attributes, which follow a '.' and so are reserved as grid and
// graph names (check 12).
static constexpr char const* node_attributes[] = {"degree", "size", "value"};
static int attribute_id(std::string const& name) {
    for (int i = 0; i < 3; ++i)
        if (name == node_attributes[i]) return i;
    return -1;
}

struct analyzer {
    ast_file const&       ast;   // the closure's merged declarations
    compiled&             out;
    diagnostics&          diags;
    module_closure const& mods;

    // Declaring module of each table entry, aligned with out.tag_names,
    // out.layers and out.param_names (rules and sequences align with the AST).
    std::vector<int> tag_mod, layer_mod, graph_mod, param_mod;

    scope scope_{};

    // Pattern variables of the pair being compiled, by their bare name (the
    // `?` marks only binding positions); null outside a pattern pair. A
    // slot's type is the binding cells' layer type: a tag id, -1 for
    // number, or node_type(g) for a node of graph g.
    struct pair_vars {
        struct var {
            std::string name;          // without the '?'
            int         type{-1};
            bool        bound{false};  // has a binding cell (a bare match-side cell)
            bool        reported{false};
        };
        std::vector<var> vars;
        int slot(std::string const& name) {
            int i = index_of(vars, name, &var::name);
            if (i >= 0) return i;
            vars.push_back({name});
            return (int)vars.size() - 1;
        }
        // The slot of a bound variable named `name`, or -1.
        int bound(std::string const& name) const {
            int i = index_of(vars, name, &var::name);
            return i >= 0 && vars[(size_t)i].bound ? i : -1;
        }
    };
    pair_vars* vars_{nullptr};
    // Compiling a write-side expression (a write-side cell or a `value`
    // argument): a tag complement is an error there, except inside an `is`
    // operand, where it is tested, not written (check 15).
    bool write_side_{false};
    int  is_depth_{0};
    // The tagset of each tag-constant expression, by arena index.
    std::unordered_map<int, int> lit_tag_{};
    // The pair being compiled is a graph pair: its variables are declared by
    // its graph block, and its writes are graph writes.
    bool graph_pair_{false};

    // ── parameters (section 5.14) ────────────────────────────────────────────

    // One parameter of a rule's or sequence's signature, resolved.
    struct sig_param {
        std::string name;
        source_loc  loc;
        enum class kind { num, tag, grid } k{kind::num};
        bool        grid_number{false};   // `grid of number`
        int         tag{-1};              // a named tagset: the value's, or the grid's
        int         tvar{-1};             // a type variable: the value's tagset, or the grid's
        int         slot{-1};             // a value parameter's slot in the call frame
        expr const* def{nullptr};         // a value default
        int         def_grid{-1};         // a grid default
        bool        has_def{false};
        bool        written{false};       // occurs in a write position (check 66)
        bool        in_union{false};      // ... inside a bare write-side union
    };
    struct signature {
        bool                     present{false};   // written, even empty
        std::vector<sig_param>   params;
        std::vector<std::string> tvars;
        int                      nslots{0};
        bool                     has_grids{false};
        bool                     failed{false};    // its body failed its check
        int index(std::string const& n) const { return index_of(params, n, &sig_param::name); }
    };
    std::vector<signature> rule_sigs_{}, seq_sigs_{};   // aligned with ast.rules / ast.sequences

    // What a body's parameters are bound to while it compiles: a grid per
    // grid parameter and a tagset per type variable, fixed at compile time.
    // Value parameters read the call frame at run time.
    struct binding {
        signature*       sig{nullptr};
        std::vector<int> grids;    // by parameter; -1 for a value parameter
        std::vector<int> tags;     // by type variable
        int              limit{-1};   // a default reads only the parameters before it
        std::vector<int> key(int decl) const {
            std::vector<int> k{decl};
            k.insert(k.end(), grids.begin(), grids.end());
            k.push_back(-9);
            k.insert(k.end(), tags.begin(), tags.end());
            return k;
        }
    };
    binding* env_{nullptr};
    // A generic pass checks a body against placeholder grids and tagsets
    // (section 5.14); its calls are checked, not instantiated, and what it
    // compiles is rolled back.
    bool generic_{false};
    // Compiling an instance for a call: its errors are reported at the call.
    struct instance_ctx { source_loc call; std::string what; };
    instance_ctx const* inst_{nullptr};
    // A call's tag argument: a name of the parameter's tagset wins over
    // every other resolution (section 5.14).
    bool tag_first_{false};
    std::map<std::vector<int>, int> rule_instances_{}, seq_instances_{};
    std::set<std::vector<int>>      seq_in_progress_{};
    // Placeholder tagsets and grids of a generic pass sit beyond these.
    int real_tags_{0}, real_layers_{0};
    // Diagnostics already reported: a body compiled for several grid
    // bindings reports each of its problems once.
    std::set<std::string> emitted_{};

    // The parameter `name` of the body being compiled: its index, -1 = none,
    // -2 = one a default may not read yet.
    int env_param(std::string const& name) const {
        if (!env_ || !env_->sig) return -1;
        int i = env_->sig->index(name);
        if (i >= 0 && env_->limit >= 0 && i >= env_->limit) return -2;
        return i;
    }
    sig_param* env_value(std::string const& name) const {
        int i = env_param(name);
        if (i < 0) return nullptr;
        auto& p = env_->sig->params[(size_t)i];
        return p.k == sig_param::kind::grid ? nullptr : &p;
    }
    // The tagset a value parameter holds under the current binding.
    int value_tag(sig_param const& p, binding const& b) const {
        return p.tvar >= 0 ? b.tags[(size_t)p.tvar] : p.tag;
    }
    bool is_grid_param(std::string const& name) const {
        int i = env_param(name);
        return i >= 0 && env_->sig->params[(size_t)i].k == sig_param::kind::grid;
    }
    // A grid as written: a grid parameter's bound grid, or a declared grid.
    int grid_named(std::string const& name) const {
        int i = env_param(name);
        if (i >= 0 && env_->sig->params[(size_t)i].k == sig_param::kind::grid)
            return env_->grids[(size_t)i];
        int id = out.layer_id(name);
        return id >= real_layers_ && real_layers_ > 0 ? -1 : id;
    }
    void require_visible_grid(source_loc at, std::string const& name, int id) {
        if (id >= 0 && !is_grid_param(name)) require_visible(at, "grid", name, layer_mod[(size_t)id]);
    }
    bool is_type_var(int tag) const { return real_tags_ > 0 && tag >= real_tags_; }

    static int  node_type(int graph) { return -2 - graph; }
    static bool is_node_type(int type) { return type <= -2; }

    std::string type_name(int type) const {
        if (is_node_type(type)) return "node of graph '" + out.graphs[(size_t)(-2 - type)].name + "'";
        if (type >= 0 && is_type_var(type)) return "type variable '" + out.tag_names[(size_t)type] + "'";
        return type < 0 ? "number" : "tagset '" + out.tag_names[(size_t)type] + "'";
    }
    static val_type value_type(int type) {
        return is_node_type(type) ? val_type::node : type < 0 ? val_type::num : val_type::mask;
    }

    // The graph of a node-typed expression (only a node variable is one), or -1.
    int node_graph(int expr) const {
        auto const& e = out.exprs[(size_t)expr];
        if (e.kind != ce_kind::var_read || !vars_) return -1;
        int type = vars_->vars[(size_t)e.ref].type;
        return is_node_type(type) ? -2 - type : -1;
    }

    // The tagsets this module sees that declare `name` as a value or named mask.
    std::vector<int> tagsets_declaring(std::string const& name, int mod) const {
        std::vector<int> found;
        for (int ti = 0; ti < (int)out.tag_names.size(); ++ti)
            if (sees(mod, tag_mod[(size_t)ti]) && out.mask_of(ti, name) != 0)
                found.push_back(ti);
        return found;
    }

    // The message for a bare name of a pair that is bound nowhere (check 44).
    std::string unbound_message(std::string const& name) const {
        return graph_pair_
            ? "'" + name + "' is not a variable of this rule's graph block, nor any other "
              "name; declare it in the block, e.g. ?" + name
            : "'" + name + "' is not bound in this pair, nor any other name; bind it with "
              "a bare ?" + name + " cell on the match side";
    }

    // A variable may not share a name with anything its pair could resolve
    // (check 60), so a bare name in a pair always means one thing.
    void check_variable_name(std::string const& name, source_loc loc) {
        std::string what = is_keyword_text(name)                ? "the reserved keyword"
                         : is_reserved_ident(name)              ? "the reserved identifier"
                         : out.param_id(name) >= 0              ? "a param"
                         : env_param(name) >= 0                 ? "a parameter"
                         : out.layer_id(name) >= 0              ? "a grid"
                         : out.graph_id(name) >= 0              ? "a graph"
                         : !tagsets_declaring(name, loc.mod).empty() ? "a tag value"
                                                                : "";
        if (!what.empty())
            error(loc, "pattern variable '" + name + "' is named like " + what + " '" + name +
                  "'; a variable is read by its bare name, so it needs a name of its own");
    }

    std::string const& label(source_loc loc) const { return mods.names[(size_t)loc.mod]; }
    void error(source_loc loc, std::string msg) {
        if (inst_) {   // an instance's own problem: the call's grids cause it
            msg += " - in " + inst_->what + " with the grids this call passes";
            loc = inst_->call;
        }
        if (!first_time(true, loc, msg)) return;
        diags.error(label(loc), loc.line, loc.col, loc.end_line, loc.end_col, std::move(msg));
    }
    bool first_time(bool err, source_loc const& loc, std::string const& msg) {
        return emitted_.insert(std::to_string(err) + ":" + std::to_string(loc.mod) + ":" +
                               std::to_string(loc.line) + ":" + std::to_string(loc.col) + ":" +
                               msg).second;
    }
    int error_count() const {
        return (int)std::count_if(diags.all.begin(), diags.all.end(),
                                  [](diagnostic const& d) { return d.is_error; });
    }
    // A word or number outside its table: "invalid <what> '<got>'; allowed: ...".
    template <class Table>
    void invalid(source_loc loc, char const* what, std::string const& got, Table const& table) {
        error(loc, std::string("invalid ") + what + " '" + got + "'; allowed: " +
              allowed_keys(table));
    }
    void warning(source_loc loc, std::string msg) {
        if (!first_time(false, loc, msg)) return;
        diags.warning(label(loc), loc.line, loc.col, loc.end_line, loc.end_col, std::move(msg));
    }

    // Visibility: a module sees itself and the modules it uses directly.
    // A name declared in the closure but not seen is an error, reported with
    // its declaring module so the fix is in the message.
    bool sees(int from, int decl) const { return mods.sees[(size_t)from][(size_t)decl] != 0; }
    void require_visible(source_loc at, char const* kind, std::string const& name, int decl) {
        if (sees(at.mod, decl)) return;
        error(at, std::string(kind) + " '" + name + "' is not visible here: it is declared in "
              "module '" + mods.names[(size_t)decl] + "', which this module does not use");
    }

    // ── expressions ──────────────────────────────────────────────────────────

    int add_expr(compiled_expr e) {
        out.exprs.push_back(e);
        return (int)out.exprs.size() - 1;
    }
    int num_lit(long long v = 0) { return add_expr({ce_kind::int_lit, v, -1, -1, -1, -1}); }
    // The typed empty value: tag → mask 0x1, number → the sentinel.
    int typed_empty(val_type t) {
        return t == val_type::mask
             ? add_expr({ce_kind::mask_lit, tag_empty, -1, -1, -1, -1})
             : add_expr({ce_kind::int_lit, num_empty, -1, -1, -1, -1});
    }

    // A tag constant of tagset `tag`.
    int tag_lit(int64_t mask, int tag) {
        int c = add_expr({ce_kind::mask_lit, mask, -1, -1, -1, -1});
        lit_tag_[c] = tag;
        return c;
    }

    // A tag value or named mask `e` of tagset `tag`. A match-only named mask
    // in a write-side expression, outside an `is` operand, is a complement
    // written (check 15).
    int name_lit(expr const& e, int tag) {
        auto nm = out.named(tag, e.ident);
        if (nm && !nm->writable() && write_side_ && is_depth_ == 0)
            error(e.loc, "named mask '" + e.ident + "' is match-only (it has a " +
                  (nm->complement ? "complement" : "'.' in a union") +
                  ") and cannot be written");
        return tag_lit(out.mask_of(tag, e.ident), tag);
    }

    // The tagset of a tag-typed expression, or -1 when nothing in it names
    // one (a bare '.'): its constants, grid reads, variables, and node values.
    int tagset_of(int idx) const {
        auto const& e = out.exprs[(size_t)idx];
        switch (e.kind) {
        case ce_kind::mask_lit:
        case ce_kind::arg_read: {
            auto it = lit_tag_.find(idx);
            return it == lit_tag_.end() ? -1 : it->second;
        }
        case ce_kind::grid_read: return out.layers[(size_t)e.ref].tag_id;
        case ce_kind::var_read: {
            int type = vars_ ? vars_->vars[(size_t)e.ref].type : -1;
            return type >= 0 ? type : -1;
        }
        case ce_kind::value_:
            return out.layers[(size_t)out.graphs[(size_t)e.ref].source].tag_id;
        case ce_kind::cell_attr_:
            return e.val == 2 ? out.layers[(size_t)out.graphs[(size_t)e.ref].source].tag_id : -1;
        case ce_kind::if_:
        case ce_kind::bit_or:
        case ce_kind::compl_: {
            int a = e.kind == ce_kind::if_ ? e.b : e.a;
            int b = e.kind == ce_kind::if_ ? e.c : e.b;
            int t = a >= 0 ? tagset_of(a) : -1;
            return t >= 0 || b < 0 ? t : tagset_of(b);
        }
        default: return -1;
        }
    }

    // `!a`: boolean not, or the complement of a tag operand within its
    // tagset, empty included (section 4.1).
    int compile_not(expr const& e, int ctx_tag, val_type& t, int hint) {
        val_type ta;
        bool dot = e.args[0]->kind == expr_kind::empty_lit;
        int a = compile_expr(*e.args[0], ctx_tag, ta,
                             dot && (hint == (int)val_type::mask || ctx_tag >= 0)
                                 ? (int)val_type::mask : hint);
        if (ta == val_type::boolean) {
            t = val_type::boolean;
            return add_expr({ce_kind::not_, 0, -1, a, -1, -1});
        }
        if (ta != val_type::mask)
            return poison(e.loc, "'!' requires a boolean or a tag value", t);
        int tag = tagset_of(a);
        if (tag < 0) tag = ctx_tag;
        if (tag < 0)
            return poison(e.loc, "'!' complements within a tagset, and nothing here names "
                          "one; complement a tag value or a grid read", t);
        if (write_side_ && is_depth_ == 0)   // check 15
            error(e.loc, "tag complement '!' is not allowed on the write side "
                  "(it is match-side only; test it with 'is')");
        t = val_type::mask;
        auto const& ce = out.exprs[(size_t)a];
        if (ce.kind == ce_kind::mask_lit) {   // fold a constant
            int64_t m = tag_universe(tag) & ~ce.val;
            if (m == 0 && !is_type_var(tag)) error(e.loc, "this complement selects nothing");
            return tag_lit(m, tag);
        }
        int c = add_expr({ce_kind::compl_, tag_universe(tag), -1, a, -1, -1});
        return c;
    }

    // The tagset an operand names before it is compiled: a tag grid read, a
    // variable bound in a tag grid, or a value parameter of a tagset, alone or
    // under '!' and '|'; -1 when it names none (a tag value, a number).
    int peek_tagset(expr const& e, int ctx_tag) const {
        switch (e.kind) {
        case expr_kind::ident: {
            std::string const& name = e.ident;
            if (int s = vars_ ? vars_->bound(name) : -1; s >= 0) {
                int type = vars_->vars[(size_t)s].type;
                return type >= 0 ? type : -1;
            }
            if (env_param(name) == -2) return -1;
            if (sig_param* p = env_value(name))
                return p->k == sig_param::kind::num ? -1 : value_tag(*p, *env_);
            if (is_reserved_ident(name) || out.param_id(name) >= 0) return -1;
            if (ctx_tag >= 0 && out.mask_of(ctx_tag, name) != 0) return -1;
            int gid = grid_named(name);
            return gid >= 0 ? out.layers[(size_t)gid].tag_id : -1;
        }
        case expr_kind::not_:
            return peek_tagset(*e.args[0], ctx_tag);
        case expr_kind::bit_or: {
            int a = peek_tagset(*e.args[0], ctx_tag);
            return a >= 0 ? a : peek_tagset(*e.args[1], ctx_tag);
        }
        default:
            return -1;
        }
    }

    // The two operands of `is`, `==`, or `!=` (section 5.8). One that names a
    // tagset (a grid read, say) is compiled first, and the other then reads
    // its bare names through that tagset, as a cell of that grid would:
    // `(marks is door)` takes marks' `door` when another tagset has one too.
    void compile_compared(expr const& e, int ctx_tag, int c[2], val_type ts[2], int hint) {
        int peek[2] = {peek_tagset(*e.args[0], ctx_tag), peek_tagset(*e.args[1], ctx_tag)};
        int first = peek[0] < 0 && peek[1] >= 0 ? 1 : 0;
        c[first] = compile_expr(*e.args[(size_t)first], ctx_tag, ts[first], hint);
        int tag = ts[first] == val_type::mask ? tagset_of(c[first]) : -1;
        if (tag < 0) tag = peek[first];   // an operand in error still names its tagset
        c[1 - first] = compile_expr(*e.args[(size_t)(1 - first)], tag >= 0 ? tag : ctx_tag,
                                    ts[1 - first], hint);
    }

    // `a is m`: the overlap test of a mask cell (section 4.1), over two tag
    // operands; a bare '.' is the empty mask.
    int compile_is(expr const& e, int ctx_tag, val_type& t) {
        ++is_depth_;
        val_type ts[2];
        int c[2];
        compile_compared(e, ctx_tag, c, ts, (int)val_type::mask);
        int a = c[0], b = c[1];
        val_type ta = ts[0], tb = ts[1];
        --is_depth_;
        t = val_type::boolean;
        if (ta != val_type::mask || tb != val_type::mask) {
            error(e.loc, "'is' takes tag operands; a number grid tests empty with "
                  "'==' / '!=' against '.'");
            return num_lit();
        }
        int sa = tagset_of(a), sb = tagset_of(b);
        if (sa >= 0 && sb >= 0 && sa != sb)
            error(e.loc, "'is' matches within one tagset; this compares '" +
                  out.tag_names[(size_t)sa] + "' with '" + out.tag_names[(size_t)sb] + "'");
        return add_expr({ce_kind::is_, 0, -1, a, b, -1});
    }

    // Report an expression error and stand in a number so nothing cascades.
    int poison(source_loc loc, std::string msg, val_type& t) {
        error(loc, std::move(msg));
        t = val_type::num;
        return num_lit();
    }

    // Compile `e` under scope `sc`, reporting `msg` at `at` unless it has
    // type `want`. A bare '.' takes `want` as its type when `type_empty`.
    int compile_as(expr const& e, val_type want, source_loc at, std::string const& msg,
                   scope sc = {}, int ctx_tag = -1, bool type_empty = true) {
        scope saved = scope_;
        scope_ = sc;
        val_type t;
        int c = compile_expr(e, ctx_tag, t, type_empty ? (int)want : -1);
        scope_ = saved;
        if (t != want) error(at, msg);
        return c;
    }

    static bool is_reserved_ident(std::string const& n) {
        return n == "x" || n == "y" || n == "width" || n == "height";
    }

    struct builtin_spec { char const* name; ce_kind kind; int arity; bool graph; };
    // A graph function's arity is its node plus, for the targeted ones, its targets.
    static constexpr builtin_spec builtins[] = {
        {"if",        ce_kind::if_,        3, false},
        {"min",       ce_kind::min_,       2, false},
        {"max",       ce_kind::max_,       2, false},
        {"abs",       ce_kind::abs_,       1, false},
        {"clamp",     ce_kind::clamp_,     3, false},
        {"mod",       ce_kind::mod_,       2, false},
        {"random",    ce_kind::random_,    2, false},
        // graph functions: a node, then a target (a node or a selector)
        {"distance",  ce_kind::distance_,  2, true},
        {"neighbors", ce_kind::neighbors_, 2, true},
        {"adjacent",  ce_kind::adjacent_,  2, true},
        {"reachable", ce_kind::reachable_, 2, true},
        {"contact",   ce_kind::contact_,   2, true},   // two nodes, no selector
        // quantifiers: a node, then a selector tested against its own cells;
        // `count` with the selector alone is a global query
        {"some",      ce_kind::some_,      2, true},
        {"count",     ce_kind::count_,     2, true},
        // a node, then two targets: the start, and the set to pick from,
        // which may be omitted (every node of the graph)
        {"farthest",  ce_kind::farthest_,  3, true},
        // global queries over a graph
        {"nodes",     ce_kind::gnodes_,    1, false},
        {"edges",     ce_kind::gedges_,    1, false},
    };
    static bool is_quantifier(ce_kind k) {
        return k == ce_kind::some_ || k == ce_kind::count_;
    }

    // Resolve a bare identifier, first match wins: x/y/width/height → param → tag
    // value or named mask of the enclosing cell's tagset → grid → a tag value
    // or named mask of the one tagset that declares it.
    int compile_ident(expr const& e, int ctx_tag, val_type& t) {
        auto const& name = e.ident;
        // a call's tag argument: the parameter's tagset first (section 5.14)
        if (tag_first_ && ctx_tag >= 0 && out.mask_of(ctx_tag, name) != 0) {
            t = val_type::mask;
            return name_lit(e, ctx_tag);
        }
        // a variable bound by the enclosing pair; check 60 keeps it from
        // shadowing anything below
        if (int s = vars_ ? vars_->bound(name) : -1; s >= 0) {
            t = value_type(vars_->vars[(size_t)s].type);
            return add_expr({ce_kind::var_read, 0, s, -1, -1, -1});
        }
        // a value parameter of the enclosing rule or sequence; a grid
        // parameter reads as the grid it is bound to, below
        if (int i = env_param(name); i == -2) {
            return poison(e.loc, "parameter '" + name + "' is declared after this default; a "
                          "default reads only the parameters before it", t);
        } else if (sig_param* p = env_value(name)) {
            if (write_side_ && is_depth_ == 0) p->written = true;   // check 66
            int c = add_expr({ce_kind::arg_read, 0, p->slot, -1, -1, -1});
            if (p->k == sig_param::kind::num) {
                t = val_type::num;
            } else {
                t = val_type::mask;
                lit_tag_[c] = value_tag(*p, *env_);
            }
            return c;
        }
        if (is_reserved_ident(name)) {
            bool dim = name == "width" || name == "height";
            if (!(dim ? scope_.allow_dims : scope_.allow_pos))
                return poison(e.loc, "'" + name + "' cannot be read here "
                      "(position/dimension is not available at this scope)", t);
            t = val_type::num;
            ce_kind k = name == "x" ? ce_kind::pos_x
                      : name == "y" ? ce_kind::pos_y
                      : name == "width" ? ce_kind::width : ce_kind::height;
            return add_expr({k, 0, -1, -1, -1, -1});
        }
        int pid = out.param_id(name);
        if (pid >= 0) {
            require_visible(e.loc, "param", name, param_mod[(size_t)pid]);
            if (scope_.param_limit >= 0 && pid >= scope_.param_limit)
                return poison(e.loc, "param '" + name + "' is referenced before it is declared", t);
            t = val_type::num;
            return add_expr({ce_kind::param_read, 0, pid, -1, -1, -1});
        }
        if (ctx_tag >= 0) {   // tag value or named mask of the enclosing cell's tagset
            int64_t m = out.mask_of(ctx_tag, name);
            if (m != 0) {
                t = val_type::mask;
                return name_lit(e, ctx_tag);
            }
        }
        int gid = grid_named(name);
        if (gid >= 0) {
            require_visible_grid(e.loc, name, gid);
            if (!scope_.allow_grids) {   // typed as the grid, so nothing cascades
                int c = poison(e.loc, "grid '" + name + "' cannot be read here "
                               "(no cell is available at this scope)", t);
                t = out.layers[gid].tag_id < 0 ? val_type::num : val_type::mask;
                return c;
            }
            t = out.layers[gid].tag_id < 0 ? val_type::num : val_type::mask;
            return add_expr({ce_kind::grid_read, 0, gid, -1, -1, -1});
        }
        if (int grid = out.graph_id(name); grid >= 0) {
            require_visible(e.loc, "graph", name, graph_mod[(size_t)grid]);
            return poison(e.loc, "graph '" + name + "' cannot be read as a value; read the node "
                          "at a cell, e.g. " + name + ".size, or bind it with a graph pattern, "
                          "e.g. " + name + "[?n]", t);
        }
        // a tag value or named mask of the one tagset this module sees that declares it
        auto tagsets = tagsets_declaring(name, e.loc.mod);
        if (tagsets.size() == 1) {
            t = val_type::mask;
            return name_lit(e, tagsets[0]);
        }
        if (tagsets.size() > 1) {
            std::string list;
            for (int ti : tagsets) list += (list.empty() ? "'" : ", '") + out.tag_names[(size_t)ti] + "'";
            // typed as a tag, so the comparison around it reports nothing more
            int c = poison(e.loc, "tag value '" + name + "' is ambiguous: it is declared by " +
                           "tagsets " + list + "; compare it with the grid it belongs to, "
                           "e.g. (grid is " + name + "), or write it in a cell of that grid", t);
            t = val_type::mask;
            return c;
        }
        if (vars_) {   // check 44; typed as its cell wants, so nothing cascades
            if (ctx_tag >= 0 && is_type_var(ctx_tag)) {   // check 67
                int c = poison(e.loc, type_var_value_message(name, ctx_tag), t);
                t = val_type::mask;
                return c;
            }
            if (ctx_tag >= 0) {   // most likely a mistyped value of the cell's tagset
                int c = poison(e.loc, "unknown tag value '" + name + "' for tagset '" +
                               out.tag_names[(size_t)ctx_tag] + "'; '" + name +
                               "' is not bound in this pair either", t);
                t = val_type::mask;
                return c;
            }
            return poison(e.loc, unbound_message(name), t);
        }
        return poison(e.loc, "unknown identifier '" + name + "' in expression", t);
    }

    // Check 67: a generic body names no value of a type variable.
    std::string type_var_value_message(std::string const& name, int tag) const {
        return "'" + name + "' is not a value of type variable '" + out.tag_names[(size_t)tag] +
               "': a type variable has no named values, so a generic body takes them as "
               "parameters, e.g. ?" + name + ": " + out.tag_names[(size_t)tag];
    }

    int compile_call(expr const& e, int ctx_tag, val_type& t, int hint) {
        auto fail = [&](std::string msg) { return poison(e.loc, std::move(msg), t); };
        // removed in 0.17: the unary graph functions are node attributes, and
        // `every` is a region read
        if (attribute_id(e.ident) >= 0)
            return fail("'" + e.ident + "(n)' was removed in 0.17; read the node attribute n." +
                        e.ident);
        if (e.ident == "every")
            return fail("'every(n, g[m])' was removed in 0.17; write the region read n.g is m, "
                        "which holds when every cell of n's region in g does");
        auto spec = lookup(builtins, e.ident);
        if (!spec) return fail("unknown function '" + e.ident + "'");
        bool global = spec->kind == ce_kind::gnodes_ || spec->kind == ce_kind::gedges_ ||
                      (spec->kind == ce_kind::count_ && e.args.size() == 1);
        if (global) return compile_global(e, *spec, t);
        // farthest's third argument is the one optional argument
        bool optional_u = spec->kind == ce_kind::farthest_ && e.args.size() == 2;
        if ((int)e.args.size() != spec->arity && spec->graph && !optional_u)
            return fail("'" + e.ident + "' takes a node" +
                        (spec->kind == ce_kind::count_
                             ? " and a selector, e.g. count(n, light[.]), or a selector alone, "
                               "e.g. count(level[floor])"
                         : is_quantifier(spec->kind) ? " and a selector, e.g. " + e.ident + "(n, light[.])"
                         : spec->arity == 3 ? ", a target, and optionally a second target, e.g. " +
                                              e.ident + "(n, rooms[Start]) or " +
                                              e.ident + "(n, rooms[Start], marks[leaf])"
                                            : " and a target, e.g. " + e.ident + "(n, rooms[Start])"));
        if ((int)e.args.size() != spec->arity && !optional_u)
            return fail("built-in '" + e.ident + "' takes " +
                        std::to_string(spec->arity) + " argument(s), got " +
                        std::to_string(e.args.size()));

        if (spec->graph) return compile_graph_call(e, *spec, t, ctx_tag);

        if (spec->kind == ce_kind::if_) {
            // if(c, a, b) — eager; a bare '.' branch types from its sibling.
            val_type tc;
            int cc = compile_expr(*e.args[0], ctx_tag, tc);
            if (tc != val_type::boolean) return fail("'if' condition must be boolean");
            bool e1 = e.args[1]->kind == expr_kind::empty_lit;
            bool e2 = e.args[2]->kind == expr_kind::empty_lit;
            val_type t1, t2;
            int c1, c2;
            if (e1 && !e2) {
                c2 = compile_expr(*e.args[2], ctx_tag, t2, hint);
                c1 = compile_expr(*e.args[1], ctx_tag, t1, (int)t2);
            } else {
                c1 = compile_expr(*e.args[1], ctx_tag, t1, hint);
                c2 = compile_expr(*e.args[2], ctx_tag, t2, e2 ? (int)t1 : hint);
            }
            if (t1 != t2) return fail("'if' branches must have the same type");
            if (t1 == val_type::node)
                return fail("a node cannot be an 'if' branch; it is valid only in '==' / '!=' "
                            "and as a graph-function argument");
            t = t1;
            return add_expr({ce_kind::if_, 0, -1, cc, c1, c2});
        }

        // every other built-in is numeric
        int a[3] = {-1, -1, -1};
        for (int i = 0; i < spec->arity; ++i) {
            val_type ta;
            a[i] = compile_expr(*e.args[i], ctx_tag, ta, (int)val_type::num);
            if (ta != val_type::num)
                return fail("'" + e.ident + "' requires number arguments");
        }
        t = val_type::num;
        return add_expr({spec->kind, 0, -1, a[0], a[1], a[2]});
    }

    // A global query (section 5.12): `count(s)` over a selector, or
    // `nodes(g)` / `edges(g)` over a graph. It reads the whole stack, which a
    // param expression cannot (checks 23, 26).
    int compile_global(expr const& e, builtin_spec const& spec, val_type& t) {
        auto fail = [&](std::string msg) { return poison(e.loc, std::move(msg), t); };
        if (e.args.size() != 1)
            return fail("'" + e.ident + "' takes one argument, got " + std::to_string(e.args.size()));
        if (!scope_.allow_global)
            return fail("'" + e.ident + "' reads the level, which a param expression cannot: "
                        "params are bound before the first statement runs");
        t = val_type::num;
        expr const& a = *e.args[0];
        if (spec.kind == ce_kind::count_) {
            if (a.kind != expr_kind::selector)
                return fail("'count' with one argument counts the cells a selector matches, "
                            "e.g. count(level[floor])");
            return add_expr({ce_kind::gcount_, compile_selector(a), -1, -1, -1, -1});
        }
        int graph = a.kind == expr_kind::ident ? out.graph_id(a.ident) : -1;
        if (graph < 0)   // check 53
            return fail("'" + e.ident + "' takes a graph name, e.g. " + e.ident + "(map)");
        require_visible(a.loc, "graph", a.ident, graph_mod[(size_t)graph]);
        return add_expr({spec.kind, 0, graph, -1, -1, -1});
    }

    // The type of a node's `value`: its graph source's.
    val_type source_type(int graph) const {
        return out.layers[(size_t)out.graphs[(size_t)graph].source].tag_id < 0 ? val_type::num
                                                                              : val_type::mask;
    }

    // `a.b` as a value (section 5.12): an attribute of a node variable, or of
    // the node covering the current cell when `a` is a graph. A region read
    // `n.g` is not a value, so here it is misplaced (check 61).
    int compile_attr(expr const& e, val_type& t) {
        auto fail = [&](std::string msg) { return poison(e.loc, std::move(msg), t); };
        int attr = attribute_id(e.member);
        std::string text = e.ident + "." + e.member;
        if (int s = vars_ ? vars_->bound(e.ident) : -1; s >= 0) {
            int type = vars_->vars[(size_t)s].type;
            if (!is_node_type(type))
                return fail("'" + e.ident + "' holds a value, not a node; '.' reads the "
                            "attributes and regions of a node");
            int graph = -2 - type;
            if (attr < 0) {
                if (grid_named(e.member) >= 0)
                    return fail("the region read " + text + " is not a value; it is an operand "
                                "of a comparison, which then holds when every cell of the "
                                "region does, e.g. " + text + " is m");
                return fail("'" + e.member + "' is neither a node attribute (degree, size, "
                            "value) nor a grid");
            }
            int node = add_expr({ce_kind::var_read, 0, s, -1, -1, -1});
            t = attr == 2 ? source_type(graph) : val_type::num;
            static constexpr ce_kind kinds[] = {ce_kind::degree_, ce_kind::size_, ce_kind::value_};
            return add_expr({kinds[attr], 0, graph, node, -1, -1});
        }
        if (int graph = out.graph_id(e.ident); graph >= 0) {
            require_visible(e.loc, "graph", e.ident, graph_mod[(size_t)graph]);
            if (attr < 0)
                return fail("after a graph name, '.' reads an attribute of the node at the "
                            "cell (degree, size, value); '" + e.member + "' is none, and a "
                            "region read needs a node variable");
            if (!scope_.allow_pos)
                return fail("'" + text + "' reads the node at the current cell, and there is no "
                            "cell here; bind the node with a graph pattern, e.g. " + e.ident +
                            "[?n], and read n." + e.member);
            t = attr == 2 ? source_type(graph) : val_type::num;
            return add_expr({ce_kind::cell_attr_, attr, graph, -1, -1, -1});
        }
        if (vars_ && grid_named(e.ident) < 0 && tagsets_declaring(e.ident, e.loc.mod).empty() &&
            out.param_id(e.ident) < 0 && !is_reserved_ident(e.ident))
            return fail(unbound_message(e.ident));
        return fail("'" + e.ident + "' before '.' is neither a node variable nor a graph");
    }

    // `n.g` with n a node variable and g a grid, or its complement `!n.g`.
    bool region_operand(expr const& e) const {
        expr const& a = e.kind == expr_kind::not_ ? *e.args[0] : e;
        if (a.kind != expr_kind::attr || attribute_id(a.member) >= 0) return false;
        int s = vars_ ? vars_->bound(a.ident) : -1;
        return s >= 0 && is_node_type(vars_->vars[(size_t)s].type) && grid_named(a.member) >= 0;
    }
    bool contains_region(expr const& e) const {
        if (region_operand(e)) return true;
        for (auto const& a : e.args)
            if (contains_region(*a)) return true;
        return false;
    }
    static bool is_comparison(expr_kind k) {
        return k == expr_kind::is_ || k == expr_kind::eq || k == expr_kind::ne ||
               k == expr_kind::lt || k == expr_kind::le || k == expr_kind::gt || k == expr_kind::ge;
    }

    // A comparison with a region read as operand `side` (section 5.12): true
    // iff it holds at every cell of the node's region. The other operand
    // contains no region read (check 61) and is evaluated once.
    int compile_region_cmp(expr const& e, int side, int ctx_tag, val_type& t) {
        t = val_type::boolean;
        expr const& rexp  = *e.args[(size_t)side];
        expr const& other = *e.args[(size_t)(1 - side)];
        bool complement = rexp.kind == expr_kind::not_;
        expr const& a = complement ? *rexp.args[0] : rexp;
        if (contains_region(other)) {
            error(e.loc, "a comparison takes one region read; its other operand contains "
                  "one too");
            return num_lit();
        }
        int s = vars_->bound(a.ident);
        int graph = -2 - vars_->vars[(size_t)s].type;
        int gid = grid_named(a.member);
        require_visible_grid(a.member_loc, a.member, gid);
        int tag = out.layers[(size_t)gid].tag_id;
        bool number = tag < 0;
        if (complement && number)
            error(rexp.loc, "'!' complements a tag read; '" + a.member + "' is a number grid");
        long long op = region_eq;
        switch (e.kind) {
        case expr_kind::is_: op = region_is; break;
        case expr_kind::eq:  op = region_eq; break;
        case expr_kind::ne:  op = region_ne; break;
        case expr_kind::lt:  op = side == 0 ? region_lt : region_gt; break;   // the region
        case expr_kind::le:  op = side == 0 ? region_le : region_ge; break;   // goes left
        case expr_kind::gt:  op = side == 0 ? region_gt : region_lt; break;
        case expr_kind::ge:  op = side == 0 ? region_ge : region_le; break;
        default: break;
        }
        bool relational = op >= region_lt;
        if (op == region_is && number)
            error(e.loc, "'is' takes tag operands; '" + a.member + "' is a number grid, so "
                  "compare it with '==' or '!='");
        if (relational && !number)
            error(e.loc, "relational operator requires numeric operands; '" + a.member +
                  "' is a tag grid");
        if (op == region_is) ++is_depth_;   // a complement in an `is` operand is tested
        val_type to;
        int oc = compile_expr(other, tag >= 0 ? tag : ctx_tag, to,
                              number ? (int)val_type::num : (int)val_type::mask);
        if (op == region_is) --is_depth_;
        if (to != (number ? val_type::num : val_type::mask))
            error(other.loc, "the region read " + a.ident + "." + a.member + " is compared "
                  "with " + (number ? "a number" : "a tag value") + " of its grid");
        long long flags = (complement ? region_complement : 0) |
                          (number && other.kind == expr_kind::empty_lit ? region_raw : 0);
        int node = add_expr({ce_kind::var_read, 0, s, -1, -1, -1});
        return add_expr({ce_kind::region_, op | flags, graph, node, oc, -1, gid});
    }

    // A graph function: its node first, then, for the targeted ones, its
    // targets (a node of the same graph, or a selector). Valid wherever a node is.
    int compile_graph_call(expr const& e, builtin_spec const& spec, val_type& t, int ctx_tag) {
        auto fail = [&](std::string msg) { return poison(e.loc, std::move(msg), t); };
        bool quant = is_quantifier(spec.kind);
        bool nodes_only = spec.kind == ce_kind::contact_;
        std::string usage = e.ident + (quant ? "(n, light[.])"
                                     : nodes_only ? "(a, b)"
                                     : spec.arity == 3 ? "(n, rooms[Start], marks[leaf])"
                                                       : "(n, rooms[Start])");
        if (e.args[0]->kind == expr_kind::selector)
            return fail("'" + e.ident + "' takes a node first, e.g. " + usage);
        val_type tn;
        int node = compile_expr(*e.args[0], ctx_tag, tn);
        int graph = node_graph(node);
        if (tn != val_type::node || graph < 0)
            return fail("'" + e.ident + "' takes a node first, a variable bound by a graph "
                        "pattern or a graph block, e.g. " + usage);
        // a target: a selector (sel = its id) or a node (target = its expr);
        // -1, or the poisoned result after reporting an error
        auto compile_target = [&](expr const& a, int& sel, int& target) {
            if (nodes_only && a.kind == expr_kind::selector)
                return fail("'" + e.ident + "' takes two nodes, not a selector, e.g. " + usage);
            if (a.kind == expr_kind::selector) {
                sel = compile_selector(a);
                return -1;
            }
            if (quant)   // cells are counted against a selector, never a node
                return fail("the second argument of '" + e.ident + "' is a selector, which it "
                            "tests against the node's cells, e.g. " + usage);
            val_type tt;
            target = compile_expr(a, ctx_tag, tt);
            if (tt != val_type::node)
                return fail("the target of '" + e.ident + (nodes_only ? "' is a node, e.g. "
                                                    : "' is a node or a selector, e.g. ") + usage);
            if (node_graph(target) != graph)
                return fail("the target of '" + e.ident + "' is a node of a different graph");
            return -1;
        };
        int sel = -1, target = -1, set_sel = -1, set_node = -1;
        for (size_t i = 1; i < e.args.size(); ++i)
            if (int bad = i == 1 ? compile_target(*e.args[1], sel, target)
                                 : compile_target(*e.args[2], set_sel, set_node);
                bad >= 0)
                return bad;
        bool pred = spec.kind == ce_kind::adjacent_ || spec.kind == ce_kind::reachable_ ||
                    spec.kind == ce_kind::some_ || spec.kind == ce_kind::farthest_;
        t = pred ? val_type::boolean : val_type::num;
        if (spec.kind == ce_kind::farthest_ && e.args.size() == 2)
            set_sel = farthest_every_node;
        return add_expr({spec.kind, sel, graph, node, target, set_node, set_sel});
    }

    // Does a bare cell or selector cell `a|!b` name a value parameter?
    bool mentions_value_param(expr const& e) const {
        if (e.kind == expr_kind::ident) return env_value(e.ident) != nullptr;
        if (e.kind == expr_kind::bit_or || e.kind == expr_kind::not_)
            for (auto const& a : e.args)
                if (mentions_value_param(*a)) return true;
        return false;
    }
    // Is a compiled value of tagset `tag`, or of none in particular?
    bool same_tagset(int expr, int tag) const {
        if (tag < 0) return true;
        int t = tagset_of(expr);
        return t < 0 || t == tag;
    }

    // A selector `g[m]`: its grid, and the one cell, tested like a pattern
    // cell of that grid. -1 after reporting an error.
    int compile_selector(expr const& e) {
        auto const& name = e.ident;
        compiled_selector s;
        s.grid = grid_named(name);
        if (s.grid < 0) {
            if (out.graph_id(name) >= 0)
                error(e.loc, "graph '" + name + "' cannot be a selector's grid; a selector "
                      "reads a grid, such as the graph's source");
            else
                error(e.loc, "undeclared grid '" + name + "' in a selector");
            return -1;
        }
        require_visible_grid(e.loc, name, s.grid);
        if (e.args.empty()) return -1;   // a parse error, reported
        expr const& cell = *e.args[0];
        int tag = out.layers[(size_t)s.grid].tag_id;
        if (mentions_value_param(cell)) {   // read per call (section 5.14)
            bool number = tag < 0;
            if (number && cell.kind != expr_kind::ident) {
                error(cell.loc, "in a number grid a parameter stands alone in its cell");
                return -1;
            }
            val_type t;
            s.expr = compile_expr(cell, tag, t, number ? (int)val_type::num : (int)val_type::mask);
            if (t != (number ? val_type::num : val_type::mask) || !same_tagset(s.expr, tag)) {
                error(cell.loc, "a selector cell on grid '" + name + "' is a value of its " +
                      type_name(tag) + "; this parameter holds another type");
                return -1;
            }
            out.selectors.push_back(s);
            return (int)out.selectors.size() - 1;
        }
        bool is_int = cell.kind == expr_kind::int_lit;
        bool empty  = cell.kind == expr_kind::empty_lit;
        bool not_empty = cell.kind == expr_kind::not_ && cell.args[0]->kind == expr_kind::empty_lit;
        if (tag >= 0 && is_int) {
            error(cell.loc, "an integer selector cell needs a number grid; '" + name +
                  "' is a tag grid");
            return -1;
        }
        if (tag >= 0) {
            s.val = tag_mask(cell, tag, "for grid '" + name + "'");
        } else if (is_int || empty || not_empty) {
            s.val = is_int ? cell.int_val : num_empty;
            s.ne  = not_empty;
        } else {
            error(cell.loc, "a selector cell on number grid '" + name + "' is an integer, "
                  "'.', or '!.'");
            return -1;
        }
        out.selectors.push_back(s);
        return (int)out.selectors.size() - 1;
    }

    // Compile + type-check one expression into the arena. `ctx_tag` is the
    // enclosing tag-grid cell's tagset (-1 when none); `hint` types a bare
    // '.' empty literal (-1 = none, else (int)val_type).
    int compile_expr(expr const& e, int ctx_tag, val_type& t, int hint = -1) {
        switch (e.kind) {
        case expr_kind::int_lit:
            t = val_type::num;
            return num_lit(e.int_val);
        case expr_kind::empty_lit:
            if (hint == (int)val_type::mask) { t = val_type::mask; return typed_empty(t); }
            if (hint == (int)val_type::num)  { t = val_type::num;  return typed_empty(t); }
            error(e.loc, "'.' has no inferable type here (use it against a grid, "
                  "an if-branch, or a target cell)");
            t = val_type::num;
            return typed_empty(val_type::num);
        case expr_kind::ident:
            return compile_ident(e, ctx_tag, t);
        case expr_kind::variable: {   // `?name` outside a binding position (check 46)
            std::string name = e.ident.substr(1);
            error(e.loc, "'" + e.ident + "' marks a binding position (a bare match-side "
                  "cell, or a graph-block item); everywhere else a variable is its bare "
                  "name, '" + name + "'");
            if (int s = vars_ ? vars_->bound(name) : -1; s >= 0) {   // go on as if bare
                t = value_type(vars_->vars[(size_t)s].type);
                return add_expr({ce_kind::var_read, 0, s, -1, -1, -1});
            }
            t = hint == (int)val_type::mask ? val_type::mask : val_type::num;
            return typed_empty(t);
        }
        case expr_kind::attr:
            return compile_attr(e, t);
        case expr_kind::call:
            return compile_call(e, ctx_tag, t, hint);
        case expr_kind::selector:
            return poison(e.loc, "a selector is valid only as the target of 'distance', "
                          "'neighbors', 'adjacent', 'reachable', or 'farthest', or the selector "
                          "argument of 'some' or 'count'", t);
        default:
            break;
        }

        if (is_comparison(e.kind)) {
            bool ra = region_operand(*e.args[0]), rb = region_operand(*e.args[1]);
            if (ra || rb) return compile_region_cmp(e, ra ? 0 : 1, ctx_tag, t);
        }

        // `g == .` / `g != .` — the emptiness tests, before generic binary
        // compilation so the empty literal needs no independent type.
        if (e.kind == expr_kind::eq || e.kind == expr_kind::ne) {
            bool a_empty = e.args[0]->kind == expr_kind::empty_lit;
            bool b_empty = e.args[1]->kind == expr_kind::empty_lit;
            if (a_empty && b_empty) {
                int c = poison(e.loc, "'. == .' has no inferable type", t);
                t = val_type::boolean;
                return c;
            }
            if (a_empty || b_empty) {
                val_type to;
                int oc = compile_expr(a_empty ? *e.args[1] : *e.args[0], ctx_tag, to);
                t = val_type::boolean;
                if (to == val_type::node)
                    return poison(e.loc, "a node is never empty", t);
                if (out.exprs[oc].kind == ce_kind::grid_read) {
                    // read the cell RAW and test emptiness (no number→0 coercion)
                    ce_kind k = e.kind == expr_kind::eq ? ce_kind::is_empty
                                                        : ce_kind::is_not_empty;
                    return add_expr({k, to == val_type::num ? 1 : 0,
                                     out.exprs[oc].ref, -1, -1, -1});
                }
                int ec = typed_empty(to);
                return add_expr({e.kind == expr_kind::eq ? ce_kind::eq : ce_kind::ne,
                                 0, -1, oc, ec, -1});
            }
        }

        if (e.kind == expr_kind::not_) return compile_not(e, ctx_tag, t, hint);
        if (e.kind == expr_kind::is_)  return compile_is(e, ctx_tag, t);

        auto op = lookup(operators, e.kind);
        if (!op) return poison(e.loc, "unsupported expression", t);
        int c[2] = {-1, -1};
        val_type ts[2];
        if (e.kind == expr_kind::eq || e.kind == expr_kind::ne)
            compile_compared(e, ctx_tag, c, ts, -1);
        else
            for (size_t i = 0; i < e.args.size(); ++i)   // a '.' in a union is the empty mask
                c[i] = compile_expr(*e.args[i], ctx_tag, ts[i],
                                    op->operand == val_type::mask ? (int)val_type::mask : -1);
        bool ok = true;
        for (size_t i = 0; i < e.args.size(); ++i)
            ok &= op->same_kind ? ts[i] == ts[0] && ts[0] != val_type::boolean
                                : ts[i] == op->operand;
        if (!ok) error(e.loc, op->message);
        else if (ts[0] == val_type::mask && c[1] >= 0 && tagset_of(c[0]) >= 0 &&
                 tagset_of(c[1]) >= 0 && tagset_of(c[0]) != tagset_of(c[1]))   // check 14
            error(e.loc, std::string(e.kind == expr_kind::bit_or ? "'|' joins" : "'==' / '!=' compare") +
                  " values of one tagset; this " + (e.kind == expr_kind::bit_or ? "joins " : "compares ") +
                  type_name(tagset_of(c[0])) + " with " + type_name(tagset_of(c[1])));
        else if (ts[0] == val_type::node && node_graph(c[0]) != node_graph(c[1]))
            error(e.loc, "'" + std::string(e.kind == expr_kind::eq ? "==" : "!=") +
                  "' compares nodes of different graphs");
        t = op->result;
        return add_expr({op->code, 0, -1, c[0], c[1], -1});
    }

    // One collision discipline for every named declaration: reserved position
    // idents are caught here with one message shape. Built-in names are not
    // reserved: a call is `IDENT '('`, and tag values, grids, and params are
    // never called.
    void check_name(source_loc loc, std::string const& kind, std::string const& name) {
        if (is_reserved_ident(name))
            error(loc, kind + " '" + name + "' collides with a reserved "
                  "expression identifier (x, y, width, height)");
    }
    // A grid or graph may not be named like a node attribute, so `n.size`
    // never names both an attribute and a region read (check 12).
    void check_layer_name(source_loc loc, std::string const& kind, std::string const& name) {
        if (attribute_id(name) >= 0)
            error(loc, kind + " '" + name + "' collides with the node attribute '" + name +
                  "' (degree, size, and value are reserved as grid and graph names)");
    }

    // ── symbol tables ────────────────────────────────────────────────────────

    void build_tables() {
        for (auto const& t : ast.tags) {
            std::string const& tname = t.name.text;
            if (out.tag_id(tname) >= 0)
                error(t.name.loc, "duplicate tag '" + tname + "'");
            if (t.values.empty() && t.masks.empty())
                error(t.name.loc, "tagset '" + tname + "' has no values");
            if ((int)t.values.size() > 30)   // bits 1..30; 0 = empty, 31 reserved
                error(t.name.loc, "tagset '" + tname + "' has " +
                      std::to_string(t.values.size()) + " values; the maximum is 30");
            std::vector<std::string> vals;
            for (auto const& [name, loc] : t.values) {
                check_name(loc, "tag value", name);
                if (index_of(vals, name) >= 0)
                    error(loc, "duplicate tag value '" + name + "' in '" + tname + "'");
                vals.push_back(name);
            }
            out.tag_names.push_back(tname);
            out.tag_values.push_back(std::move(vals));
            tag_mod.push_back(t.loc.mod);

            // Named masks: resolve in declaration order; a member is a value
            // or an earlier named mask of this tagset; a named mask shares
            // the value namespace and consumes no bit.
            int tid = (int)out.tag_names.size() - 1;
            out.named_masks.push_back({});
            for (auto const& u : t.masks) {
                auto const& [name, loc] = u.name;
                check_name(loc, "named mask", name);
                if (out.value_id(tid, name) >= 0 || out.mask_of(tid, name) != 0)
                    error(loc, "named mask '" + name +
                          "' redeclares a tag value or named mask in '" + tname + "'");
                compiled::named_mask nm{name};
                bool ok = true;
                nm.mask = named_mask_value(*u.value, tid, name, nm, ok);
                if (ok && nm.mask == 0)   // check 59
                    error(loc, "named mask '" + name + "' selects nothing: no cell can "
                          "match it");
                out.named_masks[tid].push_back(std::move(nm));
            }
        }

        for (auto const& l : ast.layers.layers) {
            if (l.is_graph) continue;   // after every grid: a source may come later
            auto const& [name, loc] = l.name;
            check_name(loc, "grid", name);
            check_layer_name(loc, "grid", name);
            if (out.layer_id(name) >= 0) {   // across every module in the closure
                error(loc, "duplicate grid '" + name + "'");
                continue;
            }
            int tag = -1;
            if (l.type != "number") {
                tag = out.tag_id(l.type);
                if (tag < 0)
                    error(loc, "grid '" + name +
                          "' references undeclared tag '" + l.type + "'");
                else
                    require_visible(loc, "tagset", l.type, tag_mod[(size_t)tag]);
            }
            out.layers.push_back({name, tag});
            layer_mod.push_back(loc.mod);
        }

        for (auto const& l : ast.layers.layers)
            if (l.is_graph) add_graph(l);

        for (auto const& p : ast.params) {
            auto const& [name, loc] = p.name;
            check_name(loc, "param", name);
            if (out.layer_id(name) >= 0)
                error(loc, "param '" + name + "' collides with a grid of the same name");
            if (out.graph_id(name) >= 0)
                error(loc, "param '" + name + "' collides with a graph of the same name");
            if (out.param_id(name) >= 0) {
                error(loc, "duplicate param '" + name + "'");
                continue;
            }
            // Every input param must carry a default.
            if (!p.is_derived && !p.value)
                error(loc, "input param '" + name +
                      "' must have a default, e.g. '" + name + ": number = 0'");
            out.param_names.push_back(name);
            param_mod.push_back(loc.mod);
        }
    }

    // The value bits of tagset `tag`: every value, no empty bit.
    int64_t value_bits(int tag) const {
        int64_t full = 0;
        for (int i = 0; i < (int)out.tag_values[(size_t)tag].size(); ++i) full |= tag_bit(i);
        return full;
    }

    // Every bit a mask over tagset `tag` may hold: empty and the value bits,
    // the universe a complement is taken in (section 4.1).
    int64_t tag_universe(int tag) const { return tag_empty | value_bits(tag); }

    // A named mask's expression over tagset `tag`, resolved; records in `nm`
    // whether it has a '!' or a '.', directly or through a name. Clears `ok`
    // after reporting a bad member (check 25).
    int64_t named_mask_value(expr const& e, int tag, std::string const& name,
                             compiled::named_mask& nm, bool& ok) {
        switch (e.kind) {
        case expr_kind::empty_lit:
            nm.dot = true;
            return tag_empty;
        case expr_kind::paren:
            return named_mask_value(*e.args[0], tag, name, nm, ok);
        case expr_kind::not_:
            nm.complement = true;
            return tag_universe(tag) & ~named_mask_value(*e.args[0], tag, name, nm, ok);
        case expr_kind::bit_or:
            return named_mask_value(*e.args[0], tag, name, nm, ok) |
                   named_mask_value(*e.args[1], tag, name, nm, ok);
        default: {   // ident
            if (auto m = out.named(tag, e.ident)) {
                nm.complement |= m->complement;
                nm.dot        |= m->dot;
                return m->mask;
            }
            int64_t m = out.mask_of(tag, e.ident);
            if (m == 0) {
                error(e.loc, "named mask '" + name + "' references '" + e.ident +
                      "', which is not a value or earlier named mask of '" +
                      out.tag_names[(size_t)tag] + "'");
                ok = false;
            }
            return m;
        }
        }
    }

    // A whitespace-free mask over tagset `tag`: its atoms' union, each `!a`
    // the complement of `a` within the tagset, empty included. Unknown atoms
    // are reported with `whose` ("for this grid") and add nothing; a mask
    // that selects no bit is reported (check 59).
    int64_t tag_mask(expr const& e, int tag, std::string const& whose) {
        std::vector<mask_atom> atoms;
        mask_atoms(e, atoms);
        int64_t mask = 0;
        bool ok = true;
        for (auto const& a : atoms) {
            int64_t m = a.name == "." ? tag_empty : out.mask_of(tag, a.name);
            if (m == 0) {
                if (is_type_var(tag)) error(a.loc, type_var_value_message(a.name, tag));
                else error(a.loc, "unknown tag value '" + a.name + "' " + whose);
                ok = false;
                continue;
            }
            mask |= a.negate ? tag_universe(tag) & ~m : m;
        }
        if (ok && mask == 0 && !is_type_var(tag))   // a type variable's values are unknown
            error(e.loc, "this mask selects nothing: no cell can match it");
        return mask;
    }

    // A graph entry: its source grid, form, and masks.
    void add_graph(layer_decl const& l) {
        auto const& [name, loc] = l.name;
        check_name(loc, "graph", name);
        check_layer_name(loc, "graph", name);
        if (out.layer_id(name) >= 0 || out.graph_id(name) >= 0) {
            error(loc, "duplicate layer '" + name + "': a grid or graph of that name is "
                  "already declared");
            return;
        }
        compiled_graph g;
        g.name = name;
        g.source = out.layer_id(l.type);
        auto is_graph = [&](layer_decl const& o) { return o.is_graph && o.name.text == l.type; };
        if (g.source < 0) {
            if (std::any_of(ast.layers.layers.begin(), ast.layers.layers.end(), is_graph))
                error(loc, "graph '" + name + "' is built from graph '" + l.type +
                      "'; a graph's source must be a grid");
            else if (out.tag_id(l.type) >= 0)
                error(loc, "graph '" + name + "' is built from tagset '" + l.type +
                      "'; a graph's source must be a grid");
            else
                error(loc, "graph '" + name + "' references undeclared grid '" + l.type + "'");
        } else {
            require_visible(loc, "grid", l.type, layer_mod[(size_t)g.source]);
        }
        out.graphs.push_back(g);
        graph_mod.push_back(loc.mod);
        if (g.source < 0) return;

        int tag = out.layers[(size_t)g.source].tag_id;
        graph_arg const* nodes = nullptr;
        graph_arg const* edges = nullptr;
        for (auto const& a : l.args) {
            bool is_nodes = a.name == "nodes";
            if (!is_nodes && !(a.name == "edges")) {
                error(a.name.loc, "unknown graph argument '" + a.name.text +
                      "'; allowed: nodes, edges");
                continue;
            }
            graph_arg const*& slot = is_nodes ? nodes : edges;
            if (slot) error(a.name.loc, "graph argument '" + a.name.text + "' given twice");
            else slot = &a;
        }
        if (tag < 0) {
            if (!l.args.empty())
                error(l.args[0].name.loc, "graph '" + name + "' is built from number grid '" +
                      l.type + "', which takes no 'nodes' or 'edges'; write 'graph of " +
                      l.type + "'");
            return;
        }
        if (edges && !nodes)
            error(edges->name.loc, "graph '" + name + "' has 'edges' without 'nodes'");

        int64_t full = value_bits(tag);
        std::string whose = "in a mask of graph '" + name + "': its source '" + l.type +
                            "' holds tagset '" + out.tag_names[(size_t)tag] + "'";
        auto mask = [&](graph_arg const* a) -> int64_t {
            int64_t m = tag_mask(*a->mask, tag, whose) & full;
            if (m == 0)
                error(a->mask->loc, "the '" + a->name.text + "' mask of graph '" + name +
                      "' selects no value");
            return m;
        };
        g.nodes = nodes ? mask(nodes) : full;
        g.edges = edges ? mask(edges) : 0;
        if (int64_t shared = g.nodes & g.edges) {
            std::string list;
            for (int i = 0; i < (int)out.tag_values[(size_t)tag].size(); ++i)
                if (shared & tag_bit(i))
                    list += (list.empty() ? "'" : ", '") + out.tag_values[(size_t)tag][(size_t)i] + "'";
            error(edges->mask->loc, "the 'nodes' and 'edges' masks of graph '" + name +
                  "' share " + list + "; a cell is a node or a connector, not both");
        }
        out.graphs.back() = g;
    }

    // Param startup expressions: derived params and input defaults share
    // one discipline — earlier params only, no grids, no position/dimensions.
    void compile_params() {
        for (int i = 0; i < (int)ast.params.size(); ++i) {
            auto const& p = ast.params[i];
            if (!p.value) continue;   // missing default already reported
            int e = compile_as(*p.value, val_type::num, p.name.loc,
                               std::string(p.is_derived ? "derived param '" : "default for param '")
                               + p.name.text + "' must evaluate to a number", scope{false, false, i, false, false});
            out.startup_exprs.push_back({i, e, !p.is_derived});
        }
    }

    // ── rules ────────────────────────────────────────────────────────────────

    // Compile one pattern of a pair of size `rows` x `cols` (section 5.4). A
    // 1x1 pattern in a larger pair is uplifted: its one cell stands for every
    // cell of the pair. Shape mismatches are reported by pair_size; a
    // pattern that does not fit is compiled at its own size.
    compiled_pattern compile_pattern(pattern const& p, int rows, int cols, bool is_rhs) {
        if (!p.node.text.empty()) return compile_graph_write(p);
        compiled_pattern cp;
        int tag = -1;
        if (p.is_where) {
            cp.grid_id  = where_grid;
            cp.is_where = true;
            if (is_rhs)
                error(p.loc, "'where' is a match-side pseudo-layer; it cannot "
                      "appear on the write side");
        } else if (int gid = out.graph_id(p.grid.text); gid >= 0) {
            require_visible(p.grid.loc, "graph", p.grid.text, graph_mod[(size_t)gid]);
            cp.graph_id = gid;
            cp.grid_id  = out.graphs[(size_t)gid].source;
            if (is_rhs) {   // check 51
                error(p.grid.loc, "graph '" + p.grid.text + "' cannot be written; a graph "
                      "changes only through writes to its source grid");
                cp.grid_id = -1;
            } else if (graph_pair_) {
                error(p.grid.loc, "a graph rule's match side is its graph block; graph '" +
                      p.grid.text + "' heads a pattern only in a grid rule");
                cp.grid_id = -1;
            }
        } else {
            cp.grid_id = grid_named(p.grid.text);
            if (cp.grid_id < 0) {
                error(p.grid.loc, env_value(p.grid.text)
                      ? "'" + p.grid.text + "' is a value parameter; a pattern is headed by a grid"
                      : "undeclared grid '" + p.grid.text + "'");
                return cp;
            }
            require_visible_grid(p.grid.loc, p.grid.text, cp.grid_id);
            tag = out.layers[cp.grid_id].tag_id;
            cp.is_number = tag < 0;
        }
        if (is_rhs && graph_pair_) {   // check 57
            error(p.loc, "every write of a graph rule is a graph write naming a block "
                  "variable, e.g. n." + (p.is_where ? std::string("rooms") : p.grid.text) +
                  " = c");
            return cp;
        }
        if (p.rows == 0 || p.cols == 0) {
            error(p.loc, "empty pattern body");
            return cp;
        }
        for (int r = 0; r < p.rows; ++r)
            if ((int)p.cells[r].size() != p.cols)
                error(p.loc, "inconsistent row widths in pattern: row " +
                      std::to_string(r + 1) + " has " +
                      std::to_string(p.cells[r].size()) + " cells, expected " +
                      std::to_string(p.cols));
        auto compile_one = [&](expr const& in) {
            return cp.graph_id >= 0 ? compile_graph_cell(in)
                                    : compile_cell(in, tag, cp.is_number, p.is_where, is_rhs);
        };
        bool one = p.rows == 1 && p.cols == 1;
        if (one && rows * cols > 1) {   // uplift: one cell over the pair
            compiled_cell cell = compile_one(*p.cells[0][0]);
            if (cell.expr >= 0 && reads_position(cell.expr))   // warning 3
                warning(p.cells[0][0]->loc, "evaluated at every cell of the pair, not at the "
                        "anchor: this 1x1 pattern is uplifted to the pair's " +
                        std::to_string(cols) + "x" + std::to_string(rows) + ", so its '" +
                        "x'/'y' read must hold at all of its cells; write the pattern at "
                        "full size to test one cell");
            cp.rows = rows;
            cp.cols = cols;
            cp.cells.assign((size_t)rows * cols, cell);
            return cp;
        }
        cp.rows = p.rows;
        cp.cols = p.cols;
        cp.cells.assign((size_t)p.rows * p.cols, {});
        for (int r = 0; r < p.rows; ++r) {
            int w = (int)p.cells[r].size() < p.cols ? (int)p.cells[r].size() : p.cols;
            for (int c = 0; c < w; ++c)
                cp.cells[r * cp.cols + c] = compile_one(*p.cells[r][c]);
        }
        return cp;
    }

    // Whether arena expression `idx` reads `x` or `y`.
    bool reads_position(int idx) const {
        if (idx < 0) return false;
        auto const& e = out.exprs[(size_t)idx];
        if (e.kind == ce_kind::pos_x || e.kind == ce_kind::pos_y) return true;
        return reads_position(e.a) || reads_position(e.b) || reads_position(e.c);
    }

    // A pair's size (section 5.4): the dimensions of its patterns that are
    // not 1x1, which must all agree (check 3); 1x1 when every pattern is.
    std::pair<int, int> pair_size(rule_pair const& pr) {
        int rows = 0, cols = 0;
        source_loc first;
        for_each_pattern(pr, [&](pattern const& p) {
            if (!p.node.text.empty() || p.rows == 0 || p.cols == 0) return;
            if (p.rows == 1 && p.cols == 1) return;
            if (rows == 0) { rows = p.rows; cols = p.cols; first = p.loc; return; }
            if (p.rows != rows || p.cols != cols)
                error(p.loc, "pattern dimension mismatch: expected " + std::to_string(rows) +
                      "x" + std::to_string(cols) + ", set by the pattern at line " +
                      std::to_string(first.line) + ", got " + std::to_string(p.rows) + "x" +
                      std::to_string(p.cols) + " (a 1x1 pattern is uplifted to the pair's size)");
        });
        return rows == 0 ? std::pair{1, 1} : std::pair{rows, cols};
    }

    // A graph write `n.g = c` (section 5.13): `c` written as a cell of grid
    // `g` over the region of block variable `n` (check 57).
    compiled_pattern compile_graph_write(pattern const& p) {
        compiled_pattern cp;
        std::string const& n = p.node.text;
        std::string const& g = p.grid.text;
        if (!graph_pair_) {
            error(p.loc, "a graph write '" + n + "." + g + " = ...' writes a node's region; it "
                  "is a write of a graph rule only, whose match side is a graph block");
            return cp;
        }
        cp.extent = vars_->bound(n);
        if (cp.extent < 0) {
            error(p.node.loc, "'" + n + "' is not a variable of this rule's graph block");
            return cp;
        }
        cp.grid_id = grid_named(g);
        if (cp.grid_id < 0) {
            error(p.grid.loc, attribute_id(g) >= 0
                  ? "'" + g + "' is a node attribute, which is read-only; a graph write names a grid"
                  : out.graph_id(g) >= 0
                  ? "graph '" + g + "' is read-only; a graph write names a grid, such as its source"
                  : "undeclared grid '" + g + "'");
            return cp;
        }
        require_visible_grid(p.grid.loc, g, cp.grid_id);
        int tag = out.layers[(size_t)cp.grid_id].tag_id;
        cp.is_number = tag < 0;
        cp.rows = cp.cols = 1;
        cp.cells.assign(1, compile_cell(*p.cells[0][0], tag, cp.is_number, false, true));
        return cp;
    }

    // The atoms of a bare mask cell `a|!b|.`: each a name ("." for empty)
    // and whether it is complemented.
    struct mask_atom { source_loc loc; std::string name; bool negate; };
    static void mask_atoms(expr const& e, std::vector<mask_atom>& out) {
        if (e.kind == expr_kind::bit_or) {
            mask_atoms(*e.args[0], out);
            mask_atoms(*e.args[1], out);
            return;
        }
        bool negate = e.kind == expr_kind::not_;
        expr const& a = negate ? *e.args[0] : e;
        out.push_back({e.loc, a.kind == expr_kind::empty_lit ? "." : a.ident, negate});
    }

    // A cell's compiled form. Every constant cell - a bare one, or a
    // parenthesized literal like `(wall)` - becomes a value the matcher tests
    // with one mask or number comparison; only a computed cell is evaluated.
    compiled_cell compile_cell(expr const& in, int tag, bool is_number,
                               bool is_where, bool is_rhs) {
        compiled_cell cc;

        if (is_where) {   // where cells are parenthesized booleans or '*'
            if (in.kind == expr_kind::wildcard) {   // no condition
                cc.what = compiled_cell::kind::wildcard;
                return cc;
            }
            cc.what = compiled_cell::kind::expr;
            if (in.kind == expr_kind::variable) {   // check 46
                error(in.loc, "a 'where' cell cannot be a binding cell; 'where' cells are "
                      "boolean expressions, e.g. (" + in.ident.substr(1) + " > 0)");
                cc.expr = num_lit(1);
            } else if (in.kind != expr_kind::paren) {
                error(in.loc, "'where' cells must be '*' or a parenthesized boolean expression");
                cc.expr = num_lit();
            } else {
                cc.expr = compile_as(*in.args[0], val_type::boolean, in.loc,
                                     "'where' cell must evaluate to a boolean", scope_);
            }
            return cc;
        }

        switch (in.kind) {
        case expr_kind::wildcard:
            cc.what = compiled_cell::kind::wildcard;
            return cc;
        case expr_kind::empty_lit:
            cc.val = is_number ? num_empty : tag_empty;
            return cc;
        case expr_kind::int_lit:
            if (!is_number)
                error(in.loc, "integer cell in a tag grid");
            cc.val = in.int_val;
            return cc;
        case expr_kind::variable: {   // a binding cell, bound and typed by bind_variables
            std::string name = in.ident.substr(1);
            if (is_rhs) {   // check 46
                error(in.loc, "'" + in.ident + "' binds on the match side only; write the "
                      "variable's value as an expression cell, (" + name + ")");
                cc.what = compiled_cell::kind::wildcard;
                return cc;
            }
            cc.what = compiled_cell::kind::variable;
            cc.var = vars_->slot(name);
            return cc;
        }
        case expr_kind::paren: {
            // `(v)` on the write side writes v's value, which must have the
            // grid's type (check 45); a node is never written
            if (is_rhs && in.args[0]->kind == expr_kind::ident)
                if (int s = vars_ ? vars_->bound(in.args[0]->ident) : -1; s >= 0) {
                    int type = vars_->vars[(size_t)s].type;
                    if (type != tag) {
                        error(in.loc, "pattern variable '" + in.args[0]->ident + "' holds a " +
                              type_name(type) + (is_node_type(type) ? "" : " value") +
                              " but is written into a " + type_name(tag) + " grid");
                        cc.what = compiled_cell::kind::wildcard;
                        return cc;
                    }
                    cc.what = compiled_cell::kind::variable;
                    cc.var = s;
                    return cc;
                }
            write_side_ = is_rhs;
            int e = compile_as(*in.args[0], is_number ? val_type::num : val_type::mask, in.loc,
                               is_number ? "expression in a 'number' grid cell must evaluate to a number"
                                         : "expression in a tag grid cell must evaluate to a tag value",
                               scope_, tag);
            write_side_ = false;
            auto const& ce = out.exprs[(size_t)e];
            if (ce.kind == ce_kind::int_lit || ce.kind == ce_kind::mask_lit)
                cc.val = ce.val;   // a literal: tested like a bare cell
            else {
                cc.what = compiled_cell::kind::expr;
                cc.expr = e;
            }
            return cc;
        }
        default:
            break;
        }

        if (mentions_value_param(in)) return compile_param_cell(in, tag, is_number, is_rhs);

        // a bare mask: ident, '.', '!', and '|' (the parser builds nothing else)
        std::vector<mask_atom> atoms;
        mask_atoms(in, atoms);
        bool has_empty = false;
        for (auto const& a : atoms) has_empty |= a.name == ".";
        if (is_number) {   // a number cell pattern is only '.' or '!.'
            if (atoms.size() == 1 && atoms[0].name == "." && atoms[0].negate) {
                if (is_rhs)
                    error(in.loc, "'!.' is not allowed on the write side");
                cc.val = num_empty;
                cc.ne = true;
            } else if (has_empty) {
                error(in.loc, "a 'number' grid has no masks: '.' combines with "
                      "nothing here (write '.' or '!.')");
            } else {
                error(in.loc, "expected an integer or wildcard in a 'number' grid cell");
            }
            return cc;
        }
        if (is_rhs) {
            // a named mask counts as its expansion: a match-only one is a
            // complement written (check 15), or '.' in a union (check 47)
            bool empty_union = has_empty && atoms.size() > 1;
            for (auto const& a : atoms) {
                if (a.negate) {   // complement is match-side only
                    error(a.loc, "tag complement '!" + a.name +
                          "' is not allowed on the write side");
                    continue;
                }
                auto nm = out.named(tag, a.name);
                if (!nm) continue;
                if (nm->complement)
                    error(a.loc, "named mask '" + a.name + "' is match-only (it has a "
                          "complement) and cannot be written");
                else if ((nm->mask & tag_empty) && (nm->mask != tag_empty || atoms.size() > 1))
                    empty_union = true;
            }
            if (empty_union)
                error(in.loc, "'.' cannot be written in a union: a cell holds empty or "
                      "values, never both");
        }
        cc.val = tag_mask(in, tag, "for this grid");
        return cc;
    }

    // A bare cell holding a value parameter (section 5.14): the value its
    // argument evaluated to, combined with the cell's other atoms. On the match
    // side it is tested in phase 1, like the literal it stands for; on the
    // write side it writes what `( ... )` around it would.
    compiled_cell compile_param_cell(expr const& in, int tag, bool is_number, bool is_rhs) {
        compiled_cell cc;
        if (is_number && in.kind != expr_kind::ident) {
            error(in.loc, "in a 'number' grid a parameter stands alone in its cell");
            return cc;
        }
        if (is_rhs) {
            std::vector<mask_atom> atoms;
            mask_atoms(in, atoms);
            bool dot = false;
            for (auto const& a : atoms) dot |= a.name == ".";
            if (dot && atoms.size() > 1)   // check 47
                error(in.loc, "'.' cannot be written in a union: a cell holds empty or "
                      "values, never both");
            if (atoms.size() > 1)   // check 66: such a parameter may not receive '.'
                for (auto const& a : atoms)
                    if (sig_param* p = env_value(a.name)) p->in_union = true;
        }
        write_side_ = is_rhs;
        val_type t;
        int e = compile_expr(in, tag, t, is_number ? (int)val_type::num : (int)val_type::mask);
        write_side_ = false;
        if (t != (is_number ? val_type::num : val_type::mask) || !same_tagset(e, tag)) {
            error(in.loc, "this parameter holds a value of another type than the cells of this " +
                  type_name(tag) + " grid");
            return cc;
        }
        cc.what = is_rhs ? compiled_cell::kind::expr : compiled_cell::kind::value;
        cc.expr = e;
        return cc;
    }

    // A graph-pattern cell: '*', or a binding variable, which binds the node
    // covering the cell (typed by bind_variables). Anything else is check 52.
    compiled_cell compile_graph_cell(expr const& in) {
        compiled_cell cc;
        cc.what = compiled_cell::kind::wildcard;
        if (in.kind == expr_kind::wildcard) return cc;
        if (in.kind == expr_kind::variable) {
            cc.what = compiled_cell::kind::variable;
            cc.var  = vars_->slot(in.ident.substr(1));
            return cc;
        }
        error(in.loc, "graph-pattern cells must be '*' or a binding variable: bind the "
              "node, e.g. map[?n], and test it in a rule guard, e.g. when (n.degree == 1)");
        return cc;
    }

    compiled_write_term compile_write_term(write_term const& t,
                                           int exp_rows, int exp_cols) {
        compiled_write_term ct;
        ct.weight = t.weight;
        if (t.what == write_term::kind::leaf) {
            ct.what    = compiled_write_term::kind::leaf;
            ct.pattern = compile_pattern(t.pat, exp_rows, exp_cols, /*is_rhs=*/true);
            return ct;
        }
        ct.what = t.what == write_term::kind::all ? compiled_write_term::kind::all
                                                  : compiled_write_term::kind::any;
        for (auto const& it : t.items)
            ct.items.push_back(compile_write_term(it, exp_rows, exp_cols));
        if (ct.what == compiled_write_term::kind::all)
            check_all_no_overlap(ct, t.loc);
        if (ct.what == compiled_write_term::kind::any && !ct.items.empty() &&
            std::none_of(ct.items.begin(), ct.items.end(),
                         [](compiled_write_term const& it) { return it.weight > 0; }))
            error(t.loc, "every item of this '{ any }' has weight 0; at least one needs a "
                  "positive weight to be picked");
        return ct;
    }

    // Within one { all } write block, two items may not write the same grid at
    // the same cell — a write-write ambiguity.
    void check_all_no_overlap(compiled_write_term const& all_node, source_loc loc) {
        auto key = [](int g, int r, int c) {
            return ((int64_t)g << 40) | ((int64_t)r << 20) | (int64_t)c;
        };
        std::unordered_set<int64_t> seen;
        for (auto const& item : all_node.items) {
            std::vector<compiled_pattern const*> leaves;
            collect_write_leaves(item, leaves);
            std::vector<int64_t> mine;
            for (auto const* p : leaves) {
                if (p->grid_id < 0) continue;
                // A node extent covers its node's region, known only at run
                // time; distinct variables are distinct nodes, whose regions
                // are disjoint, so it is keyed by its variable. A body never
                // mixes extents and grid patterns (check 58).
                if (p->extent >= 0) {
                    int64_t k = key(p->grid_id, p->extent, 0);
                    if (seen.count(k)) {
                        error(loc, "same-grid simultaneous write in '{ all }': grid '" +
                              out.layers[p->grid_id].name + "' is written twice over node '" +
                              vars_->vars[(size_t)p->extent].name + "'");
                        return;
                    }
                    mine.push_back(k);
                    continue;
                }
                for (int r = 0; r < p->rows; ++r)
                    for (int c = 0; c < p->cols; ++c) {
                        if (p->at(r, c).what == compiled_cell::kind::wildcard) continue;
                        int64_t k = key(p->grid_id, r, c);
                        if (seen.count(k)) {
                            error(loc, "same-grid simultaneous write in '{ all }': grid '" +
                                  out.layers[p->grid_id].name +
                                  "' is written twice at the same cell");
                            return;
                        }
                        mine.push_back(k);
                    }
            }
            for (int64_t k : mine) seen.insert(k);
        }
    }

    // Every bare variable cell of a real-grid match-side pattern binds; all of
    // one variable's binding cells must share a grid type. Runs before any
    // cell compiles, so a variable may be used before its binding cell.
    void bind_variables(rule_pair const& pr, pair_vars& pv) {
        for (auto const& p : pr.lhs) {
            if (p.is_where) continue;   // a bare variable there is an error, reported by its cell
            int type;
            if (int gid = grid_named(p.grid.text); gid >= 0)
                type = out.layers[gid].tag_id;
            else if (int graph = out.graph_id(p.grid.text); graph >= 0)
                type = node_type(graph);   // a graph pattern binds nodes
            else
                continue;               // reported by compile_pattern
            for (auto const& row : p.cells)
                for (auto const& c : row) {
                    if (c->kind != expr_kind::variable) continue;
                    std::string name = c->ident.substr(1);
                    auto& v = pv.vars[(size_t)pv.slot(name)];
                    if (!v.bound) {
                        v.bound = true;
                        v.type = type;
                        check_variable_name(name, c->loc);   // check 60
                        continue;
                    }
                    if (v.type != type && !v.reported) {   // check 45
                        error(c->loc, "pattern variable '" + name + "' binds a " +
                              type_name(type) + " cell here but a " +
                              type_name(v.type) + " cell elsewhere");
                        v.reported = true;
                    }
                }
        }
    }

    compiled_pair compile_base_pair(rule_pair const& pr) {
        compiled_pair cp;
        pair_vars pv;
        pair_vars* outer = vars_;
        vars_ = &pv;
        bind_variables(pr, pv);
        auto [rows, cols] = pair_size(pr);
        for (auto const& p : pr.lhs)
            cp.lhs.push_back(compile_pattern(p, rows, cols, /*is_rhs=*/false));
        for (auto const& g : pr.guards)
            cp.guards.push_back({compile_as(*g.expr, val_type::boolean, g.loc,
                                            "a rule guard must be a boolean expression",
                                            cand_scope),
                                 g.after});
        cp.rhs = compile_write_term(pr.rhs, rows, cols);
        vars_ = outer;
        for (auto const& v : pv.vars) cp.var_names.push_back(v.name);
        return cp;
    }

    // A graph pair: its block declares node variables (slots in order of first
    // appearance, the order assignments enumerate in) and edge lines; rule
    // guards and graph writes follow as in any pair.
    compiled_pair compile_graph_pair(rule_pair const& pr) {
        compiled_pair cp;
        auto const& b = pr.block;
        cp.graph = out.graph_id(b.graph.text);
        if (cp.graph < 0) {
            error(b.graph.loc, out.layer_id(b.graph.text) >= 0
                  ? "'" + b.graph.text + "' is a grid; a graph block names a graph layer"
                  : "undeclared graph '" + b.graph.text + "'");
            return cp;   // its variables have no type to check anything against
        }
        require_visible(b.graph.loc, "graph", b.graph.text, graph_mod[(size_t)cp.graph]);

        pair_vars pv;
        pair_vars* outer = vars_;
        vars_ = &pv;
        graph_pair_ = true;
        auto declare = [&](ident const& v) {
            int s = pv.slot(v.text);
            if (!pv.vars[(size_t)s].bound) check_variable_name(v.text, v.loc);   // check 60
            pv.vars[(size_t)s].bound = true;
            pv.vars[(size_t)s].type  = node_type(cp.graph);
            return s;
        };
        for (auto const& it : b.items) {
            int a = declare(it.a);
            if (it.what == graph_item::kind::edge) {
                if (it.a.text == it.b.text)
                    error(it.loc, "an edge line joins two distinct nodes; '" + it.a.text +
                          "' cannot be joined to itself");
                else
                    cp.node_edges.push_back({a, declare(it.b)});
            }
        }
        for (auto const& g : pr.guards)
            cp.guards.push_back({compile_as(*g.expr, val_type::boolean, g.loc,
                                            "a rule guard must be a boolean expression",
                                            cand_scope),
                                 g.after});
        cp.rhs = compile_write_term(pr.rhs, 0, 0);
        graph_pair_ = false;
        vars_ = outer;
        for (auto const& v : pv.vars) cp.var_names.push_back(v.name);
        return cp;
    }

    // ── symmetry=none (section 5.13): the permutations of a graph pair's
    //    block variables that map the pair onto itself, compared up to order
    //    wherever order cannot change what a candidate means ──────────────

    // Canonical text of arena expression `idx`, its variable slots renamed by
    // `perm`: the operands of commutative operators sorted, `&&` / `||`
    // chains flattened, `>` / `>=` as `<` / `<=`, and the node-symmetric
    // graph functions with their two nodes sorted.
    std::string canon(int idx, std::vector<int> const& perm) const {
        if (idx < 0) return "-";
        auto const& e = out.exprs[(size_t)idx];
        auto node = [&](ce_kind k, std::string const& a, std::string const& b) {
            return std::to_string((int)k) + "(" + std::to_string(e.val) + "," +
                   std::to_string(e.ref) + "," + std::to_string(e.c2) + ";" + a + "," + b +
                   "," + canon(e.c, perm) + ")";
        };
        auto sorted = [&](std::vector<std::string> parts) {
            std::sort(parts.begin(), parts.end());
            std::string s = std::to_string((int)e.kind) + "#" + std::to_string(e.ref) + "{";
            for (auto const& p : parts) s += p + ";";
            return s + "}";
        };
        switch (e.kind) {
        case ce_kind::var_read:
            return "v" + std::to_string(perm[(size_t)e.ref]);
        case ce_kind::and_:
        case ce_kind::or_: {
            std::vector<std::string> parts;
            conjuncts(idx, e.kind, perm, parts);
            return sorted(std::move(parts));
        }
        case ce_kind::eq: case ce_kind::ne: case ce_kind::is_: case ce_kind::bit_or:
        case ce_kind::add: case ce_kind::mul: case ce_kind::min_: case ce_kind::max_:
            return sorted({canon(e.a, perm), canon(e.b, perm)});
        case ce_kind::gt: return node(ce_kind::lt, canon(e.b, perm), canon(e.a, perm));
        case ce_kind::ge: return node(ce_kind::le, canon(e.b, perm), canon(e.a, perm));
        case ce_kind::distance_: case ce_kind::neighbors_:
        case ce_kind::adjacent_: case ce_kind::reachable_:
        case ce_kind::contact_:
            if (e.b >= 0) return sorted({canon(e.a, perm), canon(e.b, perm)});   // node target
            break;
        default:
            break;
        }
        return node(e.kind, canon(e.a, perm), canon(e.b, perm));
    }
    // The operands of a chain of `kind` (`&&` or `||`) rooted at `idx`.
    void conjuncts(int idx, ce_kind kind, std::vector<int> const& perm,
                   std::vector<std::string>& out_parts) const {
        auto const& e = out.exprs[(size_t)idx];
        if (e.kind != kind) { out_parts.push_back(canon(idx, perm)); return; }
        conjuncts(e.a, kind, perm, out_parts);
        conjuncts(e.b, kind, perm, out_parts);
    }
    // A write tree's canonical text: `{ all }` items and `{ any }`
    // alternatives (with their weights) unordered.
    std::string canon_write(compiled_write_term const& t, std::vector<int> const& perm) const {
        if (t.what == compiled_write_term::kind::leaf) {
            auto const& p = t.pattern;
            std::string s = "w" + std::to_string(p.grid_id) + ":" +
                            (p.extent >= 0 ? std::to_string(perm[(size_t)p.extent]) : "-");
            for (auto const& c : p.cells)
                s += ":" + std::to_string((int)c.what) + "," + std::to_string(c.val) + "," +
                     std::to_string(c.ne) + "," + canon(c.expr, perm);
            return s;
        }
        std::vector<std::string> parts;
        for (auto const& it : t.items)
            parts.push_back((t.what == compiled_write_term::kind::any
                                 ? std::to_string(it.weight) + "*" : std::string()) +
                            canon_write(it, perm));
        std::sort(parts.begin(), parts.end());
        std::string s = t.what == compiled_write_term::kind::all ? "A{" : "Y{";
        for (auto const& p : parts) s += p + ";";
        return s + "}";
    }
    // The whole pair: edge lines as unordered pairs, rule guards as a set of
    // conjuncts, and the write tree.
    std::string canon_pair(compiled_pair const& cp, std::vector<int> const& perm) const {
        std::vector<std::pair<int, int>> edges;
        for (auto const& e : cp.node_edges)
            edges.push_back(std::minmax(perm[(size_t)e.a], perm[(size_t)e.b]));
        std::sort(edges.begin(), edges.end());
        edges.erase(std::unique(edges.begin(), edges.end()), edges.end());
        std::string s;
        for (auto [a, b] : edges) s += std::to_string(a) + "-" + std::to_string(b) + ",";
        std::vector<std::string> parts;
        for (auto const& g : cp.guards) conjuncts(g.expr, ce_kind::and_, perm, parts);
        std::sort(parts.begin(), parts.end());
        s += "|";
        for (auto const& p : parts) s += p + "&";
        return s + "|" + canon_write(cp.rhs, perm);
    }
    // Every permutation of the block variables, other than the identity,
    // under which the canonical pair is unchanged. Only permutations that
    // preserve the block's edge set (its automorphisms) are compared.
    std::vector<std::vector<int>> pair_symmetries(compiled_pair const& cp) const {
        int k = (int)cp.var_names.size();
        std::vector<std::vector<int>> found;
        if (k < 2 || cp.graph < 0) return found;
        std::vector<std::vector<int>> adj((size_t)k);
        for (auto const& e : cp.node_edges) {
            adj[(size_t)e.a].push_back(e.b);
            adj[(size_t)e.b].push_back(e.a);
        }
        auto joined = [&](int a, int b) {
            return std::find(adj[(size_t)a].begin(), adj[(size_t)a].end(), b) != adj[(size_t)a].end();
        };
        std::vector<int> identity((size_t)k), perm((size_t)k, -1);
        for (int i = 0; i < k; ++i) identity[(size_t)i] = i;
        std::string original = canon_pair(cp, identity);
        std::vector<char> used((size_t)k, 0);
        auto search = [&](auto& self, int s) -> void {
            if (s == k) {
                if (perm != identity && canon_pair(cp, perm) == original) found.push_back(perm);
                return;
            }
            for (int img = 0; img < k; ++img) {
                if (used[(size_t)img] || adj[(size_t)img].size() != adj[(size_t)s].size()) continue;
                bool ok = true;   // every edge to an earlier slot maps to an edge
                for (int t : adj[(size_t)s])
                    if (t < s && !joined(img, perm[(size_t)t])) { ok = false; break; }
                if (!ok) continue;
                perm[(size_t)s] = img;
                used[(size_t)img] = 1;
                self(self, s + 1);
                used[(size_t)img] = 0;
            }
            perm[(size_t)s] = -1;
        };
        search(search, 0);
        return found;
    }

    // Every rule gets the slot of its declaration, so out.rules[i] is
    // ast.rules[i]. A rule with grid parameters is checked once, generically,
    // and its slot stays empty: calls apply its instances (section 5.14).
    void compile_rules() {
        for (size_t i = 0; i < ast.rules.size(); ++i) {
            auto const& r = ast.rules[i];
            if (index_of(out.rules, r.name, &compiled_rule::name) >= 0)
                error(r.name.loc, "duplicate rule '" + r.name.text + "'");
            signature& sig = rule_sigs_[i];
            if (sig.has_grids) {
                int before = error_count();
                generic_pass(sig, r.loc.mod, [&] { compile_rule(r); });
                sig.failed = error_count() > before;
                compiled_rule slot;
                slot.name = r.name.text;
                out.rules.push_back(std::move(slot));
                continue;
            }
            binding b = default_binding(sig);
            binding* saved = env_;
            env_ = sig.present ? &b : nullptr;
            check_defaults(sig, b);
            compiled_rule cr = compile_rule(r);
            env_ = saved;
            out.rules.push_back(std::move(cr));
            out.rules.back().name = r.name.text;
        }
    }

    // One rule's attributes and body, expanded into its variants.
    compiled_rule compile_rule(rule_decl const& r) {
        // attributes; an invalid one is reported and adds no variants
        auto sym = lookup(symmetries, r.symmetry);
        if (!sym) invalid(r.name.loc, "symmetry", r.symmetry, symmetries);
        std::vector<std::pair<transform, int16_t>> rots = {{transform::identity, 0}};
        for (long long a : r.rotation_angles) {
            auto rot = lookup(rotations, a);
            if (rot) rots.push_back({rot->k, (int16_t)a});
            else     invalid(r.name.loc, "rotation angle", std::to_string(a), rotations);
        }
        auto const& syms = sym ? sym->variants : symmetries[0].variants;

        compiled_rule cr;
        cr.body = r.body;
        for (auto const& pr : r.pairs) cr.sub_weights.push_back(pr.weight);
        if (r.body == body_combinator::any && !r.pairs.empty() &&   // check 54
            std::all_of(r.pairs.begin(), r.pairs.end(),
                        [](rule_pair const& p) { return p.weight <= 0; }))
            error(r.loc, "every sub-rule of this 'any' body has weight 0; at least one "
                  "needs a positive weight to be picked");
        // A graph rule has no shape to transform, and its candidates are
        // assignments, not anchors: its body is graph pairs only. Its one
        // attribute is `symmetry=none`, which drops duplicate assignments.
        if (r.pairs.size() > 0 && r.pairs[0].is_graph) {
            if (r.symmetry != "none" || !r.rotation_angles.empty())   // check 58
                error(r.name.loc, "a graph rule takes no 'rotation' and no 'symmetry' but "
                      "'none': a graph pair has no shape to transform, and symmetry=none "
                      "makes duplicate assignments one candidate");
            bool dedup = r.symmetry_given && r.symmetry == "none";
            for (int bi = 0; bi < (int)r.pairs.size(); ++bi) {
                if (!r.pairs[bi].is_graph) {
                    error(r.pairs[bi].loc, "a rule body cannot mix graph and grid sub-rules; "
                          "this sub-rule matches patterns, the first matches a graph block");
                    continue;
                }
                compiled_pair cp = compile_graph_pair(r.pairs[bi]);
                cp.sub_rule_idx = bi;
                if (dedup) cp.symmetries = pair_symmetries(cp);
                cr.pairs.push_back(std::move(cp));
            }
            return cr;
        }
        // Expand each sub-rule into its variants; dedup by (match, write)
        // equality, scoped per sub-rule so same-LHS sub-rules both survive.
        for (int bi = 0; bi < (int)r.pairs.size(); ++bi) {
            if (r.pairs[bi].is_graph) {
                error(r.pairs[bi].block.graph.loc, "a rule body cannot mix graph and grid "
                      "sub-rules; this sub-rule matches a graph block, the first matches patterns");
                continue;
            }
            compiled_pair base = compile_base_pair(r.pairs[bi]);
            base.sub_rule_idx = bi;
            std::vector<compiled_pair> variants;
            for (auto [rk, deg] : rots)
                for (auto [sk, flip] : syms) {
                    compiled_pair cand = transform_pair(sk, transform_pair(rk, base));
                    cand.sub_rule_idx = bi;
                    cand.rotation = deg;
                    cand.flip = flip;
                    bool dup = false;
                    for (auto const& v : variants)
                        if (pairs_equal(v, cand)) { dup = true; break; }
                    if (!dup) variants.push_back(std::move(cand));
                }
            for (auto& v : variants) index_pair(v);
            for (auto& v : variants) cr.pairs.push_back(std::move(v));
        }
        return cr;
    }

    // ── reductivity check. A sub-rule *definitely* sustains the fixpoint when
    //    no write that happens on every resolution ({ any } branches don't count)
    //    overwrites one of its own LHS-constrained cells with a value that no
    //    longer matches — the applied anchor then re-matches forever, and
    //    `grow` without a count never terminates. Conservative: warns only
    //    on the guaranteed case. ─────────────────────────────────────────────

    void check_reductive(compiled_rule const& rule, source_loc loc) {
        for (auto const& pair : rule.pairs) {
            if (pair.graph >= 0) continue;   // uncertain: a graph rule never warns
            std::vector<compiled_pattern const*> writes;
            collect_write_leaves(pair.rhs, writes, /*certain=*/true);

            bool invalidates = false;
            for (auto const& lp : pair.lhs) {
                if (invalidates) break;
                if (lp.is_where) { invalidates = true; break; }   // uncertain → no warning
                if (lp.grid_id < 0) continue;
                for (int r = 0; r < lp.rows && !invalidates; ++r)
                    for (int c = 0; c < lp.cols && !invalidates; ++c) {
                        auto const& req = lp.at(r, c);
                        if (req.what == compiled_cell::kind::wildcard) continue;
                        // computed matches are uncertain — never a guaranteed loop - and
                        // so is a cell holding a parameter
                        if (req.what == compiled_cell::kind::expr || req.expr >= 0) {
                            invalidates = true;
                            break;
                        }
                        // A binding cell no write touches keeps its value, and so
                        // its equality with the others.
                        for (auto const* wp : writes) {
                            if (wp->grid_id != lp.grid_id) continue;
                            auto const& w = wp->at(r, c);
                            if (w.what == compiled_cell::kind::wildcard) continue;
                            // computed writes are uncertain too. Any write over a
                            // binding cell, or of a variable, invalidates: for
                            // certain with a '.' over a binding cell or a variable
                            // over a '.' cell (both non-empty), else uncertainly.
                            if (req.what == compiled_cell::kind::variable ||
                                w.what == compiled_cell::kind::expr ||
                                w.what == compiled_cell::kind::variable) { invalidates = true; break; }
                            bool still = lp.is_number ? ((w.val == req.val) != req.ne)
                                                      : ((w.val & req.val) != 0);
                            if (!still) { invalidates = true; break; }
                        }
                    }
            }
            if (!invalidates) {
                warning(loc,
                    "'grow' over rule '" + rule.name +
                    "' may never terminate: a sub-rule's write leaves its own "
                    "match intact, so the fixpoint is unreachable");
                return;
            }
        }
    }

    // ── program operations ───────────────────────────────────────────────────

    // ── the operation table: a closed set resolved by name, exactly
    //    like expression built-ins. Adding an operation = a row here + an
    //    executor in the machine; no grammar or keyword change. ──────────────

    enum class arg_kind { int_, grid, graph, pred, value, expr, enum_ };

    struct op_param {
        char const* name;
        arg_kind    kind;
        bool        positional;   // false = named-only
        bool        required;
    };
    struct op_spec {
        char const*            name;
        op_kind                 kind;
        std::vector<op_param>   params;
    };

    static std::vector<op_spec> const& op_table() {
        static const std::vector<op_spec> table = {   // keyed by name
            {"resize",  op_kind::resize,  {{"w", arg_kind::int_, true, true},
                                           {"h", arg_kind::int_, true, true}}},
            {"upscale", op_kind::upscale, {{"n", arg_kind::int_, true, true},
                                           {"m", arg_kind::int_, true, true}}},
            {"trim",    op_kind::trim,    {}},
            {"mirror",  op_kind::mirror,  {{"axis", arg_kind::enum_, true, true}}},
            // pad(n): uniform; pad(top, right, bottom, left): per side, CSS order
            {"pad",     op_kind::pad,     {{"top",    arg_kind::int_, true, true},
                                           {"right",  arg_kind::int_, true, false},
                                           {"bottom", arg_kind::int_, true, false},
                                           {"left",   arg_kind::int_, true, false}}},
            {"path",    op_kind::path,    {{"from",         arg_kind::pred,  false, true},
                                           {"to",           arg_kind::pred,  false, true},
                                           {"into",         arg_kind::grid,  false, true},
                                           {"write",        arg_kind::value, false, true},
                                           {"over",         arg_kind::graph, false, false},
                                           {"passable",     arg_kind::pred,  false, false},
                                           {"connectivity", arg_kind::int_,  false, false},
                                           {"cost",         arg_kind::expr,  false, false}}},
            {"bsp",     op_kind::bsp,     {{"into",         arg_kind::grid,  false, true},
                                           {"min",          arg_kind::int_,  false, true},
                                           {"max",          arg_kind::int_,  false, false},
                                           {"split",        arg_kind::int_,  false, false}}},
            {"voronoi", op_kind::voronoi, {{"sites",        arg_kind::pred,  false, true},
                                           {"into",         arg_kind::grid,  false, true},
                                           {"within",       arg_kind::pred,  false, false},
                                           {"metric",       arg_kind::enum_, false, false},
                                           {"cost",         arg_kind::expr,  false, false}}},
            {"noise",   op_kind::noise,   {{"into",         arg_kind::grid,  false, true},
                                           {"lo",           arg_kind::int_,  false, true},
                                           {"hi",           arg_kind::int_,  false, true},
                                           {"scale",        arg_kind::int_,  false, true},
                                           {"octaves",      arg_kind::int_,  false, false},
                                           {"persistence",  arg_kind::int_,  false, false},
                                           {"normalize",    arg_kind::enum_, false, false}}},
            {"clear",   op_kind::clear,   {{"grid", arg_kind::grid, true, true}}},
            {"distance", op_kind::distance, {{"from",         arg_kind::pred,  false, true},
                                             {"into",         arg_kind::grid,  false, true},
                                             {"passable",     arg_kind::pred,  false, false},
                                             {"connectivity", arg_kind::int_,  false, false},
                                             {"cost",         arg_kind::expr,  false, false}}},
        };
        return table;
    }

    // "'into=' of 'path'" - how argument diagnostics name an argument.
    static std::string arg_ctx(char const* op, char const* pn) {
        return "'" + std::string(pn) + "=' of '" + op + "'";
    }

    // A bare-identifier argument's name (a `grid`, `graph`, or `enum` value), else null.
    static std::string const* bare_name(op_arg const& a) {
        return a.value->kind == expr_kind::ident ? &a.value->ident : nullptr;
    }
    static std::string arg_render(op_arg const& a) {
        if (a.value->kind == expr_kind::int_lit) return std::to_string(a.value->int_val);
        if (auto n = bare_name(a)) return *n;
        return "(expr)";
    }

    // ── per-kind argument compilers ──────────────────────────────────────────

    // A number argument. `int` arguments (resize w/h, upscale n/m, pad sides,
    // path connectivity) are statement-scope expressions, like a count;
    // out-of-range values are handled at run time. `cost` is per cell.
    int op_num(op_arg const& a, char const* op, char const* pn, bool statement) {
        return compile_as(*a.value, val_type::num, a.loc,
                          "'" + std::string(pn) + "' of '" + op + "' must be a number",
                          statement ? stmt_scope : scope{});
    }

    int op_grid(op_arg const& a, char const* op, char const* pn) {
        auto name = bare_name(a);
        if (!name) {
            error(a.loc, arg_ctx(op, pn) + " expects a grid name, got '" + arg_render(a) + "'");
            return -1;
        }
        int id = grid_named(*name);
        if (id < 0 && out.graph_id(*name) >= 0)
            error(a.loc, arg_ctx(op, pn) + ": '" + *name + "' is a graph layer; it takes a grid");
        else if (id < 0)
            error(a.loc, arg_ctx(op, pn) + ": '" + *name + "' is not a declared grid");
        else
            require_visible_grid(a.loc, *name, id);
        return id;
    }

    // A `graph` argument: a bare name of a declared graph layer.
    int op_graph(op_arg const& a, char const* op, char const* pn) {
        auto name = bare_name(a);
        if (!name) {
            error(a.loc, arg_ctx(op, pn) + " expects a graph name, got '" + arg_render(a) + "'");
            return -1;
        }
        int id = out.graph_id(*name);
        if (id < 0 && out.layer_id(*name) >= 0)
            error(a.loc, arg_ctx(op, pn) + ": '" + *name + "' is a grid; it takes a graph layer "
                  "(grid adjacency is the default; restrict cells with 'passable=')");
        else if (id < 0)
            error(a.loc, arg_ctx(op, pn) + ": '" + *name + "' is not a declared graph");
        else
            require_visible(a.loc, "graph", *name, graph_mod[(size_t)id]);
        return id;
    }

    // A grid that receives ids or values only a number grid can hold.
    int op_number_grid(op_arg const& a, char const* op, char const* pn) {
        int id = op_grid(a, op, pn);
        if (id >= 0 && out.layers[(size_t)id].tag_id >= 0) {
            error(a.loc, arg_ctx(op, pn) + ": '" + *bare_name(a) +
                  "' is a tag grid; it takes a number grid");
            return -1;
        }
        return id;
    }

    // A bare tag must belong to exactly ONE tag layer's tagset; ambiguity
    // needs the expression form naming the grid. Any other argument is a
    // per-cell boolean expression.
    int op_pred(op_arg const& a, char const* op, char const* pn) {
        auto name = bare_name(a);
        if (!name)
            return compile_as(*a.value, val_type::boolean, a.loc,
                              arg_ctx(op, pn) + " must be a tag value or a boolean expression");
        // a value parameter of a tagset: the cells of that tagset's one layer
        // that overlap its value (section 5.14)
        std::vector<int> tagsets;
        sig_param const* param = env_value(*name);
        if (param && param->k == sig_param::kind::tag) {
            int tag = value_tag(*param, *env_);
            if (is_type_var(tag) || param->tvar >= 0) {
                error(a.loc, "parameter '" + *name + "' in " + arg_ctx(op, pn) + " has a type "
                      "variable for its type, which names no layer; write an expression over "
                      "a grid parameter, e.g. " + pn + "=(src is " + *name + ")");
                return -1;
            }
            tagsets.push_back(tag);
        } else {
            tagsets = tagsets_declaring(*name, a.loc.mod);
        }
        std::vector<int> layers;
        int n_layers = real_layers_ > 0 ? real_layers_ : (int)out.layers.size();   // no placeholders
        for (int li = 0; li < n_layers; ++li)
            if (sees(a.loc.mod, layer_mod[(size_t)li]) &&
                std::count(tagsets.begin(), tagsets.end(), out.layers[li].tag_id))
                layers.push_back(li);
        if (layers.size() == 1 && param) {
            val_type t;
            int arg = compile_expr(*a.value, out.layers[(size_t)layers[0]].tag_id, t);
            int read = add_expr({ce_kind::grid_read, 0, layers[0], -1, -1, -1});
            return add_expr({ce_kind::is_, 0, -1, read, arg, -1});
        }
        if (layers.size() == 1) {
            int64_t m = out.mask_of(out.layers[(size_t)layers[0]].tag_id, *name);
            return add_expr({ce_kind::has, m, layers[0], -1, -1, -1});
        }
        if (layers.empty())
            error(a.loc, "unknown tag value '" + *name + "' in " + arg_ctx(op, pn) +
                  " (no layer this module sees has a tagset declaring it)");
        else
            error(a.loc, "predicate '" + *name + "' in " + arg_ctx(op, pn) +
                  " is ambiguous (several layers could hold it); use an expression "
                  "naming the grid, e.g. " + pn + "=(grid is " + *name + ")");
        return -1;
    }

    // A `value` argument: an expression typed by the target grid, so a bare
    // name resolves against its tagset first.
    int op_value(op_arg const& a, char const* op, char const* pn, int into_grid) {
        int tid = out.layers[into_grid].tag_id;
        write_side_ = true;
        int c = compile_as(*a.value, tid < 0 ? val_type::num : val_type::mask, a.loc,
                           arg_ctx(op, pn) + " must be " +
                           (tid < 0 ? "a number (the target grid is a number grid)"
                                    : "a tag value (the target grid is a tag grid)"),
                           scope{}, tid);
        write_side_ = false;
        return c;
    }

    // ── argument binding + per-op compilation ────────────────────────────────

    bool compile_op_call(program_stmt const& s, compiled_op& op) {
        op_spec const* spec = lookup(op_table(), s.op_name);
        if (!spec) {
            error(s.loc, "unknown operation '" + s.op_name + "'");
            return false;
        }

        int n_positional = 0;
        for (auto const& p : spec->params)
            if (p.positional) ++n_positional;

        std::vector<op_arg const*> bound(spec->params.size(), nullptr);
        int  next_pos = 0;
        bool seen_named = false, ok = true;

        for (auto const& a : s.op_args) {
            if (a.name.empty()) {
                if (seen_named) {
                    error(a.loc, "positional argument after a named argument in '" +
                          s.op_name + "(...)'");
                    ok = false;
                    continue;
                }
                if (next_pos >= n_positional) {
                    if (spec->params.empty())
                        error(a.loc, "operation '" + s.op_name + "' takes no arguments");
                    else if (n_positional == 0) {
                        std::string names;
                        for (auto const& p : spec->params)
                            names += (names.empty() ? "" : ", ") + std::string(p.name) + "=";
                        error(a.loc, "the parameters of '" + s.op_name +
                              "' are named-only (" + names + ")");
                    } else {
                        error(a.loc, "too many positional arguments for '" + s.op_name +
                              "' (takes " + std::to_string(n_positional) + ")");
                    }
                    ok = false;
                    continue;
                }
                bound[next_pos++] = &a;
            } else {
                seen_named = true;
                auto p = lookup(spec->params, a.name);
                int idx = p ? (int)(p - spec->params.data()) : -1;
                if (idx < 0) {
                    error(a.loc, "unknown parameter '" + a.name + "' of operation '" +
                          s.op_name + "'");
                    ok = false;
                    continue;
                }
                if (bound[idx]) {
                    error(a.loc, "parameter '" + a.name + "' of '" + s.op_name +
                          "' supplied twice");
                    ok = false;
                    continue;
                }
                bound[idx] = &a;
            }
        }
        for (int i = 0; i < (int)spec->params.size(); ++i)
            if (spec->params[i].required && !bound[i]) {
                error(s.loc, "operation '" + s.op_name + "' requires argument '" +
                      std::string(spec->params[i].name) +
                      (spec->params[i].positional ? "'" : "='"));
                ok = false;
            }
        if (!ok) return false;

        op.kind = spec->kind;
        // `int` arguments, positional or named, in written order: they evaluate
        // (and draw any `random`) in that order
        for (auto const& a : s.op_args)
            for (int i = 0; i < (int)spec->params.size(); ++i)
                if (bound[i] == &a && spec->params[i].kind == arg_kind::int_)
                    op.int_args.push_back({i, op_num(a, spec->name, spec->params[i].name, true)});
        switch (spec->kind) {
        case op_kind::pad: {   // one margin for every side, or all four
            int given = 0;
            for (auto const* b : bound) given += b != nullptr;
            if (given == 4) { op.w = 4; break; }
            if (given == 1 && s.op_args[0].name.empty()) { op.w = 1; break; }
            error(s.loc, "operation 'pad' takes one margin for every side, 'pad(n)', or "
                  "all four, 'pad(top, right, bottom, left)'");
            return false;
        }
        case op_kind::resize:
        case op_kind::upscale:
        case op_kind::trim:
            break;
        case op_kind::clear:   // a grid, or a grid parameter; a graph is check 35
            op.into_grid = op_grid(*bound[0], spec->name, "grid");
            if (op.into_grid < 0) return false;
            break;
        case op_kind::mirror: {
            auto axis = lookup(mirror_axes, arg_render(*bound[0]));   // its one parameter
            if (!axis) {
                invalid(bound[0]->loc, "mirror axis", arg_render(*bound[0]), mirror_axes);
                return false;
            }
            op.w = axis->w;
            break;
        }
        case op_kind::path: {
            auto index = [&](std::string_view n) {
                return (int)(lookup(spec->params, n) - spec->params.data());
            };
            auto arg = [&](char const* n) { return bound[(size_t)index(n)]; };
            op.into_grid = op_grid(*arg("into"), spec->name, "into");
            op.from      = op_pred(*arg("from"), spec->name, "from");
            op.to        = op_pred(*arg("to"), spec->name, "to");
            if (op.into_grid >= 0)
                op.write = op_value(*arg("write"), spec->name, "write", op.into_grid);
            if (arg("over"))     op.over_graph = op_graph(*arg("over"), spec->name, "over");
            if (arg("passable")) op.passable   = op_pred(*arg("passable"), spec->name, "passable");
            if (auto a = arg("cost")) {
                if (arg("over")) {   // graph routes count edges (check 35)
                    error(a->loc, arg_ctx(spec->name, "cost") + " is not allowed with 'over=': "
                          "a route over a graph counts edges, each costing 1");
                    return false;
                }
                op.cost = op_num(*a, spec->name, "cost", false);
            }
            assert(index("connectivity") == compiled_op::path_connectivity);
            if (!arg("connectivity"))   // the default, as an `int` argument
                op.int_args.push_back({compiled_op::path_connectivity, num_lit(4)});
            break;
        }
        case op_kind::bsp: {
            auto index = [&](std::string_view n) {
                return (int)(lookup(spec->params, n) - spec->params.data());
            };
            auto arg = [&](char const* n) { return bound[(size_t)index(n)]; };
            op.into_grid = op_number_grid(*arg("into"), spec->name, "into");
            assert(index("min") == compiled_op::bsp_min && index("max") == compiled_op::bsp_max &&
                   index("split") == compiled_op::bsp_split);
            op.has_max = arg("max") != nullptr;
            if (!arg("split"))
                op.int_args.push_back({compiled_op::bsp_split, num_lit(50)});
            break;
        }
        case op_kind::voronoi: {
            auto index = [&](std::string_view n) {
                return (int)(lookup(spec->params, n) - spec->params.data());
            };
            auto arg = [&](char const* n) { return bound[(size_t)index(n)]; };
            op.into_grid = op_number_grid(*arg("into"), spec->name, "into");
            op.sites     = op_pred(*arg("sites"), spec->name, "sites");
            if (arg("within")) op.within = op_pred(*arg("within"), spec->name, "within");
            op.w = 0;   // euclidean
            if (auto a = arg("metric")) {
                auto m = lookup(voronoi_metrics, arg_render(*a));
                if (!m) {
                    invalid(a->loc, "voronoi metric", arg_render(*a), voronoi_metrics);
                    return false;
                }
                op.w = m->w;
            }
            if (auto a = arg("cost")) {
                if (op.w == 0) {
                    error(a->loc, arg_ctx(spec->name, "cost") + " measures route length; it "
                          "takes metric=manhattan or metric=chebyshev, not euclidean");
                    return false;
                }
                op.cost = op_num(*a, spec->name, "cost", false);
            }
            break;
        }
        case op_kind::noise: {
            auto index = [&](std::string_view n) {
                return (int)(lookup(spec->params, n) - spec->params.data());
            };
            auto arg = [&](char const* n) { return bound[(size_t)index(n)]; };
            op.into_grid = op_number_grid(*arg("into"), spec->name, "into");
            assert(index("lo") == compiled_op::noise_lo && index("hi") == compiled_op::noise_hi &&
                   index("scale") == compiled_op::noise_scale &&
                   index("octaves") == compiled_op::noise_octaves &&
                   index("persistence") == compiled_op::noise_persistence);
            if (!arg("octaves"))
                op.int_args.push_back({compiled_op::noise_octaves, num_lit(1)});
            if (!arg("persistence"))
                op.int_args.push_back({compiled_op::noise_persistence, num_lit(50)});
            op.w = 1;   // rank
            if (auto a = arg("normalize")) {
                auto mode = lookup(noise_normalizations, arg_render(*a));
                if (!mode) {
                    invalid(a->loc, "noise normalize", arg_render(*a), noise_normalizations);
                    return false;
                }
                op.w = mode->w;
            }
            break;
        }
        case op_kind::distance: {   // path's field, written (section 6.14)
            auto index = [&](std::string_view n) {
                return (int)(lookup(spec->params, n) - spec->params.data());
            };
            auto arg = [&](char const* n) { return bound[(size_t)index(n)]; };
            op.into_grid = op_number_grid(*arg("into"), spec->name, "into");
            op.from      = op_pred(*arg("from"), spec->name, "from");
            if (arg("passable")) op.passable = op_pred(*arg("passable"), spec->name, "passable");
            if (arg("cost"))     op.cost     = op_num(*arg("cost"), spec->name, "cost", false);
            assert(index("connectivity") == compiled_op::distance_connectivity);
            if (!arg("connectivity"))
                op.int_args.push_back({compiled_op::distance_connectivity, num_lit(4)});
            break;
        }
        }
        return true;
    }

    // ── statements: the program body and every sequence body ─────────────────

    // A count: a statement-scope expression like a guard - params and
    // width/height, and a number. Out-of-range values are clamped, with a warning, at run time.
    void compile_count(program_stmt const& s, compiled_stmt& cs, std::string const& ctx) {
        cs.count = stmt_number(*s.count, "a count must be a number" + ctx);
    }

    // A statement-scope number: a count, or a coordinate of `place`. An
    // operand already in error (a grid read here, say) is not reported twice.
    int stmt_number(expr const& e, std::string const& msg) {
        scope saved = scope_;
        scope_ = stmt_scope;
        val_type t;
        int before = error_count();
        int c = compile_expr(e, -1, t);
        scope_ = saved;
        if (t != val_type::num && error_count() == before) error(e.loc, msg);
        return c;
    }

    // The anchor of `place(x, y)`: two statement-scope numbers, like a count
    // (check 21), evaluated where a count is, x first.
    void compile_place(program_stmt const& s, compiled_stmt& cs, std::string const& ctx) {
        if (!s.place_x || !s.place_y) return;   // a parse error, already reported
        cs.place_x = stmt_number(*s.place_x, "the x of 'place' must be a number" + ctx);
        cs.place_y = stmt_number(*s.place_y, "the y of 'place' must be a number" + ctx);
    }

    // Levenshtein distance - did-you-mean for unknown rule/sequence names.
    static int edit_distance(std::string const& a, std::string const& b) {
        std::vector<int> row(b.size() + 1);
        for (size_t j = 0; j <= b.size(); ++j) row[j] = (int)j;
        for (size_t i = 1; i <= a.size(); ++i) {
            int diag = row[0];
            row[0] = (int)i;
            for (size_t j = 1; j <= b.size(); ++j) {
                int up = row[j];
                row[j] = std::min({row[j] + 1, row[j - 1] + 1,
                                   diag + (a[i - 1] == b[j - 1] ? 0 : 1)});
                diag = up;
            }
        }
        return row[b.size()];
    }

    std::string did_you_mean(std::string const& name) const {
        std::string best, kind;
        int best_d = 3;   // suggest within 2 edits only
        for (auto const& r : out.rules) {
            if (r.is_inline) continue;
            int d = edit_distance(name, r.name);
            if (d < best_d) { best_d = d; best = r.name; kind = "rule"; }
        }
        for (auto const& sq : out.sequences) {
            int d = edit_distance(name, sq.name);
            if (d < best_d) { best_d = d; best = sq.name; kind = "sequence"; }
        }
        return best.empty() ? "" : "; did you mean " + kind + " '" + best + "'?";
    }

    // Rules and sequences share one namespace. Every sequence gets
    // a slot, duplicates included, so out.sequences[i] is ast.sequences[i];
    // name lookups find the first declaration.
    void register_sequences() {
        for (auto const& sq : ast.sequences) {
            int r = index_of(ast.rules, sq.name.text, &rule_decl::name);
            int k = index_of(out.sequences, sq.name.text, &compiled_sequence::name);
            if (r >= 0)
                error(sq.name.loc, "duplicate name '" + sq.name.text + "': already declared as a "
                      "rule on line " + std::to_string(ast.rules[(size_t)r].loc.line) +
                      " - rules and sequences share one namespace");
            else if (k >= 0)
                error(sq.name.loc, "duplicate sequence '" + sq.name.text + "' (first declared on line " +
                      std::to_string(ast.sequences[(size_t)k].loc.line) + ")");
            compiled_sequence cs;
            cs.name = sq.name.text;
            cs.loc  = sq.name.loc;
            out.sequences.push_back(std::move(cs));
        }
    }

    static bool holds_reset(std::vector<compiled_stmt> const& stmts) {
        for (auto const& st : stmts)
            if (st.what == compiled_stmt::kind::reset) return true;
        return false;
    }

    // Compile one statement list. `where` names the enclosing sequence for
    // diagnostics ("" = the program).
    void compile_stmts(std::vector<program_stmt> const& in,
                       std::vector<compiled_stmt>& outv, std::string const& where) {
        std::string ctx = where.empty() ? "" : " (sequence '" + where + "')";
        for (auto const& s : in) {
            compiled_stmt cs;
            cs.loc = s.loc;
            if (s.what == program_stmt::kind::op_call) {
                cs.what = compiled_stmt::kind::op_call;
                if (!compile_op_call(s, cs.op)) continue;
            } else if (s.what == program_stmt::kind::reset) {
                // Check 69: an unguarded reset only exhausts its bound.
                cs.what = compiled_stmt::kind::reset;
                if (!s.guard)
                    error(s.loc, "'reset' needs a 'when' guard, e.g. 'reset(20) when (count(g[a]) < 5)'; "
                          "without one it restarts every attempt until its retries run out" + ctx);
                // Check 21: its count of retries is a statement-scope number.
                if (s.count) cs.count = stmt_number(*s.count, "the count of 'reset' must be a number" + ctx);
            } else {
                cs.what = compiled_stmt::kind::apply;
                cs.mode = s.mode;
                cs.percent = s.count_percent;
                if (s.inline_rule) {
                    // an anonymous rule declared in the sequence's module
                    auto const& r = *s.inline_rule;
                    compiled_rule cr = compile_rule(r);
                    cr.name = "inline@" + std::to_string(r.loc.line) + ":" +
                              std::to_string(r.loc.col);
                    cr.is_inline = true;
                    out.rules.push_back(std::move(cr));
                    cs.rule_id = (int)out.rules.size() - 1;
                }
                else if (!compile_call(s, cs))
                    continue;
                if (s.count) compile_count(s, cs, ctx);
                if (s.mode == apply_mode::place) compile_place(s, cs, ctx);
                if (cs.seq_id >= 0) {
                    // Rule-only modes on a sequence.
                    if (s.mode != apply_mode::once && s.mode != apply_mode::settle)
                        error(s.loc, std::string("'") + mode_name(s.mode) + "' is not valid on sequence '" +
                              s.rule_name.text + "'; a sequence takes 'once' or 'settle'" +
                              (s.mode == apply_mode::scatter
                                   ? ", and 'scatter' belongs on the statements inside it"
                               : s.mode == apply_mode::place
                                   ? ", and has no anchor; 'place' the rules inside it" : ""));
                } else if (s.mode == apply_mode::place && cs.rule_id >= 0 &&
                           !out.rules[(size_t)cs.rule_id].pairs.empty() &&
                           out.rules[(size_t)cs.rule_id].pairs[0].graph >= 0) {
                    error(s.loc, "'place' anchors a rule at a cell, and a graph rule has no "
                          "anchor; apply it with 'once'");
                } else if (s.mode == apply_mode::grow && !s.count) {
                    // Reductivity warning: a `grow` fixpoint over a rule whose
                    // write never invalidates its own match cannot terminate.
                    check_reductive(out.rules[cs.rule_id], s.loc);
                }
            }
            // `when (expr)` guard: boolean, params and width/height — no grids,
            // no x/y (there is no candidate position at statement scope).
            if (s.guard)
                cs.guard = compile_as(*s.guard, val_type::boolean, s.loc,
                                      "'when' guard must be a boolean expression" + ctx,
                                      stmt_scope);
            outv.push_back(cs);
        }
    }


    // ── signatures and calls (section 5.14) ──────────────────────────────────

    // Check 63: a parameter is read by its bare name, so it needs one of its own.
    void check_param_name(std::string const& n, source_loc loc, bool grid) {
        std::string what = is_keyword_text(n)                ? "the reserved keyword"
                         : is_reserved_ident(n)              ? "the reserved identifier"
                         : out.param_id(n) >= 0              ? "a param"
                         : out.layer_id(n) >= 0              ? "a grid"
                         : out.graph_id(n) >= 0              ? "a graph"
                         : !tagsets_declaring(n, loc.mod).empty() ? "a tag value"
                         : grid && attribute_id(n) >= 0      ? "the node attribute"
                                                             : "";
        if (!what.empty())
            error(loc, "parameter '" + n + "' is named like " + what + " '" + n + "'; a "
                  "parameter is read by its bare name, so it needs a name of its own");
    }

    // A signature's parameters, resolved and checked (checks 62 and 63).
    signature make_signature(bool present, source_loc at, std::vector<ls::sig_param> const& ps,
                             std::string const& owner, char const* kind) {
        signature sig;
        sig.present = present;
        if (present && ps.empty())   // check 62
            error(at, std::string("a ") + kind + " without parameters is written without "
                  "parentheses: " + kind + " " + owner + " { ... }");
        for (auto const& d : ps) {
            sig_param p;
            p.name = d.name.text;
            p.loc = d.name.loc;
            p.def = d.def.get();
            p.has_def = d.def != nullptr;
            if (sig.index(p.name) >= 0)
                error(d.name.loc, "parameter '" + p.name + "' is declared twice");
            auto const& t = d.type;
            check_param_name(p.name, d.name.loc, t.is_grid);
            // a tagset or a type variable declared earlier, by name
            auto tagset = [&](std::string const& n) {
                if (int tv = index_of(sig.tvars, n); tv >= 0) { p.tvar = tv; return; }
                int id = out.tag_id(n);
                if (id < 0) {
                    error(t.loc, "unknown type '" + n + "': a parameter's type is 'number', a "
                          "tagset, a type variable declared earlier with 'grid of ?" + n +
                          "', or 'grid of ...'");
                    return;
                }
                require_visible(t.loc, "tagset", n, tag_mod[(size_t)id]);
                p.tag = id;
            };
            if (t.is_grid) {
                p.k = sig_param::kind::grid;
                sig.has_grids = true;
                if (t.is_number) {
                    p.grid_number = true;
                } else if (t.declares) {
                    if (index_of(sig.tvars, t.tag) >= 0)
                        error(t.loc, "type variable '" + t.tag + "' is declared twice; after "
                              "its declaration, write 'grid of " + t.tag + "'");
                    else if (int id = out.tag_id(t.tag); id >= 0 && sees(t.loc.mod, tag_mod[(size_t)id]))
                        error(t.loc, "type variable '" + t.tag + "' is named like tagset '" +
                              t.tag + "'; give it a name of its own");
                    sig.tvars.push_back(t.tag);
                    p.tvar = (int)sig.tvars.size() - 1;
                } else {
                    tagset(t.tag);
                }
                if (d.def) grid_default(p, *d.def, t.declares, sig);
            } else if (t.is_number) {
                p.k = sig_param::kind::num;
            } else {
                p.k = sig_param::kind::tag;
                tagset(t.tag);
            }
            if (p.k != sig_param::kind::grid) p.slot = sig.nslots++;
            sig.params.push_back(std::move(p));
        }
        return sig;
    }

    // A grid parameter's default: a grid the declaring module sees, of the
    // parameter's type; `grid of T` takes none (check 62).
    void grid_default(sig_param& p, expr const& d, bool declares, signature const& sig) {
        if (d.kind != expr_kind::ident) {
            error(d.loc, "the default of grid parameter '" + p.name + "' is a grid name");
            return;
        }
        if (p.tvar >= 0 && !declares) {
            error(d.loc, "grid parameter '" + p.name + "' has type variable '" +
                  sig.tvars[(size_t)p.tvar] + "' for its tagset, which its call binds; it takes "
                  "no default");
            return;
        }
        int g = out.layer_id(d.ident);
        if (g < 0) {
            error(d.loc, "'" + d.ident + "' is not a declared grid");
            return;
        }
        require_visible(d.loc, "grid", d.ident, layer_mod[(size_t)g]);
        int gtag = out.layers[(size_t)g].tag_id;
        if (p.grid_number != (gtag < 0) || (!p.grid_number && p.tvar < 0 && gtag != p.tag)) {
            error(d.loc, "the default of grid parameter '" + p.name + "' is not a grid of its "
                  "type: '" + d.ident + "' holds " + type_name(gtag));
            return;
        }
        p.def_grid = g;
    }

    void collect_signatures() {
        for (auto const& r : ast.rules)
            rule_sigs_.push_back(make_signature(r.has_signature, r.signature_loc, r.params,
                                                r.name.text, "rule"));
        for (auto const& sq : ast.sequences)
            seq_sigs_.push_back(make_signature(sq.has_signature, sq.signature_loc, sq.params,
                                               sq.name.text, "sequence"));
    }

    // The binding a signature's defaults make: every grid default, and the
    // type variables they bind. A grid parameter without one stays -1.
    binding default_binding(signature& sig) const {
        binding b;
        b.sig = &sig;
        b.grids.assign(sig.params.size(), -1);
        b.tags.assign(sig.tvars.size(), -1);
        for (size_t i = 0; i < sig.params.size(); ++i) {
            auto const& p = sig.params[i];
            if (p.k != sig_param::kind::grid || p.def_grid < 0) continue;
            b.grids[i] = p.def_grid;
            if (p.tvar >= 0 && b.tags[(size_t)p.tvar] < 0)
                b.tags[(size_t)p.tvar] = out.layers[(size_t)p.def_grid].tag_id;
        }
        return b;
    }

    // A value argument or default for parameter `p` of a callee bound by
    // `callee`, read in the current scope: statement scope, a name of the
    // parameter's tagset first, held to what a write may hold if `p` is
    // written (check 66).
    int compile_value(expr const& e, sig_param const& p, binding const& callee, source_loc at) {
        bool num = p.k == sig_param::kind::num;
        int tag = num ? -1 : value_tag(p, callee);
        bool sw = write_side_, st = tag_first_;
        write_side_ = p.written;
        tag_first_ = true;
        if (p.in_union && e.kind == expr_kind::empty_lit)
            error(e.loc, "'.' cannot be passed to parameter '" + p.name + "': it is written in "
                  "a union, and a cell holds empty or values, never both");
        if (p.in_union && e.kind == expr_kind::ident)   // forwarded into a union
            if (sig_param* q = env_value(e.ident)) q->in_union = true;
        int c = compile_as(e, num ? val_type::num : val_type::mask, at,
                           "parameter '" + p.name + "' takes " +
                           (num ? std::string("a number") : "a value of " + type_name(tag)),
                           stmt_scope, tag);
        if (!num && !same_tagset(c, tag))
            error(at, "parameter '" + p.name + "' takes a value of " + type_name(tag) +
                  "; this is a value of " + type_name(tagset_of(c)));
        write_side_ = sw;
        tag_first_ = st;
        return c;
    }

    // Type-check a signature's value defaults once, at the declaration.
    void check_defaults(signature& sig, binding& b) {
        binding* saved = env_;
        env_ = &b;
        for (size_t i = 0; i < sig.params.size(); ++i) {
            auto const& p = sig.params[i];
            if (p.k == sig_param::kind::grid || !p.def) continue;
            b.limit = (int)i;
            compile_value(*p.def, p, b, p.def->loc);
        }
        b.limit = -1;
        env_ = saved;
    }

    // Check a body once against placeholder grids and tagsets for its grid
    // parameters and type variables, then roll back what it compiled: its
    // instances compile for the grids their calls pass (section 5.14).
    template <class F>
    void generic_pass(signature& sig, int mod, F&& body) {
        size_t n_tags = out.tag_names.size(), n_layers = out.layers.size();
        size_t n_exprs = out.exprs.size(), n_sel = out.selectors.size();
        size_t n_rules = out.rules.size(), n_inst = out.seq_instances.size();
        binding b;
        b.sig = &sig;
        b.grids.assign(sig.params.size(), -1);
        b.tags.assign(sig.tvars.size(), -1);
        for (size_t t = 0; t < sig.tvars.size(); ++t) {
            out.tag_names.push_back(sig.tvars[t]);
            out.tag_values.push_back({});
            out.named_masks.push_back({});
            tag_mod.push_back(mod);
            b.tags[t] = (int)out.tag_names.size() - 1;
        }
        for (size_t i = 0; i < sig.params.size(); ++i) {
            auto const& p = sig.params[i];
            if (p.k != sig_param::kind::grid) continue;
            int tag = p.grid_number ? -1 : p.tvar >= 0 ? b.tags[(size_t)p.tvar] : p.tag;
            out.layers.push_back({p.name, tag});
            layer_mod.push_back(mod);
            b.grids[i] = (int)out.layers.size() - 1;
        }
        binding* saved_env = env_;
        bool saved_generic = generic_;
        env_ = &b;
        generic_ = true;
        check_defaults(sig, b);
        body();
        env_ = saved_env;
        generic_ = saved_generic;
        out.tag_names.resize(n_tags);
        out.tag_values.resize(n_tags);
        out.named_masks.resize(n_tags);
        tag_mod.resize(n_tags);
        out.layers.resize(n_layers);
        layer_mod.resize(n_layers);
        out.exprs.resize(n_exprs);
        out.selectors.resize(n_sel);
        out.rules.resize(n_rules);
        out.seq_instances.resize(n_inst);
        for (auto it = lit_tag_.begin(); it != lit_tag_.end();)
            it = it->first >= (int)n_exprs ? lit_tag_.erase(it) : std::next(it);
    }

    // A rule's instance for a binding of its grid parameters: compiled once
    // per binding, its errors reported at the call that first needs it.
    int rule_instance(int ri, binding const& b, source_loc call) {
        signature& sig = rule_sigs_[(size_t)ri];
        if (sig.failed) return -1;
        auto key = b.key(ri);
        if (auto it = rule_instances_.find(key); it != rule_instances_.end()) return it->second;
        binding bb = b;
        bb.limit = -1;
        instance_ctx ctx{call, "rule '" + ast.rules[(size_t)ri].name.text + "'"};
        binding* saved_env = env_;
        instance_ctx const* saved_inst = inst_;
        env_ = &bb;
        if (!inst_) inst_ = &ctx;
        compiled_rule cr = compile_rule(ast.rules[(size_t)ri]);
        env_ = saved_env;
        inst_ = saved_inst;
        cr.name = ast.rules[(size_t)ri].name.text;
        out.rules.push_back(std::move(cr));
        return rule_instances_[key] = (int)out.rules.size() - 1;
    }

    int seq_instance(int si, binding const& b, source_loc call) {
        signature& sig = seq_sigs_[(size_t)si];
        if (sig.failed) return -1;
        auto key = b.key(si);
        if (auto it = seq_instances_.find(key); it != seq_instances_.end()) return it->second;
        if (!seq_in_progress_.insert(key).second) return -1;   // a cycle, reported by its order
        auto const& sq = ast.sequences[(size_t)si];
        binding bb = b;
        bb.limit = -1;
        instance_ctx ctx{call, "sequence '" + sq.name.text + "'"};
        binding* saved_env = env_;
        instance_ctx const* saved_inst = inst_;
        env_ = &bb;
        if (!inst_) inst_ = &ctx;
        compiled_sequence cs;
        cs.name = sq.name.text;
        cs.nslots = sig.nslots;
        compile_stmts(sq.stmts, cs.stmts, sq.name.text);
        cs.has_reset = holds_reset(cs.stmts);
        env_ = saved_env;
        inst_ = saved_inst;
        seq_in_progress_.erase(key);
        out.seq_instances.push_back(std::move(cs));
        return seq_instances_[key] = (int)out.seq_instances.size() - 1;
    }

    // A named target and its arguments (section 5.14): resolved, bound to
    // the callee's parameters (check 64), grids bound and typed (check 65),
    // and the value arguments and defaults compiled into the frame.
    bool compile_call(program_stmt const& s, compiled_stmt& cs) {
        std::string const& name = s.rule_name.text;
        int ri = index_of(ast.rules, name, &rule_decl::name);
        int si = ri < 0 ? index_of(ast.sequences, name, &sequence_decl::name) : -1;
        if (ri < 0 && si < 0) {
            error(s.rule_name.loc, "undeclared rule or sequence '" + name + "'" + did_you_mean(name));
            return false;
        }
        if (ri >= 0) require_visible(s.rule_name.loc, "rule", name, ast.rules[(size_t)ri].loc.mod);
        else         require_visible(s.rule_name.loc, "sequence", name, ast.sequences[(size_t)si].loc.mod);
        signature& sig = ri >= 0 ? rule_sigs_[(size_t)ri] : seq_sigs_[(size_t)si];
        std::string what = std::string(ri >= 0 ? "rule '" : "sequence '") + name + "'";
        size_t n = sig.params.size();

        // positional first, then named, each parameter once (check 64)
        std::vector<op_arg const*> given(n, nullptr);
        bool ok = true, named = false;
        size_t next = 0;
        for (auto const& a : s.args) {
            if (a.name.empty()) {
                if (named) {
                    error(a.loc, "positional argument after a named argument in the call to " + what);
                    ok = false;
                } else if (next >= n) {
                    error(a.loc, n == 0 ? what + " takes no arguments: it has no parameters"
                                        : "too many arguments for " + what + ", which takes " +
                                          std::to_string(n));
                    ok = false;
                } else {
                    given[next++] = &a;
                }
                continue;
            }
            named = true;
            int i = sig.index(a.name);
            if (i < 0) {
                error(a.loc, what + " has no parameter '" + a.name + "'");
                ok = false;
            } else if (given[(size_t)i]) {
                error(a.loc, "parameter '" + a.name + "' of " + what + " is given twice");
                ok = false;
            } else {
                given[(size_t)i] = &a;
            }
        }
        for (size_t i = 0; i < n; ++i)
            if (!given[i] && !sig.params[i].has_def) {
                error(s.rule_name.loc, what + " requires argument '" + sig.params[i].name + "'");
                ok = false;
            }
        if (!ok) return false;

        // grids and type variables, at compile time (check 65)
        binding callee;
        callee.sig = &sig;
        callee.grids.assign(n, -1);
        callee.tags.assign(sig.tvars.size(), -1);
        for (size_t i = 0; i < n; ++i) {
            auto const& p = sig.params[i];
            if (p.k != sig_param::kind::grid) continue;
            int g = p.def_grid;
            source_loc at = s.rule_name.loc;
            std::string gname;
            if (given[i]) {
                at = given[i]->loc;
                auto gn = bare_name(*given[i]);
                if (!gn) {
                    error(at, "grid parameter '" + p.name + "' of " + what + " takes a grid name");
                    ok = false;
                    continue;
                }
                g = grid_named(*gn);
                if (g < 0) {
                    error(at, out.graph_id(*gn) >= 0
                              ? "'" + *gn + "' is a graph; grid parameter '" + p.name + "' takes a grid"
                          : env_value(*gn) || out.param_id(*gn) >= 0
                              ? "'" + *gn + "' is a value; grid parameter '" + p.name + "' takes a grid"
                              : "'" + *gn + "' is not a declared grid");
                    ok = false;
                    continue;
                }
                require_visible_grid(at, *gn, g);
                gname = *gn;
            } else if (g >= 0) {
                gname = out.layers[(size_t)g].name;
            }
            if (g < 0) { ok = false; continue; }
            int gtag = out.layers[(size_t)g].tag_id;
            if (p.grid_number != (gtag < 0)) {
                error(at, "grid parameter '" + p.name + "' of " + what + " takes a " +
                      (p.grid_number ? "number grid" : "tag grid") + "; '" + gname + "' is a " +
                      (gtag < 0 ? "number grid" : "tag grid"));
                ok = false;
                continue;
            }
            if (!p.grid_number && p.tvar >= 0) {
                int& t = callee.tags[(size_t)p.tvar];
                if (t < 0) {
                    t = gtag;
                } else if (t != gtag) {
                    error(at, "type variable '" + sig.tvars[(size_t)p.tvar] + "' of " + what +
                          " is bound to " + type_name(t) + " already; '" + gname + "' holds " +
                          type_name(gtag));
                    ok = false;
                    continue;
                }
            } else if (!p.grid_number && gtag != p.tag) {
                error(at, "grid parameter '" + p.name + "' of " + what + " takes a grid of " +
                      type_name(p.tag) + "; '" + gname + "' holds " + type_name(gtag));
                ok = false;
                continue;
            }
            callee.grids[i] = g;
        }
        if (!ok) return false;

        // the value arguments in written order, then the omitted defaults
        // in signature order, each reading the slots before it
        for (auto const& a : s.args)
            for (size_t i = 0; i < n; ++i)
                if (given[i] == &a && sig.params[i].k != sig_param::kind::grid)
                    cs.args.push_back({sig.params[i].slot,
                                       compile_value(*a.value, sig.params[i], callee, a.loc), false});
        binding* caller = env_;
        for (size_t i = 0; i < n; ++i) {
            auto const& p = sig.params[i];
            if (p.k == sig_param::kind::grid || given[i]) continue;
            callee.limit = (int)i;
            env_ = &callee;
            cs.args.push_back({p.slot, compile_value(*p.def, p, callee, p.def->loc), true});
            env_ = caller;
        }
        callee.limit = -1;
        cs.new_frame = true;
        cs.nslots = sig.nslots;

        if (ri >= 0) {
            cs.rule_id = ri;   // a generic pass only checks its calls
            if (sig.has_grids && !generic_ && (cs.rule_id = rule_instance(ri, callee, s.loc)) < 0)
                return false;
        } else {
            cs.seq_id = si;
            if (sig.has_grids && !generic_ && (cs.seq_inst = seq_instance(si, callee, s.loc)) < 0)
                return false;
        }
        return true;
    }

    // The sequences a sequence applies by name, as compile_call resolves them.
    std::vector<int> applied_sequences(sequence_decl const& sq) const {
        std::vector<int> out_ids;
        for (auto const& st : sq.stmts) {
            if (st.what != program_stmt::kind::apply || st.inline_rule) continue;
            if (index_of(ast.rules, st.rule_name.text, &rule_decl::name) >= 0) continue;
            int j = index_of(ast.sequences, st.rule_name.text, &sequence_decl::name);
            if (j >= 0) out_ids.push_back(j);
        }
        return out_ids;
    }

    // Sequences in the order they compile, every one after those it applies,
    // so a call knows which of its callee's parameters are written. A
    // sequence may not apply itself, directly or through others (check 38).
    std::vector<int> sequence_order() {
        int n = (int)ast.sequences.size();
        std::vector<int> state((size_t)n, 0), path, order;   // 0 new, 1 on the path, 2 done
        auto dfs = [&](auto&& self, int i) -> void {
            state[(size_t)i] = 1;
            path.push_back(i);
            for (int j : applied_sequences(ast.sequences[(size_t)i])) {
                if (state[(size_t)j] == 1) {
                    if (j == i) {
                        error(ast.sequences[(size_t)i].loc, "sequence '" +
                              ast.sequences[(size_t)i].name.text + "' applies itself");
                    } else {
                        std::string chain;
                        auto from = std::find(path.begin(), path.end(), j);
                        for (auto it = from; it != path.end(); ++it)
                            chain += "'" + ast.sequences[(size_t)*it].name.text + "' -> ";
                        error(ast.sequences[(size_t)j].loc, "sequence cycle: " + chain + "'" +
                              ast.sequences[(size_t)j].name.text + "'");
                    }
                } else if (state[(size_t)j] == 0) {
                    self(self, j);
                }
            }
            path.pop_back();
            state[(size_t)i] = 2;
            order.push_back(i);
        };
        for (int i = 0; i < n; ++i)
            if (state[(size_t)i] == 0) dfs(dfs, i);
        return order;
    }

    // Each sequence's own statements, with every grid parameter bound to its
    // default - what it runs as an entry - and its entry defaults.
    void compile_sequences() {
        for (int i : sequence_order()) {
            auto const& sq = ast.sequences[(size_t)i];
            signature& sig = seq_sigs_[(size_t)i];
            auto& cs = out.sequences[(size_t)i];
            if (sig.has_grids) {
                int before = error_count();
                generic_pass(sig, sq.loc.mod, [&] {
                    std::vector<compiled_stmt> scratch;
                    compile_stmts(sq.stmts, scratch, sq.name.text);
                });
                sig.failed = error_count() > before;
            }
            std::string missing;
            for (auto const& p : sig.params)
                if (!p.has_def) { missing = p.name; break; }
            if (!missing.empty())
                cs.entry_error = "sequence '" + sq.name.text + "' cannot be an entry: its "
                                 "parameter '" + missing + "' has no default";
            // A generic sequence runs through its instances; it has its own
            // statements only when every grid parameter has a default.
            if (sig.has_grids && (sig.failed || !missing.empty())) continue;
            binding b = default_binding(sig);
            binding* saved = env_;
            env_ = sig.present ? &b : nullptr;
            if (!sig.has_grids) check_defaults(sig, b);
            compile_stmts(sq.stmts, cs.stmts, sq.name.text);
            cs.has_reset = holds_reset(cs.stmts);
            cs.nslots = sig.nslots;
            if (missing.empty())
                for (size_t k = 0; k < sig.params.size(); ++k) {
                    auto const& p = sig.params[k];
                    if (p.k == sig_param::kind::grid) continue;
                    b.limit = (int)k;
                    cs.entry_args.push_back({p.slot, compile_value(*p.def, p, b, p.def->loc), true});
                }
            b.limit = -1;
            env_ = saved;
        }
    }

    void run(bool best_effort) {
        for (int id : mods.order) out.modules.push_back(mods.names[(size_t)id]);
        out.module_labels = mods.names;
        build_tables();
        real_tags_   = (int)out.tag_names.size();
        real_layers_ = (int)out.layers.size();
        if (!best_effort && diags.has_errors()) return;
        compile_params();
        if (!best_effort && diags.has_errors()) return;
        collect_signatures();
        compile_rules();
        if (!best_effort && diags.has_errors()) return;
        register_sequences();
        compile_sequences();
    }
};

}  // namespace

bool analyze(module_closure const& mods, compiled& out, diagnostics& diags,
             bool best_effort) {
    analyzer a{mods.merged, out, diags, mods, {}, {}, {}, {}};
    a.run(best_effort);
    return !diags.has_errors();
}

}  // namespace ls
