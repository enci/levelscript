// Rule and sequence parameters (section 5.14): binding, evaluation order,
// instances, and entries.
#include "test_support.hpp"
#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <string>
#include <vector>

using ts::compile_result;
using ts::make;
using ts::show;

namespace {

std::string const decls =
    "tag geo { F, W, D }\n"
    "layers {\n    g: grid of geo\n    h: grid of geo\n    n: grid of number\n}\n";

std::string dump(ls::level const& lv) {
    std::string out;
    for (int l = 0; l < lv.layer_count(); ++l) out += show(lv, lv.layer_name(l)) + "|";
    return out;
}

// The two programs give byte-identical levels for seeds 1-20.
void same_levels(std::string const& a, std::string const& b) {
    auto ga = make(a), gb = make(b);
    REQUIRE(ga);
    REQUIRE(gb);
    for (uint64_t seed = 1; seed <= 20; ++seed) {
        INFO("seed " << seed);
        CHECK(dump(ga.generate(ga.sequence("main"), seed)) ==
              dump(gb.generate(gb.sequence("main"), seed)));
    }
}

}  // namespace

TEST_CASE("parameters: a parameterized rule runs as the rule its arguments spell out") {
    // bare cells, a union, a complement, and an expression cell: the same
    // candidates, the same draws
    auto body = [](std::string const& spread, std::string const& edge) {
        return "resize(7, 5)\n    scatter(4) { g[.] => g[F] }\n    grow(12) " + spread +
               "\n    everywhere " + edge + "\n";
    };
    same_levels(decls +
                "rule spread(?a: geo, ?b: geo) <rotation=all> { g[a .] where[* (random(0, 3) > 0)] => { any g[* a] g[* b] } }\n"
                "rule edge(?a: geo) { g[a !a] => { all g[* D|a] n[(1) (2)] } }\n"
                "sequence main {\n    " + body("spread(F, W)", "edge(F)") + "}\n",
                decls +
                "rule spread <rotation=all> { g[F .] where[* (random(0, 3) > 0)] => { any g[* F] g[* W] } }\n"
                "rule edge { g[F !F] => { all g[* D|F] n[(1) (2)] } }\n"
                "sequence main {\n    " + body("spread", "edge") + "}\n");
}

TEST_CASE("parameters: a value argument is evaluated once per application") {
    auto gen = make(decls + "rule put(?v: number) { n[.] => n[v] }\n"
                    "sequence main { resize(6, 1) everywhere put(random(1, 1000)) }\n");
    REQUIRE(gen);
    for (uint64_t seed = 1; seed <= 10; ++seed) {
        auto n = gen.generate(gen.sequence("main"), seed)["n"];
        for (int x = 1; x < 6; ++x) CHECK(n.at(x, 0) == n.at(0, 0));
    }
}

TEST_CASE("parameters: a default reads the parameters before it") {
    auto gen = make(decls + "rule put(?a: number = 2, ?b: number = a * 3) { n[.] => n[b] }\n"
                    "sequence main { resize(3, 1) once put once put(5) once put(b=1) }\n");
    REQUIRE(gen);
    auto lv = gen.generate(gen.sequence("main"), 1);
    std::vector<int> got;
    for (int x = 0; x < 3; ++x) got.push_back(lv["n"].at(x, 0));
    std::sort(got.begin(), got.end());
    CHECK(got == std::vector<int>{1, 6, 15});
}

TEST_CASE("parameters: an inline rule reads its sequence's parameters") {
    auto gen = make(decls + "sequence fill(?v: geo, ?k: number) {\n"
                    "    scatter(k) { g[.] => g[v] }\n}\n"
                    "sequence main { resize(4, 1) once fill(W, 3) once fill(D, 9) }\n");
    REQUIRE(gen);
    CHECK(show(gen.generate(gen.sequence("main"), 3), "g").find('.') == std::string::npos);
    std::string g = show(gen.generate(gen.sequence("main"), 3), "g");
    CHECK(std::count(g.begin(), g.end(), 'W') == 3);
    CHECK(std::count(g.begin(), g.end(), 'D') == 1);
}

TEST_CASE("parameters: calls with the same grids share one instance") {
    compile_result r(decls +
                     "rule copy(?a: grid of ?T, ?b: grid of T, ?v: T) { a[v] b[.] => b[v] }\n"
                     "sequence main { resize(1, 1)\n"
                     "    everywhere copy(g, h, F)\n"
                     "    everywhere copy(g, h, W)\n"
                     "    everywhere copy(h, g, F) }\n");
    REQUIRE(r.ok);
    auto const& st = r.prog.sequences[0].stmts;
    REQUIRE(st.size() == 4);   // resize, then the three calls
    CHECK(st[1].rule_id == st[2].rule_id);
    CHECK(st[1].rule_id != st[3].rule_id);
    CHECK(r.prog.rules[(size_t)st[1].rule_id].name == "copy");
    CHECK(r.prog.rules[0].pairs.empty());   // the declaration's own slot
}

TEST_CASE("parameters: a generic body is checked even when nothing calls it") {
    CHECK(compile_result(decls + "rule r(?s: grid of ?T, ?v: T) { s[v] => s[F] }\n"
                         "sequence main { resize(1, 1) }\n")
              .has_error("'F' is not a value of type variable 'T'"));
    CHECK(compile_result(decls + "rule r(?s: grid of ?T, ?v: T) { s[v] g[.] when (v == F) => s[v] }\n"
                         "sequence main { resize(1, 1) }\n")
              .has_error("compares"));
}

TEST_CASE("parameters: an entry takes its parameters' defaults") {
    auto gen = make(decls + "sequence main(?w: number = 3, ?t: number = w + 2) { resize(w, t) }\n");
    REQUIRE(gen);
    auto lv = gen.generate(gen.sequence("main"), 1);
    CHECK(lv.width() == 3);
    CHECK(lv.height() == 5);
}

TEST_CASE("parameters: an entry with a parameter without a default runs nothing") {
    std::vector<std::string> warnings;
    auto gen = ls::generator::compile(decls + "sequence main(?w: number) { resize(w, 2) }\n",
                                      "test", {}, [&](std::string const& w) { warnings.push_back(w); });
    REQUIRE(gen);
    auto lv = gen.generate(gen.sequence("main"), 1);
    CHECK(lv.width() == 0);
    REQUIRE(warnings.size() == 1);
    CHECK(warnings[0].find("cannot be an entry: its parameter 'w' has no default") != std::string::npos);
}

TEST_CASE("parameters: a written parameter forwarded by a sequence keeps its checks") {
    std::string rules = decls + "rule put(?v: geo) { g[.] => g[v|W] }\n"
                                "sequence fwd(?t: geo) { everywhere put(t) }\n";
    CHECK(compile_result(rules + "sequence main { resize(1, 1) once fwd(.) }\n")
              .has_error("'.' cannot be passed to parameter 't'"));
    CHECK(compile_result(rules + "sequence main { resize(1, 1) once fwd(!F) }\n")
              .has_error("tag complement '!' is not allowed on the write side"));
}
