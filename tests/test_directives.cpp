#include "directives.hpp"
#include "inspect.hpp"
#include "lexer.hpp"
#include <catch2/catch_test_macros.hpp>

using namespace ls;

// Tool directives (Appendix B): `// @key=value` comments read by the tools.

static directive_set read(std::string const& src) { return read_directives(src, "test.lvs"); }

static bool warns(directive_set const& d, std::string const& needle) {
    for (auto const& w : d.warnings.all)
        if (w.message.find(needle) != std::string::npos) return true;
    return false;
}

TEST_CASE("directives: the lexer keeps directive comments only") {
    diagnostics diags;
    std::vector<directive_comment> dc;
    auto toks = lex("// plain\n// @seed=4\na // @speed=1\n\n// see @seed\nb", "t", diags, &dc);
    REQUIRE(dc.size() == 2);
    CHECK(dc[0].line == 2);
    CHECK(dc[0].leading);
    CHECK(!dc[0].trailing);
    CHECK(dc[0].code_line == 3);
    CHECK(dc[1].trailing);
    CHECK(dc[1].code_line == 3);
    CHECK(dc[1].text == " @speed=1");
    CHECK(toks.size() == 8);   // \n \n a \n \n \n b <end> - comments stay out of the stream
}

TEST_CASE("directives: the spec's examples attach") {
    auto d = read(R"(// @seed=42
// Fill-and-carve dungeon.
tag algo {
    F   // @name=floor
    W   // @name=wall
}
layers {
    level:   grid of algo
    tiles:   grid of number
}
sequence main {
    resize(60, 40)
    everywhere { level[.] => level[W] }   // @speed=0
    // @speed=100

    // a note
    everywhere { level[W] => level[F] }
}
)");
    CHECK(d.warnings.all.empty());
    CHECK(d.seed() == 42u);
    REQUIRE(d.find("name", directive_target::tag_value, "algo", "F"));
    CHECK(d.find("name", directive_target::tag_value, "algo", "F")->value == "floor");
    CHECK(d.find("name", directive_target::tag_value, "algo", "W")->value == "wall");
    CHECK(d.find("speed", directive_target::statement, "main", "", 1)->number == 0);
    CHECK(d.find("speed", directive_target::statement, "main", "", 2)->number == 100);   // stacked past a comment
}

TEST_CASE("directives: @hold attaches to statements, beside @speed") {
    auto d = read("tag t { a }\nlayers {\n g: grid of t\n}\nsequence main {\n"
                  "    resize(4, 4)   // @speed=0 @hold=12\n"
                  "    // @hold=3\n"
                  "    everywhere { g[.] => g[a] }\n"
                  "}\n");
    CHECK(d.warnings.all.empty());
    CHECK(d.find("speed", directive_target::statement, "main", "", 0)->number == 0);
    CHECK(d.find("hold", directive_target::statement, "main", "", 0)->number == 12);
    CHECK(d.find("hold", directive_target::statement, "main", "", 1)->number == 3);
    CHECK(warns(read("tag t { a }\nlayers {\n g: grid of t // @hold=1\n}\n"), "needs a statement"));
    CHECK(warns(read("tag t {\n a // @hold=x\n}\n"), "'@hold' takes a number, got 'x'"));
}

TEST_CASE("directives: a negative @speed slows a statement; other keys stay unsigned") {
    auto d = read("tag t { a }\nlayers {\n g: grid of t\n}\nsequence main {\n"
                  "    resize(4, 4)   // @speed=-6\n"
                  "    everywhere { g[.] => g[a] }   // @speed=-0\n"
                  "}\n");
    CHECK(d.warnings.all.empty());
    auto const* p = d.find("speed", directive_target::statement, "main", "", 0);
    REQUIRE(p);
    CHECK(p->number == 6);
    CHECK(p->negative);
    CHECK(p->value == "-6");
    CHECK(!d.find("speed", directive_target::statement, "main", "", 1)->negative);   // -0 is 0
    CHECK(warns(read("tag t { a }\nsequence main {\n resize(4, 4) // @hold=-1\n}\n"),
                "'@hold' cannot be negative, got '-1'"));
    CHECK(warns(read("// @seed=-1\ntag t { a }\n"), "cannot be negative"));
    CHECK(warns(read("tag t { a }\nsequence main {\n resize(4, 4) // @speed=-\n}\n"),
                "malformed directive comment"));
    CHECK(warns(read("tag t { a }\nsequence main {\n resize(4, 4) // @speed=-99999999999\n}\n"),
                "out of range"));
    CHECK(warns(read("tag t {\n a // @name=-1\n}\n"), "takes a name"));
}

TEST_CASE("directives: malformed comments, unknown keys and bad values warn") {
    auto d = read("// @seed 42\n// @seed=4 see notes\n// @frob=1 @seed=x\ntag t { a }\n");
    CHECK(d.all.empty());
    CHECK(warns(d, "malformed directive comment"));
    CHECK(warns(d, "unknown directive '@frob'"));
    CHECK(warns(d, "'@seed' takes a number, got 'x'"));
    CHECK(read("// @seed=18446744073709551615\ntag t { a }\n").seed() == UINT64_MAX);
    CHECK(warns(read("// @seed=18446744073709551616\ntag t { a }\n"), "out of range"));
    CHECK(warns(read("tag t {\n a // @name=1\n}\n"), "takes a name"));
}

TEST_CASE("directives: @color gives a tag value a default color") {
    auto d = read("tag t {\n"
                  "    a   // @color=#ff8800\n"
                  "    b   // @name=bee @color=#0A0b0C\n"
                  "    c\n"
                  "}\n");
    CHECK(d.warnings.all.empty());
    CHECK(d.find("color", directive_target::tag_value, "t", "a")->number == 0xff8800);
    CHECK(d.find("color", directive_target::tag_value, "t", "b")->number == 0x0a0b0c);
    CHECK(d.find("color", directive_target::tag_value, "t", "c") == nullptr);
    CHECK(warns(read("tag t {\n a // @color=red\n}\n"), "takes a color like #ff8800, got 'red'"));
    CHECK(warns(read("tag t {\n a // @color=#fff\n}\n"), "takes a color"));
    CHECK(warns(read("tag t {\n a // @color=#gg0000\n}\n"), "takes a color"));
    CHECK(warns(read("tag t {\n a // @color=12\n}\n"), "takes a color"));
    CHECK(warns(read("tag t { a }\nsequence main {\n resize(4, 4) // @color=#ffffff\n}\n"),
                "needs a tag value"));
    CHECK(warns(read("tag t { a }\nsequence main {\n resize(4, 4) // @speed=#fff\n}\n"),
                "takes a number"));
}

TEST_CASE("directives: @seed only before the first declaration") {
    auto d = read("tag t { a }\n// @seed=4\n");
    CHECK(!d.seed());
    CHECK(warns(d, "before the first declaration"));
    CHECK(warns(read("tag t { a } // @seed=4\n"), "before the first declaration"));
}

TEST_CASE("directives: no target, or an ambiguous one") {
    CHECK(warns(read("tag t { a, b } // @name=x\n"), "ambiguous: 2 tag values"));
    CHECK(warns(read("// @name=x\ntag t {\n a\n}\n"), "none starts on line 2"));
    CHECK(warns(read("tag t {\n a\n}\n// @name=x\n"), "none starts after it"));
    CHECK(warns(read("tag t { a }\nlayers {\n g: grid of t // @speed=1\n}\n"), "needs a statement"));
    // a tile index belongs to the tileset, not to the script
    CHECK(warns(read("tag t {\n a // @tile=3\n}\n"), "unknown directive '@tile'"));
}

TEST_CASE("directives: @view and @tileset attach to grids") {
    auto d = read("tag t { a }\nlayers {\n"
                  "    zones: grid of number   // @view=border\n"
                  "    // @view=tiles @tileset=dungeon\n"
                  "    level: grid of t\n"
                  "    algo:  grid of t        // @view=hidden\n"
                  "}\n");
    CHECK(d.warnings.all.empty());
    CHECK(d.find("view", directive_target::layer, "", "zones")->value == "border");
    CHECK(d.find("view", directive_target::layer, "", "level")->value == "tiles");
    CHECK(d.find("tileset", directive_target::layer, "", "level")->value == "dungeon");
    CHECK(d.find("view", directive_target::layer, "", "algo")->value == "hidden");
    CHECK(read("layers {\n g: grid of number // @view=text\n}\n").warnings.all.empty());
    CHECK(warns(read("tag t { a }\nlayers {\n g: grid of t // @view=dots\n}\n"),
                "'@view' takes fill, shape, corner, text, border, tiles or hidden, got 'dots'"));
    CHECK(warns(read("tag t {\n a // @view=fill\n}\n"), "needs a grid"));
    CHECK(warns(read("tag t { a }\nlayers {\n g: grid of t\n h: grid of t\n}\n"
                     "sequence main {\n resize(2, 2) // @view=fill\n}\n"), "needs a grid"));
    CHECK(warns(read("layers { g: grid of number, h: grid of number } // @view=fill\n"),
                "ambiguous: 2 grids"));
}

TEST_CASE("directives: @view attaches to graphs") {
    auto d = read("tag t { a, b }\n"
                  "layers {\n"
                  "    level: grid of t\n"
                  "    rooms: graph of level   // @view=regions\n"
                  "    // @view=nodes\n"
                  "    doors: graph of level\n"
                  "    algo:  graph of level   // @view=hidden\n"
                  "}\n");
    CHECK(d.warnings.all.empty());
    CHECK(d.find("view", directive_target::layer, "", "rooms")->value == "regions");
    CHECK(d.find("view", directive_target::layer, "", "doors")->value == "nodes");
    CHECK(d.find("view", directive_target::layer, "", "algo")->value == "hidden");
    // a graph takes its own views, and no tileset
    char const* head = "tag t { a }\nlayers {\n g: grid of t\n m: graph of g ";
    auto bad = read(std::string(head) + "// @view=fill\n}\n");
    CHECK(warns(bad, "'@view' on a graph takes nodes, regions or hidden, got 'fill'"));
    CHECK(!bad.find("view", directive_target::layer, "", "m"));
    CHECK(warns(read(std::string(head) + "// @tileset=dungeon\n}\n"),
                "'@tileset' is for a grid, and 'm' is a graph"));
    // and a grid none of a graph's
    CHECK(warns(read("tag t { a }\nlayers {\n g: grid of t // @view=nodes\n}\n"),
                "'@view' takes fill, shape, corner, text, border, tiles or hidden, got 'nodes'"));
}

TEST_CASE("directives: @preview sets the file's starting view") {
    CHECK(read("tag t { a }\n").preview() == "");
    CHECK(read("// @preview=stack\ntag t { a }\n").preview() == "stack");
    CHECK(read("// @seed=3 @preview=flat\ntag t { a }\n").preview() == "flat");
    auto d = read("// @preview=iso\ntag t { a }\n");
    CHECK(warns(d, "'@preview' takes flat or stack, got 'iso'"));
    CHECK(d.preview() == "");
    CHECK(warns(read("tag t { a } // @preview=stack\n"), "must be on its own line"));
}

TEST_CASE("directives: a @view that does not suit its grid warns") {
    CHECK(warns(read("tag t { a }\nlayers {\n g: grid of t // @view=tiles\n}\n"),
                "'@view=tiles' needs a '@tileset'"));
    // a tileset without the tiles view is kept for the tools to switch to
    CHECK(read("tag t { a }\nlayers {\n g: grid of t // @tileset=s\n}\n").warnings.all.empty());
}

TEST_CASE("directives: @view=ramp is gone, drawn as fill") {
    for (char const* type : { "number", "t" }) {
        auto d = read(std::string("tag t { a }\nlayers {\n g: grid of ") + type + " // @view=ramp\n}\n");
        CHECK(warns(d, "'@view=ramp' is no view any more"));
        auto v = d.find("view", directive_target::layer, "", "g");
        REQUIRE(v);
        CHECK(v->value == "fill");
    }
}

TEST_CASE("directives: @ramp=none gives a grid of number a colour per value") {
    auto d = read("layers {\n zones: grid of number // @view=fill @ramp=none\n}\n");
    CHECK(d.warnings.all.empty());
    CHECK(d.find("ramp", directive_target::layer, "", "zones")->value == "none");
}

TEST_CASE("directives: @ramp colours a grid of number in any view") {
    auto d = read("layers {\n"
                  "    sdf:  grid of number   // @view=corner @ramp=heat\n"
                  "    cost: grid of number   // @view=text @ramp=grey\n"
                  "    // @ramp=viridis\n"
                  "    h:    grid of number\n"
                  "}\n");
    CHECK(d.warnings.all.empty());
    CHECK(d.find("ramp", directive_target::layer, "", "sdf")->value == "heat");
    CHECK(d.find("ramp", directive_target::layer, "", "cost")->value == "grey");
    CHECK(d.find("ramp", directive_target::layer, "", "h")->value == "viridis");
    // a ramp under a view that ignores it is kept for the tools to switch to
    CHECK(read("layers {\n g: grid of number // @view=border @ramp=heat\n}\n").warnings.all.empty());
    // a tag grid has a colour per value, and a graph none
    auto tags = read("tag t { a }\nlayers {\n g: grid of t // @ramp=heat\n}\n");
    CHECK(warns(tags, "'@ramp' is for a grid of number, and 'g' holds tags; ignored"));
    CHECK(!tags.find("ramp", directive_target::layer, "", "g"));
    CHECK(warns(read("tag t { a }\nlayers {\n g: grid of t\n m: graph of g // @ramp=heat\n}\n"),
                "'@ramp' is for a grid, and 'm' is a graph"));
    CHECK(warns(read("tag t {\n a // @ramp=heat\n}\n"), "needs a grid"));
}

TEST_CASE("directives: the same key twice - the last one applies") {
    auto d = read("tag t {\n // @name=x\n a // @name=y\n}\n");
    CHECK(warns(d, "duplicate '@name'"));
    CHECK(d.find("name", directive_target::tag_value, "t", "a")->value == "y");
    CHECK(d.all.size() == 1);
}

TEST_CASE("directives: equal display names within one tagset warn") {
    CHECK(warns(read("tag t {\n a // @name=x\n b // @name=x\n}\n"), "already the display name"));
    CHECK(read("tag t {\n a // @name=x\n}\ntag u {\n a // @name=x\n}\n").warnings.all.empty());
}

TEST_CASE("directives: @entry names the tools' default entry") {
    std::string const body = "tag t { a }\nlayers {\n g: grid of t\n}\nsequence main {\n}\nsequence other {\n}\n";
    CHECK(read(body).entry() == "main");                        // no @entry: the tools' main
    CHECK(read("// @entry=other\n" + body).entry() == "other");
    CHECK(read("// @seed=3 @entry=main\n" + body).entry() == "main");
    auto d = read("// @entry=nowhere\n" + body);
    CHECK(warns(d, "'@entry' names no sequence 'nowhere'"));
    CHECK(d.entry() == "main");
    CHECK(warns(read("// @entry=9\n" + body), "takes a name"));
    CHECK(warns(read(body + "// @entry=other\n"), "must be on its own line before the first declaration"));
}

TEST_CASE("directives: @entry picks the root's sequence over a used main") {
    resolver r = [](std::string const& path, std::string const&) -> std::optional<module_source> {
        if (path != "lib.lvs") return std::nullopt;
        return module_source{"lib.lvs", "// @entry=main\ntag t { a }\nsequence main {\n}\n"};
    };
    auto d = read_directives("// @entry=decorate\nuse \"lib.lvs\"\nsequence decorate {\n once main\n}\n",
                             "root.lvs", r);
    CHECK(d.entry() == "decorate");
    CHECK(warns(d, "root file only"));   // the used file's @entry is not read
}

TEST_CASE("directives: @seed in a used module is ignored") {
    resolver r = [](std::string const& path, std::string const&) -> std::optional<module_source> {
        if (path != "lib.lvs") return std::nullopt;
        return module_source{"lib.lvs", "// @seed=9\ntag t {\n a // @name=alpha\n}\n"};
    };
    auto d = read_directives("use \"lib.lvs\"\n", "root.lvs", r);
    CHECK(!d.seed());
    CHECK(warns(d, "root file only"));
    CHECK(d.find("name", directive_target::tag_value, "t", "a"));   // other keys work in any module
}

TEST_CASE("directives: inspect reports directives and their warnings apart") {
    std::string j = inspect_json("// @seed=7\ntag t {\n a // @name=alpha\n}\n// @bogus=1\n", "test.lvs");
    CHECK(j.find("\"directives\":[{\"key\":\"seed\",\"value\":\"7\"") != std::string::npos);
    CHECK(j.find("\"target\":{\"kind\":\"tag_value\",\"range\":{\"line\":3,\"col\":2,\"end_line\":3,"
                 "\"end_col\":3},\"owner\":\"t\",\"name\":\"a\"}") != std::string::npos);
    CHECK(j.find("\"directive_warnings\":[{\"line\":5") != std::string::npos);
    CHECK(j.find("\"diagnostics\":[]") != std::string::npos);
    CHECK(j.find("\"ok\":true") != std::string::npos);
}

TEST_CASE("directives: @expect and @param take text") {
    auto d = read("// @expect run-ok\n"
                  "// @expect grid g count(wall) >= 3   // a note\n"
                  "// @expect stderr-contains no route\n"
                  "// @param difficulty=5\n"
                  "// @param bias=-2\n"
                  "tag t { a }\n");
    CHECK(d.warnings.all.empty());
    CHECK(d.expects() == std::vector<std::string>{"run-ok", "grid g count(wall) >= 3",
                                                  "stderr-contains no route"});
    CHECK(d.params() == std::vector<std::pair<std::string, int>>{{"difficulty", 5}, {"bias", -2}});
}

TEST_CASE("directives: malformed test directives warn") {
    CHECK(warns(read("// @seed 42\ntag t { a }\n"), "'@seed' takes '=': write '@seed=42'"));
    CHECK(warns(read("// @expect=run_ok\ntag t { a }\n"), "takes text"));
    CHECK(warns(read("// @expect sunny\ntag t { a }\n"), "expects 'error', 'run-ok'"));
    CHECK(warns(read("// @expect grid g count(a) = 3\ntag t { a }\n"), "expects 'grid <grid>"));
    CHECK(warns(read("// @param difficulty 5\ntag t { a }\n"), "expects '<param>=<integer>'"));
    CHECK(warns(read("// @seed=4 @expect run-ok\ntag t { a }\n"), "malformed"));
    CHECK(warns(read("tag t { a }\n// @expect run-ok\n"), "before the first declaration"));
    auto twice = read("// @param p=1\n// @param p=2\ntag t { a }\n");
    CHECK(warns(twice, "duplicate '@param'"));
    CHECK(twice.params() == std::vector<std::pair<std::string, int>>{{"p", 2}});
}

TEST_CASE("directives: test keys in a used module are ignored quietly") {
    resolver r = [](std::string const& path, std::string const&) -> std::optional<module_source> {
        if (path != "lib.lvs") return std::nullopt;
        return module_source{"lib.lvs", "// @expect run-ok\n// @param p=1\ntag t { a }\n"};
    };
    auto d = read_directives("use \"lib.lvs\"\n", "root.lvs", r);
    CHECK(d.warnings.all.empty());
    CHECK(d.expects().empty());
    CHECK(d.params().empty());
}
