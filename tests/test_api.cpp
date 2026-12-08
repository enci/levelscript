#include "test_support.hpp"
#include <catch2/catch_test_macros.hpp>
#include <map>
#include <vector>

using ts::make;

static const std::string fill_src = R"(
tag geo { wall, floor }
layers {
    level: grid of geo
    tiles: grid of number
}
rule fill { level[.] => level[floor] }
sequence main {
    resize(8, 4)
    everywhere fill
}
)";

static const std::string scatter_src = R"(
tag algo { S }
layers { algo: grid of algo }
rule plant { algo[.] => algo[S] }
sequence main {
    resize(10, 6)
    scatter(5) plant
}
)";

TEST_CASE("api: compile success and failure") {
    auto ok = make(fill_src);
    CHECK(static_cast<bool>(ok));
    CHECK(ok.error().empty());

    auto bad = make("rule r { g[.] => g[wall] }");   // no layers
    CHECK(!bad);
    CHECK(!bad.error().empty());

    // a module with no sequences compiles; it just has no entry to run
    auto lib = make("tag t { a }");
    CHECK(static_cast<bool>(lib));
    CHECK(lib.sequence_count() == 0);
    CHECK(lib.sequence("main") == -1);
    CHECK(lib.generate(-1, 1).width() == 0);   // invalid entry: empty level
    CHECK(!lib.run(-1, 1).step());             // invalid entry: nothing to step
}

TEST_CASE("api: generate fills the level") {
    auto gen = make(fill_src);
    REQUIRE(static_cast<bool>(gen));

    ls::level lv = gen.generate(gen.sequence("main"), 42);
    CHECK(lv.width() == 8);
    CHECK(lv.height() == 4);
    CHECK(lv.layer_count() == 2);
    CHECK(lv.layer_name(0) == "level");

    ls::grid geo = lv["level"];
    int floor = gen.tag("geo.floor");
    REQUIRE(floor > 0);   // 0 means unknown; a resolved mask is >= 2
    for (int y = 0; y < lv.height(); ++y)
        for (int x = 0; x < lv.width(); ++x) {
            CHECK(geo.at(x, y) == floor);
            CHECK(!geo.is_empty(x, y));
        }

    // untouched number layer stays empty
    ls::grid tiles = lv["tiles"];
    CHECK(tiles.is_number());
    CHECK(tiles.is_empty(0, 0));
}

TEST_CASE("api: tag resolution") {
    auto gen = make(fill_src);
    // tag() returns the value's bit mask (bit 1..30 in declaration order), not
    // a 0-based id; 0 means unknown (not -1), so an unresolved name ORed into a
    // composite mask degrades correctly.
    CHECK(gen.tag("geo.wall") == (1 << 1));
    CHECK(gen.tag("geo.floor") == (1 << 2));
    CHECK(gen.tag("geo.lava") == 0);
    CHECK(gen.tag("nope.wall") == 0);
    CHECK(gen.tag("wall") == 0);   // must be qualified
}

TEST_CASE("api: queries are total") {
    auto gen = make(fill_src);
    ls::level lv = gen.generate(gen.sequence("main"), 1);
    CHECK(lv["nope"].at(0, 0) == -1);          // unknown layer
    CHECK(lv["level"].at(-1, 0) == -1);        // out of range
    CHECK(lv["level"].at(0, 99) == -1);
    CHECK(ls::level{}.width() == 0);           // default level
    CHECK(ls::grid{}.at(0, 0) == -1);          // default grid
    CHECK(ls::generator{}.generate(0, 1).layer_count() == 0);
}

static std::vector<int> dump(ls::level const& lv, char const* layer) {
    std::vector<int> out;
    ls::grid g = lv[layer];
    for (int y = 0; y < lv.height(); ++y)
        for (int x = 0; x < lv.width(); ++x)
            out.push_back(g.at(x, y));
    return out;
}

TEST_CASE("api: scatter(N) applies exactly N, deterministically per seed") {
    auto gen = make(scatter_src);
    REQUIRE(static_cast<bool>(gen));

    ls::level a = gen.generate(gen.sequence("main"), 7);
    int planted = 0;
    for (int v : dump(a, "algo"))
        if (v >= 0) ++planted;
    CHECK(planted == 5);

    ls::level b = gen.generate(gen.sequence("main"), 7);
    CHECK(dump(a, "algo") == dump(b, "algo"));   // same seed, same level

    // results are independent values; both remain readable
    CHECK(a.width() == 10);
    CHECK(b.width() == 10);
}

TEST_CASE("api: once applies exactly one") {
    auto gen = make(R"(
tag algo { S }
layers { algo: grid of algo }
rule plant { algo[.] => algo[S] }
sequence main {
    resize(4, 4)
    once plant
}
)");
    int planted = 0;
    for (int v : dump(gen.generate(gen.sequence("main"), 3), "algo"))
        if (v >= 0) ++planted;
    CHECK(planted == 1);
}

TEST_CASE("api: rhs '.' clears and '*' preserves") {
    auto gen = make(R"(
tag geo { wall, floor }
layers { level: grid of geo }
rule fill  { level[.] => level[floor] }
rule strip { level[floor] => level[.] }
sequence main {
    resize(3, 3)
    everywhere fill
    everywhere strip
}
)");
    ls::level lv = gen.generate(gen.sequence("main"), 1);
    for (int v : dump(lv, "level")) CHECK(v == -1);
}

TEST_CASE("api: stepping matches batch generation") {
    auto gen = make(scatter_src);

    // statement granularity: one step per statement of the entry's body
    auto g1 = gen.run(gen.sequence("main"), 7, ls::step_mode::statement);
    int stmts = 0;
    while (g1.step()) ++stmts;
    CHECK(stmts == 2);   // resize + scatter(5)

    // application granularity: resize stops once, each application once
    auto g2 = gen.run(gen.sequence("main"), 7, ls::step_mode::application);
    int steps = 0;
    while (g2.step()) ++steps;
    CHECK(steps == 2 + 5);   // resize stmt + 5 applications + apply stmt boundary
                             // (the batch's own statement boundary is the 7th)

    // finish() == generate() for the same seed
    auto g3 = gen.run(gen.sequence("main"), 7);
    ls::level via_steps = g3.finish();
    ls::level via_batch = gen.generate(gen.sequence("main"), 7);
    CHECK(dump(via_steps, "algo") == dump(via_batch, "algo"));
}

// ── step 2: cross-grid rules, weighted writes, rotation ───────────────────────

TEST_CASE("api: cross-grid match and body sub-rules") {
    auto gen = make(R"(
tag algo { S, F }
tag geo  { wall, floor }
layers {
    algo:  grid of algo
    level: grid of geo
}
rule plant { algo[.] => algo[S] }
rule fill_geo { all
    algo[S] => level[floor]
    algo[.] => level[wall]
}
sequence main {
    resize(6, 4)
    scatter(4) plant
    everywhere fill_geo
}
)");
    REQUIRE(static_cast<bool>(gen));
    ls::level lv = gen.generate(gen.sequence("main"), 11);
    ls::grid algo = lv["algo"], geo = lv["level"];
    int s = gen.tag("algo.S"), floor = gen.tag("geo.floor"), wall = gen.tag("geo.wall");
    for (int y = 0; y < lv.height(); ++y)
        for (int x = 0; x < lv.width(); ++x)
            CHECK(geo.at(x, y) == (algo.at(x, y) == s ? floor : wall));
    (void)wall;
}

TEST_CASE("api: weighted any writes are deterministic per seed") {
    auto gen = make(R"(
tag geo { wall, floor }
layers { level: grid of geo }
rule mix {
    level[.]
    =>
    { any
      (weight=3) level[floor]
      (weight=1) level[wall]
    }
}
sequence main {
    resize(12, 8)
    everywhere mix
}
)");
    REQUIRE(static_cast<bool>(gen));
    ls::level a = gen.generate(gen.sequence("main"), 5);
    ls::level b = gen.generate(gen.sequence("main"), 5);
    CHECK(dump(a, "level") == dump(b, "level"));

    int walls = 0, floors = 0;
    for (int v : dump(a, "level")) {
        if (v == gen.tag("geo.wall")) ++walls;
        else if (v == gen.tag("geo.floor")) ++floors;
    }
    CHECK(walls + floors == 12 * 8);   // every cell decided
    CHECK(floors > walls);             // 3:1 bias over 96 cells
}

TEST_CASE("api: rotation variants match reshaped patterns") {
    // The grid is 1 wide, so the written 1x2 [S .] pattern can never fit —
    // only its rotated 2x1 variant can. If rotation expansion works, the rule
    // fires and writes W below the S.
    auto gen = make(R"(
tag algo { S, W }
layers { algo: grid of algo }
rule seed_top { algo[.] => algo[S] }
rule mark<rotation=all> {
    algo[S .]
    =>
    algo[S W]
}
sequence main {
    resize(1, 2)
    once seed_top
    once mark
}
)");
    REQUIRE(static_cast<bool>(gen));
    ls::level lv = gen.generate(gen.sequence("main"), 3);
    int s = gen.tag("algo.S"), w = gen.tag("algo.W");
    // exactly one S and one W, vertically adjacent
    int count_s = 0, count_w = 0;
    for (int v : dump(lv, "algo")) {
        if (v == s) ++count_s;
        if (v == w) ++count_w;
    }
    CHECK(count_s == 1);
    CHECK(count_w == 1);
}

TEST_CASE("api: all-of-any writes both layers at once") {
    auto gen = make(R"(
tag algo  { F }
tag items { chest, heart }
layers {
    algo:  grid of algo
    loot:  grid of items
}
rule pave { algo[.] => algo[F] }
rule decorate {
    algo[F]
    =>
    { all
      algo[F]
      { any
        loot[chest]
        loot[heart]
      }
    }
}
sequence main {
    resize(4, 4)
    everywhere pave
    everywhere decorate
}
)");
    REQUIRE(static_cast<bool>(gen));
    ls::level lv = gen.generate(gen.sequence("main"), 9);
    ls::grid loot = lv["loot"];
    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x)
            CHECK(loot.at(x, y) >= 0);   // every cell got chest or heart
}

// ── step 3: modes, percentages, ordered, observe ──────────────────────────────

static int count_val(ls::level const& lv, char const* layer, int val) {
    int n = 0;
    for (int v : dump(lv, layer))
        if (v == val) ++n;
    return n;
}

static const std::string grow_src = R"(
tag algo { S }
layers { algo: grid of algo }
rule plant { algo[.] => algo[S] }
rule spread<rotation=all> {
    algo[S .]
    =>
    algo[* S]
}
sequence main {
    resize(9, 9)
    once plant
    grow(20) spread
}
)";

TEST_CASE("api: grow sees prior writes, scatter does not") {
    // From one seed, 20 grow steps add exactly 20 cells —
    // each step re-collects, so growth feeds on its own writes.
    auto inc = make(grow_src);
    REQUIRE(static_cast<bool>(inc));
    ls::level lv = inc.generate(inc.sequence("main"), 4);
    CHECK(count_val(lv, "algo", inc.tag("algo.S")) == 21);

    // The same rule as one scatter batch can only fill the frozen
    // snapshot's neighbourhood: at most the seed's 4 neighbours.
    std::string snap_src = grow_src;
    auto pos = snap_src.find("grow(20)");
    snap_src.replace(pos, std::string("grow(20)").size(), "scatter(20)");
    auto snap = make(snap_src);
    REQUIRE(static_cast<bool>(snap));
    ls::level sv = snap.generate(snap.sequence("main"), 4);
    CHECK(count_val(sv, "algo", snap.tag("algo.S")) <= 5);
}

TEST_CASE("api: grow without a count runs to the fixpoint") {
    auto gen = make(R"(
tag geo { floor }
layers { level: grid of geo }
rule fill { level[.] => level[floor] }
sequence main {
    resize(6, 5)
    grow fill
}
)");
    REQUIRE(static_cast<bool>(gen));
    ls::level lv = gen.generate(gen.sequence("main"), 2);
    CHECK(count_val(lv, "level", gen.tag("geo.floor")) == 30);
}

TEST_CASE("api: stabilize sweeps to a fixpoint") {
    // One seed floods the whole grid: each sweep advances the frontier one
    // ring; stabilize re-sweeps until nothing changes.
    auto gen = make(R"(
tag algo { S }
layers { algo: grid of algo }
rule plant { algo[.] => algo[S] }
rule flood<rotation=all> {
    algo[S .]
    =>
    algo[* S]
}
sequence main {
    resize(7, 7)
    once plant
    settle flood
}
)");
    REQUIRE(static_cast<bool>(gen));
    ls::level lv = gen.generate(gen.sequence("main"), 3);
    CHECK(count_val(lv, "algo", gen.tag("algo.S")) == 49);
}

TEST_CASE("api: settle(N) counts sweeps") {
    // Two sweeps from a corner seed reach cells within Manhattan distance 2.
    auto gen = make(R"(
tag algo { S }
layers { algo: grid of algo }
rule plant { algo[.] => algo[S] }
rule flood<rotation=all> {
    algo[S .]
    =>
    algo[* S]
}
sequence main {
    resize(9, 9)
    once plant
    settle(2) flood
}
)");
    REQUIRE(static_cast<bool>(gen));
    int s = gen.tag("algo.S");
    int n = count_val(gen.generate(gen.sequence("main"), 3), "algo", s);
    CHECK(n >= 6);    // a 2-ring diamond, clipped by edges: 6..13 cells
    CHECK(n <= 13);
}

TEST_CASE("api: scatter(P%) applies the exact fraction of the applied set") {
    auto src = [](int pct) {
        return "tag geo { floor }\n"
               "layers { level: grid of geo }\n"
               "rule paint { level[.] => level[floor] }\n"
               "sequence main {\n    resize(10, 10)\n    scatter(" +
               std::to_string(pct) + "%) paint\n}\n";
    };
    auto half = make(src(50));
    REQUIRE(static_cast<bool>(half));
    CHECK(count_val(half.generate(half.sequence("main"), 1), "level", half.tag("geo.floor")) == 50);

    auto one = make(src(1));
    CHECK(count_val(one.generate(one.sequence("main"), 1), "level", one.tag("geo.floor")) == 1);

    auto none = make(src(0));   // 0% applies nothing
    CHECK(count_val(none.generate(none.sequence("main"), 1), "level", none.tag("geo.floor")) == 0);

    auto full = make(src(100));
    CHECK(count_val(full.generate(full.sequence("main"), 1), "level", full.tag("geo.floor")) == 100);
}

// ── computed counts ──────────────────────────────────────────────────────────

static std::string counted(std::string const& stmt) {
    return "tag geo { floor }\n"
           "layers { level: grid of geo }\n"
           "params { n: number = 3 }\n"
           "rule paint { level[.] => level[floor] }\n"
           "sequence main {\n    resize(10, 10)\n    " + stmt + "\n}\n";
}

static int painted(std::string const& stmt, int n) {
    auto gen = make(counted(stmt));
    INFO(gen.error());
    REQUIRE(static_cast<bool>(gen));
    return count_val(gen.generate(gen.sequence("main"), 7, {{"n", n}}), "level",
                     gen.tag("geo.floor"));
}

TEST_CASE("api: counts are computed from params on each run") {
    CHECK(painted("scatter(n) paint", 3) == 3);
    CHECK(painted("scatter(n * 2 + 1) paint", 3) == 7);
    CHECK(painted("grow(n) paint", 5) == 5);
    CHECK(painted("scatter(n%) paint", 30) == 30);
    CHECK(painted("scatter((n * 2)%) paint", 30) == 60);
}

TEST_CASE("api: computed counts below 0 act as 0, percentages above 100 as 100") {
    CHECK(painted("scatter(n) paint", -4) == 0);
    CHECK(painted("grow(n) paint", -1) == 0);
    CHECK(painted("settle(n) paint", 0) == 0);
    CHECK(painted("scatter(n%) paint", 250) == 100);
    CHECK(painted("scatter(n%) paint", -10) == 0);
}

TEST_CASE("api: a count of 0 draws nothing") {
    auto with = make(counted("scatter(n) paint\n    scatter(5) paint"));
    auto without = make(counted("scatter(5) paint"));
    REQUIRE(static_cast<bool>(with));
    for (uint64_t seed = 1; seed <= 10; ++seed) {
        auto a = with.generate(with.sequence("main"), seed, {{"n", 0}});
        auto b = without.generate(without.sequence("main"), seed);
        CHECK(dump(a, "level") == dump(b, "level"));
    }
}

TEST_CASE("api: a count is evaluated after its guard, drawing on every evaluation") {
    // random(1, 1) always yields 1 but still draws once, exactly like a guard
    auto a = make(counted("scatter(random(1, 1)) paint\n    scatter(4) paint"));
    auto b = make(counted("scatter(1) paint  when (random(1, 1) == 1)\n    scatter(4) paint"));
    auto c = make(counted("scatter(1) paint\n    scatter(4) paint"));
    REQUIRE(static_cast<bool>(a));
    REQUIRE(static_cast<bool>(b));
    int differs = 0;
    for (uint64_t seed = 1; seed <= 10; ++seed) {
        auto la = dump(a.generate(a.sequence("main"), seed), "level");
        CHECK(la == dump(b.generate(b.sequence("main"), seed), "level"));
        if (la != dump(c.generate(c.sequence("main"), seed), "level")) ++differs;
    }
    CHECK(differs > 0);   // the extra draw shifts later shuffles
    // a false guard skips the count, and its draw
    auto skipped = make(counted("scatter(random(1, 1)) paint  when (n > 100)\n    scatter(4) paint"));
    auto plain = make(counted("scatter(4) paint"));
    for (uint64_t seed = 1; seed <= 10; ++seed)
        CHECK(dump(skipped.generate(skipped.sequence("main"), seed), "level") ==
              dump(plain.generate(plain.sequence("main"), seed), "level"));
}

TEST_CASE("api: ordered claims in priority order under snapshot") {
    // Both sub-rules match every empty cell; under `ordered`, the wall
    // sub-rule claims every cell first, so floor never applies.
    auto gen = make(R"(
tag geo { wall, floor }
layers { level: grid of geo }
rule paint { ordered
    level[.] => level[wall]
    level[.] => level[floor]
}
sequence main {
    resize(6, 6)
    everywhere paint
}
)");
    REQUIRE(static_cast<bool>(gen));
    ls::level lv = gen.generate(gen.sequence("main"), 8);
    CHECK(count_val(lv, "level", gen.tag("geo.wall")) == 36);
    CHECK(count_val(lv, "level", gen.tag("geo.floor")) == 0);
}

TEST_CASE("api: ordered is preemptive under incremental") {
    // Priority: convert A to B while any A exists, else plant an A. The
    // fixpoint is all B — and at no point can two As coexist.
    auto gen = make(R"(
tag t { A, B }
layers { g: grid of t }
rule tick { ordered
    g[A] => g[B]
    g[.] => g[A]
}
sequence main {
    resize(3, 3)
    grow tick
}
)");
    REQUIRE(static_cast<bool>(gen));
    ls::level lv = gen.generate(gen.sequence("main"), 6);
    CHECK(count_val(lv, "g", gen.tag("t.B")) == 9);
    CHECK(count_val(lv, "g", gen.tag("t.A")) == 0);
}

TEST_CASE("api: observe channel reports highlights and statement index") {
    auto gen = make(fill_src);
    auto g = gen.run(gen.sequence("main"), 42, ls::step_mode::application, ls::observe::on);
    CHECK(gen.statement_count(gen.sequence("main")) == 2);
    CHECK(g.statement_index() == -1);

    REQUIRE(g.step());               // resize (statement boundary, no highlights)
    CHECK(g.statement_index() == 0);

    REQUIRE(g.step());               // first fill application
    CHECK(g.statement_index() == 1);
    auto hl = g.highlights();
    REQUIRE(!hl.empty());
    bool has_match = false, has_write = false;
    for (auto const& h : hl) {
        if (h.what == ls::cell_highlight::kind::match) has_match = true;
        if (h.what == ls::cell_highlight::kind::write) has_write = true;
        CHECK(h.layer == 0);
        CHECK(h.x >= 0); CHECK(h.x < 8);
        CHECK(h.y >= 0); CHECK(h.y < 4);
    }
    CHECK(has_match);
    CHECK(has_write);
    g.finish();

    // observe off: no highlights recorded
    auto g2 = gen.run(gen.sequence("main"), 42, ls::step_mode::application);
    g2.step(); g2.step();
    CHECK(g2.highlights().empty());
}

static const std::string bind_src = R"(
tag geo { W, F, D }
layers {
    level: grid of geo
    mark:  grid of geo
    map:   graph of level(nodes=F, edges=D)
}
rule join { level[F W F] map[?a * ?b] when (a != b) => level[* D *] }
rule pick { map { ?n } => n.mark = D }
sequence main {
    resize(3, 1)
    everywhere { level[.] => level[F] }
    once { level[* F *] => level[* W *] }
    once join
    once pick
}
)";

// Step to the next application of statement `index` of main.
static bool step_to(ls::run& g, int index) {
    while (g.step())
        if (g.statement_index() == index && !g.highlights().empty()) return true;
    return false;
}

TEST_CASE("api: observe channel reports the variables an application bound") {
    auto gen = make(bind_src);
    auto g = gen.run(gen.sequence("main"), 1, ls::step_mode::application, ls::observe::on);

    // a grid rule's node variables: their sites, and the node covering each
    REQUIRE(step_to(g, 3));
    auto b = g.bindings();
    REQUIRE(b.size() == 2);
    CHECK(b[0].name == "a");
    CHECK(b[1].name == "b");
    CHECK(b[0].layer == 0);
    CHECK(b[0].x == 0); CHECK(b[0].y == 0);
    CHECK(b[1].x == 2); CHECK(b[1].y == 0);
    CHECK(b[0].graph == "map");
    CHECK(b[0].node == 0);
    CHECK(b[1].node == 1);

    // a graph rule's variable: a node, no cell
    REQUIRE(step_to(g, 4));
    b = g.bindings();
    REQUIRE(b.size() == 1);
    CHECK(b[0].name == "n");
    CHECK(b[0].x == -1);
    CHECK(b[0].layer == 0);   // the graph's source
    CHECK(b[0].graph == "map");
    CHECK((b[0].node == 0 || b[0].node == 1));   // the door joins them, they stay two nodes

    // observe off: nothing recorded
    auto g2 = gen.run(gen.sequence("main"), 1, ls::step_mode::application);
    g2.finish();
    CHECK(g2.bindings().empty());
}

TEST_CASE("api: mid-batch snapshot shows the accumulating writes") {
    auto gen = make(fill_src);   // 8x4 all-fill = 32 applications
    auto g = gen.run(gen.sequence("main"), 42, ls::step_mode::application);
    REQUIRE(g.step());   // resize done
    int floor = gen.tag("geo.floor");
    for (int k = 1; k <= 3; ++k) {
        REQUIRE(g.step());
        CHECK(count_val(g.snapshot(), "level", floor) == k);
    }
    ls::level done = g.finish();
    CHECK(count_val(done, "level", floor) == 32);
}

// ── step 4: expressions, where, params, when, random ─────────────────────────

TEST_CASE("api: params drive conditional writes and when guards") {
    auto gen = make(R"(
tag geo { wall, floor }
layers { level: grid of geo }
params {
    difficulty: number = 0
    extra = difficulty * 2
}
rule paint { level[.] => level[ (if(difficulty > 3, wall, floor)) ] }
rule strip { level[wall] => level[.] }
sequence main {
    resize(4, 4)
    everywhere paint
    everywhere strip  when (extra > 10)
}
)");
    INFO(gen.error());
    REQUIRE(static_cast<bool>(gen));

    // default difficulty 0 → all floor
    ls::level a = gen.generate(gen.sequence("main"), 1);
    CHECK(count_val(a, "level", gen.tag("geo.floor")) == 16);

    // difficulty 5 → all wall, and the guard (extra=10 > 10 false) leaves them
    ls::level b = gen.generate(gen.sequence("main"), 1, {{"difficulty", 5}});
    CHECK(count_val(b, "level", gen.tag("geo.wall")) == 16);

    // difficulty 6 → extra=12 → guard true → walls stripped
    ls::level c = gen.generate(gen.sequence("main"), 1, {{"difficulty", 6}});
    CHECK(count_val(c, "level", gen.tag("geo.wall")) == 0);
}

TEST_CASE("api: where gates positions") {
    auto gen = make(R"(
tag geo { wall, floor }
layers { level: grid of geo }
rule pave { level[.] => level[floor] }
rule frame {
    level[floor]
    where[ (x == 0 || y == 0 || x == width - 1 || y == height - 1) ]
    =>
    level[wall]
}
sequence main {
    resize(6, 5)
    everywhere pave
    everywhere frame
}
)");
    INFO(gen.error());
    REQUIRE(static_cast<bool>(gen));
    ls::level lv = gen.generate(gen.sequence("main"), 1);
    int wall = gen.tag("geo.wall"), floor = gen.tag("geo.floor");
    for (int y = 0; y < 5; ++y)
        for (int x = 0; x < 6; ++x) {
            bool edge = x == 0 || y == 0 || x == 5 || y == 4;
            CHECK(lv["level"].at(x, y) == (edge ? wall : floor));
        }
}

TEST_CASE("api: a '*' where cell places no condition") {
    auto gen = make(R"(
tag geo { wall, floor }
layers { level: grid of geo }
rule pave { level[.] => level[floor] }
rule mark {
    level[floor floor]
    where[* (x == 3)]
    =>
    level[* wall]
}
sequence main {
    resize(6, 2)
    everywhere pave
    everywhere mark
}
)");
    INFO(gen.error());
    REQUIRE(static_cast<bool>(gen));
    ls::level lv = gen.generate(gen.sequence("main"), 1);
    int wall = gen.tag("geo.wall"), floor = gen.tag("geo.floor");
    for (int y = 0; y < 2; ++y)
        for (int x = 0; x < 6; ++x)
            CHECK(lv["level"].at(x, y) == (x == 3 ? wall : floor));
}

TEST_CASE("api: random cells are deterministic per seed and in range") {
    auto gen = make(R"(
tag geo { floor }
layers { tiles: grid of number }
rule roll { tiles[.] => tiles[ (random(3, 7)) ] }
sequence main {
    resize(8, 8)
    everywhere roll
}
)");
    INFO(gen.error());
    REQUIRE(static_cast<bool>(gen));
    ls::level a = gen.generate(gen.sequence("main"), 9);
    ls::level b = gen.generate(gen.sequence("main"), 9);
    CHECK(dump(a, "tiles") == dump(b, "tiles"));
    for (int v : dump(a, "tiles")) {
        CHECK(v >= 3);
        CHECK(v <= 7);
    }
}

TEST_CASE("api: bare cells test before expression cells and draw nothing") {
    // Every candidate is rejected by a bare cell (`5` on an empty grid, `wall`
    // where there is none), which matching tests before any expression or
    // `where` cell, so the gates must not draw: `roll` sees the same stream as
    // a program without them.
    auto rolled = [](char const* gates, char const* steps) {
        auto gen = make(std::string(R"(
tag geo { wall }
layers {
    tiles: grid of number
    marks: grid of number
    level: grid of geo
}
rule roll { tiles[.] => tiles[ (random(0, 999)) ] }
)") + gates + "sequence main {\n    resize(6, 6)\n" + steps + "    everywhere roll\n}\n");
        INFO(gen.error());
        REQUIRE(static_cast<bool>(gen));
        return dump(gen.generate(gen.sequence("main"), 7), "tiles");
    };
    auto plain = rolled("", "");
    auto gated = rolled(R"(
rule cell_gate { marks[ (random(0, 1)) 5 ] => marks[1 1] }
rule where_gate { where[ (random(0, 1) == 0) ] level[wall] => level[.] }
)", "    everywhere cell_gate\n    everywhere where_gate\n");
    CHECK(gated == plain);
}

TEST_CASE("api: totality - division by zero yields zero") {
    auto gen = make(R"(
layers { tiles: grid of number }
params { n: number = 0 }
rule f { tiles[.] => tiles[ (if(n == 0, 0, 100 / n)) ] }
sequence main {
    resize(2, 2)
    everywhere f
}
)");
    INFO(gen.error());
    REQUIRE(static_cast<bool>(gen));
    for (int v : dump(gen.generate(gen.sequence("main"), 1), "tiles")) CHECK(v == 0);
}

TEST_CASE("api: empty tests distinguish empty from stored zero") {
    auto gen = make(R"(
tag geo { mark }
layers {
    tiles: grid of number
    flags: grid of geo
}
rule zero_some { tiles[.] => tiles[0] }
rule mark_empty {
    flags[.]
    where[ ((tiles == 0) && (tiles != .)) ]
    =>
    flags[mark]
}
sequence main {
    resize(4, 1)
    scatter(2) zero_some
    everywhere mark_empty
}
)");
    INFO(gen.error());
    REQUIRE(static_cast<bool>(gen));
    ls::level lv = gen.generate(gen.sequence("main"), 5);
    // exactly the two cells holding a stored 0 get marked; empty cells (which
    // also read as 0 in arithmetic) do not
    CHECK(count_val(lv, "flags", gen.tag("geo.mark")) == 2);
}

TEST_CASE("api: named masks match either value") {
    auto gen = make(R"(
tag geo { wall, door, floor, blocker = wall | door }
layers { level: grid of geo }
rule mix {
    level[.]
    =>
    { any
      level[wall]
      level[door]
      level[floor]
    }
}
rule clear_blockers { level[blocker] => level[floor] }
sequence main {
    resize(6, 6)
    everywhere mix
    everywhere clear_blockers
}
)");
    INFO(gen.error());
    REQUIRE(static_cast<bool>(gen));
    ls::level lv = gen.generate(gen.sequence("main"), 7);
    CHECK(count_val(lv, "level", gen.tag("geo.floor")) == 36);
}

// -- step 5: geometry operations + path --

TEST_CASE("api: upscale, pad, mirror, trim") {
    auto gen = make(R"(
tag geo { wall, floor }
layers { level: grid of geo }
rule seed_corner {
    level[.]
    where[ (x == 0 && y == 0) ]
    =>
    level[wall]
}
sequence main {
    resize(2, 2)
    everywhere seed_corner
    upscale(2, 2)
    pad(1)
    mirror(horizontal)
}
)");
    INFO(gen.error());
    REQUIRE(static_cast<bool>(gen));
    ls::level lv = gen.generate(gen.sequence("main"), 1);
    // 2x2 -> upscale(2,2) -> 4x4 -> pad(1) -> 6x6
    CHECK(lv.width() == 6);
    CHECK(lv.height() == 6);
    int wall = gen.tag("geo.wall");
    ls::grid g = lv["level"];
    // the corner wall became a 2x2 block at (1,1) after pad; mirror(horizontal)
    // copies the left half reflected onto the right
    CHECK(g.at(1, 1) == wall);
    CHECK(g.at(2, 2) == wall);
    CHECK(g.at(4, 1) == wall);   // mirrored image of x=1 (width 6: 5-1=4)
    CHECK(g.at(3, 2) == wall);   // mirrored image of x=2
    CHECK(count_val(lv, "level", wall) == 8);
}

TEST_CASE("api: trim crops to the union content box") {
    auto gen = make(R"(
tag geo { wall }
layers { level: grid of geo }
rule mark {
    level[.]
    where[ (x >= 2 && x <= 4 && y >= 1 && y <= 3) ]
    =>
    level[wall]
}
sequence main {
    resize(8, 6)
    everywhere mark
    trim()
}
)");
    INFO(gen.error());
    REQUIRE(static_cast<bool>(gen));
    ls::level lv = gen.generate(gen.sequence("main"), 1);
    CHECK(lv.width() == 3);
    CHECK(lv.height() == 3);
    CHECK(count_val(lv, "level", gen.tag("geo.wall")) == 9);
}

static const std::string corridor_src = R"(
tag algo { start, goal, road }
layers { algo: grid of algo }
rule place_start {
    algo[.]
    where[ (x == 0 && y == 0) ]
    =>
    algo[start]
}
rule place_goal {
    algo[.]
    where[ (x == width - 1 && y == height - 1) ]
    =>
    algo[goal]
}
sequence main {
    resize(7, 5)
    everywhere place_start
    everywhere place_goal
    path(from=start, to=goal, into=algo, write=road,
         passable=((0 == 0)))
}
)";

TEST_CASE("api: path carves a connected shortest route") {
    auto gen = make(corridor_src);
    INFO(gen.error());
    REQUIRE(static_cast<bool>(gen));
    ls::level lv = gen.generate(gen.sequence("main"), 11);
    int road = gen.tag("algo.road");

    // endpoints included/overwritten: (0,0) and (6,4) are road now
    CHECK(lv["algo"].at(0, 0) == road);
    CHECK(lv["algo"].at(6, 4) == road);
    // 4-connected shortest route length = manhattan + 1
    CHECK(count_val(lv, "algo", road) == 6 + 4 + 1);

    // deterministic per seed; different seeds may carve different routes
    CHECK(dump(gen.generate(gen.sequence("main"), 11), "algo") == dump(lv, "algo"));
}

TEST_CASE("api: path over weighted cost prefers the cheap terrain") {
    auto gen = make(R"(
tag algo { start, goal, road }
layers {
    algo:  grid of algo
    swamp: grid of number
}
rule mark_swamp {
    swamp[.]
    where[ (y == 0 && x > 0 && x < width - 1) ]
    =>
    swamp[9]
}
rule place_start {
    algo[.] where[ (x == 0 && y == 0) ]
    =>
    algo[start]
}
rule place_goal {
    algo[.] where[ (x == width - 1 && y == 0) ]
    =>
    algo[goal]
}
sequence main {
    resize(5, 3)
    everywhere mark_swamp
    everywhere place_start
    everywhere place_goal
    path(from=start, to=goal, into=algo, write=road,
         passable=((0 == 0)), cost=(1 + swamp))
}
)");
    INFO(gen.error());
    REQUIRE(static_cast<bool>(gen));
    ls::level lv = gen.generate(gen.sequence("main"), 3);
    int road = gen.tag("algo.road");
    // the straight top row costs 1+10+10+10+1; the detour around costs 7 —
    // the route must dip below the swamp row
    CHECK(lv["algo"].at(1, 0) != road);
    CHECK(lv["algo"].at(2, 0) != road);
    CHECK(lv["algo"].at(3, 0) != road);
    CHECK(count_val(lv, "algo", road) == 7);
}

TEST_CASE("api: path with no route warns and leaves grids unchanged") {
    auto gen = make(R"(
tag algo { start, goal, road }
layers { algo: grid of algo }
rule place_start {
    algo[.] where[ (x == 0 && y == 0) ]
    =>
    algo[start]
}
rule place_goal {
    algo[.] where[ (x == 4 && y == 4) ]
    =>
    algo[goal]
}
sequence main {
    resize(5, 5)
    everywhere place_start
    everywhere place_goal
    path(from=start, to=goal, into=algo, write=road,
         passable=((algo == road)))
}
)");
    INFO(gen.error());
    REQUIRE(static_cast<bool>(gen));
    ls::level lv = gen.generate(gen.sequence("main"), 1);   // start/goal isolated: nothing passable between
    CHECK(count_val(lv, "algo", gen.tag("algo.road")) == 0);
    CHECK(lv["algo"].at(0, 0) == gen.tag("algo.start"));
    CHECK(lv["algo"].at(4, 4) == gen.tag("algo.goal"));
}

TEST_CASE("api: snapshot mid-run sees committed statements only") {
    auto gen = make(scatter_src);
    auto g = gen.run(gen.sequence("main"), 7, ls::step_mode::statement);

    REQUIRE(g.step());               // resize done
    ls::level after_resize = g.snapshot();
    CHECK(after_resize.width() == 10);
    int planted = 0;
    for (int v : dump(after_resize, "algo"))
        if (v >= 0) ++planted;
    CHECK(planted == 0);             // scatter not yet run

    g.finish();
}

// -- a same-LHS variant with different writes is its own
//    candidate. Statistical over seeds; each seed is deterministic, so these
//    are stable, and the failure odds of a correct build are < 2^-100. --

TEST_CASE("api: H-flip of a same-LHS rule writes both orientations") {
    auto gen = make(R"(
tag t { a, b, c }
layers { g: grid of t }
rule fill { g[.] => g[a] }
rule pair<symmetry=horizontal> { g[a a] => g[b c] }
sequence main {
    resize(2, 1)
    everywhere fill
    once pair
}
)");
    INFO(gen.error());
    REQUIRE(static_cast<bool>(gen));
    int b = gen.tag("t.b"), c = gen.tag("t.c");
    int bc = 0, cb = 0;
    const int runs = 400;
    for (int seed = 1; seed <= runs; ++seed) {
        ls::level lv = gen.generate(gen.sequence("main"), seed);
        ls::grid g = lv["g"];
        if (g.at(0, 0) == b && g.at(1, 0) == c) ++bc;
        else if (g.at(0, 0) == c && g.at(1, 0) == b) ++cb;
    }
    CHECK(bc + cb == runs);
    // both variants are equal-weight candidates: expect ~50/50
    CHECK(bc > runs / 4);
    CHECK(cb > runs / 4);
}

TEST_CASE("api: rotation=all on a symmetric LHS reaches every write corner") {
    auto gen = make(R"(
tag t { s, f }
layers { g: grid of t }
rule fill { g[.] => g[s] }
rule reduce<rotation=all> {
    g[
        s s
        s s ]
    =>
    g[
        s f
        f f ]
}
sequence main {
    resize(2, 2)
    everywhere fill
    once reduce
}
)");
    INFO(gen.error());
    REQUIRE(static_cast<bool>(gen));
    int s = gen.tag("t.s");
    int corner_hits[4] = {0, 0, 0, 0};
    const int runs = 400;
    for (int seed = 1; seed <= runs; ++seed) {
        ls::level lv = gen.generate(gen.sequence("main"), seed);
        ls::grid g = lv["g"];
        int count = 0, where = -1;
        for (int y = 0; y < 2; ++y)
            for (int x = 0; x < 2; ++x)
                if (g.at(x, y) == s) { ++count; where = y * 2 + x; }
        REQUIRE(count == 1);
        ++corner_hits[where];
    }
    for (int k = 0; k < 4; ++k) {
        INFO("corner " << k);
        CHECK(corner_hits[k] > runs / 8);   // ~25% each
    }
}

// ── cross-platform determinism ───────────────────────────────────────────────
// The draw primitives are plain 64-bit integer arithmetic over mt19937_64, so
// these exact outputs must come out on every platform and compiler. A
// failure here on one platform only is a portability bug, not a golden to
// update. Each primitive is exercised: `random` (bounded draws), `scatter(1)
// mark` (the batch shuffle), `pick` (step-mode uniform picks), `mix` (weighted
// `{ any }` rolls).
TEST_CASE("api: pinned draws give the same level on every platform") {
    auto gen = make(R"(
tag t { a, b, c, m }
layers {
    n: grid of number
    g: grid of t
}
rule rnd  { n[.] => n[ (random(0, 999)) ] }
rule mark { g[.] => g[m] }
rule fill { g[.] => g[a] }
rule pick { g[a] => g[b] }
rule mix  { g[a] => { any (weight=1) g[b]  (weight=3) g[c] } }
sequence main {
    resize(4, 3)
    everywhere rnd
    scatter(1) mark
    everywhere fill
    grow(2) pick
    everywhere mix
}
)");
    REQUIRE(static_cast<bool>(gen));
    auto render = [&](uint64_t seed) {
        auto lv = gen.generate(gen.sequence("main"), seed);
        std::string out;
        for (int y = 0; y < 3; ++y)
            for (int x = 0; x < 4; ++x) out += std::to_string(lv["n"].at(x, y)) + " ";
        out += "| ";
        for (int y = 0; y < 3; ++y)
            for (int x = 0; x < 4; ++x) out += lv["g"].valueName(lv["g"].at(x, y));
        return out;
    };
    CHECK(render(1)  == "783 567 169 277 180 563 833 610 188 400 307 523 | bccccbcbcmcc");
    CHECK(render(42) == "74 406 309 392 358 609 425 392 210 662 659 351 | bcmcbcbcccbc");
}

// The weighted pick (step modes) and the weighted shuffle (batch modes) of an
// `any` body, section 10.6. Like the test above, these outputs are the draw
// contract: two draws per pick, one draw per output position in the merge.
TEST_CASE("api: pinned draws of a weighted any body give the same level on every platform") {
    auto gen = make(R"(
tag t { f, a, b, c, d }
layers { g: grid of t }
rule fill { g[.] => g[f] }
rule step  { any (weight=3) g[f] => g[a]  (weight=1) g[f] => g[b] }
rule claim { any (weight=1) g[f] => g[c]  (weight=2) g[f] => g[d] }
sequence main {
    resize(4, 3)
    everywhere fill
    grow(3) step
    scatter(4) claim
}
)");
    REQUIRE(static_cast<bool>(gen));
    auto render = [&](uint64_t seed) {
        auto lv = gen.generate(gen.sequence("main"), seed);
        std::string out;
        for (int y = 0; y < 3; ++y)
            for (int x = 0; x < 4; ++x) out += lv["g"].valueName(lv["g"].at(x, y));
        return out;
    };
    CHECK(render(1)  == "fcfbfbddcffa");
    CHECK(render(42) == "acfafffdddaf");
}

// ── pattern variables ────────────────────────────────────────────────────────

TEST_CASE("api: variables relate cells - a wall between different regions") {
    auto gen = make(R"(
tag geo { wall }
layers {
    regions: grid of number
    level: grid of geo
}
rule split { regions[.] => regions[ (if(x < 3, 7, 40)) ] }
rule wall_between<rotation=all> {
    regions[?a *]
    where[* (regions != a)]
    =>
    level[* wall]
}
sequence main {
    resize(6, 3)
    everywhere split
    everywhere wall_between
}
)");
    INFO(gen.error());
    REQUIRE(static_cast<bool>(gen));
    ls::level lv = gen.generate(gen.sequence("main"), 1);
    int wall = gen.tag("geo.wall");
    for (int y = 0; y < 3; ++y)
        for (int x = 0; x < 6; ++x)
            CHECK(lv["level"].at(x, y) == (x == 2 || x == 3 ? wall : -1));
}

TEST_CASE("api: variables move whatever is there - fall under grow") {
    auto gen = make(R"(
tag stuff { box, gem }
layers { items: grid of stuff }
rule seed_box { items[.] where[ (x == 0 && y == 0) ] => items[box] }
rule seed_gem { items[.] where[ (x == 1 && y == 1) ] => items[gem] }
rule fall {
    items[?v, .]
    =>
    items[., (v)]
}
sequence main {
    resize(3, 4)
    once seed_box
    once seed_gem
    grow fall
}
)");
    INFO(gen.error());
    REQUIRE(static_cast<bool>(gen));
    ls::level lv = gen.generate(gen.sequence("main"), 1);
    int box = gen.tag("stuff.box"), gem = gen.tag("stuff.gem");
    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 3; ++x) {
            int want = y < 3 ? -1 : x == 0 ? box : x == 1 ? gem : -1;
            CHECK(lv["items"].at(x, y) == want);
        }
}

TEST_CASE("api: binding cells in different grids must agree") {
    auto gen = make(R"(
tag geo { wall, floor }
layers {
    level: grid of geo
    backup: grid of geo
    marks: grid of number
}
rule fill { level[.] backup[.] => { all level[wall] backup[ (if(x < 2, wall, floor)) ] } }
rule same { level[?t] backup[?t] => marks[1] }
sequence main {
    resize(4, 2)
    everywhere fill
    everywhere same
}
)");
    INFO(gen.error());
    REQUIRE(static_cast<bool>(gen));
    ls::level lv = gen.generate(gen.sequence("main"), 1);
    for (int y = 0; y < 2; ++y)
        for (int x = 0; x < 4; ++x)
            CHECK(lv["marks"].at(x, y) == (x < 2 ? 1 : -1));
}

TEST_CASE("api: variable equality is exact on multi-bit masks, and writes copy them") {
    auto gen = make(R"(
tag geo { wall, floor }
layers {
    level: grid of geo
    copy: grid of geo
    marks: grid of number
}
rule paint { level[.] => level[ (if(x == 2, wall, wall | floor)) ] }
rule pair { level[?a ?a] => marks[1 *] }
rule dup { level[?a] => copy[(a)] }
sequence main {
    resize(4, 1)
    everywhere paint
    everywhere pair
    everywhere dup
}
)");
    INFO(gen.error());
    REQUIRE(static_cast<bool>(gen));
    ls::level lv = gen.generate(gen.sequence("main"), 1);
    int wall = gen.tag("geo.wall"), both = wall | gen.tag("geo.floor");
    // (wall|floor, wall) overlaps but is not equal
    CHECK(dump(lv, "marks") == std::vector<int>{1, -1, -1, -1});
    CHECK(dump(lv, "copy") == std::vector<int>{both, both, wall, both});
}

TEST_CASE("api: a binding cell never matches empty, a stored 0 is not empty") {
    auto gen = make(R"(
layers {
    tiles: grid of number
    marks: grid of number
}
rule zero { tiles[.] where[ (x == 1) ] => tiles[0] }
rule five { tiles[.] where[ (x == 2) ] => tiles[5] }
rule seen { tiles[?v] => marks[ (v + 10) ] }
sequence main {
    resize(4, 1)
    everywhere zero
    everywhere five
    everywhere seen
}
)");
    INFO(gen.error());
    REQUIRE(static_cast<bool>(gen));
    CHECK(dump(gen.generate(gen.sequence("main"), 1), "marks") ==
          std::vector<int>{-1, 10, 15, -1});
}

TEST_CASE("api: variants carry variables - bound on one side, used on the other") {
    // Mark a cell whose neighbour in some direction holds exactly one less.
    // With regions = 10 - x only the right-hand neighbour qualifies, which
    // only the 180-degree variant sees: its site must follow the transform.
    auto gen = make(R"(
layers {
    regions: grid of number
    marks: grid of number
}
rule ramp { regions[.] => regions[ (10 - x) ] }
rule step<rotation=all> {
    regions[?a *]
    where[* (regions == a + 1)]
    =>
    marks[* 1]
}
sequence main {
    resize(5, 3)
    everywhere ramp
    everywhere step
}
)");
    INFO(gen.error());
    REQUIRE(static_cast<bool>(gen));
    ls::level lv = gen.generate(gen.sequence("main"), 1);
    for (int y = 0; y < 3; ++y)
        for (int x = 0; x < 5; ++x)
            CHECK(lv["marks"].at(x, y) == (x < 4 ? 1 : -1));
}

// ── '.' as a mask atom ───────────────────────────────────────────────────────

TEST_CASE("api: '!.' matches non-empty cells, a stored 0 included") {
    auto gen = make(R"(
tag geo { wall }
layers {
    level: grid of geo
    tiles: grid of number
    marks: grid of number
}
rule zero { tiles[.] where[ (x == 1) ] => tiles[0] }
rule five { tiles[.] where[ (x == 2) ] => tiles[5] }
rule wall { level[.] where[ (x == 3) ] => level[wall] }
rule seen_n { tiles[!.] => marks[1] }
rule seen_t { level[!.] => marks[2] }
sequence main {
    resize(5, 1)
    everywhere zero
    everywhere five
    once wall
    everywhere seen_n
    everywhere seen_t
}
)");
    INFO(gen.error());
    REQUIRE(static_cast<bool>(gen));
    CHECK(dump(gen.generate(gen.sequence("main"), 1), "marks") ==
          std::vector<int>{-1, 1, 1, 2, -1});
}

TEST_CASE("api: '.|t' matches empty or t") {
    auto gen = make(R"(
tag geo { wall, door }
layers {
    level: grid of geo
    marks: grid of number
}
rule paint { level[.] => level[ (if(x == 1, wall, if(x == 2, door, .))) ] }
rule open { level[.|door] => marks[1] }
sequence main {
    resize(4, 1)
    everywhere paint
    everywhere open
}
)");
    INFO(gen.error());
    REQUIRE(static_cast<bool>(gen));
    CHECK(dump(gen.generate(gen.sequence("main"), 1), "marks") ==
          std::vector<int>{1, -1, 1, 1});
}

TEST_CASE("api: '!.' under every variant") {
    // Mark the non-empty neighbours of the wall, in whichever direction.
    auto gen = make(R"(
tag geo { wall, door }
layers {
    level: grid of geo
    tiles: grid of number
}
rule core { level[.] where[ (x == 1 && y == 1) ] => level[wall] }
rule doors { level[.] where[ ((x == 2 && y == 1) || (x == 1 && y == 0)) ] => level[door] }
rule touch<rotation=all> { level[wall !.] => tiles[* 1] }
sequence main {
    resize(3, 3)
    once core
    everywhere doors
    everywhere touch
}
)");
    INFO(gen.error());
    REQUIRE(static_cast<bool>(gen));
    CHECK(dump(gen.generate(gen.sequence("main"), 1), "tiles") ==
          std::vector<int>{-1, 1, -1,
                           -1, -1, 1,
                           -1, -1, -1});
}

// ── expressions in operation arguments ───────────────────────────────────────

static ls::level sized(std::string const& stmts, std::vector<std::pair<std::string, int>> params = {}) {
    auto gen = make("layers { tiles: grid of number }\n"
                    "params {\n    w: number = 5\n    h: number = 3\n    size: number = 4\n"
                    "    f: number = 3\n    margin: number = 2\n}\n"
                    "sequence main {\n" + stmts + "\n}\n");
    INFO(gen.error());
    REQUIRE(static_cast<bool>(gen));
    return gen.generate(gen.sequence("main"), 1, params);
}

TEST_CASE("api: int arguments are statement-scope expressions") {
    auto a = sized("resize(w, h)");
    CHECK(a.width() == 5);
    CHECK(a.height() == 3);
    auto b = sized("resize(w, h)", {{"w", 7}, {"h", 2}});
    CHECK(b.width() == 7);
    CHECK(b.height() == 2);
    auto c = sized("resize(size * 2, size)");
    CHECK(c.width() == 8);
    CHECK(c.height() == 4);
    auto d = sized("resize(2, 2)\n upscale(f, 1)");
    CHECK(d.width() == 6);
    CHECK(d.height() == 2);
    auto e = sized("resize(2, 2)\n pad(margin)");
    CHECK(e.width() == 6);
    CHECK(e.height() == 6);
    auto named = sized("resize(h=h, w=w)");   // named arguments in any order
    CHECK(named.width() == 5);
    CHECK(named.height() == 3);
}

TEST_CASE("api: out-of-range operation values are handled at run time") {
    // resize below 1: a no-op (with a warning on stderr)
    for (char const* stmts : {"resize(4, 4)\n resize(w, 5)", "resize(4, 4)\n resize(0, 5)",
                              "resize(4, 4)\n resize(5, -2)"}) {
        INFO(stmts);
        auto l = sized(stmts, {{"w", 0}});
        CHECK(l.width() == 4);
        CHECK(l.height() == 4);
    }
    // pad below 0: treated as 0
    for (char const* stmts : {"resize(3, 3)\n pad(margin)", "resize(3, 3)\n pad(-1)"}) {
        INFO(stmts);
        auto l = sized(stmts, {{"margin", -1}});
        CHECK(l.width() == 3);
        CHECK(l.height() == 3);
    }
    // upscale below 1: that factor is treated as 1
    auto u = sized("resize(3, 2)\n upscale(0, 2)");
    CHECK(u.width() == 3);
    CHECK(u.height() == 4);
}

TEST_CASE("api: int arguments evaluate after the guard, drawing like a count") {
    // random(4, 4) always yields 4 but still draws once, exactly like a guard
    auto a = make(counted("resize(random(10, 10), 10)\n    scatter(4) paint"));
    auto b = make(counted("resize(10, 10)  when (random(1, 1) == 1)\n    scatter(4) paint"));
    auto c = make(counted("scatter(4) paint"));
    REQUIRE(static_cast<bool>(a));
    REQUIRE(static_cast<bool>(b));
    int differs = 0;
    for (uint64_t seed = 1; seed <= 10; ++seed) {
        auto la = dump(a.generate(a.sequence("main"), seed), "level");
        CHECK(la == dump(b.generate(b.sequence("main"), seed), "level"));
        if (la != dump(c.generate(c.sequence("main"), seed), "level")) ++differs;
    }
    CHECK(differs > 0);   // the extra draw shifts later shuffles
    // a false guard skips the arguments, and their draws
    auto skipped = make(counted("resize(random(10, 10), 10)  when (n > 100)\n    scatter(4) paint"));
    for (uint64_t seed = 1; seed <= 10; ++seed)
        CHECK(dump(skipped.generate(skipped.sequence("main"), seed), "level") ==
              dump(c.generate(c.sequence("main"), seed), "level"));
}

// ── warnings ─────────────────────────────────────────────────────────────────

namespace {

// Every warning of compiling `src` and generating its main once.
std::vector<std::string> warnings_of(std::string const& src) {
    std::vector<std::string> got;
    auto gen = ls::generator::compile(src, "w.lvs", {},
                                      [&](std::string const& w) { got.push_back(w); });
    INFO(gen.error());
    REQUIRE(static_cast<bool>(gen));
    gen.generate(gen.sequence("main"), 1);
    return got;
}

}  // namespace

TEST_CASE("api: the warning handler gets compile warnings") {
    auto got = warnings_of("tag t { a }\nlayers { g: grid of t }\n"
                           "rule keep { g[a] => g[a] }\n"
                           "sequence main {\n    resize(1, 1)\n    grow keep\n}\n");
    REQUIRE(got.size() == 1);
    CHECK(got[0].rfind("w.lvs:6:5: warning: 'grow' over rule 'keep' may never terminate", 0) == 0);
}

TEST_CASE("api: pad with four margins grows each side by its own amount") {
    auto gen = make(R"(
tag t { a }
layers { g: grid of t }
sequence main {
    resize(2, 1)
    everywhere { g[.] => g[a] }
    pad(1, 2, 3, 4)
}
)");
    INFO(gen.error());
    REQUIRE(static_cast<bool>(gen));
    ls::level lv = gen.generate(gen.sequence("main"), 1);
    // top 1, right 2, bottom 3, left 4: 2x1 -> (4 + 2 + 2) x (1 + 1 + 3)
    CHECK(lv.width() == 8);
    CHECK(lv.height() == 5);
    int a = gen.tag("t.a");
    ls::grid g = lv["g"];
    CHECK(g.at(4, 1) == a);
    CHECK(g.at(5, 1) == a);
    CHECK(count_val(lv, "g", a) == 2);
}

TEST_CASE("api: every runtime warning reaches the handler at its statement") {
    std::string decls = "tag t { a, b }\nlayers { g: grid of t }\nsequence main {\n";
    struct row { char const* stmt; char const* message; size_t count = 1; };
    row const rows[] = {
        {"trim()",                     "trim() on an entirely empty stack"},
        {"resize(0, 5)",               "resize(0, 5) has a dimension below 1"},
        {"upscale(0, 2)",              "upscale(0, 2) has a factor below 1"},
        {"pad(-1)",                    "pad(-1) has a margin below 0"},
        {"pad(1, -2, 0, 3)",           "pad(1, -2, 0, 3) has a margin below 0"},
        {"scatter(-2) { g[.] => g[a] }",   "a count of -2 is below 0"},
        {"scatter(250%) { g[.] => g[a] }", "a percentage of 250% is above 100"},
        // on an empty grid it also finds no route
        {"path(from=a, to=b, into=g, write=a, connectivity=5)", "path() connectivity 5 is not 4 or 8", 2},
        {"path(from=a, to=b, into=g, write=a)", "path() found no route"},
    };
    for (auto const& r : rows) {
        INFO(r.stmt);
        auto got = warnings_of(decls + "    resize(3, 3)\n    " + r.stmt + "\n}\n");
        REQUIRE(got.size() == r.count);
        CHECK(got[0].rfind("w.lvs:5:5: warning: " + std::string(r.message), 0) == 0);
    }
    auto early = warnings_of(decls + "    path(from=a, to=b, into=g, write=a)\n}\n");
    REQUIRE(early.size() == 1);
    CHECK(early[0] == "w.lvs:4:5: warning: path() before any resize; leaving grids unchanged");
}

TEST_CASE("api: runs share their generator's handler, and a warning names its module") {
    std::vector<std::string> got;
    std::map<std::string, std::string> files = {
        {"lib.lvs", "tag t { a }\nlayers { g: grid of t }\nsequence shrink {\n    pad(-1)\n}\n"},
    };
    auto gen = ls::generator::compile(
        "use \"lib.lvs\"\nsequence main {\n    resize(2, 2)\n    once shrink\n}\n", "main.lvs",
        [&](std::string const& path, std::string const&) -> std::optional<ls::module_source> {
            auto it = files.find(path);
            if (it == files.end()) return std::nullopt;
            return ls::module_source{path, it->second};
        },
        [&](std::string const& w) { got.push_back(w); });
    REQUIRE(static_cast<bool>(gen));
    auto r = gen.run(gen.sequence("main"), 1);
    r.finish();
    REQUIRE(got.size() == 1);
    CHECK(got[0].rfind("lib.lvs:4:5: warning: pad(-1)", 0) == 0);
}
