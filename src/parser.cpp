#include "parser.hpp"
#include "lexer.hpp"

#include <algorithm>
#include <cstdint>

namespace ls {

namespace {

struct parser {
    std::vector<token> const& toks;
    std::string_view          file;
    diagnostics&              diags;
    size_t                    pos{0};
    int                       mod{0};   // module id stamped into every loc
    // Newlines are whitespace everywhere except between a pattern's brackets,
    // where they separate rows. Outside a grid the
    // newline tokens are invisible to peek/eat.
    bool                      in_grid{false};

    size_t skip_nl(size_t p) const {
        if (!in_grid)
            while (p + 1 < toks.size() && toks[p].is(token_type::newline)) ++p;
        return p;
    }
    token const& peek(int off = 0) const {
        size_t p = skip_nl(pos);
        for (int i = 0; i < off; ++i) p = skip_nl(p + 1);
        return p < toks.size() ? toks[p] : toks.back();
    }
    token const& eat() {
        pos = skip_nl(pos);
        token const& t = toks[pos];
        if (pos + 1 < toks.size()) ++pos;
        return t;
    }
    bool at(token_type t) const  { return peek().is(t); }
    bool at_end() const          { return at(token_type::end); }
    bool accept(token_type t)    { if (at(t)) { eat(); return true; } return false; }

    // Contextual names: lexed as ident, matched by text.
    bool at_word(std::string_view w) const { return at(token_type::ident) && peek().text == w; }
    bool accept_word(std::string_view w)   { if (at_word(w)) { eat(); return true; } return false; }

    void error_at(token const& t, std::string msg) {
        diags.error(file, t.line, t.col, t.line, t.end_col, std::move(msg));
    }
    bool expect(token_type t, char const* what) {
        if (accept(t)) return true;
        if (t == token_type::ident && is_keyword(peek().type))
            error_at(peek(), std::string("expected ") + what + ", got '" + peek().text +
                     "' - a reserved keyword cannot be used as a name");
        else
            error_at(peek(), std::string("expected ") + what +
                     (peek().text.empty() ? "" : ", got '" + peek().text + "'"));
        return false;
    }

    void skip_newlines() { while (at(token_type::newline)) eat(); }   // grid rows only
    // list_sep ::= ','  - optional between list items
    void list_sep()      { accept(token_type::comma); }

    source_loc span(token const& t) const { return {t.line, t.col, t.line, t.end_col, mod}; }
    // the next token's location, where a construct starts
    source_loc loc() const { return span(peek()); }
    // the token just consumed, and it as a name
    source_loc prev_loc() const { return span(toks[pos - 1]); }
    ident prev_ident() const { return {toks[pos - 1].text, prev_loc()}; }

    // End `l` at the token just consumed (no token consumed: `l` stays as is).
    void close(source_loc& l) const {
        if (pos == 0) return;
        token const& t = toks[pos - 1];
        if (t.line < l.line || (t.line == l.line && t.col < l.col)) return;
        l.end_line = t.line;
        l.end_col  = t.end_col;
    }
    // Closes a node's span on every return path of the function parsing it.
    struct closing {
        parser const& p;
        source_loc&   l;
        ~closing() { p.close(l); }
    };

    // Two tokens touch (no whitespace between) — bare mask cells `a|b`, `!a`
    // are whitespace-free; a spaced `a | b` is not one cell.
    bool adjacent(token const& a, token const& b) const {
        return a.line == b.line && a.end_col == b.col;
    }

    // ── expressions (C precedence, lowest to highest) ────────────────────────

    expr_ptr make_expr(expr_kind k) {
        auto e = std::make_unique<expr>();
        e->kind = k;
        e->loc = loc();
        return e;
    }
    // A binary node spans its operands.
    expr_ptr make_binary(expr_kind k, expr_ptr a, expr_ptr b) {
        auto e = std::make_unique<expr>();
        e->kind = k;
        e->loc = a->loc;
        e->loc.end_line = b->loc.end_line;
        e->loc.end_col  = b->loc.end_col;
        e->args.push_back(std::move(a));
        e->args.push_back(std::move(b));
        return e;
    }

    // `a.b`: an identifier, '.', and an identifier, all touching.
    bool at_attr() const {
        return at(token_type::ident) && peek(1).is(token_type::dot) &&
               peek(2).is(token_type::ident) && adjacent(peek(), peek(1)) &&
               adjacent(peek(1), peek(2));
    }

    expr_ptr parse_primary() {
        if (at(token_type::integer)) {
            auto e = make_expr(expr_kind::int_lit);
            e->int_val = eat().int_val;
            return e;
        }
        if (at(token_type::dot)) {
            auto e = make_expr(expr_kind::empty_lit);
            eat();
            return e;
        }
        if (at(token_type::lparen)) {
            eat();
            auto e = parse_expr();
            expect(token_type::rparen, "')'");
            return e;
        }
        if (at(token_type::variable)) {
            auto e = make_expr(expr_kind::variable);
            e->ident = eat().text;
            return e;
        }
        if (at_attr()) {   // a.b - no whitespace around the '.'
            auto e = make_expr(expr_kind::attr);
            e->ident = eat().text;
            eat();   // '.'
            e->member_loc = loc();
            e->member = eat().text;
            close(e->loc);
            return e;
        }
        if (at(token_type::ident)) {
            bool is_call = peek(1).is(token_type::lparen);
            auto e = make_expr(is_call ? expr_kind::call : expr_kind::ident);
            e->ident = eat().text;
            if (is_call) {
                eat();   // '('
                if (!at(token_type::rparen)) {
                    e->args.push_back(parse_arg());
                    while (accept(token_type::comma))
                        e->args.push_back(parse_arg());
                }
                expect(token_type::rparen, "')'");
                close(e->loc);
            }
            return e;
        }
        error_at(peek(), "expected an expression");
        eat_bad();
        return make_expr(expr_kind::int_lit);
    }

    // number_lit ::= '-'? INTEGER - a bare cell, a selector cell, or a graph
    // write value. No whitespace separates the sign from its digits; `-3` is
    // the value of `(-3)`, saturated to 32 bits. Operators occur only inside
    // '( ... )', so a bare '-' here is always a sign.
    bool at_number_lit() const {
        return at(token_type::integer) ||
               (at(token_type::minus) && peek(1).is(token_type::integer) &&
                adjacent(peek(), peek(1)));
    }
    expr_ptr parse_number_lit() {
        auto e = make_expr(expr_kind::int_lit);
        bool neg = accept(token_type::minus);
        long long v = eat().int_val;
        e->int_val = neg ? std::max(-v, (long long)INT32_MIN) : v;
        close(e->loc);
        return e;
    }

    // arg ::= expr | selector. A selector `g[m]` is one cell: a number_lit or a
    // whitespace-free tag mask. Sema checks where one may stand.
    expr_ptr parse_arg() {
        if (!(at(token_type::ident) && peek(1).is(token_type::lbracket))) return parse_expr();
        auto e = make_expr(expr_kind::selector);
        e->ident = eat().text;
        eat();   // '['
        expr_ptr cell;
        if (at_number_lit()) {
            cell = parse_number_lit();
        } else {
            cell = parse_tag_mask();
        }
        bool ok = cell && expect(token_type::rbracket, "']' after a selector's one cell");
        if (cell) e->args.push_back(std::move(cell));
        if (!ok) recover_to(token_type::rbracket);
        close(e->loc);
        return e;
    }

    expr_ptr parse_unary() {
        if (at(token_type::minus) || at(token_type::bang)) {
            auto k = at(token_type::minus) ? expr_kind::neg : expr_kind::not_;
            source_loc l = loc();
            eat();
            auto e = std::make_unique<expr>();
            e->kind = k;
            e->loc = l;
            e->args.push_back(parse_unary());
            close(e->loc);
            return e;
        }
        return parse_primary();
    }

    // Binary operators by precedence, lowest first (C conventions, with
    // `is` between '&&' and '|'); all are left-associative but `is`, which
    // does not associate.
    struct binary_op { token_type tok; expr_kind kind; int prec; };
    static constexpr int is_prec = 3;
    static constexpr binary_op binary_ops[] = {
        {token_type::pipe_pipe, expr_kind::or_,    1},
        {token_type::amp_amp,   expr_kind::and_,   2},
        {token_type::kw_is,     expr_kind::is_,    is_prec},   // mask match
        {token_type::pipe,      expr_kind::bit_or, 4},   // tag union
        {token_type::eq_eq,     expr_kind::eq,     5},
        {token_type::bang_eq,   expr_kind::ne,     5},
        {token_type::lt,        expr_kind::lt,     6},
        {token_type::le,        expr_kind::le,     6},
        {token_type::gt,        expr_kind::gt,     6},
        {token_type::ge,        expr_kind::ge,     6},
        {token_type::plus,      expr_kind::add,    7},
        {token_type::minus,     expr_kind::sub,    7},
        {token_type::star,      expr_kind::mul,    8},
        {token_type::slash,     expr_kind::div_,   8},
    };

    // Precedence climbing: operators binding at least as tightly as `min_prec`.
    expr_ptr parse_expr(int min_prec = 1) {
        auto e = parse_unary();
        for (;;) {
            binary_op const* op = nullptr;
            for (auto const& o : binary_ops)
                if (at(o.tok)) { op = &o; break; }
            if (!op || op->prec < min_prec) return e;
            eat();
            e = make_binary(op->kind, std::move(e), parse_expr(op->prec + 1));
            if (op->kind == expr_kind::is_ && at(token_type::kw_is))
                error_at(peek(), "'is' does not chain; join two matches with '&&', "
                         "e.g. (a is m) && (b is n)");
        }
    }

    // ── declarations ─────────────────────────────────────────────────────────

    void parse_tag(ast_file& out) {
        tag_decl d;
        d.loc = loc();
        eat();   // 'tag'
        if (!expect(token_type::ident, "a tagset name")) return;
        d.name = prev_ident();
        if (!expect(token_type::lbrace, "'{'")) return;
        while (!at(token_type::rbrace) && !at_end()) {
            if (!expect(token_type::ident, "a tag value name")) { eat_bad(); list_sep(); continue; }
            ident name = prev_ident();
            if (at(token_type::equals)) {   // named mask: blocker = wall | door
                named_mask_decl u;
                u.name = std::move(name);
                eat();   // '='
                u.value = parse_named_mask();
                if (!u.value) { recover_tag_item(); continue; }
                d.masks.push_back(std::move(u));
            } else {
                d.values.push_back(std::move(name));
            }
            list_sep();
        }
        expect(token_type::rbrace, "'}'");
        close(d.loc);
        out.tags.push_back(std::move(d));
    }

    // mask_expr ::= mask_term ('|' mask_term)*; whitespace is free, since a
    // declaration is not a pattern cell. Null after reporting an error.
    expr_ptr parse_named_mask() {
        auto e = parse_named_mask_term();
        while (e && at(token_type::pipe)) {
            eat();
            auto t = parse_named_mask_term();
            if (!t) return nullptr;
            e = make_binary(expr_kind::bit_or, std::move(e), std::move(t));
        }
        return e;
    }

    // mask_term ::= '!' mask_term | IDENT | '.' | '(' mask_expr ')'
    expr_ptr parse_named_mask_term() {
        if (at(token_type::bang)) {
            auto e = make_expr(expr_kind::not_);
            eat();
            auto a = parse_named_mask_term();
            if (!a) return nullptr;
            e->args.push_back(std::move(a));
            close(e->loc);
            return e;
        }
        if (at(token_type::dot)) {
            auto e = make_expr(expr_kind::empty_lit);
            eat();
            return e;
        }
        if (at(token_type::lparen)) {
            auto e = make_expr(expr_kind::paren);
            eat();
            auto a = parse_named_mask();
            if (!a || !expect(token_type::rparen, "')'")) return nullptr;
            e->args.push_back(std::move(a));
            close(e->loc);
            return e;
        }
        if (!at(token_type::ident)) {
            if (is_keyword(peek().type))
                error_at(peek(), "expected a tag value, '.', '!' or '(' in a named mask, got '" +
                         peek().text + "' - a reserved keyword cannot be used as a name");
            else
                error_at(peek(), "expected a tag value, '.', '!' or '(' in a named mask" +
                         (peek().text.empty() ? std::string() : ", got '" + peek().text + "'"));
            return nullptr;
        }
        auto e = make_expr(expr_kind::ident);
        e->ident = eat().text;
        return e;
    }

    // After a bad named mask: skip past the next ',' or to the block's '}'.
    void recover_tag_item() {
        while (!at(token_type::rbrace) && !at_end()) {
            if (accept(token_type::comma)) return;
            eat();
        }
    }

    void parse_layers(ast_file& out) {
        if (out.has_layers)
            error_at(peek(), "only one 'layers' block per module");
        out.layers.loc = loc();
        closing closer{*this, out.layers.loc};
        out.has_layers = true;
        eat();   // 'layers'
        if (!expect(token_type::lbrace, "'{'")) return;
        while (!at(token_type::rbrace) && !at_end()) {
            layer_decl l;
            if (!expect(token_type::ident, "a layer name")) { eat_bad(); list_sep(); continue; }
            l.name = prev_ident();
            if (!expect(token_type::colon, "':'"))         { list_sep(); continue; }
            l.is_graph = accept(token_type::kw_graph);
            if (!l.is_graph && !expect(token_type::kw_grid, "'grid' or 'graph'")) { list_sep(); continue; }
            if (!expect(token_type::kw_of, "'of'"))        { list_sep(); continue; }
            if (l.is_graph) {
                if (!expect(token_type::ident, "a grid name")) { list_sep(); continue; }
                l.type = toks[pos - 1].text;
                if (accept(token_type::lparen) && !parse_graph_args(l)) {
                    recover_to(token_type::rparen);
                    list_sep();
                    continue;
                }
            } else if (accept(token_type::kw_number)) {
                l.type = "number";
            } else if (expect(token_type::ident, "a tagset name or 'number'")) {
                l.type = toks[pos - 1].text;
            } else {
                list_sep();
                continue;
            }
            out.layers.layers.push_back(std::move(l));
            list_sep();
        }
        expect(token_type::rbrace, "'}'");
    }

    // graph_args ::= '(' graph_arg (',' graph_arg)* ')', after the '('.
    // graph_arg ::= IDENT '=' tag_mask; sema checks the names.
    bool parse_graph_args(layer_decl& l) {
        do {
            graph_arg a;
            if (!expect(token_type::ident, "'nodes' or 'edges'")) return false;
            a.name = prev_ident();
            if (!expect(token_type::equals, "'='")) return false;
            a.mask = parse_tag_mask();
            if (!a.mask) return false;
            l.args.push_back(std::move(a));
        } while (accept(token_type::comma));
        return expect(token_type::rparen, "')'");
    }

    // ── params ───────────────────────────────────────────────────────────────

    void parse_params(ast_file& out) {
        if (out.has_params)
            error_at(peek(), "only one 'params' block per module");
        out.params_loc = loc();
        closing closer{*this, out.params_loc};
        out.has_params = true;
        eat();   // 'params'
        if (!expect(token_type::lbrace, "'{'")) return;
        while (!at(token_type::rbrace) && !at_end()) {
            param_decl p;
            if (!expect(token_type::ident, "a param name")) { eat_bad(); list_sep(); continue; }
            p.name = prev_ident();
            if (accept(token_type::colon)) {   // input: name ':' 'number' '=' expr
                if (!expect(token_type::kw_number, "'number'")) { list_sep(); continue; }
                if (accept(token_type::equals))
                    p.value = parse_expr();
                // a missing default is reported in sema, at the name
            } else {                           // derived: name '=' expr
                p.is_derived = true;
                if (!expect(token_type::equals, "':' or '='")) { list_sep(); continue; }
                p.value = parse_expr();
            }
            out.params.push_back(std::move(p));
            list_sep();
        }
        expect(token_type::rbrace, "'}'");
    }

    // ── patterns ─────────────────────────────────────────────────────────────

    // One whitespace-free mask atom: IDENT or '.', after an adjacent '!' for
    // the complement. Null after reporting an error.
    expr_ptr parse_mask_atom() {
        if (at(token_type::bang)) {
            auto e = make_expr(expr_kind::not_);
            token const& b = eat();
            if (!(at(token_type::ident) || at(token_type::dot)) || !adjacent(b, peek())) {
                error_at(peek(), "expected a tag value or '.' right after '!'");
                return nullptr;
            }
            e->args.push_back(parse_mask_atom());
            close(e->loc);
            return e;
        }
        if (at(token_type::dot)) {
            auto e = make_expr(expr_kind::empty_lit);
            eat();
            return e;
        }
        if (at(token_type::variable)) {
            error_at(peek(), "a pattern variable does not combine into a bare mask; "
                     "write (... | " + peek().text.substr(1) + ")");
            return nullptr;
        }
        if (!at(token_type::ident)) {
            error_at(peek(), "expected a tag value");
            return nullptr;
        }
        if (at_attr()) {
            error_at(peek(), "an attribute read is an expression, not a bare cell; "
                     "parenthesize it, e.g. (" + peek().text + "." + peek(2).text + " > 0)");
            return nullptr;
        }
        auto e = make_expr(expr_kind::ident);
        e->ident = eat().text;
        return e;
    }

    // tag_mask ::= mask_atom ('|' mask_atom)*, whitespace-free: each '|'
    // touches the atoms on both sides. Null after reporting an error.
    expr_ptr parse_tag_mask() {
        auto e = parse_mask_atom();
        while (e && at(token_type::pipe) && adjacent(toks[pos - 1], peek())) {
            token const& bar = eat();
            if (!adjacent(bar, peek())) {
                error_at(peek(), "a bare mask is whitespace-free; "
                         "wrap a spaced union in parentheses");
                return nullptr;
            }
            auto atom = parse_mask_atom();
            if (!atom) return nullptr;
            e = make_binary(expr_kind::bit_or, std::move(e), std::move(atom));
        }
        return e;
    }

    // One pattern cell, as described at `pattern`. Null after reporting an error.
    expr_ptr parse_cell() {
        if (at(token_type::star)) {
            auto e = make_expr(expr_kind::wildcard);
            eat();
            return e;
        }
        if (at_number_lit()) return parse_number_lit();
        if (at(token_type::minus)) {
            error_at(peek(), "a bare '-' in a cell is a sign and touches its digits, as in -3; "
                     "write an expression in parentheses, e.g. (0 - n)");
            return nullptr;
        }
        if (at(token_type::lparen)) {   // '( expr )' — computed cell
            auto e = make_expr(expr_kind::paren);
            eat();
            e->args.push_back(parse_expr());
            if (!expect(token_type::rparen, "')'")) return nullptr;
            close(e->loc);
            return e;
        }
        if (at(token_type::variable)) {   // pattern variable
            auto e = make_expr(expr_kind::variable);
            e->ident = eat().text;
            if (at(token_type::pipe) && adjacent(toks[pos - 1], peek())) {
                error_at(peek(), "a pattern variable does not combine into a bare mask; "
                         "write (" + e->ident.substr(1) + " | ...)");
                eat();   // the '|'; recovery skips the atom after it
                return nullptr;
            }
            return e;
        }
        if (at(token_type::ident) || at(token_type::bang) || at(token_type::dot))
            return parse_tag_mask();
        error_at(peek(), "expected a pattern cell (*, ., a tag value, an integer, "
                 "a pattern variable, or a parenthesized expression)");
        return nullptr;
    }

    bool parse_pattern(pattern& p) {
        p.loc = loc();
        closing closer{*this, p.loc};
        if (at(token_type::kw_where)) {   // where pseudo-layer
            p.is_where = true;
            eat();
        } else {
            if (!expect(token_type::ident, "a grid name")) return false;
            p.grid = prev_ident();
        }
        // Removed in 0.17: a sized pattern `g(W, H)[c]` and a node extent
        // `g(?n)[c]`. Each is reported with its replacement, and the body
        // still parses, so the rest of the rule is checked.
        if (at(token_type::lparen)) {
            std::string head = p.is_where ? "where" : p.grid.text;
            if (peek(1).is(token_type::variable))
                error_at(peek(), "node extents were removed in 0.17; a graph rule writes "
                         "a node's region with a graph write, e.g. " +
                         peek(1).text.substr(1) + "." + head + " = c");
            else
                error_at(peek(), "sized patterns were removed in 0.17; write the one cell "
                         "alone, " + head + "[c], and it is uplifted to its pair's "
                         "size, which a pattern written in full sets");
            recover_to(token_type::rparen);
        }
        if (!expect(token_type::lbracket, "'['")) return false;
        in_grid = true;    // newlines separate rows until ']'
        skip_newlines();   // '[' may be followed by a newline before the first row
        // '=>' and '}' can never be cells: an unclosed pattern stops there and
        // reports the missing ']' instead of a cell error per token
        auto body_ends = [&] {
            return at(token_type::rbracket) || at(token_type::arrow) ||
                   at(token_type::rbrace) || at_end();
        };
        // row_sep ::= ',' WS* NEWLINE? | NEWLINE. A comma inside '( ... )' is
        // consumed by the cell's expression, so only a depth-0 comma gets here.
        while (!body_ends()) {
            std::vector<expr_ptr> row;
            while (!at(token_type::newline) && !at(token_type::comma) && !body_ends()) {
                auto c = parse_cell();
                if (!c) { eat_bad(); continue; }
                row.push_back(std::move(c));
            }
            if (at(token_type::comma)) {
                token const& comma = eat();
                if (row.empty())
                    error_at(comma, "empty pattern row before ','");
                accept(token_type::newline);   // ',' + newline is a single break
                skip_newlines();
                if (body_ends())
                    error_at(peek(), "expected a pattern row after ','");
            }
            if (!row.empty()) p.cells.push_back(std::move(row));
            skip_newlines();
        }
        in_grid = false;
        if (!expect(token_type::rbracket, "']'")) return false;
        p.rows = (int)p.cells.size();
        p.cols = p.cells.empty() ? 0 : (int)p.cells[0].size();
        return true;
    }

    // ── rule attributes: <symmetry=…, rotation=…> ────────────────────────────

    void parse_rotation_value(rule_decl& r) {
        if (accept_word("none")) return;
        if (accept(token_type::kw_all)) {
            r.rotation_angles = {90, 180, 270};
            return;
        }
        if (at(token_type::integer)) {
            r.rotation_angles.push_back(eat().int_val);
            return;
        }
        if (accept(token_type::lbrace)) {   // rotation={a, b, …} — braces, as for a set of values
            bool got = false;
            while (at(token_type::integer)) {
                r.rotation_angles.push_back(eat().int_val);
                got = true;
                if (!accept(token_type::comma)) break;
            }
            if (!got) error_at(peek(), "empty rotation set");
            expect(token_type::rbrace, "'}'");
            return;
        }
        error_at(peek(), "invalid rotation value; expected none, all, an angle, or {angles}");
        eat_bad();
    }

    // attr_value ::= IDENT | INTEGER | 'all' | '{' INTEGER (',' INTEGER)* '}'
    void skip_attr_value() {
        if (accept(token_type::lbrace)) { recover_to(token_type::rbrace); return; }
        if (at(token_type::ident) || at(token_type::integer) || at(token_type::kw_all))
            eat();
    }

    // After the group's opener: '>' closes it, or ')' for the parenthesized
    // form written before 0.18, which is reported and parsed for recovery.
    void parse_rule_attrs(rule_decl& r, token_type closer = token_type::gt) {
        do {
            if (accept_word("symmetry")) {
                r.symmetry_given = true;
                if (!expect(token_type::equals, "'='")) return;
                // value text captured raw; validated in sema
                if (at(token_type::kw_all) || at(token_type::ident))
                    r.symmetry = eat().text;
                else {
                    error_at(peek(), "invalid symmetry value");
                    eat_bad();
                }
            } else if (accept_word("rotation")) {
                if (!expect(token_type::equals, "'='")) return;
                parse_rotation_value(r);
            } else {
                // generic `attr ::= IDENT '=' attr_value`: parse it
                // whole so an unknown name is one diagnostic, not a cascade
                error_at(peek(), "unknown rule attribute '" + peek().text +
                         "' (expected symmetry or rotation)");
                eat_bad();
                if (accept(token_type::equals)) skip_attr_value();
            }
        } while (accept(token_type::comma));
        expect(closer, closer == token_type::gt ? "'>' closing the attributes" : "')'");
    }

    // `(` IDENT `=` - rule attributes in the parenthesized form written
    // before 0.18; never a count, a signature, or arguments
    bool at_old_attrs() const {
        return at(token_type::lparen) && peek(1).is(token_type::ident) &&
               peek(2).is(token_type::equals) &&
               (peek(1).text == "rotation" || peek(1).text == "symmetry");
    }
    // Report the parenthesized attributes at '(' with their `< >` form, then
    // parse them, so the rest of the rule is still checked.
    void parse_old_attrs(rule_decl& r) {
        std::string inner;
        int depth = 0;
        for (int off = 1;; ++off) {
            token const& t = peek(off);
            if (t.is(token_type::end)) break;
            if (t.is(token_type::lbrace)) ++depth;
            if (t.is(token_type::rbrace)) --depth;
            if (t.is(token_type::rparen) && depth == 0) break;
            if (!inner.empty() && !t.is(token_type::comma) && !t.is(token_type::equals) &&
                !peek(off - 1).is(token_type::equals) && !peek(off - 1).is(token_type::lbrace) &&
                !t.is(token_type::rbrace))
                inner += " ";
            if (t.is(token_type::comma)) inner += ",";
            else inner += t.text;
        }
        error_at(peek(), "rule attributes are written in angle brackets since 0.18: <" +
                 inner + ">");
        eat();   // '('
        parse_rule_attrs(r, token_type::rparen);
    }

    // ── signatures: ( ?name: type (= default)?, ... ) ────────────────────────

    // param_type ::= 'number' | IDENT | 'grid' 'of' ('number' | IDENT | VARIABLE)
    bool parse_param_type(param_type& t) {
        t.loc = loc();
        closing closer{*this, t.loc};
        if (accept(token_type::kw_number)) { t.is_number = true; return true; }
        if (accept(token_type::kw_grid)) {
            t.is_grid = true;
            if (!expect(token_type::kw_of, "'of' after 'grid'")) return false;
            if (accept(token_type::kw_number)) { t.is_number = true; return true; }
            if (accept(token_type::variable)) {
                t.tag = toks[pos - 1].text.substr(1);
                t.declares = true;
                return true;
            }
            if (!expect(token_type::ident, "a tagset, a type variable '?T', or 'number'"))
                return false;
            t.tag = toks[pos - 1].text;
            return true;
        }
        if (!expect(token_type::ident, "a parameter type: 'number', a tagset, a type "
                    "variable, or 'grid of ...'"))
            return false;
        t.tag = toks[pos - 1].text;
        return true;
    }

    // After the '(': the parameters and the ')'. An empty signature parses;
    // sema reports it (check 62).
    void parse_signature(std::vector<sig_param>& out) {
        while (!at(token_type::rparen) && !at_end()) {
            sig_param p;
            p.loc = loc();
            if (at(token_type::ident) && !is_keyword(peek().type) &&
                peek(1).is(token_type::colon)) {
                error_at(peek(), "a parameter is declared with '?': ?" + peek().text);
                eat();
                p.name = prev_ident();
            } else if (!expect(token_type::variable, "a parameter '?name'")) {
                recover_to(token_type::rparen);
                return;
            } else {
                p.name = bare_variable();
            }
            if (!expect(token_type::colon, "':' and the parameter's type") ||
                !parse_param_type(p.type)) {
                recover_to(token_type::rparen);
                return;
            }
            if (accept(token_type::equals)) p.def = parse_expr();
            close(p.loc);
            out.push_back(std::move(p));
            if (!accept(token_type::comma)) break;
        }
        expect(token_type::rparen, "')' closing the signature");
    }

    // ── match side: pattern+ ─────────────────────────────────────────────────

    // A head, then '[' - or the removed `(INTEGER` / `(?n` extents, which
    // parse_pattern reports; nothing else in a rule body starts with a name
    // followed by '('.
    bool at_pattern_head() const {
        return (at(token_type::ident) || at(token_type::kw_where)) &&
               (peek(1).is(token_type::lbracket) ||
                (peek(1).is(token_type::lparen) &&
                 (peek(2).is(token_type::integer) || peek(2).is(token_type::variable))));
    }

    // A graph block `plan { ... }` - a name followed by '{'.
    bool at_graph_block() const {
        return at(token_type::ident) && peek(1).is(token_type::lbrace);
    }

    // Consecutive patterns before '=>' conjoin; there is no match-side
    // combinator and no comma between the patterns. Braces may group them for
    // the reader: `{ p1 p2 } => ...` means `p1 p2 => ...`. A graph block
    // instead makes the pair a graph pair: `plan { ... } when (...) => ...`.
    bool parse_match_side(rule_pair& pr) {
        if (at_graph_block()) return parse_graph_match(pr);
        if (!at(token_type::lbrace)) return parse_match_items(pr);
        eat();   // '{'
        if (at_graph_block()) {
            error_at(peek(), "a graph block is a whole match side; it is not grouped in braces");
            recover_to(token_type::rbrace);
            return false;
        }
        if (at(token_type::kw_all) || at(token_type::kw_any) || at(token_type::kw_ordered)) {
            error_at(peek(), "match-side braces only group patterns; they take no '" +
                     peek().text + "'");
            eat();
        }
        if (at(token_type::rbrace)) {
            error_at(peek(), "empty match-side group");
            eat();
            return false;
        }
        if (!parse_match_items(pr)) { recover_to(token_type::rbrace); return false; }
        return expect(token_type::rbrace, "'}'");
    }

    // A match side begins with a pattern; rule guards may follow any pattern.
    bool parse_match_items(rule_pair& pr) {
        if (at(token_type::kw_when)) {
            error_at(peek(), "a match side begins with a pattern; a rule guard "
                     "'when (...)' follows one, before '=>'");
            return false;
        }
        do {
            if (at(token_type::kw_when)) {
                rule_guard g;
                g.loc   = loc();
                g.after = (int)pr.lhs.size();
                eat();   // 'when'
                g.expr = parse_guard_expr();
                if (!g.expr) return false;
                close(g.loc);
                pr.guards.push_back(std::move(g));
            } else {
                pattern p;
                if (!parse_pattern(p)) return false;
                pr.lhs.push_back(std::move(p));
            }
            if (at(token_type::comma)) {
                error_at(peek(), "patterns on the match side are not separated by commas");
                eat();
            }
        } while (at_pattern_head() || at(token_type::kw_when));
        if (at_graph_block()) {
            error_at(peek(), "a graph block is a whole match side; it does not conjoin "
                     "with patterns");
            return false;
        }
        return true;
    }

    // graph_pair match side ::= graph_block guard*
    bool parse_graph_match(rule_pair& pr) {
        pr.is_graph = true;
        if (!parse_graph_block(pr.block)) { recover_to(token_type::rbrace); return false; }
        while (at(token_type::kw_when)) {
            rule_guard g;
            g.loc   = loc();
            g.after = 0;
            eat();   // 'when'
            g.expr = parse_guard_expr();
            if (!g.expr) return false;
            close(g.loc);
            pr.guards.push_back(std::move(g));
        }
        if (at_pattern_head() || at_graph_block()) {
            error_at(peek(), "a graph block is a whole match side; it does not conjoin "
                     "with patterns");
            return false;
        }
        return true;
    }

    // graph_block ::= IDENT '{' graph_item (list_sep? graph_item)* list_sep? '}'
    // graph_item  ::= VARIABLE ('--' VARIABLE)?
    // `--` is two touching '-' tokens; it is a token only here. Node tests
    // `?n[m]` were removed in 0.17: a rule guard tests what a node holds.
    bool parse_graph_block(graph_block& b) {
        b.loc = loc();
        closing closer{*this, b.loc};
        eat();
        b.graph = prev_ident();
        eat();   // '{'
        if (at(token_type::rbrace)) {
            error_at(peek(), "empty graph block; declare a node variable, e.g. '?n'");
            eat();
            return false;
        }
        while (!at(token_type::rbrace) && !at_end()) {
            graph_item it;
            it.loc = loc();
            if (!expect(token_type::variable, "a node variable '?name'")) return false;
            it.a = bare_variable();
            if (at(token_type::lbracket)) {
                error_at(peek(), "node tests were removed in 0.17; a graph block is topology "
                         "only, so test the node in a rule guard: when (" + it.a.text +
                         ".g is m), with g the graph's source grid");
                recover_to(token_type::rbracket);
                return false;
            } else if (at(token_type::minus)) {
                token const& m1 = eat();
                if (!at(token_type::minus) || !adjacent(m1, peek())) {
                    error_at(m1, "expected '--' between two node variables");
                    return false;
                }
                eat();
                it.what = graph_item::kind::edge;
                if (!expect(token_type::variable, "a node variable after '--'")) return false;
                it.b = bare_variable();
                if (at(token_type::minus)) {
                    error_at(peek(), "edge lines do not chain; write each edge on its own line");
                    return false;
                }
            }
            close(it.loc);
            b.items.push_back(std::move(it));
            list_sep();
        }
        return expect(token_type::rbrace, "'}' closing the graph block");
    }

    // The variable just consumed, without its '?': the name it has
    // everywhere but its binding position.
    ident bare_variable() const {
        ident v = prev_ident();
        v.text = v.text.substr(1);
        return v;
    }
    // '(' expr ')' after a `when` - a statement or a rule guard.
    expr_ptr parse_guard_expr() {
        if (!expect(token_type::lparen, "'('")) return nullptr;
        expr_ptr e = parse_expr();
        expect(token_type::rparen, "')'");
        return e;
    }

    // ── write side: a recursive write term ───────────────────────────────────

    // graph_write ::= IDENT '.' IDENT '=' write_value
    // write_value ::= number_lit | tag_mask | '(' expr ')'
    // Kept as a one-cell pattern whose `node` is the written node.
    bool parse_graph_write(pattern& p) {
        p.loc = loc();
        closing closer{*this, p.loc};
        p.node = {eat().text, prev_loc()};
        eat();   // '.'
        p.grid = {eat().text, prev_loc()};
        eat();   // '='
        expr_ptr v;
        if (at_number_lit()) {
            v = parse_number_lit();
        } else if (at(token_type::lparen)) {
            v = make_expr(expr_kind::paren);
            eat();
            v->args.push_back(parse_expr());
            if (!expect(token_type::rparen, "')'")) return false;
            close(v->loc);
        } else if (at(token_type::variable)) {
            error_at(peek(), "a graph write writes a value; write a variable's value as an "
                     "expression, (" + peek().text.substr(1) + ")");
            eat();
            return false;
        } else if (at(token_type::star)) {
            error_at(peek(), "a graph write writes a value; '*' writes nothing");
            eat();
            return false;
        } else if (at(token_type::ident) || at(token_type::bang) || at(token_type::dot)) {
            v = parse_tag_mask();
            if (!v) return false;
        } else {
            error_at(peek(), "expected the value of a graph write: an integer, a tag mask, "
                     "or a parenthesized expression");
            return false;
        }
        p.cells.emplace_back();
        p.cells[0].push_back(std::move(v));
        p.rows = p.cols = 1;
        return true;
    }

    // optional (weight=N) prefix - legal only on the items of an `any`: a
    // `{ any }` write item or a sub-rule of an `any` body. False on a syntax error.
    bool parse_weight(int& weight, bool allowed) {
        if (!(at(token_type::lparen) && peek(1).is(token_type::kw_weight))) return true;
        source_loc wl = loc();
        eat(); eat();   // '(' 'weight'
        if (!expect(token_type::equals, "'='")) return false;
        if (!expect(token_type::integer, "a weight")) return false;
        weight = (int)toks[pos - 1].int_val;
        if (!expect(token_type::rparen, "')'")) return false;
        if (!allowed)
            diags.error(file, wl.line, wl.col, wl.end_line, wl.end_col,
                        "(weight=N) is only allowed on '{ any }' items and on the "
                        "sub-rules of an 'any' body");
        return true;
    }

    bool parse_write_term(write_term& t, bool weight_allowed) {
        t.loc = loc();
        closing closer{*this, t.loc};

        if (!parse_weight(t.weight, weight_allowed)) return false;

        if (!at(token_type::lbrace)) {   // leaf
            t.what = write_term::kind::leaf;
            if (at_attr() && peek(3).is(token_type::equals)) return parse_graph_write(t.pat);
            return parse_pattern(t.pat);
        }

        source_loc bl = loc();
        eat();   // '{'
        bool is_any;
        if (accept(token_type::kw_all))      is_any = false;
        else if (accept(token_type::kw_any)) is_any = true;
        else {
            if (at(token_type::kw_ordered))   // 'ordered' is body-level only
                error_at(peek(), "'ordered' is a body-level combinator; it cannot "
                         "appear on the write side");
            else
                error_at(peek(), "expected 'all' or 'any' after '{' on the write side");
            recover_to(token_type::rbrace);
            return false;
        }
        t.what = is_any ? write_term::kind::any : write_term::kind::all;
        while (!at(token_type::rbrace) && !at_end()) {
            write_term item;
            if (!parse_write_term(item, /*weight_allowed=*/is_any)) {
                eat_bad();
                list_sep();
                continue;
            }
            t.items.push_back(std::move(item));
            list_sep();
        }
        expect(token_type::rbrace, "'}'");
        if (t.items.empty())
            diags.error(file, bl.line, bl.col, bl.end_line, bl.end_col, "empty combinator block");
        return !t.items.empty();
    }

    bool parse_pair(rule_pair& pr, bool weight_allowed = false) {
        pr.loc = loc();
        closing closer{*this, pr.loc};
        if (!parse_weight(pr.weight, weight_allowed)) return false;
        if (!parse_match_side(pr)) return false;
        if (!expect(token_type::arrow, "'=>'")) return false;
        if (!parse_write_term(pr.rhs, /*weight_allowed=*/false)) return false;
        if (at(token_type::kw_when)) {
            error_at(peek(), "a rule guard goes on the match side, before '=>'; "
                     "'when' after a write side guards nothing");
            eat();   // 'when'
            parse_guard_expr();
        }
        return true;
    }

    void parse_rule(ast_file& out) {
        rule_decl r;
        r.loc = loc();
        eat();   // 'rule'
        if (!expect(token_type::ident, "a rule name")) return;
        r.name = prev_ident();
        if (at(token_type::lparen) && !at_old_attrs()) {   // the signature
            r.has_signature = true;
            r.signature_loc = loc();
            eat();
            parse_signature(r.params);
            close(r.signature_loc);
        }
        if (parse_rule_rest(r)) out.rules.push_back(std::move(r));
    }

    // rule_attrs? '{' rule_body '}' - shared by named and inline rules
    bool parse_rule_rest(rule_decl& r) {
        closing closer{*this, r.loc};
        if (accept(token_type::lt)) parse_rule_attrs(r);
        else if (at_old_attrs()) parse_old_attrs(r);
        if (at(token_type::lparen) && !r.name.text.empty()) {
            error_at(peek(), "a rule's signature comes before its attributes: rule " +
                     r.name.text + "(...) <...> { ... }");
            recover_to(token_type::rparen);
        }
        if (!expect(token_type::lbrace, "'{'")) return false;

        // Body-level combinator: `rule r { all pair pair … }` — multiple
        // independent sub-rules; `ordered` makes declaration order a priority.
        // A single-pair body has no combinator.
        if (at(token_type::kw_all) || at(token_type::kw_any) ||
            at(token_type::kw_ordered)) {
            r.body = at(token_type::kw_all)     ? body_combinator::all
                   : at(token_type::kw_ordered) ? body_combinator::ordered
                                                : body_combinator::any;
            source_loc bl = loc();
            eat();
            while (!at(token_type::rbrace) && !at_end()) {
                rule_pair pr;
                if (!parse_pair(pr, r.body == body_combinator::any)) {
                    recover_to(token_type::rbrace);
                    break;
                }
                r.pairs.push_back(std::move(pr));
                list_sep();   // optional comma between pairs
            }
            if (r.pairs.empty())
                diags.error(file, bl.line, bl.col, bl.end_line, bl.end_col, "empty rule body");
        } else {
            rule_pair pr;
            if (!parse_pair(pr)) { recover_to(token_type::rbrace); return false; }
            r.pairs.push_back(std::move(pr));
        }
        expect(token_type::rbrace, "'}'");
        return true;
    }

    // ── program ──────────────────────────────────────────────────────────────

    bool at_mode() const {
        return at(token_type::kw_once) || at(token_type::kw_scatter) ||
               at(token_type::kw_everywhere) || at(token_type::kw_grow) ||
               at(token_type::kw_settle);
    }

    // Is the '(' at peek(off) closed by a ')' directly followed by '%'?
    bool paren_then_percent(int off) const {
        int depth = 0;
        for (;; ++off) {
            token const& t = peek(off);
            if (t.is(token_type::end)) return false;
            if (t.is(token_type::lparen)) ++depth;
            else if (t.is(token_type::rparen) && --depth == 0)
                return peek(off + 1).is(token_type::percent);
        }
    }

    // count         ::= '(' expr ')'                      (grow, settle)
    // scatter_count ::= expr | percent
    // percent       ::= (INTEGER | IDENT | '(' expr ')') '%'
    // The '%' binds to an atom only, so it always applies to the whole count:
    // `n * 2%` is an error, `(n * 2)%` a percentage.
    void parse_count(program_stmt& s, bool percent_ok) {
        eat();   // '('
        bool atom_percent =
            ((at(token_type::integer) || at(token_type::ident)) &&
             peek(1).is(token_type::percent)) ||
            (at(token_type::lparen) && paren_then_percent(0));
        s.count = parse_expr();
        if (at(token_type::percent)) {
            if (!percent_ok)
                error_at(peek(), "only 'scatter' takes a percentage");
            else if (!atom_percent)
                error_at(peek(), "'%' follows a number, a param name, or a parenthesized "
                         "expression; write '(...)%' for a computed percentage");
            else
                s.count_percent = true;
            eat();
        }
        expect(token_type::rparen, "')'");
    }

    // apply_stmt ::= mode target
    // mode   ::= 'once' | 'scatter' '(' scatter_count ')' | 'everywhere'
    //          | 'grow' ('(' expr ')')? | 'settle' ('(' expr ')')?
    // target ::= IDENT call_args? | rule_attrs? '{' rule_body '}'
    void parse_apply(program_stmt& s) {
        token const& m = eat();
        switch (m.type) {
        case token_type::kw_once:       s.mode = apply_mode::once;       break;
        case token_type::kw_scatter:    s.mode = apply_mode::scatter;    break;
        case token_type::kw_everywhere: s.mode = apply_mode::everywhere; break;
        case token_type::kw_grow:       s.mode = apply_mode::grow;       break;
        default:                        s.mode = apply_mode::settle;     break;
        }
        bool counted = s.mode == apply_mode::scatter || s.mode == apply_mode::grow ||
                       s.mode == apply_mode::settle;
        if (at(token_type::lparen) && !at_old_attrs()) {
            if (counted) {
                parse_count(s, s.mode == apply_mode::scatter);
            } else {
                error_at(peek(), "'" + m.text + "' takes no count" +
                         (s.mode == apply_mode::once ? "; use 'grow(N)' for N steps"
                                                     : "; use 'scatter(N)' for up to N applications"));
                recover_to(token_type::rparen);
            }
        } else if (s.mode == apply_mode::scatter) {
            error_at(peek(), "'scatter' takes a count, e.g. 'scatter(5)' or 'scatter(50%)'");
        }
        parse_target(s);
    }

    // place_stmt ::= 'place' '(' expr ',' expr ')' target
    // `place` is a mode only here, at a statement's start before '(' (no
    // operation has its name), so it stays free as a rule or tag name.
    bool at_place() const {
        return at(token_type::ident) && peek().text == "place" && peek(1).is(token_type::lparen);
    }
    void parse_place(program_stmt& s) {
        eat();   // place
        eat();   // '('
        s.mode = apply_mode::place;
        s.place_x = parse_expr();
        if (!accept(token_type::comma)) {
            error_at(peek(), "'place' takes the anchor's two coordinates, e.g. 'place(2, 5)'");
            recover_to(token_type::rparen);
        } else {
            s.place_y = parse_expr();
            if (at(token_type::comma)) {
                error_at(peek(), "'place' takes two coordinates, x and y; the rule follows the ')'");
                recover_to(token_type::rparen);
            } else {
                expect(token_type::rparen, "')'");
            }
        }
        parse_target(s);
    }

    // reset_stmt ::= 'reset' ( '(' expr ')' )?   - the guard is checked in sema (check 69)
    void parse_reset(program_stmt& s) {
        eat();   // reset
        s.what = program_stmt::kind::reset;
        if (accept(token_type::lparen)) {
            s.count = parse_expr();
            if (at(token_type::percent)) {
                error_at(peek(), "a reset's count is a number of retries; only 'scatter' takes a percentage");
                eat();
            }
            expect(token_type::rparen, "')'");
        }
    }

    void parse_target(program_stmt& s) {
        if (at(token_type::lbrace) || at(token_type::lt) || at_old_attrs()) {   // an inline rule
            auto r = std::make_unique<rule_decl>();
            r->loc = loc();
            r->name.loc = r->loc;
            if (parse_rule_rest(*r)) s.inline_rule = std::move(r);
            return;
        }
        if (expect(token_type::ident, "a rule or sequence name, or an inline rule '{ ... }'")) {
            s.rule_name = prev_ident();
            // the call's arguments: no statement begins with '(', so a '('
            // after the name is always its argument list
            if (at(token_type::lparen)) {
                s.has_args = true;
                eat();
                parse_args(s.args);
            }
        }
    }

    void parse_op_call(program_stmt& s) {
        s.what = program_stmt::kind::op_call;
        s.op_name = eat().text;   // IDENT
        if (!expect(token_type::lparen, "'('")) return;
        parse_args(s.op_args);
    }

    // After the '(': positional and named arguments, then the ')'. Order and
    // names are checked in sema.
    void parse_args(std::vector<op_arg>& out) {
        while (!at(token_type::rparen) && !at_end()) {
            op_arg a;
            a.loc = loc();
            // named argument: IDENT '=' value
            if (at(token_type::ident) && peek(1).is(token_type::equals)) {
                a.name = eat().text;
                eat();   // '='
            }
            a.value = parse_expr();
            close(a.loc);
            out.push_back(std::move(a));
            if (!accept(token_type::comma)) break;
        }
        expect(token_type::rparen, "')'");
    }

    // statement_list - the body of `program` and of every `sequence`.
    // `where` names the enclosing sequence for diagnostics ("" = program).
    void parse_statement_list(std::vector<program_stmt>& out, std::string const& where) {
        while (!at(token_type::rbrace) && !at_end()) {
            program_stmt s;
            s.loc = loc();
            if (at_mode()) {
                parse_apply(s);
            } else if (at_place()) {
                parse_place(s);
            } else if (at(token_type::kw_reset)) {
                parse_reset(s);
            } else if (at(token_type::ident) && peek(1).is(token_type::lparen)) {
                parse_op_call(s);
            } else {
                if (where.empty())
                    error_at(peek(), "expected a statement (a mode + rule, or an operation call)");
                else
                    error_at(peek(), "expected a statement in sequence '" + where +
                             "'; a rule is applied with a mode, by name or inline, "
                             "e.g. 'everywhere fill' or 'everywhere { g[.] => g[a] }'");
                // one diagnostic per bad line, not one per token
                skip_line(peek().line);
                continue;
            }
            // optional `when (expr)` guard
            if (accept(token_type::kw_when)) s.guard = parse_guard_expr();
            close(s.loc);
            out.push_back(std::move(s));
        }
    }

    // use_decl ::= 'use' STRING - only at the head of a file
    void parse_use(ast_file& out, bool after_decls) {
        source_loc l = loc();
        eat();   // 'use'
        if (after_decls)
            error_at(toks[pos - 1], "'use' declarations must come before all other "
                     "declarations of a file");
        if (!expect(token_type::string, "a module path in quotes, e.g. use \"schema.lvs\""))
            return;
        close(l);
        out.uses.push_back({l, toks[pos - 1].text});
    }

    // sequence_decl ::= 'sequence' IDENT signature? '{' statement_list '}'
    void parse_sequence(ast_file& out) {
        sequence_decl sq;
        sq.loc = loc();
        eat();   // 'sequence'
        if (!expect(token_type::ident, "a sequence name")) return;
        sq.name = prev_ident();
        if (at(token_type::lparen)) {   // the signature
            sq.has_signature = true;
            sq.signature_loc = loc();
            eat();
            parse_signature(sq.params);
            close(sq.signature_loc);
        }
        if (at(token_type::lt)) {
            error_at(peek(), "a sequence takes no attributes; write them on the rules it applies");
            recover_to(token_type::gt);
        }
        if (!expect(token_type::lbrace, "'{'")) return;
        parse_statement_list(sq.stmts, sq.name.text);
        expect(token_type::rbrace, "'}'");
        close(sq.loc);
        out.sequences.push_back(std::move(sq));
    }

    // ── recovery ─────────────────────────────────────────────────────────────

    void eat_bad() { if (!at_end()) eat(); }
    // Skip the rest of source line `line`, stopping at a '}' that may close
    // the enclosing block.
    void skip_line(int line) {
        while (!at_end() && !at(token_type::rbrace) && peek().line == line) eat();
    }
    void recover_to(token_type t) {
        while (!at(t) && !at_end()) eat();
        accept(t);
    }

    // ── entry ────────────────────────────────────────────────────────────────

    bool at_declaration() const {
        switch (peek().type) {
        case token_type::kw_use: case token_type::kw_tag: case token_type::kw_layers:
        case token_type::kw_params: case token_type::kw_rule: case token_type::kw_sequence:
            return true;
        default:
            return false;
        }
    }

    void run(ast_file& out) {
        bool after_decls = false;
        while (!at_end()) {
            if (at(token_type::kw_use)) {
                parse_use(out, after_decls);
                continue;
            }
            after_decls = true;
            switch (peek().type) {
            case token_type::kw_tag:      parse_tag(out);      break;
            case token_type::kw_layers:   parse_layers(out);   break;
            case token_type::kw_params:   parse_params(out);   break;
            case token_type::kw_rule:     parse_rule(out);     break;
            case token_type::kw_sequence: parse_sequence(out); break;
            default:
                // one diagnostic, then resume at the next declaration
                error_at(peek(), "expected a declaration (use, tag, layers, params, rule, sequence)");
                eat_bad();
                while (!at_end() && !at_declaration()) eat();
                break;
            }
        }
    }
};

}  // namespace

std::optional<ast_file> parse(std::string_view source, std::string_view file,
                              diagnostics& diags, int mod) {
    ast_file out;
    auto toks = lex(source, file, diags, &out.directive_comments);
    for (auto& d : out.directive_comments) d.mod = mod;
    parser p{toks, file, diags};
    p.mod = mod;
    p.run(out);
    return out;
}

}  // namespace ls
