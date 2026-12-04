// The `place(x, y)` mode (section 6.7) and the `clear(grid)` operation
// (section 6.15).
#include "test_support.hpp"
#include <catch2/catch_test_macros.hpp>
#include <set>
#include <string>
#include <vector>

using ts::compile_result;
using ts::make;
using ts::show;

namespace {

std::string const decls =
    "tag geo { A, B, C }\n"
    "layers {\n    g: grid of geo\n    h: grid of geo\n    n: grid of number\n    m: grid of number\n}\n";

std::string run(std::string const& body, uint64_t seed = 1, std::string const& grid = "g",
                std::vector<std::string>* warnings = nullptr) {
    auto gen = ls::generator::compile(decls + "sequence main {\n" + body + "\n}\n", "test", {},
                                      [&](std::string const& w) {
                                          if (warnings) warnings->push_back(w);
                                      });
    REQUIRE(gen);
    return show(gen.generate(gen.sequence("main"), seed), grid);
}

}  // namespace

TEST_CASE("place: the pattern's top-left cell sits at (x, y)") {
    CHECK(run("resize(4, 3) place(1, 1) { g[. .] => g[A B] }") == "..../.AB./....");
    CHECK(run("resize(4, 3) place(width - 1, height - 1) { g[.] => g[C] }") == "..../..../...C");
}

TEST_CASE("place: a rotated variant keeps its own top-left at the anchor") {
    // A at the centre; of the four turns of [A .], two have A at their top-left
    std::set<std::string> seen;
    for (uint64_t seed = 1; seed <= 30; ++seed)
        seen.insert(run("resize(3, 3) place(1, 1) { g[.] => g[A] }\n"
                        "place(1, 1) <rotation=all> { g[A .] => g[A B] }", seed));
    CHECK(seen == std::set<std::string>{".../.AB/...", ".../.A./.B."});
}

TEST_CASE("place: no match applies nothing, silently; outside the grid warns") {
    std::vector<std::string> w;
    CHECK(run("resize(3, 1) place(0, 0) { g[A] => g[B] }", 1, "g", &w) == "...");
    CHECK(run("resize(3, 1) place(2, 0) { g[. .] => g[B B] }", 1, "g", &w) == "...");   // does not fit
    CHECK(w.empty());
    CHECK(run("resize(3, 1) place(3, 0) { g[.] => g[B] }", 1, "g", &w) == "...");
    CHECK(run("resize(3, 1) place(0, -1) { g[.] => g[B] }", 1, "g", &w) == "...");
    REQUIRE(w.size() == 2);
    CHECK(w[0].find("place(3, 0) is outside the 3x1 grid; applying nothing") != std::string::npos);
    CHECK(w[1].find("place(0, -1) is outside") != std::string::npos);
}

TEST_CASE("place: random coordinates are drawn once, then tried") {
    std::set<std::string> seen;
    for (uint64_t seed = 1; seed <= 40; ++seed) {
        std::string n = run("resize(6, 1) place(random(0, 5), 0) { n[.] => n[1] }", seed, "n");
        CHECK(std::count(n.begin(), n.end(), '1') == 1);
        seen.insert(n);
    }
    CHECK(seen.size() == 6);
}

TEST_CASE("place: the pick is once's, among the candidates at the anchor") {
    for (uint64_t seed = 1; seed <= 10; ++seed) {
        CHECK(run("resize(2, 1) place(1, 0) { ordered g[.] => g[A]  g[.] => g[B] }", seed) == ".A");
        std::string any = run("resize(2, 1) place(0, 0) { any (weight=0) g[.] => g[A]  g[.] => g[B] }", seed);
        CHECK(any == "B.");
    }
}

TEST_CASE("place: draws only at its anchor, as once does where only one cell fits") {
    // Both stamp the row first (one draw each). Then the same rule runs at one
    // anchor: under place because it is the only cell tried, under once
    // because it is the only empty cell. If place tested other cells, the
    // random in its where cell would draw there, and m would differ.
    std::string rule = "{ n[.] where[(random(0, 1) >= 0)] => n[1] }";
    std::string after = "\n    everywhere { m[.] => m[(random(0, 999))] }";
    auto by_place = run("resize(6, 1) " + ts::stamp("n", {". . . . . ."}) + " place(3, 0) " + rule + after, 7, "m");
    auto by_once  = run("resize(6, 1) " + ts::stamp("n", {"2 2 2 . 2 2"}) + " once " + rule + after, 7, "m");
    CHECK(by_place == by_once);
}

TEST_CASE("place: a named rule with arguments, and a guard") {
    std::string r = "rule put(?k: geo) { g[.] => g[k] }\n";
    auto gen = make(decls + r + "sequence main { resize(3, 1) place(2, 0) put(C) place(0, 0) put(A) when (width > 5) }\n");
    REQUIRE(gen);
    CHECK(show(gen.generate(gen.sequence("main"), 1), "g") == "..C");
}

TEST_CASE("place: the name stays free outside a statement's start") {
    // a rule, a grid, and a tag value named place; `place(` begins the mode
    auto gen = make("tag geo { place, B }\nlayers { place: grid of geo }\n"
                    "rule place { place[.] => place[B] }\n"
                    "sequence main { resize(3, 1) place(1, 0) { place[.] => place[place] } everywhere place }\n");
    REQUIRE(gen);
    CHECK(show(gen.generate(gen.sequence("main"), 1), "place") == "BpB");
}

TEST_CASE("place: what it cannot apply to") {
    std::string graph = "tag geo { room }\nlayers { g: grid of geo\n map: graph of g(nodes=room) }\n";
    CHECK(compile_result(graph + "sequence main { resize(2, 2) place(0, 0) { map{?a} => a.g = room } }\n")
              .has_error("a graph rule has no anchor"));
    CHECK(compile_result(decls + "sequence s { once { g[.] => g[A] } }\n"
                         "sequence main { resize(2, 2) place(0, 0) s }\n")
              .has_error("'place' is not valid on sequence 's'"));
    compile_result grid_read(decls + "sequence main { resize(2, 2) place(g, 0) { g[.] => g[A] } }\n");
    CHECK(grid_read.has_error("grid 'g' cannot be read here"));
    CHECK(!grid_read.has_error("the x of 'place' must be a number"));   // one error, not two
    CHECK(compile_result(decls + "sequence main { resize(2, 2) place(0, A) { g[.] => g[A] } }\n")
              .has_error("the y of 'place' must be a number"));
}

TEST_CASE("clear: empties one grid and leaves the rest") {
    std::string body = "resize(3, 1) everywhere { g[.] h[.] n[.] => { all g[A] h[B] n[4] } }\n";
    CHECK(run(body + "clear(g)", 1, "g") == "...");
    CHECK(run(body + "clear(g)", 1, "h") == "BBB");
    CHECK(run(body + "clear(n)", 1, "n") == "...");
    CHECK(run(body + "clear(n)", 1, "g") == "AAA");
    // through a grid parameter
    auto gen = make(decls + "sequence wipe(?s: grid of geo) { clear(s) }\n"
                    "sequence main { " + body + " once wipe(h) }\n");
    REQUIRE(gen);
    auto lv = gen.generate(gen.sequence("main"), 1);
    CHECK(show(lv, "h") == "...");
    CHECK(show(lv, "g") == "AAA");
}

TEST_CASE("clear: takes one grid") {
    std::string graph = "tag geo { room }\nlayers { g: grid of geo\n map: graph of g(nodes=room) }\n";
    CHECK(compile_result(graph + "sequence main { clear(map) }\n").has_error("is a graph layer"));
    CHECK(compile_result(decls + "sequence main { clear() }\n").has_error("requires argument 'grid'"));
    CHECK(compile_result(decls + "sequence main { clear(g, h) }\n").has_error("too many positional"));
    CHECK(compile_result(decls + "sequence main { clear(3) }\n").has_error("expects a grid name"));
}
