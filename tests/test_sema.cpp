#include "test_support.hpp"
#include <catch2/catch_test_macros.hpp>

using ts::compile_result;

static const std::string prelude = R"(
tag geo { wall, floor }
layers {
    level: grid of geo
    tiles: grid of number
}
)";

TEST_CASE("sema: skeleton compiles into tables") {
    compile_result r(prelude + R"(
rule fill { level[.] => level[floor] }
sequence main { resize(4, 3)  everywhere fill }
)");
    INFO(r.diags.format_all());
    REQUIRE(r.ok);
    CHECK(r.prog.layer_id("level") == 0);
    CHECK(r.prog.layer_id("tiles") == 1);
    CHECK(r.prog.layers[1].tag_id == -1);
    CHECK(r.prog.value_id(0, "floor") == 1);
    REQUIRE(r.prog.rules.size() == 1);
    REQUIRE(r.prog.sequences.size() == 1);
    REQUIRE(r.prog.sequences[0].stmts.size() == 2);
}

TEST_CASE("sema: duplicate declarations") {
    // checks 39, 42
    CHECK(compile_result("tag a { x }\ntag a { y }\nsequence main { }").has_error("duplicate tag"));
    CHECK(compile_result("tag a { x, x }\nsequence main { }").has_error("duplicate tag value"));
    CHECK(compile_result(prelude +
        "rule r { level[.] => level[wall] }\nrule r { level[.] => level[wall] }\nsequence main { }")
        .has_error("duplicate rule"));
}

TEST_CASE("sema: unknown references") {
    // checks 6, 8
    CHECK(compile_result("layers { g: grid of nope }\nsequence main { }")
          .has_error("undeclared tag"));
    CHECK(compile_result(prelude + "rule r { nope[.] => nope[.] }\nsequence main { }")
          .has_error("undeclared grid"));
    CHECK(compile_result(prelude + "rule r { level[lava] => level[wall] }\nsequence main { }")
          .has_error("unknown tag value"));
    CHECK(compile_result(prelude + "rule r { level[.] => level[wall] }\nsequence main { everywhere nope }")
          .has_error("undeclared rule"));
}

TEST_CASE("sema: cell/grid type mismatches") {
    // check 14
    CHECK(compile_result(prelude + "rule r { level[3] => level[wall] }\nsequence main { }")
          .has_error("integer cell in a tag grid"));
    CHECK(compile_result(prelude + "rule r { tiles[wall] => tiles[1] }\nsequence main { }")
          .has_error("number' grid cell"));
}

TEST_CASE("sema: shape mismatch") {
    // check 3: patterns that are not 1x1 agree; a 1x1 pattern is uplifted
    CHECK(compile_result(prelude + "rule r { level[. .] => level[wall wall wall] }\nsequence main { }")
          .has_error("dimension mismatch"));
    compile_result up(prelude + "rule r { level[. .] => level[wall] }\nsequence main { }");
    INFO(up.diags.format_all());
    REQUIRE(up.ok);
    auto const& rhs = up.prog.rules[0].pairs[0].rhs.pattern;
    CHECK((rhs.rows == 1 && rhs.cols == 2));   // the write covers the pair
}

TEST_CASE("sema: inconsistent row widths") {
    // check 1
    compile_result r(prelude + R"(
rule r {
    level[
        . .
        . ]
    =>
    level[
        wall wall
        wall ]
}
sequence main { }
)");
    CHECK(r.has_error("inconsistent row widths"));
}

TEST_CASE("sema: operation table") {
    // checks 32, 34
    CHECK(compile_result(prelude + "sequence main { warp(3, 3) }").has_error("unknown operation"));
    CHECK(compile_result(prelude + "sequence main { resize(3) }").has_error("requires argument 'h'"));
    // out-of-range values are handled at run time
    CHECK(compile_result(prelude + "sequence main { resize(0, 5) }").ok);
}

TEST_CASE("sema: a zero count compiles, it applies nothing") {
    for (char const* stmt : {"scatter(0) r", "scatter(0%) r", "grow(0) r", "settle(0) r"}) {
        INFO(stmt);
        CHECK(compile_result(prelude + "rule r { level[.] => level[wall] }\nsequence main { " +
                             stmt + " }").ok);
    }
}

// -- step 2: write trees, attributes, variant expansion --

TEST_CASE("sema: same-grid simultaneous write in { all } is rejected") {
    // check 31
    CHECK(compile_result(prelude + R"(
rule r {
    level[.]
    =>
    { all
      level[wall]
      level[floor]
    }
}
sequence main { }
)").has_error("written twice at the same cell"));
}

TEST_CASE("sema: different grids at one cell in { all } are fine") {
    compile_result r(prelude + R"(
rule r {
    level[.]
    =>
    { all
      level[wall]
      tiles[1]
    }
}
sequence main { }
)");
    INFO(r.diags.format_all());
    CHECK(r.ok);
}

TEST_CASE("sema: nested write leaf shape mismatch is rejected") {
    // check 3
    CHECK(compile_result(prelude + R"(
rule r {
    level[. .]
    =>
    { any
      level[wall wall]
      level[floor floor floor]
    }
}
sequence main { }
)").has_error("dimension mismatch"));
}

TEST_CASE("sema: invalid attribute values") {
    // check 18
    CHECK(compile_result(prelude +
        "rule r<symmetry=diagonal> { level[.] => level[wall] }\nsequence main { }")
        .has_error("invalid symmetry 'diagonal'"));
    CHECK(compile_result(prelude +
        "rule r<rotation=45> { level[.] => level[wall] }\nsequence main { }")
        .has_error("invalid rotation angle"));
}

static const std::string quad = R"(
tag t4 { a, b, c, d }
layers { q: grid of t4 }
)";

TEST_CASE("sema: variant expansion counts") {
    SECTION("rotation=all on an asymmetric 1x2 gives 4 variants") {
        compile_result r(prelude +
            "rule r<rotation=all> { level[wall floor] => level[floor wall] }\nsequence main { }");
        REQUIRE(r.ok);
        CHECK(r.prog.rules[0].pairs.size() == 4);
    }
    SECTION("symmetry=all on a 1x2 gives 2 (vertical flip is identity)") {
        compile_result r(prelude +
            "rule r<symmetry=all> { level[wall floor] => level[floor wall] }\nsequence main { }");
        REQUIRE(r.ok);
        CHECK(r.prog.rules[0].pairs.size() == 2);
    }
    SECTION("symmetry=all + rotation=180 dedups the both-axis/180 coincidence") {
        compile_result r(quad + R"(
rule r<symmetry=all, rotation=180> {
    q[
        a b
        c d ]
    =>
    q[
        d c
        b a ]
}
sequence main { }
)");
        REQUIRE(r.ok);
        CHECK(r.prog.rules[0].pairs.size() == 4);
    }
    SECTION("symmetry=all + rotation=all is the 8-variant D4") {
        compile_result r(quad + R"(
rule r<symmetry=all, rotation=all> {
    q[
        a b
        c d ]
    =>
    q[
        d c
        b a ]
}
sequence main { }
)");
        REQUIRE(r.ok);
        CHECK(r.prog.rules[0].pairs.size() == 8);
    }
    SECTION("a symmetric pattern collapses to 1 variant") {
        compile_result r(prelude +
            "rule r<symmetry=all, rotation=all> { level[wall] => level[floor] }\nsequence main { }");
        REQUIRE(r.ok);
        CHECK(r.prog.rules[0].pairs.size() == 1);
    }
}

TEST_CASE("sema: sub-rule indices survive expansion") {
    compile_result r(prelude + R"(
rule fill_geo { all
    level[wall]  => tiles[2]
    level[floor] => tiles[1]
}
sequence main { }
)");
    REQUIRE(r.ok);
    REQUIRE(r.prog.rules[0].pairs.size() == 2);
    CHECK(r.prog.rules[0].pairs[0].sub_rule_idx == 0);
    CHECK(r.prog.rules[0].pairs[1].sub_rule_idx == 1);
}

// -- step 3: modes, counts, reductivity --

static const std::string rfill =
    "rule fill { level[.] => level[floor] }\n";

TEST_CASE("sema: modes and counts, out-of-range counts are run-time warnings") {
    compile_result ok(prelude + rfill + R"(
sequence main {
    resize(4, 4)
    scatter(101%) fill
    scatter(0) fill
    grow(-1) fill
    settle(3) fill
    grow fill
    scatter(100%) fill
    scatter(3) fill
    grow(2) fill
    once fill
    everywhere fill
    settle fill
}
)");
    INFO(ok.diags.format_all());
    CHECK(ok.ok);
}

TEST_CASE("sema: counts read params and dimensions and are numbers") {
    // check 21
    std::string params = "params { n: number = 4 }\n";
    for (char const* stmt : {"scatter(tiles) fill", "grow(x) fill", "scatter((y)%) fill"}) {
        INFO(stmt);
        CHECK(compile_result(prelude + params + rfill + "sequence main { " + stmt + " }")
              .has_error("cannot be read here"));
    }
    for (char const* stmt : {"settle(width - 1) fill", "scatter((height)%) fill",
                             "scatter(n + width) fill"}) {
        INFO(stmt);
        compile_result ok(prelude + params + rfill + "sequence main { " + stmt + " }");
        INFO(ok.diags.format_all());
        CHECK(ok.ok);
    }
    CHECK(compile_result(prelude + params + rfill + "sequence main { scatter(n > 2) fill }")
          .has_error("a count must be a number"));
    CHECK(compile_result(prelude + params + rfill + "sequence main { grow(floor) fill }")
          .has_error("a count must be a number"));
    compile_result ok(prelude + params + rfill + R"(
sequence main {
    resize(4, 4)
    scatter(n * 2) fill
    scatter(n%) fill
    scatter((n * 50)%) fill
    grow(random(1, n)) fill
    settle(n - 10) fill
    scatter(-1) fill
    scatter((0 - n)%) fill
}
)");
    INFO(ok.diags.format_all());
    CHECK(ok.ok);   // computed values are clamped at run time, never errors
}

static bool has_warning(compile_result const& r, std::string const& needle) {
    for (auto const& d : r.diags.all)
        if (!d.is_error && d.message.find(needle) != std::string::npos)
            return true;
    return false;
}

TEST_CASE("sema: reductivity warning for a self-sustaining fixpoint") {
    // The write never touches the matched cell ??? the anchor re-matches forever.
    compile_result bad(prelude + R"(
rule mark { level[floor] => tiles[1] }
sequence main { grow mark }
)");
    REQUIRE(bad.ok);   // a warning, not an error
    CHECK(has_warning(bad, "may never terminate"));

    // The write invalidates its own match ??? reductive, no warning.
    compile_result good(prelude + rfill +
        "sequence main { grow fill }");
    REQUIRE(good.ok);
    CHECK(!has_warning(good, "may never terminate"));

    // Bounded counts never warn, even for the self-sustaining rule.
    compile_result bounded(prelude + R"(
rule mark { level[floor] => tiles[1] }
sequence main { grow(5) mark }
)");
    REQUIRE(bounded.ok);
    CHECK(!has_warning(bounded, "may never terminate"));
}

// -- step 4: expression types, scopes, params, named masks --

static const std::string rprog = "sequence main { }\n";

TEST_CASE("sema: expression type errors") {
    // checks 6, 14
    CHECK(compile_result(prelude + "rule r { level[ (wall + 1) ] => level[floor] }\n" + rprog)
          .has_error("arithmetic operator requires numeric"));
    CHECK(compile_result(prelude + "rule r { level[ (wall == 1) ] => level[floor] }\n" + rprog)
          .has_error("require two numbers, two tag values, or two nodes"));
    CHECK(compile_result(prelude + "rule r { tiles[ (wall) ] => tiles[1] }\n" + rprog)
          .has_error("must evaluate to a number"));
    CHECK(compile_result(prelude + "rule r { level[ (tiles > 5) ] => level[floor] }\n" + rprog)
          .has_error("must evaluate to a tag value"));
    CHECK(compile_result(prelude + "rule r { level[ (. == .) ] => level[floor] }\n" + rprog)
          .has_error("no inferable type"));
    CHECK(compile_result(prelude + "rule r { level[ (nope + 1) ] => level[floor] }\n" + rprog)
          .has_error("'nope' is not bound in this pair"));
}

TEST_CASE("sema: built-in calls") {
    // checks 16, 19, 20
    CHECK(compile_result(prelude + "rule r { tiles[ (warp(1)) ] => tiles[1] }\n" + rprog)
          .has_error("unknown function 'warp'"));
    CHECK(compile_result(prelude + "rule r { tiles[ (min(1)) ] => tiles[1] }\n" + rprog)
          .has_error("takes 2 argument(s)"));
    CHECK(compile_result(prelude + "rule r { tiles[ (if(1, 2, 3)) ] => tiles[1] }\n" + rprog)
          .has_error("condition must be boolean"));
    CHECK(compile_result(prelude +
          "rule r { tiles[ (if(tiles > 0, 1, wall)) ] => tiles[1] }\n" + rprog)
          .has_error("branches must have the same type"));
    CHECK(compile_result(prelude + "rule r { tiles[ (mod(7)) ] => tiles[1] }\n" + rprog)
          .has_error("takes 2 argument(s)"));
    CHECK(compile_result(prelude + "rule r { tiles[ (mod(wall, 2)) ] => tiles[1] }\n" + rprog)
          .has_error("'mod' requires number arguments"));
    CHECK(compile_result(prelude + "rule r { where[ (mod(x, 8) == 0) ] => tiles[1] }\n" + rprog).ok);
    compile_result ok(prelude +
        "rule r { tiles[ (clamp(random(0, 9), 1, abs(-5))) ] => tiles[ (max(tiles, 1)) ] }\n" + rprog);
    INFO(ok.diags.format_all());
    CHECK(ok.ok);
}

TEST_CASE("sema: where discipline") {
    // checks 11, 14
    CHECK(compile_result(prelude + "rule r { level[.] => where[ (x == 0) ] }\n" + rprog)
          .has_error("cannot appear on the write side"));
    CHECK(compile_result(prelude + R"(
rule r {
    level[.]
    where[ (x + 1) ]
    =>
    level[floor]
}
)" + rprog).has_error("must evaluate to a boolean"));
}

TEST_CASE("sema: complement is match-side only") {
    // check 15
    CHECK(compile_result(prelude + "rule r { level[wall] => level[!wall] }\n" + rprog)
          .has_error("not allowed on the write side"));
}

TEST_CASE("sema: param scopes") {
    // checks 12, 23, 26, 27
    // input param without a default
    CHECK(compile_result("params { d: number }\n" + rprog)
          .has_error("must have a default"));
    // derived params read earlier params only
    CHECK(compile_result("params { a = b * 2\n b: number = 1 }\n" + rprog)
          .has_error("referenced before it is declared"));
    // no grids, no position at param scope
    CHECK(compile_result(prelude + "params { a = level + 1 }\n" + rprog)
          .has_error("cannot be read here"));
    CHECK(compile_result("params { a = x + 1 }\n" + rprog)
          .has_error("cannot be read here"));
    // reserved / collision names
    CHECK(compile_result("params { width: number = 3 }\n" + rprog)
          .has_error("reserved expression identifier"));
    CHECK(compile_result(prelude + "params { level: number = 3 }\n" + rprog)
          .has_error("collides with a grid"));
    // valid: defaults may use earlier params and random
    compile_result ok("params { a: number = 2\n b: number = random(0, a)\n c = a + b }\n" + rprog);
    INFO(ok.diags.format_all());
    CHECK(ok.ok);
}

TEST_CASE("sema: when guard discipline") {
    // check 22
    std::string pre = prelude + rfill + "params { d: number = 0 }\n";
    CHECK(compile_result(prelude + rfill +
          "params { d: number = 0 }\nsequence main { everywhere fill when (d + 1) }")
          .has_error("must be a boolean expression"));
    CHECK(compile_result(prelude + rfill +
          "sequence main { everywhere fill when ((level == floor)) }")
          .has_error("cannot be read here"));
    CHECK(compile_result(prelude + rfill +
          "sequence main { everywhere fill when (x > 0) }")
          .has_error("cannot be read here"));
    compile_result ok(pre + "sequence main { everywhere fill when (width > d && height > 1) }");
    INFO(ok.diags.format_all());
    CHECK(ok.ok);
}

TEST_CASE("sema: named masks") {
    // check 25
    compile_result ok(R"(
tag geo { wall, door, floor, blocker = wall | door, solid = blocker | floor }
layers { level: grid of geo }
rule r { level[blocker] => level[floor] }
sequence main { }
)");
    INFO(ok.diags.format_all());
    REQUIRE(ok.ok);
    CHECK(ok.prog.mask_of(0, "blocker") == (ls::tag_bit(0) | ls::tag_bit(1)));
    CHECK(ok.prog.mask_of(0, "solid") ==
          (ls::tag_bit(0) | ls::tag_bit(1) | ls::tag_bit(2)));
    // the rule's LHS cell carries the named mask
    CHECK(ok.prog.rules[0].pairs[0].lhs[0].at(0, 0).val == (ls::tag_bit(0) | ls::tag_bit(1)));

    CHECK(compile_result("tag geo { wall, b = nope }\n" + rprog)
          .has_error("not a value or earlier named mask"));
    CHECK(compile_result("tag geo { wall, b = c, c = wall }\n" + rprog)
          .has_error("not a value or earlier named mask"));   // forward reference
    CHECK(compile_result("tag geo { wall, wall = wall }\n" + rprog)
          .has_error("redeclares"));
}

// -- step 5: operation table binding, kinds, path --

static const std::string path_pre = R"(
tag algo { door, exit, road }
layers {
    algo:  grid of algo
    tiles: grid of number
}
)";

TEST_CASE("sema: operation argument binding") {
    // checks 33, 34
    // positional may also be supplied by name; named-only rejects positional
    compile_result named_ok(prelude + "sequence main { resize(w=4, h=3) }");
    INFO(named_ok.diags.format_all());
    CHECK(named_ok.ok);
    CHECK(compile_result(prelude + "sequence main { resize(4, w=3) }")
          .has_error("supplied twice"));
    CHECK(compile_result(prelude + "sequence main { resize(w=4, 3) }")
          .has_error("positional argument after a named argument"));
    CHECK(compile_result(prelude + "sequence main { resize(4, 3, 2) }")
          .has_error("too many positional arguments"));
    CHECK(compile_result(prelude + "sequence main { resize(4, depth=3) }")
          .has_error("unknown parameter 'depth'"));
    CHECK(compile_result(prelude + "sequence main { trim(3) }")
          .has_error("takes no arguments"));
    CHECK(compile_result(path_pre + "sequence main { path(door, exit) }")
          .has_error("named-only"));
    CHECK(compile_result(path_pre + "sequence main { path(from=door, to=exit, into=algo) }")
          .has_error("requires argument 'write='"));
}

TEST_CASE("sema: operation argument kinds and constraints") {
    // checks 21, 35
    CHECK(compile_result(prelude + "sequence main { mirror(diagonal) }")
          .has_error("invalid mirror axis"));
    CHECK(compile_result(prelude + "sequence main { mirror(3) }")
          .has_error("invalid mirror axis '3'"));
    CHECK(compile_result(prelude + "sequence main { pad(-1) }").ok);   // run time
    CHECK(compile_result(prelude + "sequence main { pad(1, 2, 3, 4) }").ok);
    CHECK(compile_result(prelude + "sequence main { pad(top=1, right=0, bottom=1, left=0) }").ok);
    for (char const* bad : {"pad(1, 2)", "pad(1, 2, 3)", "pad(top=1)", "pad(1, left=2)"})
        CHECK(compile_result(prelude + "sequence main { " + bad + " }")
              .has_error("takes one margin for every side"));
    CHECK(compile_result(prelude + "sequence main { pad(1, 2, 3, 4, 5) }")
          .has_error("too many positional arguments for 'pad' (takes 4)"));
    CHECK(compile_result(prelude + "sequence main { upscale(0, 2) }").ok);
    CHECK(compile_result(path_pre +
          "sequence main { path(from=door, to=exit, into=nope, write=road) }")
          .has_error("not a declared grid"));
    CHECK(compile_result(path_pre +
          "sequence main { path(from=lava, to=exit, into=algo, write=road) }")
          .has_error("unknown tag value 'lava'"));
    CHECK(compile_result(path_pre +
          "sequence main { path(from=door, to=exit, into=algo, write=road, connectivity=5) }").ok);
    CHECK(compile_result(path_pre +
          "sequence main { path(from=door, to=exit, into=algo, write=road, connectivity=tiles) }")
          .has_error("cannot be read here"));   // an `int`: statement scope
    CHECK(compile_result(path_pre +
          "sequence main { path(from=door, to=exit, into=tiles, write=road) }")
          .has_error("must be a number"));   // number grid wants a number write
    compile_result ok(path_pre + R"(
sequence main {
    resize(8, 8)
    path(from=door, to=exit, into=algo, write=road,
         passable=((tiles > 0)), connectivity=8, cost=(1 + tiles))
}
)");
    INFO(ok.diags.format_all());
    CHECK(ok.ok);
}

TEST_CASE("sema: ambiguous bare predicate needs the expression form") {
    // check 35
    CHECK(compile_result(R"(
tag a { door }
tag b { door, road }
layers {
    g1: grid of a
    g2: grid of b
}
sequence main { path(from=door, to=road, into=g2, write=road) }
)").has_error("ambiguous"));
}

TEST_CASE("sema: tagset over the 30-value cap") {
    // check 10
    std::string big = "tag t { ";
    for (int i = 0; i < 31; ++i) big += "v" + std::to_string(i) + ", ";
    big += "}\nsequence main { }";
    CHECK(compile_result(big).has_error("maximum is 30"));
}

// -- variant dedup key, contextual names --

static const std::string trio = R"(
tag t3 { a, b, c }
layers { g: grid of t3 }
)";

TEST_CASE("sema: variant dedup keys on the (match, write) pair") {
    SECTION("same LHS, different writes: the H-flip survives") {
        compile_result r(trio + "rule r<symmetry=horizontal> { g[a a] => g[b c] }\n" + rprog);
        REQUIRE(r.ok);
        CHECK(r.prog.rules[0].pairs.size() == 2);
    }
    SECTION("same LHS, same writes: collapses to 1") {
        compile_result r(trio + "rule r<symmetry=horizontal> { g[a a] => g[b b] }\n" + rprog);
        REQUIRE(r.ok);
        CHECK(r.prog.rules[0].pairs.size() == 1);
    }
    SECTION("a symmetric LHS with a single-corner write keeps all four rotations") {
        compile_result r(trio + R"(
rule r<rotation=all> {
    g[
        a a
        a a ]
    =>
    g[
        a b
        b b ]
}
)" + rprog);
        REQUIRE(r.ok);
        CHECK(r.prog.rules[0].pairs.size() == 4);
    }
    SECTION("{ any } item order is part of the key (an accepted cost)") {
        compile_result r(trio +
            "rule r<symmetry=horizontal> { g[a a] => { any g[b c] g[c b] } }\n" + rprog);
        REQUIRE(r.ok);
        CHECK(r.prog.rules[0].pairs.size() == 2);
    }
    SECTION("a flip-invariant weighted { any } write collapses to 1") {
        compile_result r(trio +
            "rule r<symmetry=horizontal> { g[a a] => { any (weight=3) g[b b]  g[c c] } }\n" + rprog);
        REQUIRE(r.ok);
        CHECK(r.prog.rules[0].pairs.size() == 1);
    }
}

TEST_CASE("sema: contextual names") {
    // checks 6, 18
    SECTION("none/horizontal/vertical/symmetry/rotation are legal names") {
        compile_result r(R"(
tag none { horizontal, vertical }
layers { symmetry: grid of none }
params { rotation: number = 1 }
rule r<symmetry=horizontal> { symmetry[horizontal vertical] => symmetry[vertical horizontal] }
sequence main { mirror(horizontal) }
)");
        INFO(r.diags.format_all());
        CHECK(r.ok);
    }
    SECTION("built-in names are not reserved") {
        compile_result r(R"(
tag t { max, random }
layers { min: grid of t  n: grid of number }
params { abs: number = 3  if = abs * 2 }
rule r { min[.] => min[random] }
rule s { min[random] n[.] where[ (max(abs, if) == 6) ] => n[ (min(abs, 7)) ] }
rule u { min[max] => min[ (if(abs > 1, random, max)) ] }
sequence main { resize(2, 2) everywhere r everywhere s everywhere u }
)");
        INFO(r.diags.format_all());
        REQUIRE(r.ok);
        CHECK(r.prog.param_id("abs") >= 0);
        CHECK(r.prog.layer_id("min") >= 0);
    }
    SECTION("a bare built-in name with no declaration still does not resolve") {
        CHECK(compile_result(trio + "rule r { where[ (abs > 0) ] => g[a] }\n" + rprog)
              .has_error("'abs' is not bound in this pair"));
    }
    SECTION("attribute and axis values are still validated") {
        CHECK(compile_result(trio + "rule r<symmetry=rotation> { g[.] => g[a] }\n" + rprog)
              .has_error("invalid symmetry 'rotation'"));
        CHECK(compile_result(trio + "sequence main { mirror(none) }\n").has_error("none"));
    }
}

TEST_CASE("sema: a module needs no entry - an empty file compiles") {
    CHECK(compile_result(prelude).ok);
    CHECK(compile_result("").ok);
}

TEST_CASE("sema: variants record the rotation and flip that produced them") {
    using mirror = ls::compiled_pair::mirror;
    // an asymmetric 1x2: symmetry=all keeps identity and the H flip (the V flip
    // of one row is the identity); rotation=90 adds its rotated variants
    compile_result r(prelude +
        "rule r<symmetry=all, rotation=90> { level[wall floor] => level[floor wall] }\n"
        "sequence main { }\n");
    REQUIRE(r.ok);
    std::vector<std::pair<int, mirror>> got;
    for (auto const& p : r.prog.rules[0].pairs) got.push_back({p.rotation, p.flip});
    CHECK(got == std::vector<std::pair<int, mirror>>{
        {0, mirror::none}, {0, mirror::h}, {90, mirror::none}, {90, mirror::v}});
}

TEST_CASE("sema: inline rules compile as anonymous rules named by position") {
    compile_result r(prelude + R"(
rule fill { level[.] => level[floor] }
sequence main {
    resize(2, 2)
    everywhere fill
    everywhere <symmetry=horizontal> { level[floor .] => level[* wall] }
}
)");
    INFO(r.diags.format_all());
    REQUIRE(r.ok);
    REQUIRE(r.prog.rules.size() == 2);
    CHECK(!r.prog.rules[0].is_inline);
    CHECK(r.prog.rules[1].is_inline);
    CHECK(r.prog.rules[1].name == "inline@12:16");
    CHECK(r.prog.rules[1].pairs.size() == 2);   // the H variant
    CHECK(r.prog.sequences[0].stmts[2].rule_id == 1);
}

TEST_CASE("sema: inline rules get every rule check, located at the rule") {
    // checks 6, 8, 18
    CHECK(compile_result(prelude + "sequence main { everywhere { level[lava] => level[floor] } }")
          .has_error("unknown tag value 'lava'"));
    CHECK(compile_result(prelude + "sequence main { everywhere <symmetry=diagonal> { level[.] => level[floor] } }")
          .has_error("invalid symmetry 'diagonal'"));
    // the reductivity warning names the rule by its position
    compile_result w(prelude + "sequence main {\n    grow { level[floor] => tiles[1] }\n}");
    CHECK(w.ok);
    CHECK(has_warning(w, "'grow' over rule 'inline@8:10' may never terminate"));
    // and an inline rule is never a did-you-mean suggestion
    compile_result u(prelude + "sequence main { everywhere { level[.] => level[floor] } everywhere inlin }");
    CHECK(u.has_error("undeclared rule or sequence 'inlin'"));
    CHECK(!u.has_error("did you mean"));
}

// ── pattern variables ────────────────────────────────────────────────────────

static bool variables_check_ok(std::string const& src) {
    compile_result r(prelude + src + rprog);
    INFO(r.diags.format_all());
    return r.ok;
}

TEST_CASE("sema: pattern variables bind, type, and are used") {
    CHECK(variables_check_ok("rule r { tiles[?a *] where[* (tiles != a)] => level[* wall] }"));
    CHECK(variables_check_ok("rule r { tiles[?v .] => tiles[. (v)] }"));
    CHECK(variables_check_ok("rule r { level[?t ?t] => level[. (t)] }"));
    CHECK(variables_check_ok("rule r { tiles[?d] where[ (d > 3) ] => tiles[ (d - 1) ] }"));
    CHECK(variables_check_ok("rule r { level[?t] => level[ (t | wall) ] }"));
    CHECK(variables_check_ok("rule r { level[(t)] level[?t] => level[*] }"));   // a use before the binding cell
    // check 60: a variable is read by its bare name, so it has a name of its own
    CHECK(compile_result(prelude + "rule r { level[?all] => level[*] }\n" + rprog)
          .has_error("named like the reserved keyword 'all'"));
    CHECK(compile_result(prelude + "rule r { level[?level] => level[*] }\n" + rprog)
          .has_error("named like a grid 'level'"));
    CHECK(compile_result(prelude + "rule r { level[?wall] => level[*] }\n" + rprog)
          .has_error("named like a tag value 'wall'"));
    CHECK(compile_result(prelude + "rule r { level[?x] => level[*] }\n" + rprog)
          .has_error("named like the reserved identifier 'x'"));
}

TEST_CASE("sema: unbound pattern variables") {
    // check 44
    compile_result write(prelude + "rule r { level[.] => level[(v)] }\n" + rprog);
    CHECK(write.has_error("'v' is not bound in this pair"));
    compile_result paren(prelude + "rule r { level[(v)] => level[*] }\n" + rprog);
    CHECK(paren.has_error("'v' is not bound in this pair"));
    CHECK(!paren.has_error("must evaluate to"));   // no cascade
    compile_result where(prelude + "rule r { level[*] where[ (v > 1) ] => level[*] }\n" + rprog);
    CHECK(where.has_error("'v' is not bound in this pair"));
    // the sub-rules of one body share no variables
    compile_result sub(prelude + "rule r { all\n level[?v] => level[.]\n level[.] => level[(v)]\n}\n" + rprog);
    CHECK(sub.has_error("'v' is not bound in this pair"));
}

TEST_CASE("sema: pattern variable types") {
    // check 45
    CHECK(compile_result(prelude + "rule r { level[?v] tiles[?v] => level[*] }\n" + rprog)
          .has_error("binds a number cell here but a tagset 'geo' cell elsewhere"));
    CHECK(compile_result(prelude + "rule r { tiles[?v] => level[(v)] }\n" + rprog)
          .has_error("holds a number value but is written into a tagset 'geo' grid"));
    CHECK(compile_result(prelude + "rule r { level[?v] => tiles[(v)] }\n" + rprog)
          .has_error("is written into a number grid"));
    CHECK(compile_result(prelude + "rule r { tiles[?v] => level[ (v) ] }\n" + rprog)
          .has_error("holds a number value but is written into"));
}

TEST_CASE("sema: pattern variables outside a pattern") {
    // check 46: `?v` marks a binding position, which these places have none of
    auto outside = [](std::string const& src) {
        return compile_result(prelude + src).has_error("marks a binding position");
    };
    CHECK(outside("rule r { level[.] => level[wall] }\nsequence main { once r when (?v > 0) }"));
    CHECK(outside("rule r { level[.] => level[wall] }\nsequence main { scatter(?v) r }"));
    CHECK(outside("params { p: number = ?v }\nsequence main { }"));
    CHECK(outside("sequence main { path(from=wall, to=floor, into=level, write=floor, "
                  "passable=(level == ?v)) }"));
    // ... and inside ( ... ), a variable is its bare name
    CHECK(outside("rule r { tiles[?v] => tiles[(?v + 1)] }\n" + rprog));
    CHECK(compile_result(prelude + "rule r { tiles[?v] where[?v] => tiles[.] }\n" + rprog)
          .has_error("cannot be a binding cell"));
    // a write-side binding cell: the value is written as an expression cell
    CHECK(compile_result(prelude + "rule r { tiles[?v] => tiles[?v] }\n" + rprog)
          .has_error("write the variable's value as an expression cell, (v)"));
}

TEST_CASE("sema: rule guards read params, dimensions, and variables") {
    std::string pre = prelude + "params { k: number = 1 }\n";
    for (char const* rule : {
             "rule r { tiles[?a ?b] when (a != b) => level[* wall] }",
             "rule r { level[?t] when (t == wall) => level[floor] }",
             "rule r { tiles[?a] when (k > 0 && width > a) when (random(0, 1) == 0) "
             "=> tiles[.] }",
             "rule r { tiles[?a] when (height > 1) where[(a > x)] => tiles[.] }",
         }) {
        INFO(rule);
        compile_result ok(pre + rule + "\n" + rprog);
        INFO(ok.diags.format_all());
        CHECK(ok.ok);
    }
}

TEST_CASE("sema: rule guard scope") {
    // check 56
    std::string pre = prelude + "params { k: number = 1 }\n";
    auto err = [&](std::string const& rule) { return compile_result(pre + rule + "\n" + rprog); };
    CHECK(err("rule r { tiles[?a] when (x > 0) => tiles[.] }").has_error("cannot be read here"));
    CHECK(err("rule r { tiles[?a] when (y > 0) => tiles[.] }").has_error("cannot be read here"));
    CHECK(err("rule r { tiles[?a] when (tiles > 0) => tiles[.] }").has_error("cannot be read here"));
    CHECK(err("rule r { tiles[?a] when (a + k) => tiles[.] }")
          .has_error("a rule guard must be a boolean expression"));
    CHECK(err("rule r { tiles[?a] when (a.degree > 0) => tiles[.] }")
          .has_error("'a' holds a value, not a node"));
    // check 44: a guard binds nothing
    CHECK(err("rule r { tiles[.] when (v > 0) => tiles[.] }").has_error("'v' is not bound in this pair"));
}

TEST_CASE("sema: rule guards are part of the variant dedup key") {
    std::string pre = prelude + "params { k: number = 1 }\n";
    // a one-cell rule's rotations collapse, guard and all
    compile_result one(pre + "rule r<rotation=all> { tiles[?a] when (a > k) => tiles[.] }\n" + rprog);
    REQUIRE(one.ok);
    REQUIRE(one.prog.rules[0].pairs.size() == 1);
    REQUIRE(one.prog.rules[0].pairs[0].guards.size() == 1);
    // variants keep their guard, unchanged
    compile_result two(pre + "rule r<symmetry=horizontal> { tiles[?a ?b] when (a < b) "
                       "=> tiles[. *] }\n" + rprog);
    REQUIRE(two.ok);
    auto const& pairs = two.prog.rules[0].pairs;
    REQUIRE(pairs.size() == 2);
    CHECK(pairs[0].guards[0].expr == pairs[1].guards[0].expr);
}

TEST_CASE("sema: 'where' cells are '*' or parenthesized booleans") {
    // check 13
    compile_result star(prelude + "rule r { level[floor floor] where[* (x > 1)] => level[* wall] }\n" + rprog);
    INFO(star.diags.format_all());
    CHECK(star.ok);
    CHECK(compile_result(prelude + "rule r { level[*] where[wall] => level[*] }\n" + rprog)
          .has_error("'where' cells must be '*' or a parenthesized boolean expression"));
    CHECK(compile_result(prelude + "rule r { level[*] where[.] => level[*] }\n" + rprog)
          .has_error("'where' cells must be '*' or a parenthesized boolean expression"));
}

TEST_CASE("sema: reductivity with pattern variables") {
    auto warns = [](std::string const& rule) {
        compile_result r(prelude + rule + "\nsequence main { grow r }\n");
        INFO(r.diags.format_all());
        REQUIRE(r.ok);
        return has_warning(r, "may never terminate");
    };
    // binding cells no write touches keep their values: a certain loop
    CHECK(warns("rule r { level[?v] => tiles[1] }"));
    CHECK(warns("rule r { level[?v] tiles[?n] => tiles[*] }"));
    CHECK(warns("rule r { tiles[?n ?n] => level[floor *] }"));
    // certain invalidation: '.' over a binding cell, a variable over a '.' cell
    CHECK(!warns("rule r { level[?v, .] => level[., (v)] }"));   // fall
    CHECK(!warns("rule r { level[?v] => level[.] }"));
    CHECK(!warns("rule r { level[?v .] => level[* (v)] }"));
    // uncertain: any other write over a binding cell, or of a variable
    CHECK(!warns("rule r { level[?v] => level[(v)] }"));
    CHECK(!warns("rule r { level[?v ?v] => level[* wall] }"));
    CHECK(!warns("rule r { level[?v wall] => level[* (v)] }"));
}

// ── '.' as a mask atom ───────────────────────────────────────────────────────

TEST_CASE("sema: '.' composes in match-side masks") {
    for (char const* rule : {"rule r { level[!.] => level[*] }",
                             "rule r { level[.|wall] => level[floor] }",
                             "rule r { level[wall|.] => level[.] }",
                             "rule r { level[!.|wall] => level[*] }",
                             "rule r { tiles[!.] => tiles[.] }",
                             "rule r { tiles[.] => tiles[0] }"}) {
        compile_result r(prelude + rule + "\n" + rprog);
        INFO(rule << "\n" << r.diags.format_all());
        CHECK(r.ok);
    }
}

TEST_CASE("sema: misplaced empty masks") {
    // checks 15, 47
    CHECK(compile_result(prelude + "rule r { level[wall] => level[!.] }\n" + rprog)
          .has_error("tag complement '!.' is not allowed on the write side"));
    CHECK(compile_result(prelude + "rule r { tiles[1] => tiles[!.] }\n" + rprog)
          .has_error("'!.' is not allowed on the write side"));
    CHECK(compile_result(prelude + "rule r { level[wall] => level[.|floor] }\n" + rprog)
          .has_error("'.' cannot be written in a union"));
    CHECK(compile_result(prelude + "rule r { level[wall] => level[floor|.] }\n" + rprog)
          .has_error("'.' cannot be written in a union"));
    for (char const* cell : {"wall|.", ".|.", "!.|."}) {
        INFO(cell);
        CHECK(compile_result(prelude + "rule r { tiles[" + cell + "] => tiles[*] }\n" + rprog)
              .has_error("a 'number' grid has no masks"));
    }
    // a plain tag value in a number grid keeps its message
    CHECK(compile_result(prelude + "rule r { tiles[wall] => tiles[*] }\n" + rprog)
          .has_error("expected an integer or wildcard in a 'number' grid cell"));
}

TEST_CASE("sema: reductivity sees through '!.'") {
    auto warns = [](std::string const& rule) {
        compile_result r(prelude + rule + "\nsequence main { grow r }\n");
        INFO(r.diags.format_all());
        REQUIRE(r.ok);
        return has_warning(r, "may never terminate");
    };
    CHECK(warns("rule r { level[!.] => level[wall] }"));    // still non-empty
    CHECK(warns("rule r { tiles[!.] => tiles[5] }"));
    CHECK(!warns("rule r { level[!.] => level[.] }"));
    CHECK(!warns("rule r { tiles[!.] => tiles[.] }"));
    CHECK(!warns("rule r { level[.|wall] => level[floor] }"));
}

// ── expressions in operation arguments ───────────────────────────────────────

TEST_CASE("sema: operation arguments are expressions resolved by kind") {
    // checks 21, 35
    auto ok = [](std::string const& src) {
        compile_result r(src);
        INFO(r.diags.format_all());
        return r.ok;
    };
    std::string params = prelude + "params { w: number = 4\n h: number = 3\n f: number = 2 }\n";
    CHECK(ok(params + "sequence main { resize(w, h) }"));
    CHECK(ok(params + "sequence main { resize(w * 2, h + 1)  upscale(f, 1)  pad(f - 1) }"));
    CHECK(ok(params + "sequence main { resize(random(2, 9), 4) }"));
    CHECK(ok(params + "sequence main { resize(w, h)  resize(width + 4, height) }"));
    // statement scope: params and width/height, a number
    CHECK(compile_result(params + "sequence main { resize(x, 5) }")
          .has_error("cannot be read here"));
    CHECK(compile_result(params + "sequence main { resize(level, 5) }")
          .has_error("cannot be read here"));
    CHECK(compile_result(params + "sequence main { resize(w > 1, 5) }")
          .has_error("must be a number"));
    // grid and enum arguments are names; parentheses are transparent
    CHECK(compile_result(prelude + "sequence main { mirror(horizontal + 1) }")
          .has_error("invalid mirror axis"));
    CHECK(compile_result(path_pre + "sequence main { path(from=door, to=exit, into=(algo + 1), write=road) }")
          .has_error("expects a grid name"));
    CHECK(compile_result(prelude + "sequence main { mirror((horizontal)) }").ok);
}

TEST_CASE("sema: a tag name outside a tag cell names the one tagset declaring it") {
    // check 6
    // a named mask resolves like a value (a 'where' cell has no tagset of its own)
    CHECK(compile_result("tag t { a, b, ab = a | b }\nlayers { g: grid of t }\n"
                         "rule r { g[*] where[(g == ab)] => g[b] }\nsequence main { }\n").ok);
    // two tagsets declaring the name make it ambiguous; inside a cell it is
    // not, and neither is it beside a read of the grid (section 5.8)
    std::string two = "tag t { a }\ntag u { a }\nlayers { g: grid of t }\n";
    CHECK(compile_result(two + "rule r { g[*] where[(a == a)] => g[a] }\nsequence main { }\n")
          .has_error("tag value 'a' is ambiguous"));
    CHECK(compile_result(two + "rule r { g[.] => g[(a)] }\nsequence main { }\n").ok);
    CHECK(compile_result(two + "rule r { g[*] where[(g == a)] => g[a] }\nsequence main { }\n").ok);
}

TEST_CASE("sema: a tag name beside a grid read resolves through that grid's tagset") {
    // section 5.8: either operand order, under '!' and '|', in 'is', '==', '!='
    std::string decls = "tag geo { floor, door }\ntag mark { door, key }\n"
                        "layers { level: grid of geo\n marks: grid of mark\n d: grid of number }\n";
    auto ok = [&](std::string const& body) {
        compile_result r(decls + body);
        INFO(r.diags.format_all());
        return r.ok;
    };
    CHECK(ok("sequence main { distance(from=(marks is door), passable=(level is floor), into=d) }\n"));
    CHECK(ok("rule r { level[*] where[(door == marks)] => level[floor] }\nsequence main { }\n"));
    CHECK(ok("rule r { level[*] where[(marks != door)] => level[door] }\nsequence main { }\n"));
    CHECK(ok("rule r { level[(if(marks is !door|key, floor, door))] => level[*] }\nsequence main { }\n"));
    CHECK(ok("rule r { level[?v] when (v is door) => level[floor] }\nsequence main { }\n"));
    CHECK(ok("rule r(?k: mark) { level[*] where[(marks is k|door)] => level[floor] }\nsequence main { }\n"));
    // the error names the fix, and stands alone
    compile_result amb(decls + "rule r { level[*] where[(door is door)] => level[floor] }\nsequence main { }\n");
    CHECK(amb.has_error("compare it with the grid it belongs to, e.g. (grid is door)"));
    CHECK(amb.diags.format_all().find("'is' takes tag operands") == std::string::npos);
}

TEST_CASE("sema: path arguments need no parentheses") {
    auto ok = [](std::string const& src) {
        compile_result r(src);
        INFO(r.diags.format_all());
        return r.ok;
    };
    std::string head = path_pre + "params { c: number = 2 }\n";
    // the old parenthesized forms still parse
    CHECK(ok(head + "sequence main { path(from=door, to=exit, into=algo, write=road, "
                    "passable=((0 == 0)), cost=(1 + tiles)) }"));
    // and the bare forms are the same expressions
    CHECK(ok(head + "sequence main { path(from=door, to=exit, into=algo, write=road, "
                    "passable=tiles > 0, cost=1 + tiles) }"));
    // a bare name that is not a tag value is an expression: a param here
    CHECK(ok(head + "sequence main { path(from=door, to=exit, into=algo, write=road, cost=c) }"));
    CHECK(ok(head + "sequence main { path(from=door, to=exit, into=tiles, write=c) }"));
    CHECK(ok(head + "sequence main { path(from=door, to=exit, into=tiles, write=c * 2) }"));
}

TEST_CASE("sema: constant cells compile to plain mask and number tests") {
    // Constant cells, bare or parenthesized, are tested with one comparison
    // each; only the computed ones are evaluated per candidate.
    compile_result r(prelude + R"(
rule r {
    level[wall (floor) !wall|. * (if(x > 0, wall, floor))]
    tiles[3 (4) . !. (x + 1)]
    =>
    { all level[* * * * *] tiles[* * * * *] }
}
sequence main { }
)");
    INFO(r.diags.format_all());
    REQUIRE(r.ok);
    auto const& lhs = r.prog.rules[0].pairs[0].lhs;
    CHECK(lhs[0].bare.size() == 3);       // wall, (floor), !wall|.
    CHECK(lhs[0].computed.size() == 1);   // the if(...)
    CHECK(lhs[0].bare[1].val == ls::tag_bit(r.prog.value_id(0, "floor")));
    CHECK(lhs[1].bare.size() == 3);       // 3, (4), .
    CHECK(lhs[1].bare_ne.size() == 1);    // !.
    CHECK(lhs[1].computed.size() == 1);   // x + 1
    CHECK(lhs[1].bare[1].val == 4);
}

TEST_CASE("sema: an { any } needs a positive weight") {
    // check 54
    std::string decls = "tag t { a, b }\nlayers { g: grid of t }\n";
    CHECK(compile_result(decls + "rule r { g[.] => { any (weight=0) g[a] (weight=0) g[b] } }")
              .has_error("has weight 0"));
    CHECK(compile_result(decls + "rule r { g[.] => { any (weight=0) g[a] } }")
              .has_error("has weight 0"));
    CHECK(compile_result(decls + "rule r { g[.] => { any (weight=0) g[a] g[b] } }").ok);

    // a zero-weight item is never picked
    auto gen = ts::make(decls + "sequence main {\n    resize(8, 8)\n"
                        "    everywhere { g[.] => { any (weight=0) g[a] g[b] } }\n}\n");
    REQUIRE(static_cast<bool>(gen));
    auto g = gen.generate(gen.sequence("main"), 3)["g"];
    int b = gen.tag("t.b");
    for (int y = 0; y < 8; ++y)
        for (int x = 0; x < 8; ++x) CHECK(g.at(x, y) == b);
}

TEST_CASE("sema: sub-rule weights are for an `any` body only") {
    std::string decls = "tag t { a, b }\nlayers { g: grid of t }\n";
    CHECK(compile_result(decls + "rule r { any (weight=3) g[a] => g[b]  (weight=1) g[b] => g[a] }").ok);
    CHECK(compile_result(decls + "rule r { all (weight=3) g[a] => g[b] }").has_error("only allowed"));
    CHECK(compile_result(decls + "rule r { ordered (weight=3) g[a] => g[b] }").has_error("only allowed"));
    // check 54
    CHECK(compile_result(decls + "rule r { any (weight=0) g[a] => g[b]  (weight=0) g[b] => g[a] }")
              .has_error("weight 0"));
    CHECK(compile_result(decls + "rule r { any (weight=0) g[a] => g[b]  g[b] => g[a] }").ok);
}

TEST_CASE("sema: an `any` body picks a sub-rule by weight, then a candidate") {
    // 9 `p` cells and one `q` cell: by candidate count `q` would be hit 1 time in
    // 10; weighted 1:1 over sub-rules, about 1 time in 2.
    std::string src = "tag t { p, q, a, b }\nlayers { g: grid of t }\n"
        "rule fill { g[.] => g[p] }\n"
        "rule one  { g[p] => g[q] }\n"
        "rule r { any %s g[p] => g[a]  %s g[q] => g[b] }\n"
        "sequence main {\n    resize(10, 1)\n    everywhere fill\n    once one\n    once r\n}\n";
    auto make_src = [&](char const* w1, char const* w2) {
        std::string s = src;
        s.replace(s.find("%s"), 2, w1);
        s.replace(s.find("%s"), 2, w2);
        return s;
    };
    auto count_b = [&](std::string const& s) {
        auto gen = ts::make(s);
        REQUIRE(static_cast<bool>(gen));
        int b = gen.tag("t.b"), hits = 0;
        for (uint64_t seed = 1; seed <= 200; ++seed) {
            auto g = gen.generate(gen.sequence("main"), seed)["g"];
            for (int x = 0; x < 10; ++x) hits += g.at(x, 0) == b;
        }
        return hits;
    };
    int even = count_b(make_src("", ""));
    CHECK(even > 60);
    CHECK(even < 140);
    int heavy = count_b(make_src("(weight=9)", "(weight=1)"));   // `p` first: `q` rarely
    CHECK(heavy < 40);
    // a weight-0 sub-rule is never tested, so never applied
    CHECK(count_b(make_src("", "(weight=0)")) == 0);
}

TEST_CASE("sema: a combinator block needs an item") {
    // check 4
    std::string decls = "tag t { a }\nlayers { g: grid of t }\n";
    CHECK(compile_result(decls + "rule r { g[.] => { any } }").has_error("empty combinator block"));
    CHECK(compile_result(decls + "rule r { g[.] => { all } }").has_error("empty combinator block"));
    CHECK(compile_result(decls + "rule r { any }").has_error("empty rule body"));
    CHECK(compile_result(decls + "rule r { g[.] => { any g[a] } }").ok);
}

TEST_CASE("sema: a derived param is a number") {
    // check 24
    std::string decls = "tag t { a }\nlayers { g: grid of t }\n";
    CHECK(compile_result(decls + "params { p = a }").has_error("derived param 'p' must evaluate to a number"));
    CHECK(compile_result(decls + "params { p = 1 > 0 }").has_error("derived param 'p' must evaluate to a number"));
    CHECK(compile_result(decls + "params { p = 2 * 3 }").ok);
}

TEST_CASE("sema: a 1x1 pattern is uplifted to its pair") {
    // section 5.4; check 3
    std::string decls = "tag t { a, b }\nlayers { g: grid of t\n n: grid of number }\n";
    auto shape = [&](std::string const& rule, int pattern) {
        compile_result r(decls + rule);
        INFO(r.diags.format_all());
        REQUIRE(r.ok);
        auto const& pr = r.prog.rules[0].pairs[0];
        auto const& p = pattern < (int)pr.lhs.size() ? pr.lhs[(size_t)pattern] : pr.rhs.pattern;
        return std::to_string(p.cols) + "x" + std::to_string(p.rows);
    };
    // the pair's size comes from the patterns written in full, on either side
    CHECK(shape("rule r { g[.] => g[a a a, b b b] }", 0) == "3x2");
    CHECK(shape("rule r { g[. . ., . . .] => g[a] }", 1) == "3x2");
    CHECK(shape("rule r { g[.] where[(x > 0)] => g[a a a, b b b] }", 1) == "3x2");
    // a pair of 1x1 patterns is 1x1
    CHECK(shape("rule r { g[.] => g[a] }", 0) == "1x1");
    // patterns that are not 1x1 still agree
    CHECK(compile_result(decls + "rule r { g[. . .] => g[a a] }").has_error("dimension mismatch"));
    CHECK(compile_result(decls + "rule r { g[. .] => { any g[a] g[a, a] } }").has_error("dimension mismatch"));
    // sized patterns were removed (check 55 retired)
    CHECK(compile_result(decls + "rule r { g(3, 2)[.] => g[a a a, b b b] }").has_error("sized patterns were removed"));
}

TEST_CASE("sema: an uplifted position read is warned about") {
    // warning 3
    std::string decls = "tag t { a, b }\nlayers { g: grid of t\n n: grid of number }\n";
    auto warns = [&](std::string const& rule) {
        compile_result r(decls + rule);
        INFO(r.diags.format_all());
        REQUIRE(r.ok);
        for (auto const& d : r.diags.all)
            if (!d.is_error && d.message.find("evaluated at every cell of the pair") != std::string::npos)
                return true;
        return false;
    };
    CHECK(warns("rule r { g[. .] where[(x == 0)] => g[a] }"));
    CHECK(warns("rule r { g[. .] => g[(if(y > 0, a, b))] }"));
    CHECK_FALSE(warns("rule r { g[. .] where[(x == 0) *] => g[a] }"));   // written in full
    CHECK_FALSE(warns("rule r { g[.] where[(x == 0)] => g[a] }"));      // a 1x1 pair
    CHECK_FALSE(warns("rule r { g[. .] where[(width > 2)] => g[a] }")); // no position read
}

TEST_CASE("sema: an uplifted pattern runs as its written-out form") {
    // one id per 2x2 room; `?r` over the whole room lines the template up
    std::string decls = "tag t { a, b }\nlayers { g: grid of t\n n: grid of number }\n";
    auto run = [&](std::string const& rule) {
        auto gen = ts::make(decls + rule + R"(
sequence main {
    resize(3, 2)
    everywhere { n[.] => n[(y * width + x)] }
    upscale(2, 2)
    everywhere r
}
)");
        INFO(gen.error());
        REQUIRE(static_cast<bool>(gen));
        return ts::show(gen.generate(gen.sequence("main"), 7), "g");
    };
    std::string uplifted = run("rule r { n[?r] where[(r > 1)] => g[a a, a a] }");
    std::string written  = run("rule r { n[?r ?r, ?r ?r] where[(r > 1) (r > 1), (r > 1) (r > 1)]"
                               " => g[a a, a a] }");
    CHECK(uplifted == written);
    CHECK(uplifted == "....aa/....aa/aaaaaa/aaaaaa");
}
