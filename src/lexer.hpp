#pragma once
#include "ast.hpp"   // directive_comment
#include "diagnostic.hpp"
#include <string>
#include <string_view>
#include <vector>

namespace ls {

enum class token_type {
    ident, integer, string, newline, end, bad,
    variable,   // '?name', a pattern variable; text keeps the '?'
    // keywords; contextual names such as `symmetry` or `horizontal` lex as
    // ident and are matched by text in the parser
    kw_tag, kw_layers, kw_grid, kw_graph, kw_of, kw_number, kw_rule, kw_sequence,
    kw_all, kw_any, kw_ordered, kw_weight,
    kw_once, kw_scatter, kw_everywhere, kw_grow, kw_settle,   // modes
    kw_params, kw_where, kw_when, kw_is, kw_reset, kw_use,
    // punctuation
    lbrace, rbrace, lbracket, rbracket, lparen, rparen,
    comma, colon, equals, arrow, star, dot,
    percent,   // '%' closing a scatter percentage
    // expression operators
    plus, minus, slash, pipe, bang,
    eq_eq, bang_eq, lt, le, gt, ge, amp_amp, pipe_pipe,
};

// Reserved words - the kw_* block above.
inline bool is_keyword(token_type t) {
    return t >= token_type::kw_tag && t <= token_type::kw_use;
}
// Whether `text` lexes as a reserved word rather than a name.
bool is_keyword_text(std::string_view text);

struct token {
    token_type  type{token_type::end};
    std::string text;
    long long   int_val{0};
    int         line{1}, col{1};
    int         end_col{1};   // one past the token's last character (tokens are one line)

    bool is(token_type t) const { return type == t; }
};

// Tokenize the whole source. Newlines are tokens (row separators in pattern
// grids; the parser treats them as whitespace everywhere else); lex errors are reported and yield a `bad` token.
// The last token is always `end`. Comments are skipped; directive comments
// (Appendix B) are appended to `directives` when it is given.
std::vector<token> lex(std::string_view source, std::string_view file,
                       diagnostics& diags,
                       std::vector<directive_comment>* directives = nullptr);

}  // namespace ls
