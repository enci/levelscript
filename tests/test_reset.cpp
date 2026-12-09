// The `reset` statement (section 6.10): generate-and-test inside one seed.
// When its guard holds, the stack returns to the state its iteration began
// with and the body runs again; the PRNG runs on.
#include "test_support.hpp"
#include <catch2/catch_test_macros.hpp>
#include <set>
#include <string>
#include <vector>

using ts::compile_result;
using ts::show;

namespace {

std::string const decls =
    "tag geo { A, B, C }\n"
    "layers {\n    g: grid of geo\n    n: grid of number\n}\n";

ls::generator compile(std::string const& rest, std::vector<std::string>* warnings = nullptr) {
    auto gen = ls::generator::compile(decls + rest, "test", {}, [=](std::string const& w) {
        if (warnings) warnings->push_back(w);
    });
    INFO(gen.error());
    REQUIRE(gen);
    return gen;
}

// The entry `main` with `body`, generated at `seed`.
ls::level run(std::string const& body, uint64_t seed = 1, std::vector<std::string>* warnings = nullptr,
              std::string const& more = "") {
    auto gen = compile(more + "sequence main {\n" + body + "\n}\n", warnings);
    return gen.generate(gen.sequence("main"), seed);
}

bool levels_equal(ls::level const& a, ls::level const& b) {
    if (a.width() != b.width() || a.height() != b.height() ||
        a.layer_count() != b.layer_count())
        return false;
    for (int l = 0; l < a.layer_count(); ++l) {
        ls::grid ga = a.layer(l), gb = b.layer(l);
        for (int y = 0; y < a.height(); ++y)
            for (int x = 0; x < a.width(); ++x)
                if (ga.is_empty(x, y) != gb.is_empty(x, y) || ga.at(x, y) != gb.at(x, y))
                    return false;
    }
    return true;
}

// Byte-identical levels for seeds 1-20.
void check_equivalent(std::string const& a, std::string const& b) {
    auto ga = compile(a), gb = compile(b);
    for (uint64_t seed = 1; seed <= 20; ++seed) {
        INFO("seed " << seed);
        CHECK(levels_equal(ga.generate(ga.sequence("main"), seed),
                           gb.generate(gb.sequence("main"), seed)));
    }
}

int count_warnings(std::vector<std::string> const& w, std::string const& needle) {
    int n = 0;
    for (auto const& s : w) n += s.find(needle) != std::string::npos;
    return n;
}

}  // namespace

// ── syntax and checks ────────────────────────────────────────────────────────

TEST_CASE("reset: parses with and without a count; the guard is required (check 69)") {
    CHECK(compile_result(decls + "sequence main { resize(2, 2) reset when (width > 1) }").ok);
    CHECK(compile_result(decls + "sequence main { resize(2, 2) reset(20) when (count(n[1]) < 2) }").ok);
    CHECK(compile_result(decls + "sequence main { reset(width * 2) when (width > 1) }").ok);

    compile_result bare(decls + "sequence main { resize(2, 2) reset(3) }");
    CHECK_FALSE(bare.ok);
    CHECK(bare.has_error("'reset' needs a 'when' guard"));
    CHECK_FALSE(compile_result(decls + "sequence main { reset }").ok);
}

TEST_CASE("reset: its count is a statement-scope number (check 21)") {
    CHECK(compile_result(decls + "sequence main { reset(width > 1) when (width > 1) }")
              .has_error("the count of 'reset' must be a number"));
    CHECK_FALSE(compile_result(decls + "sequence main { reset(x) when (width > 1) }").ok);
    CHECK_FALSE(compile_result(decls + "sequence main { reset(50%) when (width > 1) }").ok);
}

TEST_CASE("reset: the keyword is reserved") {
    CHECK_FALSE(compile_result("tag geo { reset }\nlayers { g: grid of geo }\nsequence main { }").ok);
    CHECK_FALSE(compile_result(decls + "rule reset { g[.] => g[A] }\nsequence main { }").ok);
}

// ── semantics ────────────────────────────────────────────────────────────────

TEST_CASE("reset: retries until its guard is false") {
    // each attempt draws a new digit; only a 7 gets past the reset
    std::string body = "resize(1, 1)\n"
                       "place(0, 0) { n[.] => n[(random(0, 9))] }\n"
                       "reset when (count(n[7]) == 0)";
    for (uint64_t seed = 1; seed <= 20; ++seed) {
        INFO("seed " << seed);
        CHECK(show(run(body, seed), "n") == "7");
    }
}

TEST_CASE("reset: N retries per iteration, then passed with a warning") {
    std::vector<std::string> w;
    std::string body = "resize(1, 1)\n"
                       "place(0, 0) { n[.] => n[(random(0, 9))] }\n"
                       "reset(3) when (count(n[100]) == 0)\n"   // never satisfied
                       "everywhere { g[.] => g[A] }";           // runs after the last attempt
    auto lv = run(body, 1, &w);
    CHECK(show(lv, "g") == "A");
    CHECK(show(lv, "n") != ".");   // the last attempt's draw is kept
    REQUIRE(w.size() == 1);
    CHECK(w[0].find("reset(3) has used its 3 retries in this iteration") != std::string::npos);
    CHECK(w[0].find("continuing with the last attempt") != std::string::npos);

    // the stack shows each attempt; a fired reset is a step
    auto gen = compile("sequence main {\n" + body + "\n}\n");
    auto r = gen.run(gen.sequence("main"), 1, ls::step_mode::statement, ls::observe::on);
    std::set<int> attempts;
    while (r.step()) attempts.insert(r.stmt_stack().back().attempt);
    CHECK(attempts == std::set<int>{0, 1, 2, 3});
}

TEST_CASE("reset: a count of 0, or below, never fires") {
    std::vector<std::string> w;
    CHECK(show(run("resize(2, 1) everywhere { g[.] => g[A] } reset(0) when (width > 0)", 1, &w),
               "g") == "AA");
    CHECK(count_warnings(w, "reset(0) has used its 0 retries") == 1);
    w.clear();
    run("resize(2, 1) reset(-2) when (width > 0)", 1, &w);
    CHECK(count_warnings(w, "below 0") == 1);
    CHECK(count_warnings(w, "reset(0) has used its 0 retries") == 1);
}

TEST_CASE("reset: a false guard passes, and the body continues") {
    std::vector<std::string> w;
    CHECK(show(run("resize(2, 1) reset(5) when (width > 9) everywhere { g[.] => g[B] }", 1, &w),
               "g") == "BB");
    CHECK(w.empty());
}

TEST_CASE("reset: in the entry, restarts from the empty stack, dimensions included") {
    std::vector<std::string> w;
    // were the dimensions kept, each attempt would grow the grid by one
    auto lv = run("resize(width + 1, 1)\n"
                  "reset(2) when (width > 0)",
                  1, &w);
    CHECK(lv.width() == 1);
    CHECK(lv.height() == 1);
    CHECK(w.size() == 1);
}

TEST_CASE("reset: restores every layer to the iteration's start") {
    // one write per layer per attempt: without the restore, five attempts
    // would fill all three cells of each
    std::string more = "sequence fill {\n"
                       "    once { g[A] => g[B] }\n"
                       "    once { n[.] => n[3] }\n"
                       "    reset(4) when (count(g[B]) > 0)\n"
                       "}\n";
    // the outer statements before `once fill` are not undone, the inner ones are
    std::vector<std::string> w;
    auto lv = run("resize(3, 1)\n"
                  "everywhere { g[.] => g[A] }\n"
                  "once fill",
                  1, &w, more);
    int b = 0, three = 0;
    for (char c : show(lv, "g")) { b += c == 'B'; CHECK(c != '.'); }
    for (char c : show(lv, "n")) three += c == '3';
    CHECK(b == 1);       // the last attempt's write, over the kept A's
    CHECK(three == 1);
    CHECK(w.size() == 1);
}

TEST_CASE("reset: acts on the innermost sequence") {
    std::vector<std::string> w;
    std::string more = "sequence inner {\n"
                       "    once { n[.] => n[1] }\n"
                       "    reset(2) when (count(n[1]) > 1)\n"   // only the outer write is kept
                       "}\n";
    auto lv = run("resize(3, 1)\n"
                  "place(0, 0) { n[.] => n[1] }\n"
                  "once inner",
                  1, &w, more);
    CHECK(show(lv, "n").size() == 3);
    int ones = 0;
    for (char c : show(lv, "n")) ones += c == '1';
    CHECK(ones == 2);   // the outer write and the last attempt's
    CHECK(w.size() == 1);
}

TEST_CASE("reset: the PRNG is not rewound; failed attempts only consume draws") {
    // one fired reset is the same draws as running the body twice from the start
    check_equivalent(
        "sequence main {\n"
        "    resize(1, 1)\n"
        "    place(0, 0) { n[.] => n[(random(0, 999))] }\n"
        "    reset(1) when (width > 0)\n"
        "}\n",
        "sequence main {\n"
        "    resize(1, 1)\n"
        "    place(0, 0) { n[.] => n[(random(0, 999))] }\n"
        "    clear(n)\n"
        "    place(0, 0) { n[.] => n[(random(0, 999))] }\n"
        "}\n");
    // and the attempts differ: across seeds the value is not always the first draw
    int differ = 0;
    for (uint64_t seed = 1; seed <= 20; ++seed) {
        auto a = run("resize(1, 1) place(0, 0) { n[.] => n[(random(0, 999))] }", seed);
        auto b = run("resize(1, 1) place(0, 0) { n[.] => n[(random(0, 999))] }\n"
                     "reset(1) when (width > 0)", seed);
        differ += !levels_equal(a, b);
    }
    CHECK(differ > 15);
}

TEST_CASE("reset: a sequence's arguments are evaluated once per application") {
    std::string decl = "sequence put(?k: number) {\n"
                       "    resize(1, 1)\n"
                       "    place(0, 0) { n[.] => n[(k)] }\n"
                       "    %RESET%\n"
                       "}\n";
    auto with = [&](std::string const& reset) {
        std::string d = decl;
        d.replace(d.find("%RESET%"), 7, reset);
        return d;
    };
    // every attempt sees the k drawn when `put` was applied
    check_equivalent(with("reset(3) when (width > 0)") + "sequence main { once put(k=random(0, 999)) }\n",
                     with("") + "sequence main { once put(k=random(0, 999)) }\n");
}

TEST_CASE("reset: a retry is not an iteration of settle(N)") {
    std::vector<std::string> w;
    std::string more = "sequence step {\n"
                       "    once { n[.] => n[1] }\n"
                       "    reset(1) when (count(n[1]) > 0)\n"   // fires once per iteration
                       "}\n";
    std::string body = "resize(3, 1)\nsettle(2) step";
    auto lv = run(body, 1, &w, more);
    int ones = 0;
    for (char c : show(lv, "n")) ones += c == '1';
    CHECK(ones == 2);    // two iterations, each keeping one write
    CHECK(w.size() == 2);   // each iteration has its own retries

    auto gen = compile(more + "sequence main {\n" + body + "\n}\n");
    auto r = gen.run(gen.sequence("main"), 1, ls::step_mode::statement, ls::observe::on);
    int max_it = -1, max_attempt = -1;
    while (r.step()) {
        auto st = r.stmt_stack();
        if (st.size() < 2) continue;
        max_it = std::max(max_it, st[1].iteration);
        max_attempt = std::max(max_attempt, st[1].attempt);
    }
    CHECK(max_it == 1);        // 2 iterations
    CHECK(max_attempt == 1);   // the tally restarts with each iteration
}

TEST_CASE("reset: only the completed attempt is judged for stability") {
    // settle runs `grow1` until an iteration changes nothing; a reset that
    // fires when the stack is full makes the last attempt write nothing
    std::string more = "sequence grow1 {\n"
                       "    once { g[.] => g[A] }\n"
                       "    reset(1) when (count(g[A]) == 3)\n"
                       "}\n";
    std::vector<std::string> w;
    auto lv = run("resize(3, 1)\nsettle grow1", 1, &w, more);
    CHECK(show(lv, "g") == "AAA");
}
