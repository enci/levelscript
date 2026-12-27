#include "inspect.hpp"
#include "directives.hpp"
#include "modules.hpp"
#include "parser.hpp"
#include "sema.hpp"
#include <cstdio>

namespace ls {

namespace {

// Hand-rolled JSON emission — ls_lib stays dependency-free.
void js(std::string& o, std::string_view s) {
    o += '"';
    for (char c : s) {
        switch (c) {
        case '"':  o += "\\\""; break;
        case '\\': o += "\\\\"; break;
        case '\n': o += "\\n";  break;
        case '\r': o += "\\r";  break;
        case '\t': o += "\\t";  break;
        default:
            if ((unsigned char)c < 0x20) {
                char buf[8];
                std::snprintf(buf, sizeof buf, "\\u%04x", c);
                o += buf;
            } else {
                o += c;
            }
        }
    }
    o += '"';
}

// `"line":L,"col":C,"len":N` for a span on one line (len 0 otherwise).
std::string span_json(source_loc const& l) {
    int len = l.end_line == l.line ? l.end_col - l.col : 0;
    return "\"line\":" + std::to_string(l.line) + ",\"col\":" + std::to_string(l.col) +
           ",\"len\":" + std::to_string(len);
}

struct comma_list {
    std::string& o;
    bool first{true};
    void next() {
        if (!first) o += ',';
        first = false;
    }
};

// Palette slot of a named mask: the "next colors" after its tag's values,
// so a named mask reads as its own swatch rather than a blend of its members.
int mask_slot(compiled const& prog, int tid, std::string const& name) {
    int u = prog.named_mask_id(tid, name);
    return u < 0 ? -1 : (int)prog.tag_values[(size_t)tid].size() + u;
}

// A stable palette slot (0..11) for a name: FNV-1a, so a variable keeps its
// color from run to run and in every editor.
int hash_slot(std::string_view name) {
    unsigned h = 2166136261u;
    for (char c : name) h = (h ^ (unsigned char)c) * 16777619u;
    return (int)(h % 12u);
}

// A variable's name without its '?'.
std::string_view var_name(std::string_view s) {
    return !s.empty() && s[0] == '?' ? s.substr(1) : s;
}

// The pattern variables a sub-rule binds: `?v` cells (bare or inside a
// computed cell) and graph-block nodes, without the '?'.
std::vector<std::string> pair_variables(rule_pair const& pr) {
    std::vector<std::string> vars;
    auto add = [&](std::string_view n) {
        for (auto const& v : vars) if (v == n) return;
        vars.emplace_back(n);
    };
    auto walk = [&](auto& self, expr const& e) -> void {
        if (e.kind == expr_kind::variable) add(var_name(e.ident));
        for (auto const& a : e.args) self(self, *a);
    };
    for (auto const& p : pr.lhs)
        for (auto const& row : p.cells)
            for (auto const& c : row) walk(walk, *c);
    if (pr.is_graph)
        for (auto const& it : pr.block.items) {
            add(var_name(it.a.text));
            if (it.what == graph_item::kind::edge) add(var_name(it.b.text));
        }
    return vars;
}

// The hash key of a computed cell: the first variable it reads or binds, so
// `?c` and `(c + 20)` share a color; failing that, the names and numbers it
// is made of, so the same computation reads the same everywhere.
std::string computed_key(expr const& e, std::vector<std::string> const& vars) {
    std::string first, all;
    auto walk = [&](auto& self, expr const& x) -> void {
        if (x.kind == expr_kind::variable || x.kind == expr_kind::ident) {
            std::string_view n = var_name(x.ident);
            if (first.empty())
                for (auto const& v : vars) if (v == n) { first = v; break; }
            all += n;
            all += ' ';
        } else if (x.kind == expr_kind::int_lit) {
            all += std::to_string(x.int_val) + ' ';
        } else if (x.kind == expr_kind::call) {
            all += x.ident + "( ";
        }
        for (auto const& a : x.args) self(self, *a);
    };
    walk(walk, e);
    return first.empty() ? "()" + all : first;
}

// One colorable occurrence in a pattern cell — what the colored-pattern
// decorations paint. tag >= 0: a tag value or named mask (value = palette slot);
// -1: '*'; -2: '.'; -3: a number-grid literal (value = the number);
// -4: a hashed cell (value = a palette slot from a name): a `?v` binding, a
// computed `( ... )` cell, a name the grid's tagset does not know, or any
// name in a grid that does not resolve. Every cell paints: '!' and '|' are
// painted through to their atoms.
// `tid` is the cell's tagset (-1: a number grid or none).
void emit_cell_tokens(std::string& o, comma_list& cl, compiled const& prog, int tid,
                      std::vector<std::string> const& vars, expr const& cell) {
    auto paint = [&](auto& self, expr const& e) -> void {
        auto token = [&](int tag, long long value) {
            cl.next();
            o += "{" + span_json(e.loc) + ",\"tag\":" + std::to_string(tag) +
                 ",\"value\":" + std::to_string(value) + "}";
        };
        switch (e.kind) {
        case expr_kind::wildcard:  token(-1, -1); return;
        case expr_kind::empty_lit: token(-2, -2); return;
        case expr_kind::int_lit:   token(-3, e.int_val); return;
        case expr_kind::not_:
        case expr_kind::bit_or:
            for (auto const& a : e.args) self(self, *a);
            return;
        case expr_kind::variable:  token(-4, hash_slot(var_name(e.ident))); return;
        case expr_kind::ident: {
            int vid = tid < 0 ? -1 : prog.value_id(tid, e.ident);
            if (tid >= 0 && vid < 0) vid = mask_slot(prog, tid, e.ident);
            if (vid >= 0) token(tid, vid);
            else token(-4, hash_slot(e.ident));
            return;
        }
        default:   // a computed cell
            token(-4, hash_slot(computed_key(e, vars)));
            return;
        }
    };
    paint(paint, cell);
}

void emit_pattern_tokens(std::string& o, comma_list& cl, compiled const& prog,
                         std::vector<std::string> const& vars, pattern const& p) {
    int gid = p.is_where ? -1 : prog.layer_id(p.grid.text);
    int tid = gid < 0 ? -1 : prog.layers[gid].tag_id;   // -1: number grid, `where`, unresolved
    for (auto const& row : p.cells)
        for (auto const& c : row)
            if (c) emit_cell_tokens(o, cl, prog, tid, vars, *c);
}

// A pattern head as a hover/definition reference: a grid ("layer") or a graph.
void emit_pattern_refs(std::string& o, comma_list& cl, compiled const& prog, pattern const& p) {
    if (p.is_where) return;
    if (p.grid.text.empty()) return;
    bool graph = prog.layer_id(p.grid.text) < 0 && prog.graph_id(p.grid.text) >= 0;
    cl.next();
    o += "{" + span_json(p.grid.loc) + ",\"kind\":\"" + (graph ? "graph" : "layer") +
         "\",\"target\":";
    js(o, p.grid.text);
    o += "}";
}

// `,"loc":{...}` of a declared name, with its module's canonical name, so an
// editor can jump into the file that declares it.
void emit_loc(std::string& o, module_closure const& mods, ident const& name) {
    o += ",\"loc\":{" + span_json(name.loc) + ",\"module\":";
    js(o, mods.names[(size_t)name.loc.mod]);
    o += "}";
}

// Every sub-rule of the root module's rules: declared rules, then those
// written inline in its sequences' statements.
// References inside an expression: a grid read by name, a selector's grid, an
// attribute read's graph head (`map.size`), and a region read's grid
// (`n.rooms`). A node variable before '.' is no reference.
void emit_expr_refs(std::string& o, comma_list& cl, compiled const& prog, expr const& e) {
    auto ref = [&](source_loc at, std::string const& name, char const* kind) {
        cl.next();
        o += "{" + span_json(at) + ",\"kind\":\"" + kind + "\",\"target\":";
        js(o, name);
        o += "}";
    };
    auto head = [&](std::string const& name) {   // the name at the start of e.loc
        source_loc at = e.loc;
        at.end_line = at.line;
        at.end_col = at.col + (int)name.size();
        return at;
    };
    switch (e.kind) {
    case expr_kind::ident:
        if (prog.layer_id(e.ident) >= 0) ref(e.loc, e.ident, "layer");
        else if (prog.graph_id(e.ident) >= 0) ref(e.loc, e.ident, "graph");
        break;
    case expr_kind::selector:
        if (prog.layer_id(e.ident) >= 0) ref(head(e.ident), e.ident, "layer");
        break;
    case expr_kind::attr:
        if (prog.graph_id(e.ident) >= 0) ref(head(e.ident), e.ident, "graph");
        if (prog.layer_id(e.member) >= 0) ref(e.member_loc, e.member, "layer");
        break;
    default:
        break;
    }
    for (auto const& a : e.args) emit_expr_refs(o, cl, prog, *a);
}

template <class F>
void for_each_root_pair(ast_file const& ast, int root, F&& f) {
    auto rule = [&](rule_decl const& r) {
        for (auto const& pr : r.pairs) f(pr);
    };
    for (auto const& r : ast.rules)
        if (r.loc.mod == root) rule(r);
    for (auto const& sq : ast.sequences)
        if (sq.loc.mod == root)
            for (auto const& s : sq.stmts)
                if (s.inline_rule) rule(*s.inline_rule);
}


// `{"line":L,"col":C,"end_line":EL,"end_col":EC}`
std::string range_json(source_loc const& l) {
    return "{\"line\":" + std::to_string(l.line) + ",\"col\":" + std::to_string(l.col) +
           ",\"end_line\":" + std::to_string(l.end_line) +
           ",\"end_col\":" + std::to_string(l.end_col) + "}";
}

// The range of every node of the root module's rules and sequences but a lone
// token (an editor selects words itself) - what folding and expand-selection
// work from.
struct span_list {
    std::string& o;
    comma_list   cl{o};

    void add(source_loc const& l) { cl.next(); o += range_json(l); }
    void expr(ls::expr const& e) {
        if (e.args.empty()) return;
        add(e.loc);
        for (auto const& a : e.args) expr(*a);
    }
    void pattern(ls::pattern const& p) {
        add(p.loc);
        for (auto const& row : p.cells)
            for (auto const& c : row) expr(*c);
    }
    void write(write_term const& t) {
        if (t.what != write_term::kind::leaf || t.weight != 1) add(t.loc);
        if (t.what == write_term::kind::leaf) pattern(t.pat);
        for (auto const& it : t.items) write(it);
    }
    void rule(rule_decl const& r) {
        add(r.loc);
        for (auto const& pr : r.pairs) {
            add(pr.loc);
            if (pr.is_graph) add(pr.block.loc);
            for (auto const& p : pr.lhs) pattern(p);
            for (auto const& g : pr.guards) {
                add(g.loc);
                expr(*g.expr);
            }
            write(pr.rhs);
        }
    }
    void statement(program_stmt const& s) {
        add(s.loc);
        for (auto const& a : s.op_args) {
            add(a.loc);
            expr(*a.value);
        }
        if (s.count) expr(*s.count);
        if (s.inline_rule) rule(*s.inline_rule);
        if (s.guard) expr(*s.guard);
    }
};

// One document-outline entry: its whole range, and the part to select (its
// name) when it is picked.
void emit_symbol(std::string& o, comma_list& cl, char const* kind, std::string const& name,
                 source_loc const& range, source_loc const& select) {
    cl.next();
    o += "{\"kind\":\"" + std::string(kind) + "\",\"name\":";
    js(o, name);
    o += ",\"range\":" + range_json(range) + ",\"select\":" + range_json(select);
}

// A block's keyword: the first `len` characters of its range.
source_loc keyword_of(source_loc l, int len) {
    l.end_line = l.line;
    l.end_col  = l.col + len;
    return l;
}

}  // namespace

std::string inspect_json(std::string const& source, std::string const& name,
                         resolver const& resolve) {
    diagnostics diags;
    module_closure mods = load_closure(source, name, resolve, diags);
    compiled prog;
    bool ok = analyze(mods, prog, diags, /*best_effort=*/true) && !diags.has_errors();
    ast_file const* ast = &mods.merged;
    // tokens and refs are positions in the edited file: the root module only
    auto in_root = [&](source_loc l) { return l.mod == mods.root; };

    std::string o = "{\"ok\":";
    o += ok ? "true" : "false";

    o += ",\"diagnostics\":[";
    {
        comma_list cl{o};
        for (auto const& d : diags.all) {
            cl.next();
            o += "{\"line\":" + std::to_string(d.line) +
                 ",\"col\":" + std::to_string(d.col) +
                 ",\"end_line\":" + std::to_string(d.end_line) +
                 ",\"end_col\":" + std::to_string(d.end_col) + ",\"module\":";
            js(o, d.file);
            o += ",\"severity\":";
            o += d.is_error ? "\"error\"" : "\"warning\"";
            o += ",\"message\":";
            js(o, d.message);
            o += "}";
        }
    }
    o += "]";

    // Tool directives (Appendix B), and their warnings apart from the diagnostics
    directive_set dirs = read_directives(mods);
    o += ",\"directives\":[";
    {
        comma_list cl{o};
        for (auto const& d : dirs.all) {
            static char const* const targets[] = {"file", "tag_value", "statement", "layer"};
            cl.next();
            o += "{\"key\":";
            js(o, d.key);
            o += ",\"value\":";
            js(o, d.value);
            o += ",\"loc\":{" + span_json(d.loc) + ",\"module\":";
            js(o, mods.names[(size_t)d.loc.mod]);
            o += "},\"target\":{\"kind\":\"" + std::string(targets[(int)d.target]) + "\"";
            if (d.target != directive_target::file) o += ",\"range\":" + range_json(d.target_loc);
            if (!d.owner.empty()) { o += ",\"owner\":"; js(o, d.owner); }
            if (!d.name.empty())  { o += ",\"name\":";  js(o, d.name); }   // @param: the param
            if (d.index >= 0) o += ",\"index\":" + std::to_string(d.index);
            o += "}}";
        }
    }
    o += "],\"directive_warnings\":[";
    {
        comma_list cl{o};
        for (auto const& d : dirs.warnings.all) {
            cl.next();
            o += "{\"line\":" + std::to_string(d.line) + ",\"col\":" + std::to_string(d.col) +
                 ",\"end_line\":" + std::to_string(d.end_line) +
                 ",\"end_col\":" + std::to_string(d.end_col) + ",\"module\":";
            js(o, d.file);
            o += ",\"message\":";
            js(o, d.message);
            o += "}";
        }
    }
    o += "]";

    o += ",\"tokens\":[";
    {
        comma_list cl{o};
        for_each_root_pair(*ast, mods.root, [&](rule_pair const& pr) {
            auto vars = pair_variables(pr);
            for_each_pattern(pr, [&](pattern const& p) { emit_pattern_tokens(o, cl, prog, vars, p); });
        });
    }
    o += "]";

    o += ",\"refs\":[";
    {
        comma_list cl{o};
        // Rule / sequence references in program and sequence statements
        auto stmt_refs = [&](std::vector<program_stmt> const& stmts) {
            for (auto const& s : stmts) {
                if (s.what != program_stmt::kind::apply || s.inline_rule) continue;
                bool is_seq = !lookup(ast->rules, s.rule_name.text) &&   // rules win lookups
                              lookup(ast->sequences, s.rule_name.text);
                cl.next();
                o += "{" + span_json(s.rule_name.loc) +
                     ",\"kind\":\"" + (is_seq ? "sequence" : "rule") + "\",\"target\":";
                js(o, s.rule_name.text);
                o += "}";
            }
        };
        for (auto const& sq : ast->sequences)
            if (in_root(sq.loc)) stmt_refs(sq.stmts);
        // Grid references in rule patterns, named and inline, and the graph
        // a graph block names
        for_each_root_pair(*ast, mods.root, [&](rule_pair const& pr) {
            if (pr.is_graph) {
                cl.next();
                o += "{" + span_json(pr.block.graph.loc) + ",\"kind\":\"graph\",\"target\":";
                js(o, pr.block.graph.text);
                o += "}";
            }
            for_each_pattern(pr, [&](pattern const& p) {
                emit_pattern_refs(o, cl, prog, p);
                for (auto const& row : p.cells)
                    for (auto const& c : row) emit_expr_refs(o, cl, prog, *c);
            });
            for (auto const& g : pr.guards) emit_expr_refs(o, cl, prog, *g.expr);
        });
    }
    o += "]";

    // The root module's declarations, nested as an outline
    o += ",\"outline\":[";
    {
        comma_list cl{o};
        for (auto const& t : ast->tags) {
            if (!in_root(t.loc)) continue;
            emit_symbol(o, cl, "tag", t.name.text, t.loc, t.name.loc);
            o += ",\"children\":[";
            comma_list vl{o};
            for (auto const& v : t.values) { emit_symbol(o, vl, "value", v.text, v.loc, v.loc); o += "}"; }
            for (auto const& u : t.masks) {
                emit_symbol(o, vl, "mask", u.name.text, u.name.loc, u.name.loc);
                o += "}";
            }
            o += "]}";
        }
        if (ast->has_layers && in_root(ast->layers.loc)) {
            emit_symbol(o, cl, "layers", "layers", ast->layers.loc, keyword_of(ast->layers.loc, 6));
            o += ",\"children\":[";
            comma_list gl{o};
            for (auto const& l : ast->layers.layers) {
                if (!in_root(l.name.loc)) continue;
                emit_symbol(o, gl, l.is_graph ? "graph" : "grid", l.name.text, l.name.loc,
                            l.name.loc);
                o += "}";
            }
            o += "]}";
        }
        if (ast->has_params && in_root(ast->params_loc)) {
            emit_symbol(o, cl, "params", "params", ast->params_loc, keyword_of(ast->params_loc, 6));
            o += ",\"children\":[";
            comma_list pl{o};
            for (auto const& p : ast->params) {
                if (!in_root(p.name.loc)) continue;
                source_loc whole = p.name.loc;   // the name through its value
                if (p.value) {
                    whole.end_line = p.value->loc.end_line;
                    whole.end_col  = p.value->loc.end_col;
                }
                emit_symbol(o, pl, "param", p.name.text, whole, p.name.loc);
                o += "}";
            }
            o += "]}";
        }
        for (auto const& r : ast->rules) {
            if (!in_root(r.loc)) continue;
            emit_symbol(o, cl, "rule", r.name.text, r.loc, r.name.loc);
            o += "}";
        }
        for (auto const& sq : ast->sequences) {
            if (!in_root(sq.loc)) continue;
            emit_symbol(o, cl, "sequence", sq.name.text, sq.loc, sq.name.loc);
            o += "}";
        }
    }
    o += "]";

    o += ",\"spans\":[";
    {
        span_list sl{o};
        if (ast->has_layers && in_root(ast->layers.loc)) sl.add(ast->layers.loc);
        if (ast->has_params && in_root(ast->params_loc)) sl.add(ast->params_loc);
        for (auto const& t : ast->tags)
            if (in_root(t.loc)) sl.add(t.loc);
        for (auto const& r : ast->rules)
            if (in_root(r.loc)) sl.rule(r);
        for (auto const& sq : ast->sequences) {
            if (!in_root(sq.loc)) continue;
            sl.add(sq.loc);
            for (auto const& s : sq.stmts) sl.statement(s);
        }
    }
    o += "]";

    o += ",\"symbols\":{\"modules\":[";
    {
        comma_list cl{o};
        for (int id : mods.order) { cl.next(); js(o, mods.names[(size_t)id]); }
    }
    o += "],\"tags\":[";
    {
        comma_list cl{o};
        for (int ti = 0; ti < (int)prog.tag_names.size(); ++ti) {
            tag_decl const* td = ti < (int)ast->tags.size() ? &ast->tags[(size_t)ti] : nullptr;
            cl.next();
            o += "{\"name\":";
            js(o, prog.tag_names[ti]);
            if (td) emit_loc(o, mods, td->name);
            o += ",\"values\":[";
            comma_list vl{o};
            for (int i = 0; i < (int)prog.tag_values[ti].size(); ++i) {
                vl.next();
                o += "{\"name\":";
                js(o, prog.tag_values[ti][i]);
                if (td && i < (int)td->values.size())
                    emit_loc(o, mods, td->values[(size_t)i]);
                o += "}";
            }
            o += "],\"masks\":[";
            comma_list ul{o};
            if (ti < (int)prog.named_masks.size())
                for (auto const& u : prog.named_masks[ti]) {
                    std::string const& uname = u.name;
                    ul.next();
                    o += "{\"name\":";
                    js(o, uname);
                    if (auto au = td ? lookup(td->masks, uname) : nullptr)
                        emit_loc(o, mods, au->name);
                    o += "}";
                }
            o += "]}";
        }
    }
    o += "],\"layers\":[";
    {
        comma_list cl{o};
        for (auto const& l : prog.layers) {
            cl.next();
            o += "{\"name\":";
            js(o, l.name);
            o += ",\"type\":";
            js(o, l.tag_id >= 0 ? prog.tag_names[(size_t)l.tag_id] : "number");
            if (auto al = lookup(ast->layers.layers, l.name))   // first declaration wins
                emit_loc(o, mods, al->name);
            o += "}";
        }
    }
    o += "],\"graphs\":[";
    {
        comma_list cl{o};
        for (auto const& g : prog.graphs) {
            cl.next();
            o += "{\"name\":";
            js(o, g.name);
            o += ",\"source\":";
            js(o, g.source >= 0 ? prog.layers[(size_t)g.source].name : "");
            if (auto al = lookup(ast->layers.layers, g.name))   // first declaration wins
                emit_loc(o, mods, al->name);
            o += "}";
        }
    }
    o += "],\"params\":[";
    {
        comma_list cl{o};
        for (int pi = 0; pi < (int)prog.param_names.size(); ++pi) {
            bool derived = false;
            for (auto const& se : prog.startup_exprs)
                if (se.param == pi && !se.is_default) derived = true;
            cl.next();
            o += "{\"name\":";
            js(o, prog.param_names[(size_t)pi]);
            o += ",\"derived\":";
            o += derived ? "true" : "false";
            if (auto ap = lookup(ast->params, prog.param_names[(size_t)pi]))
                emit_loc(o, mods, ap->name);
            o += "}";
        }
    }
    o += "],\"rules\":[";
    {
        comma_list cl{o};
        for (auto const& r : ast->rules) {
            cl.next();
            o += "{\"name\":";
            js(o, r.name.text);
            emit_loc(o, mods, r.name);
            o += "}";
        }
    }
    o += "],\"sequences\":[";
    {
        comma_list cl{o};
        for (auto const& sq : ast->sequences) {
            cl.next();
            o += "{\"name\":";
            js(o, sq.name.text);
            emit_loc(o, mods, sq.name);
            o += "}";
        }
    }
    // completion vocabulary — kept in sync with the sema tables by the tests
    o += "],\"ops\":[\"resize\",\"upscale\",\"trim\",\"mirror\",\"pad\",\"path\",\"bsp\",\"voronoi\",\"noise\",\"distance\",\"clear\"]";
    o += ",\"builtins\":[\"if\",\"min\",\"max\",\"abs\",\"clamp\",\"mod\",\"random\"]";
    o += ",\"graph_functions\":[\"distance\",\"neighbors\",\"adjacent\",\"reachable\",\"contact\","
         "\"some\",\"count\",\"farthest\",\"nodes\",\"edges\"]";
    o += ",\"node_attributes\":[\"degree\",\"size\",\"value\"]";
    o += "}}";
    return o;
}

}  // namespace ls
