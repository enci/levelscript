# LevelScript

**Status**: Draft 0.22.1
**File extension**: `.lvs`
**CLI**: `levelscript [--seed N] [--entry name] [--param name=value ...] <file.lvs>` (`--entry` defaults to the root file's `@entry` directive, else `main`, and `--seed` to its `@seed` directive, all tool conventions; section 6, Appendix B)
**Embedding**: namespace `ls::` (see Appendix A)
**Scope**: Core language semantics for grid-based procedural generation.

LevelScript is a domain-specific language for procedural generation of grid-based content (roguelike dungeons, puzzle layouts, tile maps). A generator describes how to transform a stack of correlated grids through a sequence of pattern-rewrite rules, orchestrated by a small set of built-in operations.

The reference implementation is a C++ library first and a CLI second, built around a single coroutine-backed execution core, a self-contained compiled artifact, and an embedding-first API (section 10, Appendix A). Graph layers (section 4.3) read structure out of grids, and graph rules (section 5.13) write their nodes' regions; rewriting the topology is planned (section 9). This document has no changelog.

---

## 1. Design principles

1. **Declarative**: a generator describes *what to match and write*, not *how to iterate*.
2. **Visual**: pattern bodies look like the grids they match; an editor can render them with colored backgrounds.
3. **Minimal surface area**: a small set of orthogonal concepts (tags, grids, graphs, rules, sequences, operations, modules) covers the design space.
4. **Predictable execution**: snapshot-based rule application; one well-defined collect-then-pick model for all modes.
5. **Cognitive load over terseness**: a rule should read clearly in isolation, even if that costs a few characters. Boilerplate is required only when ambiguity would otherwise exist.

---

## 2. Lexical and file structure

Formal grammar productions throughout this document use EBNF: `::=` defines a production; `|` separates alternatives; `?` is zero or one; `*` is zero or more; `+` is one or more; `( )` groups; quoted strings are literal terminals; `UPPER_CASE` names are lexical tokens; lowercase names are non-terminals. Whitespace and comments are skipped between tokens everywhere except inside pattern cell grids, where newlines and commas act as row separators (section 5.3).

**Grammar** - top-level structure:
```
source_file ::= use_decl* top_decl*
top_decl    ::= tag_decl | layers_decl | params_decl | rule_decl | sequence_decl
```

### 2.1 Source files

LevelScript source files have the extension `.lvs` and are UTF-8 encoded. Identifiers are ASCII (see section 2.3); non-ASCII bytes are only valid inside comments. Unicode identifiers are deferred to a future version. Each source file is a module (section 2.6).

### 2.2 Comments

```
// single-line comment
```

Block comments are not supported.

A comment whose text begins with `@` is a **directive comment**, read by the tools (Appendix B). To the language it is an ordinary `COMMENT`: it is skipped like any other, and it never affects compilation, the compiled artifact, or a run's output.

### 2.3 Identifiers

- **Start character**: an ASCII letter (`A`-`Z`, `a`-`z`) or `_`.
- **Continue character**: an ASCII letter, an ASCII digit (`0`-`9`), or `_`.

So `wall`, `Mauer`, `_internal` are valid; non-ASCII names lex as errors. This rule applies to tag names, tag value names, grid names, graph names, param names, rule names, sequence names, and parameter and type variable names alike.

**Grammar:**
```
IDENT          ::= IDENT_START IDENT_CONTINUE*
IDENT_START    ::= [A-Za-z_]
IDENT_CONTINUE ::= [A-Za-z0-9_]
INTEGER        ::= [0-9]+
VARIABLE       ::= '?' IDENT_START IDENT_CONTINUE*
STRING         ::= '"' <any chars except '"' and NEWLINE> '"'
COMMENT        ::= '//' <any chars> NEWLINE
```
A `STRING` has no escape sequences and is ASCII (section 2.1). Its only use is the module path of a `use` declaration (section 2.6). A `VARIABLE` is a single token - no whitespace separates `?` from the name - and marks the position where a name gets its value: a **binding position** of a pattern variable (section 5.11), or the **declaration** of a parameter or type variable in a signature (section 5.14). Everywhere else the name is written bare, as an `IDENT`.

### 2.4 Reserved keywords

```
tag  layers  grid  graph  of  number
rule  sequence  params  where  when  use
any  all  ordered
once  scatter  everywhere  grow  settle
weight  is  reset
```

Keywords are ASCII and match exactly.

```
RESERVED_CHARS ::= '[' | ']' | '{' | '}' | '(' | ')' | '<' | '>' | ',' | '='
                 | ':' | '*' | '.' | '"' | '%' | '?' | WS | NEWLINE
                 | <ASCII letters, digits, and '_'>
```
`?` begins a `VARIABLE` (section 2.3), which is valid only at a binding position - a bare match-side cell of a grid or graph pattern, or an item of a graph block (section 5.11) - or as a declaration in a signature (section 5.14). `<` and `>` are comparison operators inside an expression, and delimit an **attribute group** (section 5.6) everywhere else; the two never occur in the same position (section 5.6). `.` written between two identifiers with no whitespace on either side (`n.size`, `map.degree`) is **attribute access** (section 5.12); anywhere else it is the empty mask literal (section 2.5).

**Contextual names.** A few grammar terminals are matched by identifier text rather than reserved: the attribute names and values of section 5.6 (`symmetry`, `rotation`, `none`, `horizontal`, `vertical`), and the graph arguments `nodes` and `edges` (section 4.3), which followed by `(` are also built-in functions (section 5.10). They lex as `IDENT` and may also be used as names, since each slot resolves them against its own table.

**Operation names are not keywords.** The built-in operations `resize`, `upscale`, `trim`, `mirror`, `pad`, `path`, `bsp`, `voronoi`, `noise`, `distance`, and `clear` (section 6.0) are resolved from the operation table, not reserved - like the built-in *functions* of section 5.10, a bare name that is not an operation call is just an identifier. They may be used as tag values, grid names, or params; they resolve as operations only in `op_call` position (section 6). `distance` also names a built-in function (section 5.10): an operation call is a statement and a function call is part of an expression, so the two never occur in the same position. The mode `place` (section 6) is not reserved either: it is a mode only at the start of a statement and followed by `(`, where no operation is named `place`, so it may name a rule, a tag value, a grid, or a param.

**Reserved expression identifiers.** Inside expressions (section 5.8) the bare identifiers `x`, `y`, `width`, `height` are reserved: `x`/`y` denote the current candidate position, `width`/`height` the current grid dimensions. A tag value, grid name, or param named `x`, `y`, `width`, or `height` is a compile error.

### 2.5 Pattern tokens

A pattern cell is an **expression** (section 5.8). Cells are whitespace-separated; line breaks, and commas outside parentheses, are row breaks (section 5.3). Three surface forms exist:

- **Bare mask literal** - written without internal whitespace:

  | Form | Meaning |
  |------|---------|
  | `*` | match any value, incl. empty (mask = all bits); on the RHS, **preserve** (not in the write footprint, section 5.7) |
  | `.` | empty (mask `0x1`) - match empty, or on the RHS clear the cell |
  | `!.` | non-empty (every value bit: the complement of `.`) - match any non-empty cell; **match-side only** |
  | *tag* | a tag value (its single bit) |
  | `!`*tag* | tag complement: every bit the tag lacks, empty included (section 4.1) - **match-side only** |
  | *tag* `\|` *tag* ... | tag union (bitwise OR of masks) |
  | *integer* | a numeric value (for `grid of number`), optionally negative: `-3` |

- **Parenthesized expression** - `( ... )`, which may contain whitespace and uses the full expression grammar (section 5.8). Required for any computed form (comparison, arithmetic, logical, function call, multi-token reads). Example: `( tiles > 5 )`.

- **Binding cell** - `?`*name*, written bare, on the match side only. It binds the variable or must equal its value (section 5.11). Everywhere else the variable is its bare *name*: inside `( ... )` it is an expression operand, and a write of its value is the expression cell `(`*name*`)`.

A bare `*` is always the wildcard; the multiplication operator `*` occurs only inside `( ... )`. A spaced operator (e.g. `wall | floor` with spaces) is **not** a bare cell - wrap it: `(wall | floor)`, or write it whitespace-free: `wall|floor`. A variable does not combine into a bare mask: `?a|wall` is a parse error; use the variable in an expression, `(a | wall)`.

A `mask_atom`'s `IDENT` (section 5.3) may be a `tag_value` or a `named_mask` (section 3), or a value parameter of the grid's tagset (section 5.14), which stands for its argument's mask; all three resolve to masks and compose under `|` and `!` identically. A `mask_atom` may also be `.` (bit 0), which composes the same way on the match side: `!.` matches any non-empty cell, and `.|door` matches an empty cell or a door. Because `!` complements over empty too (section 4.1), `!door` already matches an empty cell, and `!door|.` is the same mask. On the write side `.` stands alone; a write-side union containing `.` is a compile error (check 47), as is a match-only named mask (section 3, check 15).

### 2.6 Modules

Every source file is a **module**. A module may begin with `use` declarations, each naming another module whose declarations it may reference:

```ls
// schema.lvs
tag algo { R, W }
layers { level: grid of algo }

// carve.lvs
use "schema.lvs"
rule seed_room { level[.] => level[R] }
sequence carve {
    resize(16, 7)
    once seed_room
}

// dungeon.lvs
use "carve.lvs"
sequence main {
    once carve
}
```

`dungeon.lvs` sees `seed_room` and `carve`, but not `level` or `algo`. Those are declared in `schema.lvs`, which `dungeon.lvs` does not use itself.

**Grammar:**
```
use_decl ::= 'use' STRING
```
`use` declarations precede all other declarations of a file (`source_file`, section 2). `STRING` is defined in section 2.3.

**Resolution.** The string is a module path. The embedder's resolver (Appendix A) maps it to a module, meaning a **canonical name** and its source text; the resolver receives the path and the canonical name of the using module. The tools resolve paths relative to the using file's directory, with `/` as the separator. Within one compile, a module is identified by its canonical name and loaded once: paths that resolve to the same canonical name denote the same module. A path the resolver cannot map is a compile error (section 7.3, check 9).

**The closure.** The module passed to the compiler is the **root**. The root and every module it uses, directly or through other modules, form its **closure**, which compiles to one generator (Appendix A). The `use` graph must be acyclic (check 40), and a module may use a given module only once (check 41). The closure's declarations are merged; at run time, nothing records which module declared what.

**Names.** Names are unique across the closure. Two tagsets, two layers (grids or graphs), or two params with the same name are a compile error wherever they are declared (check 42); so are two rules or sequences (check 39). There are no qualified names (`schema.level`) and there is no selective `use`. Because a name denotes the same declaration in every module, `use` determines only which names a module may reference.

**Visibility.** A module **sees** its own declarations and the declarations of the modules it uses directly. A `use` is not re-exported: in the example above, `carve.lvs` sees `schema.lvs` and `dungeon.lvs` sees `carve.lvs`, but `dungeon.lvs` does not see `schema.lvs`. Every tagset, grid, graph, param, rule, and sequence name a module writes must resolve to a declaration it sees (check 8). Tag values and tag unions need no visibility of their own; they resolve through the declared tagset of the grid they are written in (sections 3 and 5.8). Nor do the layers bound to grid parameters (section 5.14): a rule or sequence names its grid parameters, never the layers its callers pass, so a module of such rules can serve modules whose layers it does not see. The tag arguments of a call resolve through the parameter's tagset in the same way, so a caller need not see it. A module's meaning therefore depends only on its own `use` declarations. It compiles identically as the root or as a dependency, and it can be compiled on its own.

**Canonical order.** The closure's modules are put in **canonical order** by a depth-first, post-order walk from the root. The walk follows each module's `use` declarations in written order and visits each module once, so every module comes after the modules it uses, and the root comes last (in the example: `schema.lvs`, `carve.lvs`, `dungeon.lvs`). Declarations are ordered by module in canonical order, then by position in their file. Canonical order fixes the layer order (section 4), the param evaluation order (section 4.2), and the sequence ids of the embedding API (Appendix A). Everything a module sees from another module precedes it in this order.

---

## 3. Tag declarations

A `tag` declares a tagset: a closed set of named values that a grid can hold.

```ls
tag items    { chest, heart, potion, sword, shield }
tag enemies  { goblin, troll, dragon }
tag geometry { wall, floor }
```

Tag values are referenced by their name in pattern bodies. Two tagsets may define values with the same name; resolution is by the grid's declared tagset, in a cell of the grid and beside a read of it in a comparison (`(marks is door)`, section 5.8).

**Grammar:**
```
tag_decl       ::= 'tag' IDENT '{' tag_item_list? '}'
tag_item_list  ::= tag_item (list_sep? tag_item)* list_sep?
tag_item       ::= tag_value | named_mask
tag_value      ::= IDENT
named_mask     ::= IDENT '=' mask_expr
mask_expr      ::= mask_term ('|' mask_term)*
mask_term      ::= '!' mask_term | IDENT | '.' | '(' mask_expr ')'
```
Commas between list items are optional, and a trailing comma is permitted. Line breaks are ordinary whitespace (section 2), so items may share a line or each take their own. The grammar delimits items: each list item ends unambiguously - a pattern at `]`, a block at `}`, a pattern pair after its write side, and a name, union, or expression at the first token that cannot continue it.

A `named_mask` names a mask over the tagset's own members, written as an expression: `|` is union, `!` is complement (section 4.1), `.` is empty, and parentheses group. Whitespace is free, since a declaration is not a pattern cell. Each `IDENT` is a `tag_value` of the same tagset, or a `named_mask` declared **earlier** in the same block (so names may build on names - `hazard = blocker | lava` - while remaining acyclic). A named mask references only members of its own tagset; there is no cross-tagset mask.

```ls
tag geometry {
    wall, floor, door
    blocker = wall | door
    open    = !blocker         // floor or empty
    ground  = !(blocker | .)   // floor: neither a blocker nor empty
}
```

A named mask is **writable** iff, with its names expanded, it would be a legal write-side mask: it contains no `!`, and `.` only on its own (checks 15 and 47). Any other named mask, such as `open` above, is **match-only**.

**Encoding and cap.** A tagset holds at most **30** `tag_value`s (compile error if exceeded); these occupy bits 1..30 **in declaration order** - the first value declared is bit 1, the second bit 2, and so on. Bit 0 is reserved for **empty** (section 4.1), bit 31 is reserved. The bit assignment is normative: embedders may rely on it to compute a value's mask directly from its declaration position, without a name lookup. Each cell of a tag grid stores a 32-bit mask. A normal (single-valued) cell has exactly one value bit set; a cell may hold a multi-bit mask when written by a `|` expression or a writable named mask (section 5.5).

A `named_mask` is a **named alias** for a mask over the tagset's bits: its value bits and, through `.` or `!`, bit 0. It consumes **no** bit of its own and does **not** count toward the 30-value cap. A named mask resolves, everywhere it may appear, to the mask its expression denotes; using the name is equivalent to writing that mask inline. A named mask shares the tagset's value namespace (redeclaring a value name is a duplicate error).

This encoding applies to **tag grids only**. `grid of number` cells store integers and are matched by value, not by mask.

---

## 4. Grids, graphs, and the `layers` block

Grids are declared in `layers` blocks, at most one per module (section 2.6):

```ls
layers {
    level:   grid of geometry
    tiles:   grid of number
    enemies: grid of enemies
    items:   grid of items
}
```

A grid entry is `name: grid of <type>`, where `<type>` is either:
- A tagset name (`grid of geometry`)
- The keyword `number` (for numeric/scalar grids)

A graph entry, `name: graph of <grid>`, declares a read-only view of one grid instead (section 4.3).

Grids have no declared size; size is set at run time via `resize`. All grids share the current size at all times.

**Layer order.** The grids of every module in the closure (section 2.6) form one stack. Its order, the **layer order**, follows canonical order: modules in canonical order, and within a module the order of its `layers` entries. The embedding API exposes layers in this order (Appendix A). Every grid of the closure is in the stack, whether or not a given module sees it; visibility governs only which grid names a module may write. Graph layers are not in the stack and have no place in the layer order (section 4.3).

**Grammar:**
```
layers_decl      ::= 'layers' '{' layer_entry_list? '}'
layer_entry_list ::= layer_entry (list_sep? layer_entry)* list_sep?
layer_entry      ::= IDENT ':' 'grid' 'of' grid_type
                   | IDENT ':' 'graph' 'of' IDENT graph_args?
grid_type        ::= IDENT | 'number'
graph_args       ::= '(' graph_arg (',' graph_arg)* ')'
graph_arg        ::= IDENT '=' tag_mask
```
`IDENT` after `grid of` must reference a declared tag; `IDENT` after `graph of` must reference a grid, and each `graph_arg` names `nodes` or `edges` (semantic checks, section 4.3). `tag_mask` is defined in section 5.3.

### 4.1 Empty cells

Every cell of every grid starts empty. For tag grids, **empty is bit 0** of the cell's mask (value `0x1`) - a real bit, not the absence of bits. A non-empty tag cell has bit 0 clear and at least one value bit set. Empty is matched and written via `.`, which is the mask `0x1`.

```ls
algo[.]       // match an empty cell
algo[.]       // (on the RHS) clear the cell
```

Numeric grids represent empty separately from `0`; `0` is a distinct stored value (section 10.3). A number grid has no masks: its only mask forms are `.`, which matches or writes empty, and `!.`, which matches any stored number, `0` included (check 47).

Matching is uniform across all mask forms: a pattern cell carries a mask, and it matches the stored cell when `(stored & pattern_mask) != 0`. In a tag grid this is the test the `is` operator performs (section 5.8): a mask cell `m` in grid `g` matches exactly where `(g is m)` is true. The **complement** `!m` of a tag mask is every bit of its tagset that `m` lacks, counting bit 0 (empty) and the tagset's value bits, so `!` means "not" for empty and values alike. Thus `.` (mask `0x1`) matches only empty; `!.` (every value bit) matches any non-empty cell; a tag `t` (its single bit) matches a cell containing `t`; `!t` matches an empty cell or one holding a value other than `t`; `*` (all bits, section 2.5) matches anything including empty.

Empty is also nameable in expressions as the literal `.` (section 5.8): `(g == .)` tests empty, `(g != .)` tests non-empty, and a `.` result on the RHS clears the cell.

### 4.2 Params

A `params` block declares runtime numeric inputs:

```ls
params {
    difficulty: number = 3
    budget = difficulty * 10
}
```

**Grammar:**
```
params_decl      ::= 'params' '{' param_entry_list? '}'
param_entry_list ::= param_entry (list_sep? param_entry)* list_sep?
param_entry      ::= input_param | derived_param
input_param      ::= IDENT ':' 'number' '=' expr
derived_param    ::= IDENT '=' expr
```

Two kinds of param, distinguished solely by the `: number` annotation:

- An **input param** (`name: number = default`) may be supplied at runtime - via the embedding API's `generate(entry, seed, params)` / `begin(...)` or the CLI's `--param name=value` - alongside the seed. The `= expr` **default is required**: it is evaluated once at startup only when the runtime does not supply the param; a supplied value overrides it and the default expression is not evaluated. Because every input is defaulted, a run always has a complete configuration from the seed alone - **there is no "missing required param" runtime failure**.
- A **derived param** (`name = expr`) is computed once, at startup, when the input params bind. It is never settable from outside.

Both kinds carry an expression under the same scope discipline: literals, input params, and **earlier-declared** params only - no grid reads, no `x`/`y`, and no `width`/`height` (dimensions change during a run, so a startup-frozen dimension would be stale; read `width`/`height` directly in a cell or statement-scope expression instead). References resolve in declaration order; a forward reference or any cycle is a compile error. The expression may call `random` (section 5.10), drawing once at that single evaluation. Because both kinds are fixed once inputs bind, params are run-constant and determinism (section 7.2) holds.

At most one `params` block per module. Declaration order spans modules: the closure's params are ordered canonically (section 2.6), so a param expression may reference only params that are declared earlier **and** that its module sees. (A param of a directly used module is always earlier.) A param name (input or derived) must not collide with a grid name or a reserved identifier (section 2.4). Param values and expressions are numbers; a derived param whose expression is not a number is a compile error.

A param is an input of the **run**. It is not a **parameter** (section 5.14), which is an input of one application of a rule or sequence, supplied by the statement that applies it.

### 4.3 Graph layers

A **graph layer** is a read-only view of one grid, its **source**. Its nodes and edges are regions of the source's cells, extracted from the source's current contents each time the graph is read. A graph holds no state of its own: nothing writes it, and it changes only when its source changes.

```ls
layers {
    level:  grid of algo
    rooms:  grid of room
    zones:  grid of number
    map:    graph of level(nodes=R, edges=H)   // rooms joined through halls
    layout: graph of level(nodes=R|H)          // rooms and the halls touching them, one node per patch
    areas:  graph of zones                     // one node per zone
}
```

**Forms.** A graph entry takes one of three forms:

| form | node cells | connector cells |
|---|---|---|
| `graph of g` | every non-empty cell | none |
| `graph of g(nodes=M)` | non-empty cells with `(stored & M) != 0` | none |
| `graph of g(nodes=M, edges=E)` | non-empty cells with `(stored & M) != 0` | non-empty cells with `(stored & E) != 0` |

`M` and `E` are tag masks over the source's tagset (section 5.3). They must select at least one value and must not share one (check 50). The masked forms need a tag-grid source; a number-grid source takes the first form only (check 49). To leave values of a number grid out of its graph, a rule writes them empty first.

**Nodes.** In a number grid a node is a **value region**: a maximal set of cells holding the same integer, connected through 4-neighbours (cells sharing a side). Two separate patches of one value are two nodes; adjacent cells of different values belong to different nodes. In a tag grid a node is a maximal 4-connected set of node cells, whatever values they hold: with `nodes=R|H`, a patch of `R` and `H` cells touching each other is one node. A node's `value` (section 5.12) is the union of its cells' masks, which for a patch of one value is that value.

**Edges.** A **connector region** is a maximal 4-connected set of connector cells; unlike a node, it does not split by value. Two distinct nodes are **adjacent**, joined by one undirected edge, iff a cell of one is a 4-neighbour of a cell of the other, or one connector region has a 4-neighbour in each. A connector region touching k nodes therefore joins every pair of them. The graph is simple: at most one edge per pair, and no edge from a node to itself. A cell that is neither a node cell nor a connector cell, empty cells included, separates: contact across it joins nothing. The masks share no value (check 50), but a union write can store one that overlaps both: such a cell is a node cell.

**Node order.** Nodes are numbered from 0 in row-major order of each region's first cell. The order fixes node ids in the embedding API (Appendix A) and the candidate order of graph rules (section 5.13), and is otherwise unobservable.

**Reading a graph.** Graph patterns (section 5.12), graph rules (section 5.13), the graph reads of expressions (section 5.12), `path` (section 6.6), and the embedding API read graphs. Each read sees the graph of the source as the reader sees it: a rule reads the graph of its pass's snapshot (section 7.1), a statement-scope expression the stack as its statement is reached, `path` the stack as it runs, and the API the level's final grids. Extraction reads only the source and draws nothing.

**A graph is not a grid.** It has no cells, is not part of the stack, and has no place in the layer order (section 4). Geometric operations do not act on it: after `upscale` or `mirror`, the next read extracts from the transformed source. A graph name is a layer name (check 42) with five uses: heading a match-side graph pattern of a grid rule (`map[?n]`, section 5.12), naming the graph of a graph block (section 5.13), heading an attribute read at a cell (`map.size`, section 5.12), as the argument of `nodes` and `edges` (section 5.12), and as the `over` argument of `path` (section 6.6). Any other use - as the head of a write-side pattern or of a pattern in a graph pair, as a value in an expression, as a selector's grid, or where an operation expects a grid - is an error (check 51).

---

## 5. Rules

A rule is a match-write transformation, declared by name with `rule` or written inline in a statement (section 6). Its body declares one or more *match patterns* (left of `=>`) and one or more *write patterns* (right of `=>`). A named rule may declare **parameters**, supplied by each statement that applies it (section 5.14), and **attributes**, which fix how it is applied (section 5.6).

### 5.1 Basic form

```ls
rule start {
    algo[.]
    =>
    algo[S]
}
```

The simplest rule body has a single match and a single write. When a position in the grid matches the LHS, the matched cells are replaced according to the RHS.

**Grammar** - rule structure:
```
rule_decl         ::= 'rule' IDENT signature? rule_attrs? '{' rule_body '}'
                                                (* signature - section 5.14 *)
rule_attrs        ::= '<' attr_list '>'
attr_list         ::= attr (',' attr)*
attr              ::= IDENT '=' attr_value
attr_value        ::= IDENT | INTEGER | 'all' | '{' INTEGER (',' INTEGER)* '}'
rule_body         ::= pattern_pair
                    | 'any' weighted_list
                    | ('all' | 'ordered') pattern_pair_list
pattern_pair_list ::= pattern_pair (list_sep? pattern_pair)* list_sep?
weighted_list     ::= weighted_pair (list_sep? weighted_pair)* list_sep?
weighted_pair     ::= weight? pattern_pair      (* weight - section 5.2 *)
pattern_pair      ::= match_side '=>' write_side
```
The three kinds of bracket after a rule's name keep to their meanings elsewhere: `( )` holds values, here the signature (section 5.14); `< >` holds how the rule is applied, its attributes (section 5.6); `{ }` holds the body. Whitespace between them is free: `rule fill<rotation=all> {` and `rule fill <rotation=all> {` are the same.

### 5.2 Combinators (`any` / `all` / `ordered`)

**Combinator blocks are required when grouping more than one item at the same level; a single-item block is also legal.** A rule containing a single match-write pair with a single write pattern needs no combinator anywhere - but `{ all p }`, `{ any p }`, and a one-sub-rule combinator body all parse and run, with the obvious meaning. An **empty** combinator block (zero items) is a compile error.

> Single-item blocks run with zero special-casing, which matters for generated or heavily-edited sources where an alternative list shrinks to one entry. Semantics: `{ all p }` is identical to bare `p`; a single-item `{ any p }` always picks its one item but, having no special case, **still consumes its one PRNG draw** (section 6.7) like any other `{ any }` node.

A combinator block is needed for:

- A RHS that picks among alternatives (use `{ any ... }`).
- A rule body containing multiple independent match-write sub-rules (use `any`, `all`, or `ordered` at the rule body level).

Concretely (a one-match, one-write rule like `start` in section 5.1 needs none):

```ls
// Multiple write alternatives - { any } on the RHS.
rule reward {
    algo[S]
    =>
    { any
      items[chest]
      items[heart]
      items[potion]
    }
}

// Multiple independent sub-rules - combinator at the rule body level.
rule fill_geo { all
    algo[W] => level[wall]
    algo[F] => level[floor]
    algo[S] => level[floor]
}
```

There is no default combinator: in any context that contains more than one item, `any`, `all` (or, at body level, `ordered`) must be stated explicitly. The match side is the exception, because it has only one meaning: consecutive patterns conjoin.

**Grammar** - match and write sides:
```
match_side      ::= pattern match_item*
                  | '{' pattern match_item* '}'
                  | graph_block guard*         (* a graph pair, section 5.13 *)
match_item      ::= pattern | guard            (* guard - section 6; a rule guard, section 5.9.1 *)
write_side      ::= write_term
write_term      ::= pattern
                  | graph_write                 (* graph pairs only, section 5.13 *)
                  | '{' 'all' all_item_list '}'
                  | '{' 'any' any_item_list '}'
all_item_list   ::= write_term (list_sep? write_term)* list_sep?
any_item_list   ::= any_item (list_sep? any_item)* list_sep?
any_item        ::= weight? write_term
weight          ::= '(' 'weight' '=' INTEGER ')'
```
All item lists are one-or-more. A match side is one or more patterns, each optionally followed by rule guards (section 5.9.1), the whole optionally grouped in braces; a write side is a bare pattern or a braced combinator block:
- A **match side** conjoins its patterns across grids: every pattern before `=>` must match at the anchor. There is no match-side combinator; disjunctive matching would change the candidate model, read footprints, and conflict semantics, and is out of scope. Line breaks between the patterns are ordinary whitespace (section 2). Braces around a match side group it for the reader and change nothing: `{ level[floor] loot[.] } => loot[chest]` is `level[floor] loot[.] => loot[chest]`. A group holds one or more patterns, takes no combinator keyword, and does not nest. A match side may also carry rule guards, `when (expr)` items that condition the candidate as a whole (section 5.9.1); it begins with a pattern, so a `when` directly after a write side is a parse error rather than a guard on the next sub-rule. A match side may instead be a **graph block** followed by rule guards, which makes the pair a graph pair (section 5.13).
- A **write side** is a recursive `write_term`: a `{ any ... }` (pick one alternative) or `{ all ... }` (write every item simultaneously), whose items may themselves be blocks to any depth.

`weight` attaches only to the items of an `any`: a `{ any ... }` write block, or an `any` rule body (section 5.5). It is not part of the grammar for `{ all ... }` blocks, bare patterns, or `all` and `ordered` bodies, so `(weight=N)` there is rejected at parse time. A weight on a nested block (an `{ all }` option inside an `{ any }`) weights the choice of that whole sub-tree.

**Nested write blocks.** Because a write item may itself be a block, two composite shapes are available at one matched position:

```ls
// all-of-any - floor always; an item chosen independently (mostly nothing)
=> { all
     level[floor]
     { any
       (weight=8) items[.]
       (weight=1) items[chest]
       (weight=1) items[heart]
     }
   }

// any-of-all - one correlated combination of both layers
=> { any
     { all level[floor] items[chest] }
     { all level[wall]  items[.] }
   }
```

An `{ all }` writes every item; an `{ any }` picks exactly one item (weighted), then resolves it. Evaluation walks the write tree once per application: each `{ any }` node on the resolved path contributes **one draw**, in **declaration order** (outer before inner, earlier sibling first), deterministic per seed (section 10.6). Nesting composes the writer only; it changes neither matching nor the write-protection mask (section 6.8), which act on the final resolved set of cell writes.

**The `ordered` body-level combinator.** `ordered` is a **body-level** combinator only (not a write-side form). In `{ ordered s1 s2 ... }`, the sub-rules carry a **priority** in declaration order (s1 highest). `ordered` is purely an *ordering key on the candidate vector*: candidates are grouped by sub-rule priority (all of s1's, then s2's, ...) and shuffled only *within* each group. What that ordering *does* is inherited from the mode (section 6.7) that runs the statement - `ordered` is orthogonal to the mode, affecting only order:
- Under the **batch modes** (`scatter`, `everywhere`): pull in priority order under the write mask - s1 claims its cells first, s2 fills what's left, s3 last. Spatial priority / conflict resolution in one batch ("place big rooms; where you can't, small; else floor").
- Under the **step modes** (`once`, `grow`): re-collect each step and take the highest-priority available match - s1 keeps firing while it can; when a lower rule fires and reopens an s1 match, the next step prefers s1 again. This is **preemptive priority** (the ordered-rule / MarkovJunior loop), the behaviour statement-sequencing cannot express.
- Under **`settle`**: priority-ordered sweeps to fixpoint.

`any` chooses among its matching sub-rules by weight, then uniformly among the chosen sub-rule's candidates (section 5.5); `all` collects every matching sub-rule's candidates together and treats them alike, whichever sub-rule they belong to (uniform priority). The three body combinators thus order candidates by **strict priority** (`ordered`), **weighted share** (`any`), or not at all (`all`). Because `ordered` is body-level only, using it as a write-side combinator is a compile error (section 7.3, check 29).

### 5.3 Pattern bodies

A pattern body is a rectangular grid of cells enclosed in `[ ]`. Whitespace between cells is required; line breaks within `[ ... ]` denote row breaks, as do commas outside parentheses (below).

```ls
algo[
    * * *
    * S W
    * * * ]
```

The above is a 3x3 pattern. The center cell must be `S`, the right-center must be `W`, and the eight cells marked `*` match anything (including empty).

Single-cell patterns are written inline: `algo[S]`. Rows may also be separated by commas, so a tall pattern can be written on one line: `algo[* * *, * S W, * * *]` is the 3x3 pattern above, and `g[a, b, c]` is a 1x3 vertical one. A comma followed by a newline (with only whitespace between) is a single row break, so rows may end in commas across lines without creating empty rows.

Multi-row pattern grammar:
- Empty rows are illegal.
- Trailing whitespace on a row is ignored.
- The closing `]` may be on its own line or at the end of the last row.
- Inconsistent column counts across rows are a compile error.

**Grammar:**
```
pattern      ::= pattern_head '[' cell_grid ']'
pattern_head ::= IDENT | 'where'
cell_grid    ::= cell_row (row_sep cell_row)*
row_sep      ::= ',' WS* NEWLINE? | NEWLINE
cell_row     ::= WS* cell (WS+ cell)* WS*
cell         ::= '*' | number_lit | tag_mask | VARIABLE | '(' expr ')'   (* VARIABLE: match side only *)
number_lit   ::= '-'? INTEGER
tag_mask     ::= mask_atom ('|' mask_atom)*
mask_atom    ::= '!'? (IDENT | '.')
```
A `tag_mask` is whitespace-free (the cell ends at the next whitespace or comma). So is a `number_lit`: no whitespace separates `-` from its digits, and `-3` denotes the value of the expression `(-3)` (section 5.8). Operators occur only inside `( ... )`, so a bare `-` before digits is always a sign. A comma inside `( ... )` belongs to the expression; only a comma outside parentheses separates rows. A newline separates rows everywhere in the grid, inside `( ... )` too, so a parenthesized cell is written on one line; one broken across lines is a parse error. `expr` inside `( ... )` follows section 5.8 and may contain whitespace. `tag_mask` (which includes bare `.` and `!.`) and the bare `*` are exactly the mask literals, and a bare `VARIABLE` is a binding cell, valid on the match side only (section 5.11); every other expression must be parenthesized. A pattern head `IDENT` names a grid or a grid parameter (section 5.14), or, on the match side of a grid rule, a graph (a graph pattern, section 5.12). In a number grid, a `tag_mask` that is a single `IDENT` is a number parameter (section 5.14), which stands for its argument's number.

**One-cell patterns in larger pairs.** A 1x1 pattern in a pair whose other patterns are larger is **uplifted**: it stands for the pattern of the pair's size every cell of which is its one cell (section 5.4). There is no sized-pattern syntax; a pair takes its size from the patterns written in full, so at least one pattern of a larger pair is written out.

The opening `[` may be followed immediately by content on the same line or by a newline starting the first row. The closing `]` may follow the last row or sit on its own line.

**Expression cells in real grids.** A parenthesized expression in a real grid cell must evaluate to that grid's type (a tag-mask for a tag grid; a number for a number grid); a type mismatch is a compile error.
- **On the LHS**, the cell matches by mask test `(stored & value_mask) != 0` (tag grids) or by equality (number grids). Matching is strict - an expression cell does not implicitly mean `*`.
- **On the RHS**, the evaluated value is written. A multi-bit tag result (e.g. `wall|floor`) is written as-is; single-bit results are not enforced. `*` on the RHS still means preserve, distinct from writing all bits.

Same-position self-reads see the snapshot value (section 7.1), so a counter reads naturally:
```ls
tiles[ (tiles < 9) ] => tiles[ (tiles + 1) ]
```

Conditional writes select among tags with `if` (section 5.10): `level[ (if(difficulty > 3, wall, floor)) ]`. A parenthesized RHS expression may evaluate to empty (via `.`), clearing the cell - e.g. `g[ (if(cond, floor, .)) ]` writes `floor` or clears.

### 5.4 Match-write shape constraint

Every pattern of a match-write pair - its match-side patterns, its `where` patterns, and every leaf of its write tree at any depth, hence every `{ any }` alternative and every `{ all }` item - is either **1x1** or of the pair's size. The patterns that are not 1x1 must all have identical dimensions, W x H, which are the pair's size; a pair whose patterns are all 1x1 is 1x1. The compiler rejects two patterns of one pair that are not 1x1 and differ in dimensions, at any depth (check 3).

**Uplift.** A 1x1 pattern `g[c]` in a W x H pair stands for the W x H pattern every cell of which is `c`. In a 3x3 pair, `items[.]` on the match side tests all nine cells, and `level[floor]` on the write side writes all nine:

```ls
rule place_vault {
    level[. . .
          . . .
          . . .]
    items[.]
    =>
    { all
        level[floor]
        items[. . .
              . chest .
              . . .]
    }
}
```

An uplifted pattern is its expansion in every respect - footprints (section 5.7), variants (section 5.6), and evaluation - so an expression cell in it evaluates once per cell, and a binding cell `?a` occupies every cell and therefore matches only a uniform area. A pair takes its size only from patterns written in full, so a large uniform stamp appears in the source at its true size. The shorthand has two costs. A 1x1 pattern written by mistake into a larger pair is not a shape error. And an uplifted expression cell that reads `x` or `y` tests every cell of the pair, not the anchor, so `where[ (x == 0) ]` in a pair two columns wide never holds; the compiler warns about it (section 7.4).

A graph pair (section 5.13) has no patterns and no size: every leaf of its write tree is a graph write instead (check 57).

### 5.5 Weights and union writes

Within an `{ any }` block, options may carry a weight:

```ls
{ any
  (weight=2) algo[F S]
  (weight=1) algo[S F]
}
```

Weight is per-option, prefixed before the option. It is written in parentheses, like the other values of the language, not in the angle brackets of a rule's attributes (section 5.6): a weight is a number used in the choice, while an attribute changes which variants a rule has. Omitted weight defaults to `1`. Weights bias random selection proportionally. A weight is an integer literal, so it is known at compile time; an item of weight `0` is never picked, and a block whose weights are all `0` is a compile error (check 54).

**Sub-rule weights.** The sub-rules of an `any` body may carry weights in the same way, with the same default (`1`) and the same literal rule:

```ls
rule decorate { any
    (weight=3) level[floor] items[.] => items[plant]
    (weight=1) level[wall]  items[.] => items[torch]
}
```

An `any` body chooses in two stages: first a **sub-rule**, among those that have at least one candidate, in proportion to its weight; then one of that sub-rule's candidates, uniformly. A sub-rule's share therefore does not depend on how many candidates it has: under `once`, `decorate` places plants and torches 3:1 whether the grid holds ten floor cells or a thousand. Variants are candidates of their sub-rule (section 6.7), so `rotation` or `symmetry` does not raise a sub-rule's share. A sub-rule of weight `0` is never tested, as if absent; a body whose weights are all `0` is a compile error (check 54).

What the choice decides follows the mode (section 6.7). A step mode makes the two-stage choice once per step. A batch mode orders its candidates by making it repeatedly - the weighted shuffle of section 10.6 - so weights decide which sub-rule claims contested cells first under the write mask, and which applications a `scatter` cap keeps. Where no candidates compete, as under `everywhere` without overlaps, every candidate applies and the weights change nothing. Weights are a soft priority: `ordered` makes a lower sub-rule wait until no higher one can apply, while a weighted `any` only makes it less likely to go first.

**Union writes.** A RHS tag cell may be a union mask, e.g. `level[wall|floor]`, written via `|` (section 5.8). The cell then stores a multi-bit mask. Single-bit writes are **not** required. The meaning of a multi-valued cell under later matching is the any-overlap rule `(stored & mask) != 0` (section 4.1).

A **named mask** (section 3) behaves identically to the equivalent inline mask: on the LHS it matches by the any-overlap rule, on the RHS (if writable, section 3) it writes the combined bits, and `!blocker` (match-side only) is the complement of the named mask (section 4.1).

### 5.6 Rule attributes

Rules may declare attributes in angle brackets, after the rule name and its signature (section 5.14), if it has one. An inline rule writes them before its body (section 6):

```ls
rule rwalk<rotation=all> { ... }
rule reduce<symmetry=all, rotation=all> { ... }
rule place_marker(?kind: room, ?marker: entities) <rotation=all> { ... }

everywhere <rotation=all> { level[D .] => level[D E] }
scatter(15%) <rotation=all> { level[F .] => level[F F] }
```

The angle-bracket group has one form wherever it occurs: on a rule and on an inline rule. Its values are names, integers, `all`, and `{ }` angle sets, never expressions, so its first `>` always closes it, and `<` cannot begin one where an expression could continue: a group follows a rule's name or signature, or a mode or its parenthesized count, and an expression occurs in neither place. Weights stay in parentheses, `(weight=3)` (section 5.5). A future attribute whose value is an expression would parenthesize it (section 9).

Before 0.18, attributes were written in parentheses, `(rotation=all)`. That form is now a parse error, and the compiler reports the angle-bracket form; after a rule name, parentheses hold its signature (section 5.14).

#### 5.6.1 `symmetry`
Generates additional pattern variants by flipping. Identity is always included.

- `symmetry=none` - only the pattern as written.
- `symmetry=horizontal` - adds the horizontal flip.
- `symmetry=vertical` - adds the vertical flip.
- `symmetry=all` - adds the horizontal, vertical, and both-axis flips (identity + H + V + both-axis = 4 variants).

All four are dimension-preserving (W x H unchanged). The both-axis flip (H and V applied together) is geometrically a 180-degree rotation, so it coincides with `rotation=180`. This overlap is handled by the compiler, not the author: when `symmetry` and `rotation` are combined, coincident variants are de-duplicated (section 5.6.2, section 10.2). The author writes `all` on each axis and gets the expected set with no duplicate work at runtime.

On a graph rule, `symmetry` takes only `none`, which makes duplicate assignments one candidate (section 5.13); `rotation` does not apply to graph rules (check 58).

#### 5.6.2 `rotation`
Generates additional pattern variants by rotation. Identity is always included.

- `rotation=none` - only the pattern as written.
- `rotation=90`  - adds the 90-degree rotation (identity + 90 = 2 variants).
- `rotation=180` - adds the 180-degree rotation.
- `rotation=270` - adds the 270-degree rotation.
- `rotation=all` - adds the 90-, 180-, and 270-degree rotations.
- `rotation={a, b, ...}` - adds each listed angle (a **set** of angles). The set is an additive union with identity always included and duplicates removed, e.g. `rotation={90, 270}` = {identity, 90, 270}. `all` is shorthand for `{90, 180, 270}`. A set with one element (`{90}`) is equivalent to the bare value (`90`).

The set delimiter is `{ }` - the existing set brackets (section 3 tag value sets) - not `[ ]`, which is reserved for pattern bodies. An angle set is confined to this attribute slot: it is not a value and introduces no array type (section 5.8 is unchanged).

The angle values `90`, `180`, `270` are integer literals validated in this attribute slot; they are not keywords, and they do not interact with numeric grids or expressions. An angle other than 90/180/270 is a compile error.

`symmetry` and `rotation` are independent; the variant set is the **de-duplicated union** of the two attributes' variants composed together (identity always included). Two variants are duplicates iff both their transformed match side and their transformed write tree are structurally equal (section 10.2). A variant whose match side coincides with another's but whose writes differ is kept: for example, the H-flip of `g[a a] => g[b c]` survives as `g[a a] => g[c b]`, and the two compete as separate candidates (section 6.7). Because `symmetry=all` includes the both-axis flip and `rotation=all` includes 180, those coincide and collapse to a single variant. The full dihedral group D4 is `symmetry=all, rotation=all` - 8 distinct variants after de-duplication.

**Value constraints** (semantic, applied to the generic `attr` form of section 5.1):
```
attr       ::= 'symmetry' '=' sym_value
             | 'rotation' '=' rot_value
sym_value  ::= 'none' | 'horizontal' | 'vertical' | 'all'
rot_value  ::= 'none' | 'all' | angle | angle_set
angle_set  ::= '{' angle (',' angle)* '}'
angle      ::= '90' | '180' | '270'
```
These are checks, not productions: the parser accepts any `attr` of section 5.1, and the compiler validates it against the table above (section 7.3, checks 7 and 18). The quoted names (`symmetry`, `rotation`, `none`, `horizontal`, `vertical`) match `IDENT` text; they are contextual names, not keywords (section 2.4). `all` is the keyword. `90`/`180`/`270` are the `INTEGER` token, accepted only here and only with those three values. A single-element set `{90}` is legal and equals the bare `90`. `symmetry` stays single-valued.

### 5.7 Match and write footprints

Each pattern carries two compile-time footprints, derived from its cells:

- **Read footprint**: the set of cell offsets the matcher actually reads. Every cell other than `*` contributes to the read footprint: a tag value, a complement, an inline union or a named mask, an integer literal, `.` (empty), a binding cell (section 5.11), or a bare cell holding a parameter (section 5.14). Expression cells are covered below. Cells marked `*` (any) are *not* in the read footprint, since the matcher never inspects them.
- **Write footprint**: the set of cell offsets the rewriter actually writes. Every cell other than `*` contributes to the write footprint: a tag value, an inline union or a writable named mask, an integer literal, `.` (which clears the cell), or a bare cell holding a parameter (section 5.14). A write of a variable's value is the expression cell `(a)` (section 5.11). Expression cells are covered below. Cells marked `*` are *not* in the write footprint, since they preserve whatever was matched.

Footprints are defined relative to the pattern's origin (top-left corner). When the rule fires at grid position (x, y), each footprint is translated by (x, y) to identify which grid cells are read or written.

The bounding rectangle of a pattern is its W x H region, but the footprints may be sparse subsets (a 3x3 pattern with `*` corners has plus-shaped footprints). The write footprint drives the write-protection mask (section 6.8). The read footprint does not participate in conflict handling; it defines which cells a match inspects, and which cells the observe channel reports as matched (Appendix A).

**Expression cells.** An expression cell's read footprint is the set of grid cells its expression reads at the current position. Same-position cross-grid reads (a bare grid name, section 5.8) contribute the referenced grid's cell at this offset. Reads of `x`, `y`, `width`, `height`, params, value parameters (section 5.14), and pattern variables read no grid cell and contribute nothing (a variable's binding cells are already in the read footprint). `where` cells contribute to the read footprint only (never the write footprint); a `*` `where` cell contributes nothing. An attribute read at a cell (`map.size`, section 5.12) contributes the graph's source cell at this offset, the cell whose node it reads. The non-local reads of section 5.12 contribute nothing: region reads, the cells `some` and `count` test, graph functions, and global queries. On the RHS, an expression cell's write footprint is its own grid cell. A rule guard (section 5.9.1) reads no grid cell and contributes nothing.

Because there is no coordinate indexing (section 5.8), every read offset is statically known, so footprints are compile-time static. Pattern variables and parameters carry values, not positions, and preserve this; a grid parameter names one grid in each instance (section 5.14), so its patterns have the footprints of that grid's. The one exception is a graph rule, whose footprints are node regions known only when the candidate is evaluated (section 5.13).

### 5.8 Expressions

Expressions are **deterministic for a given seed**. Every built-in is pure except `random` (section 5.10), which advances the shared PRNG (section 10.6); `random` is the one expression form whose repeated evaluation may yield different values within a run. All other functions and operators are pure and side-effect-free. Expressions appear in four **scopes**, which differ in what they may read:

- **Cell scope** - pattern cells (sections 2.5/5.3), `where` cells (section 5.9), and the per-cell arguments of an operation (the `pred`, `value`, and `expr` kinds, section 6.0). May read grids at the current position (below), attributes of the node at the current position (section 5.12), `x`/`y`, `width`/`height`, params, the parameters of the enclosing rule or sequence (section 5.14), and global queries (section 5.12). Pattern and `where` cells may also read the pair's pattern variables (section 5.11); in a graph rule, the value of a graph write also reads the block's node variables and their graph reads (section 5.13). Evaluated per cell.
- **Candidate scope** - rule guards (section 5.9.1). May read params, `width`/`height`, the parameters of the enclosing rule or sequence, the pattern variables bound on the same match side, the graph reads of node variables (section 5.12), and global queries; no grid read at a position and no `x`/`y`. Evaluated once per candidate.
- **Statement scope** - statement `when` guards, counts (section 6), `int` operation arguments (section 6.0), and the value arguments of a call and the defaults of a signature (section 5.14). May read params, `width`/`height`, the parameters of the enclosing sequence (section 5.14), and global queries (section 5.12); no grid read at a position and no `x`/`y`, since there is no candidate position. Evaluated each time its statement is reached, before the statement runs, so `width`/`height` are the dimensions the statement starts from (`0` x `0` before the first `resize`, section 6), and a global query reads the stack as it is then.
- **Param scope** - param expressions (section 4.2). May read earlier params only, and no parameters; there is no stack yet, so no global queries. Evaluated once, at startup.

`random` (section 5.10) is allowed in every scope.

**Grammar.**
```
expr        ::= or_expr
or_expr     ::= and_expr ('||' and_expr)*
and_expr    ::= is_expr ('&&' is_expr)*
is_expr     ::= bor_expr ('is' bor_expr)?      (* mask match; operands must be tag-typed *)
bor_expr    ::= eq_expr  ('|'  eq_expr)*        (* tag-union; operands must be tag-typed *)
eq_expr     ::= rel_expr (('==' | '!=') rel_expr)*
rel_expr    ::= add_expr (('<' | '<=' | '>' | '>=') add_expr)*
add_expr    ::= mul_expr (('+' | '-') mul_expr)*
mul_expr    ::= unary_expr (('*' | '/') unary_expr)*
unary_expr  ::= ('!' | '-') unary_expr | primary
primary     ::= INTEGER
              | '.'                         (* empty literal - section 4.1; polymorphic *)
              | IDENT                       (* grid read @ current position | param | parameter | pattern variable | x/y/width/height *)
              | IDENT '.' IDENT             (* attribute or region read - section 5.12; no whitespace around '.' *)
              | IDENT '(' arg_list? ')'     (* built-in function call - section 5.10 *)
              | '(' expr ')'
arg_list    ::= arg (',' arg)*
arg         ::= expr | selector              (* selector - section 5.12; a graph name for nodes/edges *)
```
Precedence follows C conventions (lowest to highest): `||`, `&&`, `is`, `|`, equality, relational, additive, multiplicative, unary, primary. So `level is floor|door && x > 0` is `(level is (floor|door)) && (x > 0)`, and `!(level is wall)` negates a match while `!level is wall` complements the read. With a mask of several values the second can read differently from what the code suggests: `!level is floor|door` complements the read before the overlap test, so it holds on a floor cell, whose complement still holds `door`. Write `!(level is floor|door)` for "neither".

**Identifier resolution** (in order): a name followed by `(` is a built-in function call (section 5.10); else a pattern variable bound by the enclosing pair (section 5.11); else a parameter of the enclosing rule or sequence (section 5.14) - a value parameter is its value, and a grid parameter resolves as the grid it is bound to, wherever a grid name is read below; else `x`/`y`/`width`/`height` are the reserved position/dimension values (section 2.4); else a declared param - input or derived (section 4.2); else, **inside a tag-grid cell**, a `tag_value` or `named_mask` of that grid's tagset (a named mask resolves to its mask, section 3); else a grid name, which reads **that grid's value at the current cell position** (same-position cross-grid read - no indices); else a `tag_value` or `named_mask` of the **one** tagset, among those the module sees (section 2.6), that declares the name - outside a tag-grid cell (a `where` cell, a guard, an operation argument) this is how tag names resolve, and a name that several such tagsets declare is ambiguous there. **Beside a grid read**, a comparison supplies the tagset a cell would: in `a is m`, `a == m`, and `a != m`, when one operand names a tagset - a tag grid read, a variable bound in a tag grid, or a value parameter of a tagset, alone or under `!` and `|` - the other operand resolves its bare names as in a cell of that tagset, so that tagset's values and named masks come right after the parameters, ahead of the grid names. `(marks is door)` therefore reads `marks`' `door` even where another tagset declares a `door`, as `marks[door]` would, in either operand order, in a `where` cell and in an operation argument alike (`distance(from=(marks is door), ...)`). Only a name with no such operand beside it, as in `(door is door)`, is ambiguous. A region read (section 5.12) does the same for the operand compared with it. A name resolving to none of these is a compile error; inside a pattern pair it is reported as unbound (check 44). A variable or parameter never shadows: one named like any other name its pair could resolve is a compile error (checks 60 and 63), so the order places them first only for diagnostics. In an attribute access `a.b` (section 5.12), `a` resolves as a node variable or a graph name, and `b` as a node attribute or, after a node variable, a grid.

**Types.** Four value kinds: **tag-mask**, **number**, **bool**, and **node** (section 5.12).
- Tag operators: `|` (union), `!` (complement over bit 0 and the value bits, section 4.1; never written, check 15), `is` (match: `a is m` iff `(a & m) != 0`, the test of a mask cell, section 4.1), and `==`/`!=` (exact equality) between same-tagset operands -> bool. `is` takes tag operands only; a number grid tests empty with `==`/`!=` against `.`.
- Number operators: `+ - * /` -> number; `== != < <= > >=` -> bool. `number` is a signed 32-bit integer. `/` is integer division truncating toward zero; **`n / 0` is defined as `0`**. Arithmetic **saturates**: a result outside the 32-bit range is clamped to `-2^31` or `2^31 - 1`, so `-(-2^31)` and `-2^31 / -1` are `2^31 - 1`. Every expression is therefore **total**: it always evaluates to a value, never a fault.
- Bool operators: `&& || !` -> bool.
- Node operators: `==`/`!=` between nodes of one graph -> bool (identity). A node is otherwise valid only as the head of an attribute read, region read, or graph write, or as a graph-function argument (sections 5.12 and 5.13): it has no arithmetic and cannot be written to a grid.
- A grid read yields tag-mask (tag grid) or number (number grid). `x`/`y`/`width`/`height`, params, and global queries yield number. An attribute read yields number (`degree`, `size`) or the graph source's type (`value`); a region read is not a value but quantifies its comparison (section 5.12).
- A value parameter yields its declared type: a number, or a tag-mask of its tagset (section 5.14). A tagset written as a **type variable** `T` is distinct from every other tagset in the body, the one its instance binds included, so a `T` operand compares only with another `T` operand.
- A pattern variable yields the type of its binding cells' layer: a tag-mask of that tagset, a number, or, bound by a graph pattern, a node of that graph (sections 5.11 and 5.12). A variable declared by a graph block is a node of that graph (section 5.13).
- Mixing kinds (e.g. `|` on numbers, `+` on tags, comparing tag to number) is a compile error.

Operands evaluate left to right; `&&` and `||` short-circuit, and `if` is eager (section 5.10). Order is observable only through `random` draws.

**The empty literal `.`** denotes the empty value (section 4.1). It is **polymorphic**: in a tag context it is the empty mask `0x1`; in a number context it is the empty sentinel. Its type is inferred from context - the other operand of a comparison, the sibling branch of an `if`, or the grid of the cell it is written into. A `.` with no inferable type (e.g. `(. == .)`) is an expression type error (section 7.3, check 14).

- **Tag context:** `(g == .)` is true iff the cell is empty; `(g != .)` iff non-empty. `.` composes in `if` (`if(c, floor, .)` -> tag), and on the RHS writes empty (a conditional clear).
- **Number context:** reading an **empty** number cell yields **0** in arithmetic and comparison (expressions stay total). Therefore `(tiles == 0)` is true for an empty cell; `(tiles == .)` is the **only** test that distinguishes empty from a stored `0`. `if(c, 5, .)` writes `5` or clears; on the RHS `.` writes the empty sentinel.

`*` is **not** an expression value (inside `( )` it is multiplication); only `.` crosses from mask literal into the expression grammar.

**Same-position reads only.** An expression reads other grids exclusively at the current cell's position. The exceptions are the graph reads of section 5.12 - attributes, region reads, graph functions, and global queries - which depend on a whole graph or grid. There is no coordinate indexing; neighbour structure is expressed by the surrounding pattern grid, not by expressions. This keeps read footprints static (section 5.7). To relate a cell to the value of another cell of the pattern, bind that value with a pattern variable (section 5.11).

**`random` and footprints.** A `random` call reads no grid cell, so it contributes nothing to the read footprint; footprints stay compile-time static. `random`'s only effect is advancing the PRNG.

### 5.9 The `where` pseudo-layer

`where` is a reserved pseudo-grid usable as a pattern head on the **LHS only**. It is not declared in `layers`. Each `where` cell holds a **boolean** expression (section 5.8) and is therefore parenthesized, or is `*`, which places no condition:

```ls
where[ (y < height/2)  (tiles > 5) ]
```

A `where` cell matches at a position iff its expression evaluates to true there; a `*` cell matches everywhere and reads nothing. `where` cells read but never write - they contribute to the read footprint (section 5.7) and never to the write footprint. A `where` pattern conjoins with real-grid patterns on the match side (section 5.2):

```ls
rule deep_water {
    level[floor]
    where[ (tiles > 5) ]
    =>
    level[water]
}
```

A `where` pattern on the RHS is a compile error. Numeric range/comparison matching is expressed through `where`; there is no numeric-cell comparison syntax. A `where` cell may reference pattern variables bound on the same match side, e.g. `where[ (d > 3) ]` with `d` bound by a `?d` cell (section 5.11).

#### 5.9.1 Rule guards

A match side may carry **rule guards**: `when (expr)` items (the `guard` production of section 6) placed after its first pattern. A rule guard holds one **boolean** expression, evaluated **once per candidate** - per anchor and variant - rather than per cell:

```ls
rule wall_between<rotation=all> {
    regions[?a ?b]
    when (a != b)
    =>
    level[* wall]
}
```

A rule guard is a candidate-scope expression (section 5.8): it reads params, `width`/`height`, the parameters of the enclosing rule or sequence (section 5.14), pattern variables bound on the same match side, the graph reads of node variables (section 5.12), and global queries, and may call any built-in. It reads no grid at a position and no `x`/`y` (check 56): it has no cell, and the anchor is the transformed pattern's top-left cell, a different pattern cell in each variant (section 5.6). A condition on a particular cell is a `where` cell. A rule guard contributes nothing to the read footprint (section 5.7).

A candidate matches only if every rule guard on its match side is true. Rule guards evaluate in phase 2 (section 5.11), in match-side order with the expression cells of the surrounding patterns, so a guard written before a pattern with costly or drawing cells short-circuits them. A rule guard is unchanged by every variant transform and is compared as an expression tree in de-duplication (section 10.2).

A rule guard and a statement guard (section 6) share the keyword and differ in scope: a statement guard reads no variables and is evaluated once when its statement is reached, deciding *whether* the statement runs; a rule guard is evaluated per candidate, deciding *which candidates* match.

### 5.10 Built-in functions

LevelScript has a closed set of **built-in** functions; there are no user-defined functions. A function call is recognised by the section 5.8 rule (an identifier followed by `(`), then resolved against the table below. A call to a name not in the table is a compile error (section 7.3). Built-ins are resolved by name against a schema table, exactly like operations (section 6.0) one layer up - adding one is a table row plus an evaluator, with no grammar change.

| Call | Signature | Result |
|------|-----------|--------|
| `if(c, a, b)` | `if(bool, T, T) -> T`, `T` in {number, tag, bool} | `a` if `c` else `b`. **Eager** - both `a` and `b` are evaluated. `a` and `b` must have the same type; that type is the result type. |
| `min(a, b)` | `(number, number) -> number` | smaller of `a`, `b` |
| `max(a, b)` | `(number, number) -> number` | larger of `a`, `b` |
| `abs(a)` | `(number) -> number` | absolute value (`abs(-2^31)` saturates to `2^31 - 1`, section 5.8) |
| `clamp(v, lo, hi)` | `(number, number, number) -> number` | `max(lo, min(v, hi))` |
| `mod(a, b)` | `(number, number) -> number` | `a` modulo `b`, **floored**: the result is `0` or has the sign of `b`, so `mod(-1, 8)` is `7`. `mod(a, 0)` is `0`, as `a / 0` is (section 5.8) |
| `random(lo, hi)` | `(number, number) -> number` | a value in `[lo, hi]` inclusive (`lo` when `hi < lo`); **advances the PRNG** (section 10.6). One draw per call. The one non-pure built-in. |
| `distance(n, t)` | `(node, target) -> number` | fewest edges from `n` to a node of `t` (`0` if `n` is in `t`); `2^30` when none is reachable |
| `neighbors(n, t)` | `(node, target) -> number` | number of nodes of `t` adjacent to `n` |
| `adjacent(n, t)` | `(node, target) -> bool` | `neighbors(n, t) > 0` |
| `reachable(n, t)` | `(node, target) -> bool` | `distance(n, t) < 2^30` |
| `contact(a, b)` | `(node, node) -> number` | how much joins `a` and `b`: the cell sides they share plus the cells of the connector regions touching both; `0` when they are not adjacent |
| `some(n, s)` | `(node, selector) -> bool` | `count(n, s) > 0` |
| `count(n, s)` | `(node, selector) -> number` | number of cells of `n`'s region that match `s` |
| `count(s)` | `(selector) -> number` | number of cells of `s`'s grid that match `s`; a global query (section 5.12) |
| `nodes(g)` | `(graph) -> number` | number of nodes of graph `g`; a global query |
| `edges(g)` | `(graph) -> number` | number of edges of graph `g`; a global query |
| `farthest(n, t, u?)` | `(node, target, target?) -> bool` | `n` is a node of `u` reachable from `t`, and no node of `u` reachable from `t` is farther from it; `u` defaults to every node of `n`'s graph |

Arities are fixed, except that `count` takes one argument (a global query) or two, and the third argument of `farthest` is optional (section 5.12). `min`/`max` are binary; nest for more operands (`min(a, min(b, c))`). `if` is the only function whose type is parametric in `T`; it is a single generic signature, not overloading. Because evaluation is eager and all operators are total (section 5.8), `if(c, a, b)` never faults on its unused branch - e.g. `if(n == 0, 0, 100 / n)` is safe at `n == 0`.

**Built-in names are not reserved.** A call is recognised syntactically (an identifier followed by `(`, section 5.8), and tag values, grids, and params are never called, so `if`, `min`, `max`, `abs`, `clamp`, `mod`, `random`, and the graph functions `distance`, `neighbors`, `adjacent`, `reachable`, `contact`, `some`, `count`, `farthest`, `nodes`, and `edges` may also be used as tag value, grid, graph, or param names. Followed by `(`, such a name always denotes the built-in; otherwise it resolves per section 5.8. Like operation names (section 2.4), built-in names are not keywords. The node attributes `degree`, `size`, and `value` (section 5.12) are not functions: they follow a `.`, and are reserved as grid and graph names only, so that `n.size` never names both an attribute and a grid (check 12).

**`random` is impure; the others are pure.** Because `if` is eager, `if(c, random(0,9), random(0,9))` evaluates **both** branches and therefore draws **twice**, in left-to-right order, discarding the unused value. This is defined behaviour, not a fault; if exactly one draw is wanted, place the `random` outside the `if`. (Eager `if` is deliberate: totality makes the dead branch safe, and the fixed two-draw cost keeps the draw sequence trivially pinned.) `random` may appear in any expression position (match cells, `where`, write cells, `when` guards, param expressions): it reads no grid, position, or dimension, so the statement- and param-scope restrictions (section 5.8) do not exclude it. It draws once each time its expression is evaluated.

### 5.11 Pattern variables

A **pattern variable** relates cells of one pattern pair to each other by value. Without variables, a pattern tests each cell only against constants, so "these two cells differ" or "move whatever is here" must enumerate every value, which is impossible for a number grid. A variable is written `?`*name* (the `VARIABLE` token, section 2.3) at its **binding positions**, and as its bare *name* everywhere else in its pair.

```ls
// A wall between two adjacent cells of different regions, whatever the
// region numbers are. `a` is never empty, so neither is a cell that differs.
rule wall_between<rotation=all> {
    regions[?a *]
    where[* (regions != a)]
    =>
    level[* wall]
}

// Move any item down into an empty cell.
rule fall {
    items[?v, .]
    =>
    items[., (v)]
}
```

**Scope.** A variable belongs to one pattern pair: its match side and its write tree. The sub-rules of one body share no variables, and an inline rule's variables are its own. A parameter (section 5.14) is not a variable: the statement that applies the rule binds it, once, for every candidate and every pair of the body. Outside its binding positions a variable is a bare `IDENT` in the identifier space of section 5.8, so it must not share a name with anything its pair could resolve: a tag value or named mask of a tagset its module sees, a grid, a graph, a param, a parameter of its rule or sequence, or a reserved identifier (check 60). Nor may it be named like a reserved keyword (section 2.4), which never lexes as an `IDENT`, so such a variable could bind but never be read. With collisions excluded, a bare name in a pair always means one thing.

**Binding.** Every bare `?a` cell on the match side is a **binding cell** of `a`. A binding cell of a graph pattern binds a node rather than a value (section 5.12), and in a graph pair a variable is bound by its graph block instead (section 5.13). A candidate matches only if all binding cells of `a` hold **non-empty** values that are **equal**; `a` then denotes that value. Binding is order-free: no binding cell is privileged, and equality is symmetric and transitive, so the cell order a symmetry or rotation variant produces (section 5.6) cannot change the outcome.

- **Equality** is exact: two tag masks are equal iff they are bitwise identical (a cell holding `wall|floor` equals only another `wall|floor`), and two numbers iff they are the same integer. This is the `==` of section 5.8, not the overlap test of a mask cell.
- **Non-empty.** A binding cell never matches an empty cell (section 4.1); match empty with `.`, and match "any non-empty value" without binding one with `!.`. Capturing empty would add nothing a `.` write cannot do, and it would let a moving rule such as `fall` match empty over empty forever. In a number grid, a stored `0` is non-empty.
- **Type.** All binding cells of one variable lie in layers of one type: grids of the same tagset, all `number` grids, or graph patterns of one graph (check 45). They may lie in different grids: `level[?t] backup[?t]` matches where the two grids agree.

A parenthesized `(a)` is an expression cell, not a binding cell: on the match side it binds nothing and matches by the rules of section 5.3 (the overlap test on a tag grid); on the write side it writes the captured value.

**Use.** Everywhere in its pair other than a binding position, a variable is its bare name: in match-side expression cells, `where` cells, rule guards (section 5.9.1), and write-side expression cells, and, for a node variable, in the attribute reads, region reads, and graph writes of sections 5.12 and 5.13. A write of the captured value, multi-bit masks included, is the expression cell `(a)`; the target grid must have the variable's type (check 45). `?a` is valid only at a binding position: on the write side, inside `( ... )`, or in a `where` cell it is an error, as is any `VARIABLE` in a graph write, a statement guard, a count, a param expression, an operation argument, or a call argument (check 46). Every variable used must be bound on the match side of its pair: a bare name that resolves to nothing else and is not bound there is reported as unbound (check 44). Like binding, this range restriction does not depend on cell order.

**Evaluation order.** Because an expression may read a variable, testing a candidate runs in two phases:

1. **Bare cells.** Every match-side cell that is not an expression - `*`, `.`, integers, tag masks, and binding cells - in every match-side pattern. These cells are pure, so their order is unobservable. Any mismatch, including binding cells that disagree, rejects the candidate.
2. **Expression cells and rule guards.** The parenthesized cells of real-grid patterns, the non-`*` cells of `where` patterns, and rule guards (section 5.9.1), with every variable bound. They evaluate item by item in match-side order and, within a pattern, in row-major order of the variant being tested, stopping at the first that fails.

The two phases apply to every rule, with or without variables. Only phase 2 can draw (`random`), so a candidate rejected by its bare cells consumes no draws (section 10.6).

**Variants.** A symmetry or rotation variant moves cells together with the variables in them; names are unchanged. De-duplication (section 10.2) compares variables by name.

### 5.12 Graph reads

A graph (section 4.3) is read through **node variables**, which graph patterns bind in grid rules (below) and graph blocks declare in graph rules (section 5.13), and through the graph's name. There are four kinds of graph read: the **attributes** of a node, **region reads** of a grid over a node's region, the **graph functions**, and **global queries**. All are pure, draw nothing, and read the graph of the snapshot their scope reads (section 7.1).

**Attributes.** An attribute read `a.b` names a node and an attribute, with no whitespace around the `.` (section 2.4). Three built-in attributes describe a node:

- `degree` - the number of nodes adjacent to it.
- `size` - the number of cells in its region.
- `value` - the one value every cell of its region holds in the graph's source: a tag mask of the source's tagset, or a number (section 4.3).

They are read-only (check 57), and their names are reserved as grid and graph names (check 12). For a node variable `n`, `n.degree`, `n.size`, and `n.value` read its node, wherever the variable may be used (section 5.11).

**Attributes at a cell.** In cell scope, a graph name heads an attribute read of the node that covers the current position: `map.size` is the size of the room the cell lies in. A cell that no node covers - a connector cell, any other non-node cell, or an empty cell - reads `0` for `degree` and `size` and `.` for `value`. A node's size is never `0`, so `map.size > 0` tests whether a node covers the cell. This relates a cell to its region without naming the node; a graph pattern (below) names it:

```ls
// A chest on every empty cell of every dead-end room.
rule dead_end_chest {
    items[.]
    where[ (map.degree == 1) ]
    =>
    items[chest]
}
```

An attribute at a cell needs a position, so it is invalid in candidate and statement scope (check 61).

**Graph patterns.** A graph name may head a pattern on the match side of a grid rule; its cells **bind nodes**. A cell is `*`, which places no condition, or a binding cell `?n`, which binds `n` to the node whose region covers the cell's position (check 52). At a cell no node covers - a connector cell, any other non-node cell, or an empty cell - the candidate fails. All binding cells of one variable must lie in one node (section 5.11), so `map[?n ?n]` matches two cells of one region, and `map[?a ?b]` with the rule guard `when (a != b)` two cells of different regions. Binding cells are bare cells: they are tested in phase 1 (section 5.11) and draw nothing. A graph pattern follows the shape rules of section 5.4 like any pattern, so `map[?n]` uplifted into a larger pair requires every cell of the pair to lie in one node.

```ls
// Open a wall between two rooms that are not already connected.
rule open_if_unconnected<rotation=all> {
    level[floor wall floor]
    map[?a * ?b]
    when (distance(a, b) > 1)
    =>
    level[* door *]
}
```

A node bound by a graph pattern is a node like a block variable's: its attributes, its region reads, and the graph functions apply to it in the pair's rule guards, `where` cells, and expression cells on either side, e.g. `rooms[ (if(n.size > 20, Hall, Room)) ]`. A grid pair writes cells, not regions, so graph writes stay in graph rules (check 57). Under a batch mode every candidate of `open_if_unconnected` sees the same graph, so two walls between the same pair of rooms can both open; under a step mode (section 6.7) each application sees the doors opened before it.

**Region reads.** For a node variable `n` and a grid `g` - any grid, the graph's source included - `n.g` is a **region read**: the cells of `n`'s region in `g`. It is not a value. It is valid only as a direct operand of a comparison (`is`, `==`, `!=`, `<`, `<=`, `>`, `>=`), optionally complemented with `!` on a tag grid, whose other operand contains no region read; the comparison then holds iff it holds for **every** cell of the region (check 61). A region is never empty, so there is no vacuous case.

```ls
when (n.light is .)           // an unlit room: every cell of light is empty
when (n.rooms is Hall|Shop)   // every cell is a Hall or a Shop
when (n.depth > 3)            // every cell is deeper than 3
```

Negation follows section 5.8: `!(n.items is chest)` negates the quantified comparison - not every cell holds a chest - while `!n.items is chest` complements each cell's read - no cell holds a chest. For "at least one" and "how many", use `some` and `count` (below).

**Graph functions.** Eight built-ins (section 5.10) relate a node to other nodes or to grid content. Each takes a node `n` first. Four also take a **target** `t`, which is a node or a selector (below) and denotes a set of nodes of `n`'s graph (a node target is the set holding just that node), and `farthest` a target and an optional second target `u`; two take a selector `s` that they test against the cells of `n`'s region; and `contact` takes a second node, never a selector:

- `distance(n, t)` - the fewest edges from `n` to a node of `t`: `0` if `n` is in `t`, and `2^30` if no node of `t` is reachable from `n`, including when `t` is empty.
- `neighbors(n, t)` - the number of nodes of `t` adjacent to `n`; `n` is not its own neighbour.
- `adjacent(n, t)` - `neighbors(n, t) > 0`.
- `reachable(n, t)` - `distance(n, t) < 2^30`.
- `contact(a, b)` - how much joins `a` and `b`: the number of pairs of 4-neighbouring cells with one in each (the cell sides they share), plus the number of cells of every connector region with a 4-neighbour in each (section 4.3). It is symmetric, positive iff `a` and `b` are adjacent, and `0` for a node and itself. At most one term is nonzero: a number grid has no connectors, and in a tag grid touching node cells are one node. A connector region counts whole for every pair it joins, whatever its shape, so a hall's contact is its area, not its width.
- `count(n, s)` - the number of cells of `n`'s region that match `s`: a cell matches iff its value in `s`'s grid matches `s`'s cell under the usual cell semantics (section 4.1).
- `some(n, s)` - `count(n, s) > 0`: at least one cell of the region matches.
- `farthest(n, t, u)` - whether `n` is a node of `u` farthest from `t`. `u` is optional: `farthest(n, t)` compares against every node of `n`'s graph, so `farthest(n, m)` holds for the rooms farthest from `m`. In full, `n` is in `u`, `reachable(n, t)`, and `distance(m, t) <= distance(n, t)` for every node `m` of `u` with `reachable(m, t)`. Ties are not broken: every node of `u` at the greatest distance satisfies it, and the mode chooses among the candidates (section 5.13). The greatest distance is taken over the whole graph, not `n`'s component, and leaves out the unreachable nodes of `u`, so an unreachable node is never farthest; with `t` or `u` empty, `farthest` is false. `u` is a target, not a condition on nodes: a set defined by structure, such as the dead ends, is written to a grid first and selected from it (section 5.13).

None of them returns empty. A node target, and `contact`'s second node, must belong to the first node's graph (check 53).

**Unreachable is far.** Every real distance is smaller than the graph's node count, and so smaller than `2^30`. The value is part of the language, not an implementation detail: an unreachable node is farther than every reachable one, so `distance(n, t) > k` is true and `distance(n, t) <= k` false for it, and arithmetic on it saturates (section 5.8) instead of wrapping. Test reachability with `reachable`, not with the constant.

**Selectors.** A target may be a **selector**: a one-cell pattern `g[m]` over a grid `g` the module sees or a grid parameter (section 5.14), either the graph's source or any other grid. `m` is a tag mask for a tag grid, or an integer (optionally negative: `zones[-1]`), `.`, `!.`, or a number parameter for a number grid. A node is selected iff at least one cell of its region matches `m` in `g` under the usual cell semantics (mask overlap or number equality, section 4.1). A selector is not an expression and appears nowhere but as a target or the selector argument of `some` and `count` (check 53).

```
selector      ::= IDENT '[' selector_cell ']'
selector_cell ::= number_lit | tag_mask         (* number_lit - section 5.3 *)
```

```ls
// Rooms next to a boss room.
rule guarded {
    map { ?n }
    when (adjacent(n, rooms[Boss]))
    =>
    n.rooms = Guarded
}

// Spread a single Start cell over its whole room.
rule spread_start {
    map { ?n }
    when (distance(n, rooms[Start]) == 0)
    =>
    n.rooms = Start
}
```

**Global queries.** Three built-ins read a whole grid or graph instead of a position or a node:

- `count(s)` - the number of cells of `s`'s grid that match the selector `s`, e.g. `count(level[floor])`.
- `nodes(g)` - the number of nodes of graph `g`.
- `edges(g)` - the number of edges of graph `g`.

A global query is valid in statement, candidate, and cell scope (section 5.8), and not in param scope, where there is no stack yet (checks 23 and 26). It reads the state its scope reads: in statement scope, the stack as the statement is reached; in candidate and cell scope, the pass's snapshot (section 7.1). Under a batch mode every candidate therefore sees statement-entry state, while under a step mode each application sees the ones before it:

```ls
// Under grow, stops at ten chests. Under everywhere, every candidate sees
// the count at statement entry, so the guard does not limit the batch.
rule chest {
    level[floor] items[.]
    when (count(items[chest]) < 10)
    =>
    items[chest]
}

sequence decorate {
    grow chest
    scatter(count(level[floor]) / 40) place_enemies   // scales with the floor area
    everywhere place_bosses  when (nodes(map) > 6)     // only on maps with enough rooms
}
```

**State and order.** Every graph read reads the graph of the snapshot its pass matches against (sections 4.3 and 7.1): in a batch pass statement-entry state, in a `settle` sweep the previous sweep, in a step mode every prior application; in statement scope, the stack as the statement is reached. Graph reads evaluate wherever their expressions do: in rule guards and match-side expression cells during phase 2 (section 5.11), and in write-side cells at application.

**Footprint.** A graph-pattern binding cell and an attribute read at a cell each add the graph's source cell at their position to the read footprint (section 5.7), so their `cell_highlight` (Appendix A) names the source layer. Extraction, region reads, graph functions, selectors, and global queries read beyond that, but those reads are not part of the footprint, which stays compile-time static. As for every read footprint, this affects only the observe channel, never conflicts (section 6.8).

### 5.13 Graph rules

A **graph rule** matches a subgraph and writes the regions of its nodes. The match side of each of its pairs is a **graph block** naming a graph layer, followed by rule guards (section 5.9.1); the leaves of its write side are **graph writes** (below). In the examples, `plan` is `graph of rooms`, and `decor` and `marks` are other tag grids:

```ls
// A dead end away from the start; under `once`, chosen uniformly among rooms.
rule treasure_room {
    plan { ?n }
    when (n.degree == 1 && distance(n, rooms[Start]) > 3)
    =>
    n.rooms = Treasure
}

// A hall with four neighbours, one a shop.
rule market_hub {
    plan {
        ?hub -- ?a
        ?hub -- ?b
        ?hub -- ?c
    }
    when (hub.degree == 4 && hub.rooms is Hall && a.rooms is Shop)
    =>
    { all
        hub.rooms = Market
        a.decor = stall
    }
}

// The dead end farthest from the start. A selector reads grid content,
// not degree, so the dead ends are marked first; ties are separate
// candidates, and `once` chooses uniformly among them.
sequence place_exit {
    everywhere { plan { ?n } when (n.degree == 1) => n.marks = leaf }
    once {
        plan { ?n }
        when (farthest(n, rooms[Start], marks[leaf]))
        =>
        n.rooms = Exit
    }
}
```

**Graph blocks.**
```
graph_block ::= IDENT '{' graph_item (list_sep? graph_item)* list_sep? '}'
graph_item  ::= VARIABLE ('--' VARIABLE)?
```
`IDENT` names a graph layer (check 58). A block declares structure only, one item per line by convention:

- `?n` declares a node variable.
- `?a -- ?b` declares both variables and requires an edge between their nodes. `--` is a token only inside a graph block; inside `( ... )` two minus signs stay two operators.

A block is topology only. Every other condition - the content of a node's region, its degree or size, distances, relations between nodes - is a rule guard: `when (n.rooms is Hall)` tests what a node holds (section 5.12).

**Matching.** A candidate is an **assignment**: one node of the graph per block variable, such that distinct variables are assigned distinct nodes, every edge line joins adjacent nodes, and every rule guard is true. Matching is **non-induced**: assigned nodes may have edges the block does not list, and "no edge" is the guard `!adjacent(a, b)`. A symmetric block yields several assignments per subgraph (`?a -- ?b` matches every edge twice, once in each direction), and each is a separate candidate, as the variants of a grid rule are (section 5.6). In `market_hub`, `?b` and `?c` are interchangeable, so each choice of hub, shop, and two further neighbours yields two assignments, one per order of `?b` and `?c`. Under `once`, a hall next to two shops is twice as likely as one next to a single shop: it offers two shops for `?a`. Edge lines are bare and draw nothing (phase 1, section 5.11); rule guards evaluate after them, in written order (phase 2). Block variables are nodes (section 5.12), usable in the pair's rule guards and graph writes.

**`symmetry=none`.** With this attribute (section 5.6.1), duplicate assignments are one candidate: of the assignments that pick the same nodes for roles the pair cannot tell apart, one is kept. Two assignments are **duplicates** iff some permutation of the block's variables maps one onto the other and maps the pair - its block, rule guards, and write tree - onto itself, compared after renaming and **up to order** wherever order cannot change what a candidate means:

- The block is a set of undirected edges: `?a -- ?b` is `?b -- ?a`, and its lines may come in any order.
- The rule guards are a set of conjuncts: `when (p && q)` is `when (q && p)`.
- In an expression, the operands of `&&`, `||`, `==`, `!=`, `is`, `|`, `+`, `*`, `min`, and `max` are unordered; `a > b` is `b < a`, and `a >= b` is `b <= a`; and `contact`, and `distance`, `neighbors`, `adjacent`, and `reachable` with a node target, are symmetric in their two nodes, since edges are undirected.
- The items of an `{ all }` and the weighted alternatives of an `{ any }` are unordered.

Everything else is compared as written, as variants are (section 10.2). Of each set of duplicates that match, the first in collection order (below) is the candidate; the others are dropped after matching, so rule guards draw exactly as without the attribute.

```ls
// Every pair of adjacent shops gets stalls, once per pair.
rule shop_pair<symmetry=none> {
    plan { ?a -- ?b }
    when (a.rooms is Shop && b.rooms is Shop)
    =>
    { all
        a.decor = stall
        b.decor = stall
    }
}
```

Swapping `?a` and `?b` maps the edge, the guard, and the writes onto themselves, so each pair of shops is one candidate instead of two. In `market_hub`, swapping `?b` and `?c` does the same, so under `symmetry=none` each choice of hub, shop, and two further neighbours is one candidate instead of two. Every match has as many duplicates as the pair has symmetries, so with guards that draw nothing the attribute changes no probability: the hall next to two shops stays twice as likely, for the two shops it offers `?a`. What it changes is the number of candidates, and with it the work and the draws of collection and selection, and, under a `random` guard, whether one subgraph can be several candidates. A permutation that changes the writes is no symmetry: in `map { ?a -- ?b } => a.rooms = X`, the two orientations of an edge write different rooms and stay two candidates. The comparison is syntactic: a symmetry that shows only after algebra, such as `a.size - b.size != 0`, is not found, and both orientations stay candidates. Without the attribute, every assignment is a candidate.

**Order.** Each sub-rule's assignments are collected in turn, in sub-rule declaration order; within a sub-rule, assignments are enumerated in lexicographic order of node ids (section 4.3) over the block's variables in order of first appearance. This is the collection order of section 10.6. The search is otherwise unobservable: any correct matcher yields the same assignments in this order, so rule guards draw in this order too.

**Writes.** The write side is an ordinary write tree (section 5.2) whose leaves are **graph writes** naming block variables (check 57):

```
graph_write ::= IDENT '.' IDENT '=' write_value
write_value ::= number_lit | tag_mask | '(' expr ')'   (* number_lit - section 5.3 *)
```

`n.g = c` writes `c` into every cell of `n`'s region in grid `g`, which may be any grid, the graph's source included. `n` is a block variable; `g` is a grid, never a graph or a node attribute, which are read-only. `c` is written as a cell of `g`: its type is `g`'s, a bare name resolves first through `g`'s tagset (section 5.8), and what a write-side cell may not hold, it may not hold (checks 15 and 47). As in a cell, a bare `c` is a literal and a computed value is parenthesized, so a variable's value is written `n.g = (v)`. An expression in `c` evaluates once per cell, row-major over the region, with `x`/`y` that cell; each `{ any }` node draws once per application, as in any rule. Writing the source changes the graph later snapshots extract: a region rewritten to a neighbour's value merges with it at the next extraction, and a region written empty leaves the graph.

**Modes and conflicts.** Every mode applies (section 6.7), with assignments in place of anchors. `once` and `scatter(N)` choose uniformly among assignments, so a one-variable block chooses uniformly among nodes, whatever their size. Under a batch mode, the write mask (section 6.8) works on cells as always: two assignments conflict iff they write the same grid over a node they share. Regions are disjoint, so a one-variable rule never conflicts with itself.

**Restrictions.** A graph pair has no anchor and no shape. A rule with a graph pair takes no `rotation` attribute and no `symmetry` other than `none` (above), and one body cannot mix graph and grid pairs (check 58); the sub-rules of a body may name different graphs. A graph block admits no grid patterns: a node relates to grid content through region reads, `some`, and `count` (section 5.12), and through `value`. `when (n.light is .)` matches an unlit room, `when (count(n, items[!.]) >= 5)` one holding at least five items.

**Footprints.** A graph rule's footprints are not compile-time static (section 5.7). Its read footprint is its assigned nodes' regions in the graph's source grid, and its write footprint the cells its leaves write, both fixed when the candidate is evaluated against its snapshot. They serve the write mask and the observe channel (Appendix A) as any footprints do.

### 5.14 Parameters

A rule or a sequence may declare **parameters** in a **signature** after its name. Each statement that applies it supplies **arguments** for them, so one declaration serves several tags, grids, or tile sets. A parameter is not a param (section 4.2): a param is an input of the run, fixed at startup; a parameter is an input of one application, supplied by the statement that applies the rule or sequence. Nor is it one of the parameters of an operation (section 6.0), which are fixed rows of the operation table; elsewhere, "parameter" means a parameter of a rule or sequence.

```ls
// A marker in a room of the given kind, with its back to a wall.
rule place_marker(?kind: room, ?marker: entities) <rotation=all> {
    rooms[* * *, * kind *, * * *]
    entities[.]
    level[
        W W W
        F F F
        F F F ]
    => entities[
        * *      *
        * marker *
        * *      * ]
}

sequence place_markers {
    once place_marker(Start, P)
    once place_marker(kind=Exit, marker=E)
}
```

A **grid parameter** takes a layer. With a **type variable** for its tagset, a rule or sequence names no tagset and no layer of its own, so a module of them can be used by any generator (section 2.6). An auto-tiling library:

```ls
// edges.lvs - declares no tagset and no layer
rule edge_tiles(?src: grid of ?T, ?solid: T, ?into: grid of number, ?base: number = 0) { ordered
    src[* solid *, solid solid solid, * solid *] => into[* * *, * base *, * * *]          // inside
    src[* !solid *, * solid *, * * *]           => into[* * *, * (base + 1) *, * * *]    // open above
    src[* * *, * solid *, * !solid *]           => into[* * *, * (base + 2) *, * * *]    // open below
    src[* * *, !solid solid *, * * *]           => into[* * *, * (base + 3) *, * * *]    // open left
    src[* * *, * solid !solid, * * *]           => into[* * *, * (base + 4) *, * * *]    // open right
}

sequence paint_terrain(?src: grid of ?T, ?solid: T, ?into: grid of number, ?base: number = 0) {
    // remove one-cell spurs, then pick the tiles
    settle <rotation=90> { src[?o solid ?o] when (o != solid) => src[* (o) *] }
    everywhere edge_tiles(src, solid, into, base)
}
```

```ls
// island.lvs
use "edges.lvs"

tag terrain { rock, water, sand }
layers {
    land:  grid of terrain
    tiles: grid of number
}

sequence main {
    // ... generate land ...
    once paint_terrain(land, rock, tiles, 40)
    once paint_terrain(src=land, solid=water, into=tiles, base=80)
}
```

**Grammar:**
```
signature   ::= '(' param_decl (',' param_decl)* ')'
param_decl  ::= VARIABLE ':' param_type ('=' expr)?
param_type  ::= 'number' | IDENT | 'grid' 'of' grid_of
grid_of     ::= 'number' | IDENT | VARIABLE
call_args   ::= '(' op_args? ')'                 (* op_args - section 6 *)
```
A signature follows the name of a rule (section 5.1) or a sequence (section 6.10); inline rules have none. Newlines are permitted inside a signature, as inside an argument list (section 6). A signature lists at least one parameter: a rule or sequence without parameters is written without parentheses (check 62). After a rule's name, `(` always begins a signature, because attributes are written `< >` (section 5.6).

**Declarations.** A parameter is declared `?name: type`. As for a pattern variable (section 5.11), the `?` marks the place where the name gets its value, and everywhere else the parameter is written as its bare name. A parameter is a **value parameter** or a **grid parameter**:

| type | kind | argument | in the body |
|---|---|---|---|
| `number` | value | a number expression | a number |
| `S`, a tagset the module sees | value | a tag-mask expression of `S` | a tag-mask of `S` |
| `T`, a type variable | value | a tag-mask expression of the tagset bound to `T` | a tag-mask of `T` |
| `grid of number` | grid | a number grid | that grid |
| `grid of S` | grid | a grid of tagset `S` | that grid |
| `grid of ?T` | grid | any tag grid; binds `T` to its tagset | that grid, holding values of type `T` |
| `grid of T` | grid | a grid of the tagset bound to `T` | that grid, holding values of type `T` |

`?T` after `grid of` declares the **type variable** `T`, which each call binds to the tagset of the grid it passes; a call inside a generic body, which passes one of its own grid parameters, binds `T` to the caller's type variable (`paint_terrain` passing `src` to `edge_tiles`). A type variable is declared once, before its other uses in the signature, and appears nowhere but in the signature. It stands for a tagset, never for `number`, so a number grid cannot bind it (check 65). Several grid parameters may share one type variable; their grids must then share a tagset.

**Defaults.** `= expr` makes a parameter optional. A value parameter's default is an expression of the parameter's type, written in the declaring module and evaluated at each call that omits the argument. It reads what a statement-scope expression reads (section 5.8): params, `width`/`height`, and global queries, and of parameters only those declared before it in its own signature, never the caller's. A bare name in a tag default resolves through the parameter's tagset, as in an argument (below); a parameter of type `T` can have no tag default but `.` (check 67). A grid parameter's default is the name of a grid the declaring module sees. Only `grid of number`, `grid of S`, and `grid of ?T` parameters take a grid default: for `grid of ?T`, it also binds `T` when the argument is omitted, while a `grid of T` grid has the tagset its type variable was bound to, which no single grid can match. A rule or sequence whose parameters all have defaults may be applied without arguments.

**Using a parameter.** Inside the body, a parameter is written as its bare name. A **value parameter** may be used:
- wherever an expression of its type may be: in expression cells, `where` cells, rule guards, the values of graph writes, counts, statement guards, operation arguments, and the arguments of calls in the body;
- bare in a pattern cell or a selector (section 5.12): in a tag-grid cell of its tagset as a mask atom, so it composes with `|` and `!` (`src[!solid]`, `entities[marker|D]`); in a number-grid cell on its own (`into[* base *]`);
- bare as an operation's `pred` argument (section 6.0), where a parameter of tagset `S` reads the unique layer of `S` as a bare tag does (section 6.6). One of type `T` names no layer, so it is written as an expression over a grid parameter: `from=(src is solid)`.

A bare cell holding a parameter stands for the mask or number its argument evaluated to. It is a bare cell: it is tested in phase 1 (section 5.11), contributes to the footprints like the literal it stands for (section 5.7), and is compared by name in de-duplication (section 10.2). A bare union containing a parameter is the union of the masks: `marker|D` writes what `(marker | D)` writes.

A **grid parameter** may be used wherever a grid name may be: as the head of a pattern on either side of a pair, as a same-position read in an expression, in region reads and graph writes (`n.dst = marker`, for a tag grid parameter `dst`, sections 5.12 and 5.13), as a selector's grid, as a `grid` argument of an operation (`bsp(into=zones, ...)`), and as the argument of a grid parameter in a call in the body. It is never a graph: a graph layer's source is fixed in `layers` (section 4.3), and graph parameters are deferred (section 9).

A rule's parameters belong to its whole body: unlike pattern variables, they are shared by every sub-rule and every pattern pair. A sequence's parameters belong to every statement of its body, the inline rules among them: an inline rule reads the parameters of the sequence it is written in. A parameter must not share a name with anything its body could resolve (check 63), and a pattern variable must not share a name with a parameter of its rule or sequence (check 60).

**Calls.** A target name may be followed by arguments (section 6): `once place_marker(Start, P)`. They follow the convention of operation calls (section 6.0): positional arguments first, filling the parameters in signature order, then named ones, which name a parameter without its `?` (`kind=Exit`). Every parameter may be given either way. A parameter is given at most once; an omitted parameter takes its default, and one without a default must be given (check 64). A rule or sequence without a signature takes no arguments. Empty parentheses supply none, so they are legal after any target name: `once r()` is `once r`.

Arguments are written in the **caller's** scope: the statement scope of the calling statement, which reads params, `width`/`height`, the parameters of the enclosing sequence, and global queries, and may call `random`. In a tag argument, a bare name that is a tag value or named mask of the parameter's tagset denotes that value, ahead of every other resolution of section 5.8, a param or parameter of the caller with the same name included; only a name the tagset does not declare resolves as section 5.8 describes. `place_marker(Start, P)` therefore needs no visibility of `room` or `entities` from the caller, and `paint_terrain(land, rock, ...)` resolves `rock` through `terrain`, the tagset `land` binds to `T`. A grid argument is a single name: a grid layer the caller sees, or a grid parameter of the enclosing sequence; never a graph or an expression (check 65).

**Binding.** Grids and values are bound at different times:
- **Grid parameters and type variables are bound at compile time.** Each call fixes them, so footprints stay compile-time static (section 5.7), and every pattern of the body reads and writes grids known before the run. Each distinct binding is an **instance** of the rule or sequence; instances are unobservable.
- **Value arguments are evaluated at run time,** once each time the calling statement is reached: after its guard and its count (section 6), the given arguments in written order, then the defaults of omitted parameters in signature order. The values are then fixed for the whole application: every pass, sweep, and step of a rule, and every iteration of a sequence. A `random` argument therefore draws once per application, not per candidate; for a draw per candidate, write `random` in the body.

**Checking.** A body is checked once, against its signature, not once per call. In particular, a body is generic over its type variables. No value of `T` can be named in it (check 67): a pattern over a `grid of ?T` holds `*`, `.`, `!.`, parameters of type `T` with `|` and `!`, binding cells, and expressions of type `T`. A call whose arguments pass checks 64 to 66 never makes the body fail, with one exception: two writes to one grid in one `{ all }` (check 31), which arises when a call binds two grid parameters to one grid. That check is made for each instance and reported at the call that first needs it. The reductivity warning (section 6.9) also analyses each instance, with its grids. A mask holding a parameter is not checked for selecting nothing (check 59), since its argument is known only at run time; where it selects no bit, it matches nothing.

A body whose check fails has no instances: its calls report nothing more.

A value parameter is **written** if it occurs in a write position: a write-side cell, the value of a graph write, a `value` operation argument, or the argument of a written parameter of a call in the body. A written parameter must receive a writable argument: no complement and no match-only named mask; no union of `.` with another atom; and, if the parameter occurs in a bare write-side union such as `marker|D`, not the literal `.` (check 66, as checks 15 and 47 constrain a write-side cell). A computed argument that evaluates to empty there writes what the expression `(marker | D)` writes (section 5.3).

**Entries.** A sequence with parameters can be an entry (section 6) only if every parameter has a default; the entry is then applied as `once S`, with every default, and its instance is the one its grid defaults bind, compiled whether or not a statement applies it. With a parameter that has no default, it is an invalid entry (Appendix A). The inputs of a run are its params (section 4.2), not an entry's parameters.

**Restrictions.** A graph rule takes parameters like any rule; its graph block names a graph layer, never a parameter. Parameters do not make recursion possible: a sequence that applies itself, directly or through others, is still an error (check 38), whatever its arguments.

---

## 6. Statements and entries

Generation is orchestrated by **statements** (operation calls, rule applications, and sequence applications), written in the bodies of sequences (section 6.10). A run applies one sequence, the **entry**, to an empty stack:

```ls
sequence main {
    resize(60, 40)
    scatter(5)   start
    grow(100)    rwalk
    upscale(2, 2)
    everywhere   reduce
    everywhere   reward
    everywhere   fill_geo
    scatter(10)  place_enemies
    everywhere   decorate
}
```

Statements execute top to bottom.

**Entries.** The embedder names the entry when it starts a run (Appendix A). Any sequence can be the entry, if each of its parameters has a default (section 5.14); the language designates none. A run first binds the params (section 4.2), then applies the entry exactly as `once S` (section 6.10) to a 0 x 0 stack: one iteration of its body, with every parameter taking its default. Applying the entry involves no guard and no stability check, and draws only where a default calls `random`. A rule is not an entry; to run a single rule, apply it from a sequence.

The tools (the `levelscript` CLI, `levelscript-debugger` and the web lab) run the sequence the root file's `@entry` directive names (B.12), else the sequence named `main`, unless told otherwise. That is a tool convention, not part of the language: `main` is an ordinary sequence name, and the embedding API always takes an explicit entry. The tools also read directive comments (Appendix B), such as a default seed and a statement's animation pace.

**Grammar:**
```
statement_list  ::= statement*
statement       ::= (op_call | apply_stmt | reset_stmt) guard?
reset_stmt      ::= 'reset' ( '(' expr ')' )?          (* a guard is required - section 6.10, check 69 *)
guard           ::= 'when' '(' expr ')'
op_call         ::= IDENT '(' op_args? ')'
op_args         ::= positional_args
                  | named_args
                  | positional_args ',' named_args
positional_args ::= arg_value (',' arg_value)*
named_args      ::= named_arg (',' named_arg)*
named_arg       ::= IDENT '=' arg_value
arg_value       ::= expr
apply_stmt      ::= mode target
mode            ::= 'once'
                  | 'scatter' '(' scatter_count ')'
                  | 'everywhere'
                  | 'grow'   ( '(' expr ')' )?
                  | 'settle' ( '(' expr ')' )?
                  | 'place'  '(' expr ',' expr ')'   (* 'place' is not a keyword *)
target          ::= IDENT call_args? | inline_rule   (* call_args - section 5.14 *)
inline_rule     ::= rule_attrs? '{' rule_body '}'
scatter_count   ::= expr | percent
percent         ::= (INTEGER | IDENT | '(' expr ')') '%'
```
A statement is an **operation call** (`op_call` - a built-in operation applied to the grid stack, section 6.0), an **application** (`apply_stmt` - a mode keyword, with its count where the mode takes one, and a target), or a **reset** (`reset_stmt` - a restart of the enclosing sequence's iteration, with an optional count of retries, section 6.10). In an `op_call`, arguments are **positional first, then named**; the operation name and its arguments resolve **semantically** against the operation table (section 6.0), not by the grammar - there are no per-verb productions and no verb keywords. Newlines are permitted inside an argument list. Every argument is an expression (section 5.8), resolved by the kind of the parameter it fills (section 6.0); a named argument begins with `IDENT '='`, a single `=` (`==` begins an expression). A target is either a name, which must reference a rule or sequence its module sees (sections 2.6 and 6.10; semantic check; forward references are fine), optionally followed by the arguments of a **call** (section 5.14), or an **inline rule**, which begins with `{` or with its attributes, `<` (section 5.6). A call's arguments follow the convention of an `op_call`'s. Because no statement begins with `(` or `<`, a `(` after a target name always begins its arguments, and a `(` after a mode always begins its count. A statement that begins with `place(` is an application in the mode `place`, never an operation call: the identifier `place` is a mode in that position only (section 2.4), so in `place(2, 5) mark(Exit)` the `mark(Exit)` is the call that is the target. A guard (`when`) may follow any statement.

**Modes.** The mode fixes how many applications occur and what each one sees (section 6.7 for rules, section 6.10 for sequences):

| mode | over a rule | over a sequence |
|---|---|---|
| `once` | one application (a single uniform pick) | one iteration |
| `scatter(N)`, `scatter(P%)` | up to `N` applications from one batch; with `P%`, that percentage of the batch | invalid |
| `everywhere` | every non-conflicting application of one batch | invalid |
| `grow`, `grow(N)` | up to `N` steps, each seeing the last; without a count, until no candidate remains (fixpoint) | invalid |
| `settle`, `settle(N)` | batch sweeps until one changes nothing; with a count, at most `N` sweeps | iterations until one is stable; with a count, at most `N` |
| `place(x, y)` | at most one application, anchored at the cell (x, y) | invalid |

A rule-only mode on a sequence is an error (check 37). Over a rule the modes fall into two kinds, plus `settle`: the **batch modes** (`scatter`, `everywhere`) apply from one snapshot in one shuffled pass under the write mask; the **step modes** (`once`, `grow`, `place`) re-snapshot after every application and use no mask; `settle` repeats batch sweeps until nothing changes.

**Counts.** A count is a statement-scope expression (section 5.8). Like a guard, it reads params, `width`/`height`, the parameters of the enclosing sequence, and global queries (section 5.8): a grid read at a position or `x`/`y` in a count is a compile error, as is a count that is not a number (check 21). It is evaluated each time its statement is reached, after the guard and only if the guard passed, and before the target's arguments (section 5.14); a `random` in it draws on every evaluation. The two coordinates of `place(x, y)` are statement-scope expressions like a count, held to the same check (21), and evaluated where a count is: `x` first, then `y`. The `N` of `reset(N)` is a count of retries (section 6.10). A count of `0` applies nothing (over a sequence, it runs no iteration). A count below `0` is treated as `0`, and a percentage above `100` as `100`, each with a runtime warning (section 7.4). The checks happen at run time because counts are expressions: a literal and a computed count are treated alike. The `%` follows a literal, a param or parameter name, or a parenthesized expression (`50%`, `density%`, `(n * 2)%`), so it always applies to the whole count; `n * 2%` is a parse error. It is part of `scatter`'s count, not of the expression: it selects a percentage of the batch (section 6.7) and is not a value.

**Inline rules.** A target may be a rule written in place, with the grammar of a named rule minus `rule IDENT` and the signature (section 5.1): optional attributes, then a braced body. An inline rule behaves exactly as a named rule with the same attributes and body, declared in the enclosing sequence's module and applied by name; its names resolve in that module. In a sequence with parameters (section 5.14), it behaves as a rule that declares the sequence's parameters and is called with them, so it reads the values and grids of the sequence's application. To apply one rule from several places, declare it with `rule`. Diagnostics and the debugger locate an inline rule by its source position (section 10.8); the observe channel identifies statements by position, not by rule name (Appendix A).

Reads:
```ls
everywhere fill                           // one batch, every non-conflicting match
settle smooth                             // CA: re-sweep until nothing changes
grow(200) walk                            // drunkard's walk, each step sees the last
scatter(50%) carve                        // half of one batch
scatter(budget / 10) place_enemies        // count computed from params
scatter(count(level[floor]) / 40) place_enemies  // count computed from the stack (section 5.12)
everywhere { algo[F|S] => level[floor] }  // inline rule
everywhere <rotation=all> { level[D .] => level[D E] }  // inline rule with attributes
once place_marker(Exit, E)                // call with arguments (section 5.14)
path(from=door, to=exit, into=site, write=road)  // structural op: carve a route
```

A `guard` may follow any statement. Its expression (section 5.8) is **boolean** and reads **params** (input or derived), `width`/`height`, the dimensions when the statement is reached, the parameters of the enclosing sequence (section 5.14), and global queries (section 5.12), which read the stack as the statement is reached; a grid read at a position or `x`/`y` in a `when` guard is a compile error (there is no candidate position at statement scope). The guard is evaluated **once**, when the statement is reached. If it is false, the statement is skipped in full - no operation, no rule application, no collection pass. If true, the statement runs exactly as it would unguarded; the guard gates *whether* the statement runs, never *which cells* within it (that is `where` and rule guards, sections 5.9 and 5.9.1). A guard on an operation call gates that operation the same way.

```ls
sequence main {
    resize(60, 40)
    scatter(5)   start
    everywhere   place_bosses  when (difficulty > 3)
    everywhere   cave_pass     when (style == 0)
    everywhere   room_pass     when (style == 1)
}
```
Selection among rules is expressed by complementary guards, as with `style` above. There is no `if`/`else` block; statements stay a flat, top-to-bottom list. A sequence (section 6.10) does not change this: it is a named statement list applied by name, like a rule, not a nested block.

### 6.0 Built-in operations

LevelScript has a **closed set of built-in operations** that transform the grid stack; there are no user-defined operations. An `op_call` (section 6 grammar) is resolved by name against the table below, then its arguments are validated against that operation's **parameter schema**. This mirrors expression built-ins (section 5.10): operations are **not keywords**, and a bare name not in the table does not resolve (compile error, section 7.3).

Each parameter has a **kind**, a **binding** (positional or named-only), and required/optional status with a default. Argument kinds:

| kind | written as | resolves to |
|------|-----------|-------------|
| `int` | a number expression, statement scope (section 5.8) | an integer, evaluated once when the statement is reached, before the operation runs |
| `grid` | a name | a declared grid name (section 4), or a grid parameter (section 5.14) |
| `graph` | a name | a declared graph layer (section 4.3) |
| `pred` | a tag value, named mask, or value parameter of a tagset, or a boolean expression, cell scope | a per-cell predicate (a tag or named mask means "cell overlaps this mask", section 6.6; an expression means its truth per cell) |
| `value` | an expression typed by the target grid, cell scope | a cell value to write |
| `expr` | a number expression, cell scope | a numeric expression evaluated per cell |
| `enum{...}` | a name | one of a fixed set of words (validated per operation) |

Every argument is written as an expression (section 6 grammar), and parentheses around it change nothing: `into=(tiles)` is `into=tiles`. Where a parameter takes a *name* - a `grid`, a `graph`, or an `enum` - the argument must be a single `IDENT`. A `pred` that is a single `IDENT` is a tag value, a named mask, or a value parameter of a tagset (sections 5.14 and 6.6). A `value` is an expression in a cell of the target grid, so under section 5.8 a name resolves first as a tag value or named mask of that grid's tagset. Every other argument resolves under section 5.8.

**Operation table.**

| operation | parameters | effect |
|-----------|-----------|--------|
| `resize` | `w:int`, `h:int` (positional) | set size to W x H, content-preserving, top-left anchored (section 6.1) |
| `upscale` | `n:int`, `m:int` (positional) | multiply size by N x M, duplicating cells (section 6.2) |
| `trim` | *(none)* | crop all layers to the content bounding box (section 6.3) |
| `mirror` | `axis:enum{horizontal,vertical}` (positional) | fold one half onto the other, all layers (section 6.4) |
| `pad` | `n:int` (positional) | uniform empty border of N on all sides (section 6.5) |
| `pad` | `top:int`, `right:int`, `bottom:int`, `left:int` (positional) | empty border with one margin per side (section 6.5) |
| `path` | `from:pred`, `to:pred`, `into:grid`, `write:value`, `over:graph?`, `passable:pred?`, `connectivity:int?=4`, `cost:expr?=1` (**all named**) | write a shortest route between predicates into a grid, over the grid's cells or a graph's nodes (section 6.6) |
| `bsp` | `into:grid`, `min:int`, `max:int?`, `split:int?=50` (**all named**) | split the grid into rectangular leaves, writing leaf ids into a number grid (section 6.11) |
| `voronoi` | `sites:pred`, `into:grid`, `within:pred?`, `metric:enum{euclidean,manhattan,chebyshev}?=euclidean`, `cost:expr?` (**all named**) | partition the cells by nearest site, writing zone ids into a number grid (section 6.12) |
| `noise` | `into:grid`, `lo:int`, `hi:int`, `scale:int`, `octaves:int?=1`, `persistence:int?=50`, `normalize:enum{rank,range}?=rank` (**all named**) | write gradient noise mapped onto `[lo, hi]` into a number grid (section 6.13) |
| `distance` | `from:pred`, `into:grid`, `passable:pred?`, `connectivity:int?=4`, `cost:expr?=1` (**all named**) | write each cell's least route cost from the nearest `from` cell into a number grid (section 6.14) |
| `clear` | `grid:grid` (positional) | make every cell of one grid empty (section 6.15) |

**Binding: positional vs. named-only.** Each parameter is declared **positional** or **named-only** by convention: positional when its meaning is obvious from the operation and its order (a single argument, or an unmistakable order like width-then-height); named-only when the operation has several same-kind or optional arguments with no self-evident order. So `resize(10, 20)`, `pad(2)`, `mirror(horizontal)` read clean without names, while `path(from=..., to=..., ...)` is named throughout. A positional parameter may also be supplied by name; a named-only parameter supplied positionally is an error.

**Argument resolution.** Positional arguments come first and fill positional parameters left to right; named arguments follow and fill by name. A parameter may be given at most once; omitted optional parameters take their default. The validator checks, per call: the operation exists; positional args do not exceed the positional parameters; no named-only parameter given positionally; every named argument names a real parameter; no parameter supplied twice; every required parameter present; each argument's kind and scope match; each `enum` value is in range (section 7.3, checks 32-36). This one check-set covers every operation, present and future - a new operation is a table row plus an executor, with no grammar or keyword change (see section 9 for anticipated entries).

### 6.1 `resize(W, H)`

Sets the active grid size to W columns by H rows, across all layers. The grid **origin is the top-left cell (0, 0)**; all geometric operations (sections 6.1-6.6) anchor there and content grows to the right and down. Only `pad` (section 6.5) grows from a different side.

`resize` is **content-preserving and top-left anchored**:
- **First call** (grids empty): every cell is empty at the new size.
- **Growing** (new W/H larger): existing cells keep their positions; new cells on the right and bottom are empty.
- **Shrinking** (new W/H smaller): the top-left W x H region is kept; cells outside it are discarded.
- **Unchanged** dimension: no effect on that axis.

`resize` never clears surviving content. (To discover-and-crop by content, use `trim`, section 6.3; to add margins, use `pad`, section 6.5.)

Dimensions are statement-scope expressions (section 6.0), so a generator can size its grid from its params or its current size: `resize(map_w, map_h)`, `resize(size * 2, size)`, `resize(width + 4, height)`. Both arguments evaluate before the resize, so `resize(width * 2, width)` reads the old width twice. A dimension below 1 makes the statement a no-op with a runtime warning (section 7.4); `resize` has no value that would leave the grid unchanged.

### 6.2 `upscale(N, M)`

Multiplies the current grid size by N in width and M in height. Every existing cell is duplicated into an N x M block across all layers, preserving its value. Empty cells remain empty after upscale. Factors are statement-scope expressions (section 6.0). A factor below 1 is treated as 1, leaving that axis unchanged, with a runtime warning (section 7.4).

### 6.3 `trim()`

Crops the active grids to the smallest rectangle that contains all meaningful content.

```ls
sequence main {
    resize(60, 40)
    once start
    grow(100) rwalk
    trim()
}
```

Semantics:

- Compute the union bounding box of all cells that are non-empty *in any layer*. A cell counts as non-empty if any grid of the stack holds a value (not `.`) at that position.
- Crop every layer to that bounding box. The new active size becomes the bounding-box dimensions.
- Cells inside the bounding box keep their values; cells outside are discarded.
- The bounding box is shifted to origin (0, 0); coordinates of remaining cells are translated accordingly.

Edge cases:

- If every cell of every layer is empty, `trim()` is a no-op and a warning is emitted (section 7.4).
- `trim()` takes no arguments.

`trim` is a distinct operation rather than a mode of `resize`: it *discovers* dimensions from content rather than *setting* them.

### 6.4 `mirror(axis)`

Folds the grid across its centre axis, copying the origin-side half onto the far side (reflected), across **all layers** at once. Dimensions unchanged.

- `mirror(horizontal)` - reflect across the vertical centre axis: the **left** half is copied onto the right, mirrored. For odd width W, the middle column (index floor(W/2)) is on the axis and unchanged. For even width, the left floor(W/2) columns reflect onto the right floor(W/2) (no fixed middle).
- `mirror(vertical)` - reflect across the horizontal centre axis: the **top** half is copied onto the bottom, mirrored. For odd height, the middle row is unchanged.

The origin-side half (left / top) is the source and is never modified; the far half is overwritten with the reflection. Operating per (grid, cell) across all layers keeps co-registered layers aligned. `mirror` takes one axis; there is no `mirror(both)` (compose horizontal then vertical for quadrant symmetry) and no per-axis value (asymmetric/partial mirroring is out of scope - keep the grid small instead). `mirror` is the statement-level counterpart of the `symmetry` rule attribute (section 5.6.1) and reuses its axis vocabulary.

### 6.5 `pad(N)`, `pad(TOP, RIGHT, BOTTOM, LEFT)`

`pad(N)` adds `N` empty rows/columns on **all four sides**, across all layers, shifting existing content by (N, N). New size = (W + 2N, H + 2N); added cells are empty.

`pad(TOP, RIGHT, BOTTOM, LEFT)` gives each side its own margin, in CSS order (clockwise from the top). Content shifts by (LEFT, TOP); new size = (W + LEFT + RIGHT, H + TOP + BOTTOM). `pad(N)` is `pad(N, N, N, N)`.

`pad` takes exactly one argument or four; two or three is an error. The four sides may also be named (`pad(top=1, right=0, bottom=2, left=0)`), but all four must be given: a single named side is an error, so `pad(top=1)` never reads as a uniform border. Each margin is a statement-scope expression (section 6.0); a margin below 0 is treated as 0, adding nothing on that side, with a runtime warning (section 7.4).

`pad` is the only geometric operation not top-left anchored - a top or left margin necessarily moves content off the origin, which is its purpose (framing a generated region, spacing a mirrored arena). To *remove* margins, use `resize` (top-left crop) or `trim` (content crop); `pad` only adds. The side names are parameter names, not keywords: like every operation parameter they mean something only before `=` inside `pad(...)`, so `left`, `top` and the rest stay free as tag values, grids, and params.

### 6.6 `path(...)`

Computes a shortest route from any `from` cell to the nearest reachable `to` cell over the traversable cells, and writes `write` into `into` along that route (endpoints included and overwritten). Over a graph (`over`, below), the route runs from a `from` node to the nearest reachable `to` node, and `write` is stamped over the regions of the nodes it passes. Other cells of `into` are left as they are. The first **structural** operation: the non-local work is one operation; downstream *rules* consume the result with ordinary same-position reads.

Parameters (section 6.0):
- `from : pred` (required) - start cell(s): a tag or union, or a boolean expression; multi-source allowed.
- `to : pred` (required) - goal cell(s); the route ends at the nearest reachable one.
- `into : grid` (required) - the grid the route is stamped into.
- `write : value` (required) - the value stamped on each route cell (typed by `into`).
- `over : graph?` (optional) - the **connectivity substrate**. Omitted, the route runs over the implicit grid adjacency of the coordinate space, cell to cell. Given a graph layer (section 4.3), it runs over the graph's edges, node to node (**Routing over a graph**, below). A grid here is a kind error (check 35): grid adjacency is the same for every grid, so which cells a route may use is `passable`'s job.
- `passable : pred?` (optional, default: any non-empty cell) - traversable cells. `from`/`to` cells are always traversable.
- `connectivity : int?` (optional, default `4`) - 4- or 8-neighbour grid adjacency; any other value is treated as `4`, with a runtime warning (section 7.4). Ignored when `over` is a graph.
- `cost : expr?` (optional, default `1`) - per-step weight at the entered cell. Default 1 is breadth-first (uniform shortest path); a non-constant cost is weighted (Dijkstra). Non-positive cost is treated as 1. Over a graph every edge costs 1, and a `cost` argument is a kind error (check 35); weighted graph routes are deferred (section 9).

Semantics: the route is the minimum-total-cost sequence of adjacent traversable cells from a `from` cell to the nearest `to` cell, **overwriting** `into` on the route cells. Ties break deterministically by seed (section 7.2). If no `to` is reachable (including an empty `from` or `to` set), `path` is a **no-op and emits a warning** (like `trim` on empty content, section 7.4), not an error. It writes only the route; the field it searches is written by `distance` (section 6.14). Because a grid is an implicit graph, `path` also underlies connectivity guarantees, corridor carving, and room-linking; it generalizes to explicit graphs through `over`.

**Routing over a graph.** With `over=g`, `path` routes over the nodes and edges of `g`, extracted from the stack as the statement runs (section 4.3):

- **Node sets.** `from`, `to`, and `passable` stay cell predicates and evaluate exactly as for a grid route. A node is a `from`, `to`, or passable node iff at least one cell of its region satisfies the predicate, the rule a selector uses (section 5.12). `from` and `to` nodes are always passable; with the default `passable` every node is, since node cells are never empty.
- **Route.** A sequence of nodes from a `from` node to the nearest reachable `to` node, each adjacent to the next, every intermediate node passable, with the fewest edges. That is the distance of `distance(n, t)` (section 5.12) restricted to passable nodes, so a route over an unrestricted graph has length `distance(start, goal)`. A node in both `from` and `to` is a route of one node.
- **Stamping.** `write` is stamped over the region of each node on the route, start to goal, each region row-major. If `write` is an expression, it evaluates once per stamped cell in that order. Connector cells are not stamped: an edge has no cells of its own, and one connector region can join several pairs of nodes (section 4.3), so a door belongs to no single step of the route.
- **Doors.** A shortest route has no shortcut, so two of its nodes are adjacent only if they are consecutive on it. A rule run after `path` can therefore mark the route's doors exactly: a door cell with route cells on both sides joins two consecutive nodes.
- **`into`** may be any grid, the graph's source included; writing the source changes the graph that later statements extract.

```ls
// The critical path: one shortest route of rooms from the start to the exit.
path(from=(rooms is Start), to=(rooms is Exit), over=map, into=marks, write=critical)

// Its doors: a door with route cells on both sides joins consecutive rooms.
rule route_doors<rotation=90> {
    marks[critical * critical]
    level[* door *]
    =>
    marks[* critical *]
}
```

Under the draw contract below, a graph route is as reproducible as a grid route: nodes take the place of cells, and the search algorithm stays unobservable.

**Predicate resolution.** A **bare tag** (or named mask, or value parameter of a tagset, section 5.14) as a `pred` reads **the unique tag layer whose tagset declares that name**, among the grids its module sees (section 2.6), with pattern-cell overlap semantics (`(stored & mask) != 0`, section 4.1); if no seen layer's tagset declares it, or **more than one** seen layer could hold it, that is a compile error (section 7.3, check 35) - use the expression form and name the grid (e.g. `passable=(level is floor)`). An expression `pred` is any boolean expression over same-position reads, `x`/`y`/`width`/`height`, params, and parameters (section 5.14). The **default `passable`** - "any non-empty cell" - means non-empty in **at least one layer**, the same union-of-layers content notion `trim` uses (section 6.3). In the expression form, `is` (section 5.8) applies the same overlap test as the bare-tag form.

**The draw contract.** `path` pins its evaluation and PRNG behaviour exactly, so that the output is a pure function of (seed, params) regardless of how the search is implemented:

1. The `from`, `to`, and `passable` predicates each evaluate in **one row-major pass** over the current extents, **in that order** (`from` first, then `to`, then `passable`). A `random` inside a predicate draws in that pass order.
2. `cost` evaluates **once per traversable cell**, row-major, clamped to >= 1; the search runs on those fixed weights. A `random(...)` cost draws once per traversable cell, reproducibly.
3. Tie-breaking consumes **exactly one stream draw per `path` statement**. Per-cell tie keys are derived from that single draw `d` as `uniform_hash(d, i)`, with `i` the row-major cell index `y * W + x` (section 10.6) - there are **no per-discovery draws**, so the number of draws a `path` statement consumes never depends on grid content or search order.
4. The route is a **pure function of the distance field** the fixed weights induce. The nearest goal is the reachable `to` cell minimizing (distance, tie key) lexicographically. The route is derived by walking backward from that goal, at each step choosing the minimum-tie-key predecessor among those on an optimal (shortest) path. The route is then stamped **start -> goal**: if `write` is an expression, it evaluates once per route cell in that order.

**Over a graph**, items 1 to 4 hold with nodes in place of cells. The predicate passes are the same row-major passes over cells (item 1). There is no `cost` pass (item 2). The one draw `d` gives node `i` the tie key `uniform_hash(d, i)`, with `i` its node id (section 4.3) (item 3). The nearest goal is the reachable `to` node minimizing (distance, tie key), and the route walks back from it choosing the minimum-tie-key predecessor among those on a shortest route, then is stamped as above (item 4).

Consequence, stated normatively: **the search algorithm is unobservable.** Any correct shortest-path implementation - BFS at uniform cost, Dijkstra, A* with an admissible heuristic - produces the identical distance field and hence the identical route, draw count, and output.

### 6.7 Rule application semantics

An application over a rule pairs a **mode** (section 6) with the rule. The mode bounds how many applications occur and governs what each application sees and how conflicts are handled. (An application over a sequence takes `once` or `settle` only; see section 6.10.)

All modes share **candidate collection**: for each anchor position in row-major `(y, x)` order, the rule's match side is tested - every sub-rule and every symmetry/rotation variant (section 5.6) - at that anchor. Testing one variant at one anchor runs the two phases of section 5.11: bare cells first, then expression cells. Each matching `(anchor, sub-rule, variant)` is a **candidate**. The anchor is the pattern's top-left origin (section 5.7); a candidate exists only where the (possibly reshaped) variant fits entirely within the grid - **matching is bounded, never wrapped**. A graph rule collects assignments instead of anchors (section 5.13).

**Batch modes** (`scatter`, `everywhere`) - one frozen snapshot, one pass:
1. Snapshot the grid stack (section 7.1); collect all candidates against it.
2. Shuffle the candidates (seeded; in an `any` body, the weighted shuffle of sections 5.5 and 10.6). Empty the write-protection mask (section 6.8).
3. In shuffled order, for each candidate: if its **write** footprint intersects a marked (grid, cell), skip; else apply the write and mark its write footprint. Count one application.
4. Stop at the cap (`scatter(N)` = N; `everywhere` = the whole set). For `scatter(P%)`, the cap is floor(P * A / 100) where **A is the number of applications a full pass would make** - the non-conflicting applied set, *not* the raw candidate count (raw candidates would let redundant variants and skipped conflicts inflate the denominator, so `50%` could cover far more than half the grid). Concretely: the pass first determines the non-conflicting sequence the batch would apply, then applies its first floor(P * A / 100) entries.

Because all candidates saw one snapshot, earlier writes are invisible to later applications; the mask alone prevents two applications writing the same cell. Only `scatter` takes a percentage, because a percentage needs one batch's applied set as its denominator.

**Step modes** (`once`, `grow`) - each application re-snapshots and therefore sees prior writes:
1. Snapshot; collect; pick one candidate - uniformly (a single draw); under `ordered`, uniformly within the highest-priority group (section 10.4); in an `any` body, a sub-rule by weight and then one of its candidates uniformly (two draws, section 5.5). Apply and commit; the `{ any }` alternatives on its write tree are drawn at application, weighted per section 5.5.
2. Repeat. Each step re-snapshots, so the next pick sees the last write.

One application per step means no intra-step conflict, so **step modes use no mask**. `once` stops after one application and `grow(N)` after N; `grow` without a count runs until a step finds no candidate (**fixpoint**, section 6.9). Over a rule, `once` and `grow(1)` make the same application.

**`place(x, y)`** - one step at one anchor. It is `once` with collection restricted to the single anchor `(x, y)`: every sub-rule and variant is tested there, in declaration order, and nowhere else, so a `random` in a match cell, a `where` cell, or a rule guard draws only for that anchor. Among the candidates found there - several sub-rules, or several variants that fit - the pick is `once`'s: uniform, by priority under `ordered`, by weight in an `any` body. With none, nothing applies and nothing more is drawn, as for `once`. The anchor is each variant's top-left origin, as for every mode, so `place(2, 5) { level[. .] => level[start key] }` writes `start` at (2, 5) and `key` at (3, 5). A rotated variant keeps its own top-left at `(x, y)`.

`once` finds a candidate wherever one exists; `place` tries one position and may miss. With coordinates drawn by `random`, the position is drawn once and then tried, which neither `once` nor a `where` guard on the position (drawing per cell) can express:

```ls
sequence main {
    resize(30, 20)
    everywhere { level[.] => level[floor] }
    place(1, 1) { level[floor] => level[start] }
    place(width - 2, random(1, height - 2)) { level[floor] => level[exit] }
}
```

An anchor outside the grid applies nothing, with a runtime warning (section 7.4); a variant that does not fit at an anchor inside it is no candidate, silently, as everywhere. A graph rule has no anchor, so `place` over one is an error (check 68), as is `place` over a sequence (check 37).

**`settle`** - iterated batch sweeps to a fixpoint:
1. Run a full `everywhere` sweep (steps 1-4 above, applying the whole set).
2. If that sweep changed any cell, repeat from a fresh snapshot; else stop.

Each sweep is internally a batch (mask per sweep); between sweeps the grid re-snapshots, so a later sweep sees the previous sweep's result. This is the cellular-automaton case (smooth until stable). For `settle` the count unit is a **sweep**: `settle` = sweeps to fixpoint; `settle(N)` = at most N sweeps, stopping early after a sweep that changes nothing.

**Variants and alternatives.** Each matching variant is a **separate candidate**, so shuffling treats variants with equal priority (in an `any` body, the variants of one sub-rule) - no top-left/first-declared bias; when several variants match one anchor, the one applied is whichever the shuffle selects. At application the runtime walks the resolved write tree and draws once per `{ any }` node on the resolved path (section 5.2), each weighted per section 5.5 and reproducible per seed (section 10.6).

All random choices are deterministic per (seed, params) and per implementation version (section 7.2).

### 6.8 The write-protection mask

The mask exists only in **batch passes** (`scatter`, `everywhere`, and each sweep of `settle`). The step modes (`once`, `grow`) apply one write per step and need no mask.

- The mask is keyed by **(grid, cell)** - a per-layer set, not a single grid-sized mask. Marking `level` at (x, y) does not protect `items` at (x, y).
- It tracks **write footprints only**. A candidate is skipped iff its **write** footprint intersects a cell already marked this pass. **Read footprints do not participate** - under snapshot semantics (section 7.1) a candidate reading a just-written cell already sees the pre-write snapshot value, so there is nothing to protect against, and skipping on reads would wrongly prevent a synchronous CA sweep (every cell that reads a neighbour's written value would be suppressed).
- Skipped candidates do not consume the count budget.
- A graph rule's write footprint is the set of cells its graph writes cover, fixed when the candidate is evaluated (section 5.13); the mask treats it like any other.
- Footprint intersection is per (grid, cell), never per bounding rectangle: two candidates whose rectangles overlap both apply if the overlap is entirely `*`-preserved (not in either write footprint) in the same grid.

The mask is the only conflict mechanism; the runtime special-cases no other "conflict." It is reset at the start of each batch pass (and each `settle` sweep).

### 6.9 Termination

**Bounded modes over a rule always terminate** (for sequences, see below): `once`, `scatter`, and `everywhere` (a single pass over a finite candidate set), `grow(N)`, and `settle(N)`.

**Fixpoint modes run until nothing changes:** `grow` and `settle` without a count. These terminate **iff the rule is reductive** - iff repeated application cannot keep producing new matches. A reductive rule (fills empties, removes tags, narrows values) reaches a fixpoint; a generative one (a rule whose write recreates its own match) may not, and a fixpoint mode will then loop forever.

The language does not verify reductivity in general - a fixpoint mode is a loop with a computed exit, like `while (...)`: the construct is provided, and not writing a divergent rule is the author's responsibility. This is a deliberate, scoped weakening of universal termination: bounded modes keep it; fixpoint modes trade it for expressive iteration.

**The reductivity warning.** The compiler does, however, flag the *guaranteed*-divergent case. For a `grow` statement without a count, consider each sub-rule's **unconditional** writes - the write leaves that occur on every resolution of the write tree; leaves under an `{ any }` do **not** count, since the pick may avoid them. If some sub-rule has no unconditional write that **invalidates its own LHS** - i.e. no write that overwrites an LHS-constrained cell of the same grid with a value that no longer matches that cell's requirement - then an applied anchor re-matches forever and the fixpoint is unreachable: the compiler emits the warning *"'grow' over rule '<name>' may never terminate: a sub-rule's write leaves its own match intact, so the fixpoint is unreachable."* For an inline rule, `<name>` is its source position.

The analysis is conservative in both directions:
- **Uncertainty suppresses the warning.** A computed (expression) match or write cell, and any `where` guard, make the invalidation question undecidable at compile time; such a sub-rule is assumed to invalidate and produces no warning. Only the statically certain case warns. Pattern variables (section 5.11) are decided only where the answer is certain: a binding cell requires a non-empty value, so a `.` written over it invalidates; a written variable is non-empty, so it invalidates a `.` cell. Any other case involving a variable is uncertain. A graph rule (section 5.13) is uncertain and never warns. A bare cell holding a value parameter (section 5.14) is uncertain; a rule with grid parameters is analysed per instance, with the grids its call binds.
- **Silence proves nothing.** Passing the check does not prove termination; a rule can still diverge through interactions the per-sub-rule check cannot see.

`settle` is **exempt**: its loop exits on a no-change sweep, so an idempotent write (one that re-matches but rewrites the same value) still reaches the fixpoint - the guaranteed-loop argument does not apply.

The warning is a compile-time **warning**, not an error (section 7.4); it is surfaced to embedders via `generator::warnings()` (Appendix A) and to CLI users on stderr.

**Sequences** (section 6.10). `once S` and `settle(N) S` bound the number of **iterations**; each iteration terminates iff its body statements do, so a fixpoint statement inside the body can still diverge. A `reset(N)` bounds the retries of each iteration; a `reset` without a count retries until its guard is false, which may be never. `settle S` is a fixpoint mode: it terminates iff some iteration is stable. As with rules, that is the author's responsibility; the compiler flags only the case that is certain to diverge by changing dimensions (section 6.10).

### 6.10 Sequences

A **sequence** is a named, reusable statement list, applied by name like a rule.

```ls
sequence smooth {
    everywhere erode
    everywhere dilate
}

sequence main {
    resize(40, 25)
    everywhere fill
    settle(4) smooth    // up to 4 iterations of the body
    settle smooth       // iterate until an iteration changes nothing
}
```

**Grammar:**
```
sequence_decl ::= 'sequence' IDENT signature? '{' statement_list '}'   (* signature - section 5.14 *)
```
A sequence may declare parameters in a signature (section 5.14), which its body statements read in their counts, guards, operation arguments, and inline rules, and pass on in the arguments of their calls; a sequence takes no attributes. The body is a `statement_list` (section 6): rule applications, sequence applications, operation calls, each with an optional `when` guard, and resets, each with a required one. Rules may also be written inline in a statement (section 6). Rules and sequences share one namespace; an `apply_stmt`'s target name resolves to either one (section 7.3, check 39). A sequence may apply other sequences. A sequence that applies itself, directly or through others, is a compile error (check 38). Declaration order does not matter, and an unapplied sequence is legal, like an unused rule. An empty body is legal; every iteration of it is stable.

**Iteration.** Applying a sequence runs its body from top to bottom; one run of the body is an **iteration**. Each body statement executes as sections 6.0-6.9 specify, with its own mode, count, and guard, and sees every prior write. A sequence adds no snapshot, write mask, or pass of its own; a reset (below) restores the state its iteration began with.

**Stability.** An iteration is **stable** iff the grid stack at its end equals the stack at its start: the same dimensions, and every cell of every layer holding the same value. Stability compares states, not writes. Writing an unchanged value does not count as a change, and neither does a cell changed and changed back within the iteration. Stability is judged on the iteration just run. A stable iteration ends the statement even if a further iteration could have changed the stack through different draws (`random`, `{ any }`, `path` ties); the same holds for `settle` sweeps over a rule (section 6.7).

**Modes.** A sequence application takes `once` or `settle`; the count unit is one iteration:

| statement | runs |
|---|---|
| `once S` | exactly one iteration |
| `settle(N) S` | up to N iterations; stops early after a stable iteration |
| `settle S` | iterations until one is stable (**fixpoint**, section 6.9) |

`settle` means the same over a sequence as over a rule (section 6.7): repeat until a repetition changes nothing, with `N` as an upper bound. `scatter`, `everywhere`, and `grow` are not valid on a sequence (check 37): they select among one rule's candidates, and a sequence has no candidates of its own. For a fraction of each inner batch, write `scatter(P%)` on the inner statements.

**Guards.** A `when` on a sequence application gates the whole application. It is evaluated once, when the statement is reached (section 6), and so are the application's arguments (section 5.14): every iteration sees the same parameter values. A `when` on a statement inside the body is evaluated each time that statement is reached, which is once per iteration. Guards read params and `width`/`height`, so the value is constant across iterations unless the guard calls `random`, which draws on every evaluation, or reads a dimension that the body changes. Counts (section 6) are evaluated the same way.

**Resets.** A `reset` statement restarts the iteration it is in when its guard holds:

```ls
sequence layout {
    bsp(into=zones, min=6, max=14)
    everywhere carve_rooms
    reset(20) when (nodes(map) < 6)                // too few rooms: try again
    path(from=(rooms is Start), to=(rooms is Exit), over=map, into=marks, write=critical)
    reset(20) when (count(marks[critical]) < 40)   // critical path too short
    everywhere decorate
}
```

A reset belongs to the innermost sequence whose body holds it. When it **fires**, the stack returns to the state at the start of the current iteration, the same dimensions and every cell of every layer, and the body runs again from its first statement. That run is a new **attempt** of the same iteration. Graph layers follow their sources (section 4.3). Three things are not restored:
- **The PRNG stream.** It is not rewound, so each attempt draws on from where the last stopped, and an attempt that failed is not repeated. The output stays a pure function of (entry, seed, params) (section 7.2): failed attempts only consume draws.
- **Arguments.** The sequence's arguments were evaluated once, when it was applied (section 5.14), so every attempt sees the same parameter values.
- **The count of retries.** It belongs to the iteration, not to the attempt.

The guard is required (check 69). It is a statement guard (section 6): evaluated when the reset is reached, in statement scope, so its global queries read the stack as the attempt has built it. A false guard passes the reset, and the body continues. Placed mid-body, a reset abandons an attempt as soon as it is known to fail, before the statements after it run.

**Retries.** `reset(N)` fires at most `N` times in one iteration. Its count is evaluated when the reset is reached with its guard true, like any count (section 6). When the guard is true and the reset has already fired `N` times in this iteration, the reset is passed with a runtime warning (section 7.4), and the iteration goes on with the attempt it has. Each reset statement keeps its own tally, and every tally starts at `0` when an iteration starts, not when an attempt does. A `reset` without a count fires whenever its guard is true; like `grow` and `settle` without a count (section 6.9), it terminates only if some attempt makes its guard false.

**Iterations and stability.** A fired reset ends an attempt, not an iteration. It does not count toward a `settle(N)` over the sequence, and only the attempt that completes the body is judged for stability, against the state the iteration began with. Under `settle S`, every iteration has its own retries.

**The entry.** The entry is applied as `once S` (section 6), so a reset in its body restarts the run from the empty stack, under the same seed.

**Draw order.** A sequence application has no draw sites of its own, and the stability check draws nothing. Body statements draw per section 10.6 as each one is reached, iteration after iteration and attempt after attempt. A reset draws only in its guard and its count; restoring the stack draws nothing.

**Dimension changes.** A `settle S` without a count whose every iteration changes the grid dimensions (an unguarded `upscale` or `pad` that always grows the stack) can never reach a stable iteration, and so never terminates. The compiler does not detect this: the factors and margins are expressions evaluated at run time. Give such a `settle` a count.

Like the reductivity warning, this check is conservative. A guard suppresses the warning, because it may be false. Silence proves nothing, because a rule in the body can still keep recreating its own match. Bounded applications (`once`, `settle(N)`) are never warned: `settle(3) grow_and_upscale` is legitimate intended growth.

### 6.11 `bsp(...)`

Recursively splits the grid into rectangular **leaves** that tile it, and writes each leaf's id into a number grid. `bsp` and `voronoi` (section 6.12) are the **partition** operations: the operation computes regions; rules place what goes into them, and a graph layer (section 4.3) reads their adjacency.

```ls
tag geo { wall }
layers {
    zones: grid of number
    level: grid of geo
}
rule border<rotation=all> {
    zones[?a *]
    where[* (zones != a)]
    =>
    level[* wall]
}
sequence main {
    resize(48, 32)
    bsp(into=zones, min=6, max=14)
    everywhere border
}
```

Parameters (section 6.0, all named):
- `into : grid` (required) - a number grid (check 35). Every cell is overwritten.
- `min : int` (required) - the minimum leaf side. A value below 1 is treated as 1, with a runtime warning (section 7.4).
- `max : int?` (optional, default: none) - a node with a side longer than `max` must split, if it can.
- `split : int?` (optional, default `50`) - the percentage chance that a node `max` does not force still splits, if it can. It is clamped to 0-100, with a runtime warning.

**Splitting.** The root is the whole stack, W x H. A node of width `w` and height `h` can split iff its longer side `s = max(w, h)` is at least `2 * min`; otherwise it is a leaf. A node that can split is **forced** iff `max` is given and `w > max` or `h > max`. A forced node splits. An unforced node splits iff `uniform(100) < split`; that draw is taken only when `0 < split < 100`, since at 0 such a node never splits and at 100 it always does. A splitting node splits its longer side; when `w == h`, `uniform(2)` picks the side (0 the width, 1 the height). The cut lies `c = min + uniform(s - 2 * min + 1)` cells from the node's left (or top) edge: the first child is the `c` columns (or rows) before the cut, the second the rest, and both are at least `min`.

**Draw contract.** Nodes are visited in pre-order, the first child's whole subtree before the second child. Each node takes, in this order and only where the rule above leaves a choice: the split decision, the side, the cut. The draws therefore depend only on the stack size and the arguments, never on grid content.

**Output.** Leaves are numbered from 0 in row-major order of their top-left cells, which is also the order of graph nodes (section 4.3): over `bsp`'s output, `graph of zones` has node `i` = leaf `i`. Every cell of `into` receives its leaf's id. A zero-sized stack writes nothing, with a runtime warning.

**Guarantees.** Every leaf side is at least `min`, unless the stack itself is shorter than `min` along that axis. A leaf side exceeds `max` only where splitting it would leave a child shorter than `min` (the side is below `2 * min`). With `split=100` and no `max`, every leaf side is below `2 * min`. A `max` below `min` needs no special case: every node that can split is forced.

### 6.12 `voronoi(...)`

Partitions the cells by nearest **site** and writes each cell's zone id into a number grid. On open ground the default `metric=euclidean` gives the Euclidean Voronoi diagram of the sites; `within` confines the zones, and the step metrics measure distance as route length through it. Rules place the sites, with their usual modes and counts; the operation only partitions.

```ls
tag geo  { floor }
tag mark { site }
layers {
    level: grid of geo
    marks: grid of mark
    zones: grid of number
}
rule place_site { level[floor] marks[.] => marks[site] }
sequence main {
    // ... carve floor ...
    scatter(12) place_site
    voronoi(sites=site, within=floor, into=zones)
}
```

Parameters (section 6.0, all named):
- `sites : pred` (required) - the site cells. Each 4-connected region of site cells is **one** site, so a blob seeds one zone.
- `into : grid` (required) - a number grid (check 35). Every cell is overwritten.
- `within : pred?` (optional, default: every cell) - the cells that can be claimed; distance is measured through them. Site cells always count as `within`.
- `metric : enum{euclidean, manhattan, chebyshev}?` (optional, default `euclidean`) - how distance is measured (below).
- `cost : expr?` (optional, default `1`; step metrics only) - the per-step weight at the entered cell, as for `path`. Non-positive cost is treated as 1. Given under `metric=euclidean`, it is a compile error (check 35).

**Sites and zones.** Sites are indexed from 0 in row-major order of each region's first cell; site `s`'s **tie key** is `uniform_hash(d, s)` (section 10.6), with `d` the statement's raw draw. Each site's own cells are claimed by it, and every other `within` cell is claimed by at most one site, as the metric decides. A site's claimed cells are its **zone**; every site has one. Zones are numbered from 0 in row-major order of each zone's first cell, which is also the order of graph nodes (section 4.3): under `euclidean` and `manhattan`, `graph of zones` has node `i` = zone `i`. `into` receives the claiming site's zone id at every claimed cell, and empty everywhere else: outside `within`, and wherever no site reaches. With no site cell at all, every cell is empty, with a runtime warning. A zero-sized stack writes nothing, with a runtime warning.

**`metric=euclidean`: growing by straight-line distance.** Let `D(s, c)` be the squared Euclidean distance from cell `c` to the nearest cell of site `s`, `(cx - px)^2 + (cy - py)^2` over cell coordinates, computed exactly. The zones grow one cell at a time: among the unclaimed `within` cells 4-adjacent to a cell claimed by some site `s`, the pair `(s, c)` minimizing (`D(s, c)`, tie key of `s`, row-major index of `c`) lexicographically claims `c` for `s`; this repeats until no such cell remains. On open ground the zones are the Euclidean Voronoi diagram of the sites, cell-sampled, with one exception: where that diagram would give a zone a cell it touches only diagonally - which no 4-connected zone can hold - the cell joins the zone it grows from instead. Such cells are rare - about one in several thousand with random sites - and lie on borders, where the competing distances are close. `within` only stops growth: a cell around a wall is still measured by the straight line. Every zone grows 4-adjacently from its site, so it is 4-connected.

**`metric=manhattan` and `metric=chebyshev`: route length.** The distance from site `s` to a cell is the least total cost of a route of adjacent `within` cells from any cell of `s`, charging each entered cell's `cost` - 4-neighbour adjacency under `manhattan`, 8-neighbour under `chebyshev`; a site's own cells are at distance 0. Each reachable cell is claimed by the site minimizing (distance, tie key) lexicographically. Every cell on a shortest route from a site to a cell it claims is claimed by the same site, so each zone is connected under the metric's adjacency. Under `chebyshev` a zone may hold together only diagonally in places; a graph layer, which is 4-connected, then reads it as several nodes.

**Draw contract.**
1. `sites` and `within` each evaluate in one row-major pass over the current extents, in that order; a `random` in either draws in that order.
2. Under a step metric, `cost` evaluates once per `within` cell, row-major, and is clamped to at least 1.
3. Tie-breaking consumes **exactly one raw draw** `d` per `voronoi` statement. Tie keys are keyed by site index rather than by cell: two sites resolve every tie between them the same way, which keeps borders coherent rather than jagged.
4. The claims are a pure function of the sites, `within`, the costs, and the tie keys, so, as for `path`, the search algorithm is unobservable.

### 6.13 `noise(...)`

Writes two-dimensional gradient noise (Perlin's improved noise, in fixed-point arithmetic) into a number grid, mapped onto a declared range.

```ls
tag geo { water }
layers {
    level:     grid of geo
    elevation: grid of number
}
rule flood { level[*] where[ (elevation < 30) ] => level[water] }
sequence main {
    resize(64, 64)
    noise(into=elevation, lo=0, hi=99, scale=16, octaves=3)
    everywhere flood
}
```

Under the default `normalize=rank`, `elevation < 30` selects 30% of the cells for every seed and every `scale`.

Parameters (section 6.0, all named):
- `into : grid` (required) - a number grid (check 35). Every cell is overwritten.
- `lo : int`, `hi : int` (required) - the inclusive output range. With `hi < lo`, every cell receives `lo`, with a runtime warning (section 7.4).
- `scale : int` (required) - the lattice spacing of the first octave, in cells. A value below 1 is treated as 1, with a runtime warning.
- `octaves : int?` (optional, default `1`) - octave `k` (from 0) has spacing `scale >> k`. Octaves whose spacing would fall below 1 are dropped, and a value below 1 is treated as 1, each with a runtime warning.
- `persistence : int?` (optional, default `50`) - each octave's amplitude as a percentage of the previous octave's. It is clamped to 0-100, with a runtime warning.
- `normalize : enum{rank, range}?` (optional, default `rank`) - how the raw field maps onto `[lo, hi]`.

**Normalization.** Let `N = W * H` and `R = hi - lo + 1`.
- `rank`: order the cells by (raw value, `uniform_hash(d, i)`, `i`), ascending, where `i` is the row-major cell index and `d` the statement's raw draw (below). The cell at position `r` (from 0) receives `lo + floor(r * R / N)`. Hashed tie-breaking matters at small `scale`, where many cells share a raw value: ordering ties by index alone would band the output from top to bottom. Each output value then covers the same share of the cells, to within one cell, so a threshold selects a fixed fraction of the grid whatever the seed and scale.
- `range`: with `mn` and `mx` the least and greatest raw values, each cell receives `lo + floor((raw - mn) * (hi - lo) / (mx - mn))`, and every cell receives `lo` when `mx == mn`. The field's shape is kept; its extremes map to `lo` and `hi`.

Both products are computed exactly (wider than 64 bits where needed).

**The algorithm.** Normative, so that the output is identical on every platform (section 7.2). Every value is a signed 64-bit integer; `>>` is an arithmetic shift (floor division by a power of two), and `/` is applied to non-negative operands only. Let `d` be the statement's one raw draw. Octave `k` has spacing `s = scale >> k` and amplitude `a(k)`, with `a(0) = 65536` and `a(k + 1) = a(k) * persistence / 100`. For each octave and each cell `(x, y)`:

1. **Lattice position**, sampled at the cell's centre (Q16 fixed point): `fx = ((2x + 1) * 65536) / (2s)`, `ix = fx >> 16`, `tx = fx & 65535`; likewise `fy`, `iy`, `ty` from `y`. Because cells are sampled at their centres, no cell sits on a lattice point.
2. **Gradients.** The gradient at lattice point `(i, j)` is entry `uniform_hash(uniform_hash(d, k), i | (j << 32)) & 7` (unsigned) of the table `(1,0) (-1,0) (0,1) (0,-1) (1,1) (-1,1) (1,-1) (-1,-1)`, indexed from 0.
3. **Corners.** For each corner `(cx, cy)` in `{0,1} x {0,1}`, with gradient `(gx, gy)` at `(ix + cx, iy + cy)`: `n(cx, cy) = gx * (tx - 65536 * cx) + gy * (ty - 65536 * cy)`.
4. **Fade**, `6t^5 - 15t^4 + 10t^3` in Q16: `q = ((t * (6 * t - 983040)) >> 16) + 655360`, then `fade(t) = (((((t * t) >> 16) * t) >> 16) * q) >> 16`.
5. **Interpolation**, with `lerp(a, b, f) = a + (((b - a) * f) >> 16)`: `v = lerp(lerp(n(0,0), n(1,0), fade(tx)), lerp(n(0,1), n(1,1), fade(tx)), fade(ty))`.
6. **Octave sum**: the cell's raw value is the sum over octaves of `(v * a(k)) >> 16`.

**Draw contract.** A `noise` statement consumes **exactly one raw draw**, taken after its `int` arguments evaluate; every gradient is a hash of it. A zero-sized stack writes nothing, with a runtime warning.

### 6.14 `distance(...)`

Writes each cell's **distance** from the nearest `from` cell into a number grid: the least total cost of a route of adjacent passable cells, measured as `path` measures it (section 6.6). This is the field `path` searches and does not write; rules read it with ordinary same-position reads. The graph function `distance(n, t)` (section 5.12) measures the same thing between the nodes of a graph, one node at a time; the operation measures it over the cells of the grid and writes every cell.

```ls
tag geo  { floor }
tag mark { door, chest }
layers {
    level: grid of geo
    marks: grid of mark
    depth: grid of number
}
rule far_chest {
    level[floor] marks[.]
    where[ (depth > 20) ]
    =>
    marks[chest]
}
sequence main {
    // ... carve floor, place a door ...
    distance(from=door, passable=floor, into=depth)
    scatter(3) far_chest
}
```

Parameters (section 6.0, all named):
- `from : pred` (required) - the source cells, each at distance 0; several are allowed.
- `into : grid` (required) - a number grid (check 35). Every cell is overwritten.
- `passable : pred?` (optional, default: any non-empty cell) - the cells a route may enter, with `path`'s default (section 6.6). `from` cells are always passable.
- `connectivity : int?` (optional, default `4`) - 4- or 8-neighbour adjacency; any other value is treated as `4`, with a runtime warning (section 7.4).
- `cost : expr?` (optional, default `1`) - the per-step weight at the entered cell, as for `path`. Non-positive cost is treated as 1.

**Semantics.** A cell's distance is the least total cost of a route of adjacent passable cells from any `from` cell to it, charging each entered cell's `cost`; a `from` cell's distance is `0`. With the default `cost`, it is the number of steps. `into` receives each reachable cell's distance, summed with saturating arithmetic (section 5.8), and empty at every other cell: outside `passable`, and wherever no `from` cell reaches. Predicates resolve as `path`'s do (section 6.6). With no `from` cell at all, every cell is empty, with a runtime warning. A zero-sized stack writes nothing, with a runtime warning.

**Unreachable is empty.** The function `distance(n, t)` must return a number, so it returns `2^30` for an unreachable target (section 5.12). A grid can hold no value, so the operation leaves an unreachable cell empty, as `voronoi` leaves a cell no site reaches (section 6.12). An empty number cell reads as `0` in arithmetic and comparison (section 5.8), the distance of a `from` cell, so a test that holds at `0` also holds where nothing is reachable. `where[ (depth > 20) ]` leaves unreachable cells out, but `where[ (depth < 3) ]` takes them in. To test reachable cells only, match `depth[!.]` alongside the condition, or write `where[ (depth != . && depth < 3) ]`.

**Draw contract.** `distance` takes no draw of its own: a cell's distance is unique, so there is no tie to break.
1. `from` and `passable` each evaluate in one row-major pass over the current extents, in that order; a `random` in either draws in that order.
2. `cost` evaluates once per passable cell, row-major, and is clamped to at least 1.
3. The distances are a pure function of the predicates and the costs, so, as for `path`, the search algorithm is unobservable.

### 6.15 `clear(grid)`

Makes every cell of one grid empty, a tag grid or a number grid alike. The size of the stack is unchanged, and so is every other layer. A graph layer extracted from the grid sees the change at its next read (section 4.3).

```ls
sequence main {
    resize(40, 30)
    noise(into=scratch, lo=0, hi=99, scale=8)
    everywhere { scratch[?v] level[.] when (v > 60) => level[rock] }
    clear(scratch)   // the noise did its job; leave the layer empty
}
```

Parameters (section 6.0):
- `grid : grid` (positional, required) - a grid the module sees, or a grid parameter (section 5.14). A graph layer is a kind error (check 35): it is a view, so clear its source.

`clear(g)` is what `everywhere { g[!.] => g[.] }` writes, without collecting a candidate per cell. It draws nothing. On a zero-sized stack it has nothing to clear and does nothing.

---

## 7. Execution model

### 7.1 Snapshot semantics

Matching is always evaluated against a **snapshot** of the grid, never against a partially-written live grid. The unit that shares a snapshot is the **pass**, and passes differ by mode: a batch mode (`scatter`, `everywhere`) is one pass (every candidate sees statement-entry state); `settle` is a sequence of passes (each sweep re-snapshots, seeing the prior sweep); a step mode (`once`, `grow`) re-snapshots every application (each sees all prior writes). Within any single pass, all candidates see the same input and earlier applications' writes are invisible; the write-protection mask (section 6.8) prevents conflicting writes within a batch pass. At end of statement the live grid becomes the next statement's input. A graph layer read during a pass is extracted from that pass's snapshot (section 4.3), and a global query (section 5.12) reads the same snapshot; in statement scope, where there is no pass, a global query reads the stack as its statement is reached.

Implementations may realize a pass's snapshot as a full copy, copy-on-write per touched cell, or any equivalent mechanism (section 10.3); only the visibility rules above are observable.

The snapshot mechanism is independent of the write-protection mask (section 6.8). The snapshot guarantees match consistency *across* candidates within a pass; the mask (used by batch passes) prevents conflicting *writes* among the candidates that have already succeeded.

### 7.2 Determinism

A LevelScript run's output is a pure function of **(entry, seed, params, implementation version)**. Entry, seed, and params are part of the runtime invocation, not the source; given the same entry, seed, and param values (section 4.2), an implementation version produces the same output, bit for bit, **on every platform and compiler**. A seed therefore names one level everywhere the version runs, which is what curated seed pools rely on. A `@seed` directive (Appendix B) only supplies the tools' default for the invocation seed; the seed remains an input, not part of the source.

The mechanism is a **single sequential PRNG stream** - `mt19937_64` as specified by the C++ standard, seeded with the 64-bit invocation seed - with **pinned draw primitives** (section 10.6: every mapping from the stream to a decision is integer arithmetic defined in this document, never a standard-library distribution or shuffle, whose algorithms differ between libraries) and a **pinned draw order**: every stochastic decision - candidate shuffling, weighted `{ any }` selection, `random(...)` calls, `path` and `voronoi` tie keys, `bsp` splits, `noise` gradients - consumes draws from that one stream at points fixed by the execution model (section 10.6). There is **no position-keyed PRNG**: one stream is deliberately kept for simplicity, accepting the relaxed cross-version claim below (a position-keyed PRNG would decouple draws from evaluation order and permit parallel matching; it remains a possible future change).

Consequences:
- Param expressions are evaluated **once**, at startup, so each param is constant for the run. A statement `when` guard, a count, and a call's value arguments (section 5.14) are evaluated each time their statement is reached, so each is constant unless it calls `random`, which draws on every evaluation, reproducibly, or reads `width`/`height` or a global query, which follow the stack.
- The source of a generator is its whole closure (section 2.6). Reordering `use` declarations can change canonical order, and with it the layer order and the param evaluation order; when a param expression calls `random`, that shifts the draw sequence.
- Changing an input param may shift the draw sequence and cascade through the rest of the run - expected in PCG, not a determinism defect (a small input change is not expected to produce a small output change).
- Determinism is **per implementation version**, not per build: every build of a version agrees, on every platform. A future version may change evaluation/scan/shuffle order and remain deterministic; cross-version (and cross-implementation) reproducibility of specific outputs is not promised. What *is* promised across versions is the semantics of this document, not the byte-identical artifact of a given seed.

### 7.3 Compile-time checks

The compiler must reject:

1. **Pattern bodies with inconsistent row widths.** All rows must have the same number of cells.
2. **Empty pattern bodies.** A pattern body with zero cells is a syntax error; with zero meaningful rows it is a semantic error.
3. **Shape mismatch.** Two patterns of one `pattern_pair` that are not 1x1 and differ in dimensions, at any depth of nested write blocks; a 1x1 pattern is uplifted to the pair's size (section 5.4).
4. **Empty combinator block.** A combinator block (`{ all }`, `{ any }`, or a combinator rule body) with zero items. (Single-item blocks are legal, section 5.2.)
5. **Weight scope.** `(weight=N)` is rejected inside `{ all ... }` blocks and on bare patterns (parse error).
6. **Tag/grid resolution.** Every identifier in a pattern cell must resolve per section 5.8 (for a bare mask literal: a tag value or named mask of the grid's declared tagset, or a value parameter of that tagset; in a number grid, a number parameter).
7. **Attribute validation.** Attribute names and values must be in the table of section 5.6. Attributes written in parentheses, the form before 0.18, are a parse error, reported with the `< >` form (section 5.6).
8. **Reference resolution.** Every tagset, grid, graph, param, rule, and sequence name must resolve to a declaration the referencing module sees (section 2.6); a parameter resolves within its rule or sequence, and the layers bound to grid parameters need no visibility (section 5.14). A name declared in the closure but not seen is reported as not visible, naming its declaring module. Rules and sequences may be referenced before they are declared; declaration order does not matter for them.
9. **Unresolved module.** A `use` path that the resolver cannot map to a module (section 2.6, Appendix A).
10. **Tagset over cap.** A tagset with more than 30 values.
11. **`where` on RHS.** A `where` pattern on the write side.
12. **Reserved-name collision.** A tag value, grid, graph, or param named `x`, `y`, `width`, or `height`; a param colliding with a grid or graph name; or a grid or graph named `degree`, `size`, or `value`, the node attributes (section 5.12).
13. **Bare computed expression.** A computed expression (comparison/arithmetic/logical/call) in a cell without enclosing `( ... )`.
14. **Expression type errors.** An operator applied to the wrong value kind; an expression in a real cell not evaluating to the grid's type; comparing across distinct tagsets; a `.` with no inferable type.
15. **Complement write.** A complement written: `!`tag, `!.`, or a match-only named mask (section 3) as a write-side cell or a `value` argument (section 6.0), or `!` in a write-side expression other than within an operand of `is` (complement is match-side only).
16. **Unknown function.** A call to a name that is not a section 5.10 built-in.
17. **Duplicate params block.** More than one `params` block per module.
18. **Invalid transform value.** A `rotation=` value that is not `none`/`all`, a bare `90`/`180`/`270`, or a set `{...}` of those angles; a `symmetry=` value other than `none`/`horizontal`/`vertical`/`all`; or an angle set containing a value other than 90/180/270. (An empty set `{}` and a `symmetry` set are also errors.)
19. **Function arity.** A built-in call with the wrong number of arguments (for `count`, other than one or two; for `farthest`, other than two or three).
20. **Function argument type.** A built-in argument of the wrong kind (e.g. `abs` of a tag); or `if` whose two branches differ in type; or `if` whose condition is not bool.
21. **Statement-scope expression.** A count, including the count of a `reset`, or a coordinate of `place` (sections 6 and 6.10), or an `int` operation argument (section 6.0) that reads a grid at a position (a bare grid name, or an attribute at a cell) or `x`/`y`; or whose expression is not a `number`. Global queries are allowed (section 5.12).
22. **Guard scope.** A statement `when` guard that reads a grid at a position (a bare grid name, or an attribute at a cell) or `x`/`y`; or whose expression is not boolean. Global queries are allowed (section 5.12).
23. **Derived param scope.** A derived param expression that reads a grid (at a position or through a global query), `x`/`y`, or `width`/`height`; or that forward-references a later param; or that participates in a cycle.
24. **Derived param type.** A derived param whose expression is not a `number`.
25. **Invalid named mask.** A `named_mask` whose member is not a `tag_value` or earlier `named_mask` of the same tagset; a member that forward-references a later name; or a cycle. (A named mask colliding with a `tag_value` name, a grid, a param, a reserved identifier, or a built-in is caught by the existing duplicate/collision checks - a named mask shares the tagset's value namespace.)
26. **Default param scope.** A default expression (section 4.2) that reads a grid (at a position or through a global query), `x`/`y`, or `width`/`height`; that forward-references a later param; or that participates in a cycle. (Same discipline as check 23; a default may reference earlier params and may call `random`.)
27. **Input param without a default.** An `input_param` written as `name : number` with no `= expr` (every input param must carry a default, section 4.2).
28. **Zero count.** Retired in 0.9.4: a count is an expression, and an out-of-range one is clamped at run time with a warning (sections 6, 7.4).
29. **`ordered` misplacement.** `ordered` used as a write-side combinator (it is body-level only).
30. **Percentage over 100.** Retired in 0.9.4: clamped at run time with a warning, like check 28 (sections 6, 7.4).
31. **Same-grid simultaneous write.** Within one `{ all }` write block, two items whose write footprints overlap on the **same grid** at the same cell (e.g. `{ all g[wall] g[floor] }`). Simultaneous writes to one cell are ambiguous; use a union `|` (section 5.5) to store multiple values. (Different grids at the same position are fine - the mask is (grid, cell)-keyed, section 6.8.) For graph writes, two items on the same grid naming the same variable (section 5.13). Where grid parameters are involved, the check is made per instance and reported at the call: two parameters bound to one grid are the same grid (section 5.14).
32. **Unknown operation.** An `op_call` (section 6.0) whose name is not in the operation table.
33. **Operation argument arity/binding.** More positional arguments than the operation's positional parameters; a named-only parameter supplied positionally; a named argument preceding a positional one; or a parameter supplied both positionally and by name.
34. **Missing required operation argument.** A required parameter not supplied.
35. **Operation argument kind / enum.** An argument whose kind does not match the parameter (e.g. `grid` given a non-grid; `graph` given a non-graph, such as a grid in `path`'s `over`; `cost` given to `path` with a graph `over`; a tag grid where an operation requires a number grid - the `into` of `bsp`, `voronoi`, `noise`, and `distance`; `cost` given to `voronoi` under `metric=euclidean`; or an expression that is not a single name where a name is required); an `enum` value outside its set (`mirror` axis not in {horizontal, vertical}, `voronoi` metric, `noise` normalize); or an ambiguous bare-tag `pred` (no layer the module sees, or more than one, could hold the tag - section 6.6), which includes a bare value parameter whose type is a type variable (section 5.14).
36. **Operation value constraint.** Retired in 0.9.2: out-of-range `resize`, `upscale`, and `pad` values are handled at run time, with a warning (sections 6.1, 6.2, 6.5, 7.4).
37. **Mode on a sequence.** `scatter`, `everywhere`, `grow`, or `place` applied to a sequence (section 6.10).
38. **Sequence cycle.** A sequence that applies itself, directly or through other sequences.
39. **Duplicate rule or sequence name.** Rules and sequences share one namespace: two declarations with the same name anywhere in the closure (section 2.6), whether both are rules, both are sequences, or one of each.
40. **Module cycle.** A module that uses itself, directly or through other modules (section 2.6).
41. **Duplicate use.** A module with two `use` declarations that resolve to the same canonical name.
42. **Duplicate tagset, layer, or param name.** Two tagsets, two layers (grids or graphs, in any combination), or two params with the same name anywhere in the closure, in one module or in different ones (section 2.6).
43. **Duplicate layers block.** More than one `layers` block in a module.
44. **Unbound variable.** A bare name in a pattern pair that resolves to no declaration and is bound neither by a binding cell on the pair's match side nor, in a graph pair, by its graph block; it is reported as unbound in that pair rather than as an unknown name (section 5.11).
45. **Variable type.** Binding cells of one variable in layers of different types (distinct tagsets, a tag grid and a `number` grid, a grid and a graph pattern, or graph patterns of two graphs); or a variable written, through an expression cell `(a)` or a graph write, into a grid whose type differs from the variable's, which includes every node variable.
46. **Misplaced variable token.** A `VARIABLE` (`?`*name*) anywhere but a binding position (a bare match-side cell of a grid or graph pattern, or an item of a graph block): on the write side, inside `( ... )`, in a `where` cell or a graph write, or in a statement `when` guard, a count, a param expression, an operation argument, or a call argument (section 5.11). A parameter written with `?` outside its signature is the same error.
47. **Misplaced empty mask.** A write-side `tag_mask` that unions `.` with any other atom (e.g. `.|wall`), written or through a named mask; or, in a number grid, a `tag_mask` other than `.`, `!.`, or a single number parameter (sections 4.1 and 5.14).
48. **Graph source.** A graph layer whose `of` name does not resolve to a grid: a tagset, another graph, or an undeclared name (section 4.3).
49. **Graph form.** A graph argument other than `nodes` or `edges`, or one given twice; `edges` without `nodes`; or `nodes`/`edges` on a graph whose source is a number grid (section 4.3).
50. **Graph mask.** A `nodes` or `edges` mask naming a value outside the source grid's tagset; a mask that selects no value (e.g. `.`); or `nodes` and `edges` masks that share a value (section 4.3).
51. **Graph misuse.** A graph name used other than to head a match-side graph pattern of a grid rule, name a graph block, head an attribute read at a cell, be the argument of `nodes` or `edges`, or be the `over` argument of `path`: as the head of a write-side pattern or of a pattern in a graph pair, as a value in an expression, as a selector's grid, or passed as an operation's `grid` argument (also check 35) (sections 4.3 and 5.12).
52. **Graph-pattern cell.** A graph-pattern cell other than `*` or a binding variable (section 5.12).
53. **Graph function arguments.** A call to `distance`, `neighbors`, `adjacent`, `reachable`, `contact`, `farthest`, `some`, or two-argument `count` whose first argument is not a node; a target that is neither a node nor a selector; a second argument of `contact` that is not a node; a selector argument of `some` or of `count` (either form) that is not a selector; an argument of `nodes` or `edges` that is not a graph name; a node target, or a `==`/`!=` operand, that is a node of a different graph; a selector anywhere but as a target or the selector argument of `some` or `count`; or a selector cell that does not fit its grid (a tag mask on a number grid other than `.`, `!.`, or a number parameter, or an integer on a tag grid) (section 5.12).
54. **Zero-weight `any`.** An `{ any }` block, or an `any` rule body, whose items all have weight `0` (section 5.5).
55. **Sized pattern.** Retired in 0.17.0: sized patterns were removed; a 1x1 pattern is uplifted to its pair's size (section 5.4).
56. **Rule-guard scope.** A rule guard that reads a grid at a position (a bare grid name, or an attribute at a cell) or `x`/`y`; or whose expression is not boolean (section 5.9.1). Global queries and the graph reads of node variables are allowed (section 5.12).
57. **Graph write.** A graph write `n.g = c` outside the write side of a graph pair; whose `n` is not a variable of that pair's graph block; or whose `g` is not a grid (a graph, or a node attribute: attributes are read-only); or, in a graph pair, a write-side leaf that is not a graph write (section 5.13). The value `c` is checked as a write-side cell of `g` (checks 14, 15, and 47).
58. **Graph rule form.** A graph block whose name is not a graph layer; an edge line joining a variable to itself; a `rotation` attribute, or a `symmetry` attribute other than `none`, on a rule with a graph pair; or a body mixing graph and grid pairs (section 5.13).
59. **Empty mask.** A pattern-cell mask or a named mask that selects no bit (e.g. `!(F|W|.)` in `tag t { F, W }`), which no cell can match (section 4.1). A mask holding a parameter is not checked: its argument is known only at run time, and where it selects no bit it matches nothing (section 5.14).
60. **Variable name collision.** A pattern variable named like a tag value or named mask of a tagset its module sees, a grid, a graph, a param, a parameter of its rule or sequence, a reserved identifier `x`, `y`, `width`, or `height`, or a reserved keyword (sections 2.4 and 5.11).
61. **Attribute or region read.** An attribute access `a.b` whose `a` is not a node variable or a graph name, or whose `b` is neither a node attribute (`degree`, `size`, `value`) nor, after a node variable, a grid; an attribute read at a cell (a graph-name head) outside cell scope; or a region read anywhere but as a direct operand of a comparison, optionally complemented with `!` on a tag grid, whose other operand contains no region read (section 5.12).
62. **Signature form.** A signature with no parameter (`rule r()`); a parameter declared twice in one signature; a parameter type that is not `number`, a tagset the module sees, a type variable declared earlier in the signature, or `grid of` followed by `number`, such a tagset, `?T`, or such a type variable; a type variable declared twice, used before its declaration, or named like a tagset the module sees; a value default that is not an expression of the parameter's type, that reads a grid at a position or `x`/`y`, or that reads a parameter not declared before it; or a grid default that is not a grid the module sees, of the parameter's type, or that is given to a `grid of T` parameter (section 5.14).
63. **Parameter name collision.** A parameter named like a tag value or named mask of a tagset its module sees, a grid, a graph, a param, a reserved identifier `x`, `y`, `width`, or `height`, or a reserved keyword; or a grid parameter named `degree`, `size`, or `value`, the node attributes, as check 12 reserves them for grids (sections 2.4, 5.12, and 5.14). (A pattern variable named like a parameter is check 60.)
64. **Call arity and binding.** A call with more positional arguments than its target's parameters; a named argument that names no parameter; a named argument preceding a positional one; a parameter given twice; a parameter without a default not given; or arguments to a rule or sequence without a signature (section 5.14). The same as checks 33 and 34 for operations.
65. **Call argument kind.** A grid parameter given anything but a single name of a grid the caller sees or a grid parameter of the enclosing sequence, such as a graph, a param, or an expression; a grid of the wrong type: another tagset, a tag grid for `grid of number` or the reverse, a number grid for `grid of ?T`, or, for the uses of one type variable, grids of different tagsets; or a value argument that is not of its parameter's type (check 14), or that reads a grid at a position or `x`/`y` (statement scope, check 21) (section 5.14).
66. **Unwritable argument.** A written value parameter (section 5.14) given a complement (`!`tag, `!.`, or `!` outside an operand of `is`), a match-only named mask, or a union of `.` with another atom; or, where the parameter occurs in a bare write-side union, given the literal `.`. The argument of a write-side cell is held to what the cell may hold (checks 15 and 47).
67. **Value of a type variable.** In a body whose signature declares `T`, a tag value or named mask written where the tagset is `T`: in a cell of a pattern over a `grid of ?T` or `grid of T` parameter, as an operand compared or combined with a value of type `T`, or as an argument for a parameter of type `T` in a call in the body. `T` has no named values; its values come from parameters, binding cells, and reads (section 5.14).
68. **`place` over a graph rule.** `place(x, y)` applied to a rule whose pairs are graph pairs, which have no anchor (sections 5.13 and 6.7).
69. **Unguarded reset.** A `reset` statement without a `when` guard (section 6.10).

### 7.4 Warnings

Warnings never stop compilation or execution; the runtime degrades with a warning and continues, never faults.

Every warning goes to the generator's warning handler (Appendix A), formatted like a diagnostic and positioned at its declaration or statement. Without a handler, warnings are written to the standard error stream.

**Compile-time warnings** (also surfaced via `generator::warnings()`, Appendix A):

1. **Reductivity.** `grow` without a count over a rule where no unconditional write invalidates its own LHS - "may never terminate" (section 6.9). Not an error: the analysis is conservative, and a build pipeline may still choose to treat warnings as failures.
2. **Unreachable sequence fixpoint.** Retired in 0.9.4: it could only see literal operation arguments (section 6.10).
3. **Uplifted position read.** An uplifted pattern (section 5.4) with an expression cell that reads `x` or `y` - "evaluated at every cell of the pair, not at the anchor". The pattern stands for the pair-sized pattern every cell of which holds that expression, so it holds only if the expression holds at all of the pair's cells, and a test such as `where[ (x == 0) ]` in a pair wider than one column never does. Writing the pattern at full size states the intent and silences the warning.

**Runtime warnings** (reported at the statement that raised them; the run continues, with the value clamped or the statement skipped as noted):

- An entry with a parameter that has no default (section 5.14); the run yields an empty level.
- `trim()` on an entirely empty stack (section 6.3).
- `resize(...)` with a dimension below 1; the statement is a no-op (section 6.1).
- `upscale(...)` with a factor below 1; the factor is treated as 1 (section 6.2).
- `pad(...)` with a margin below 0; the margin is treated as 0 (section 6.5).
- A count below 0, treated as 0, or a `scatter` percentage above 100, treated as 100 (section 6).
- `place(x, y)` with the anchor outside the grid; nothing applies (section 6.7).
- `reset(N)` whose guard is true after `N` retries in one iteration; the reset is passed and the iteration continues with its last attempt (section 6.10).
- `path(...)` or `distance(...)` with a `connectivity` other than 4 or 8; it is treated as 4 (sections 6.6 and 6.14).
- `path(...)` with no reachable route, or an empty `from`/`to` set (section 6.6); `path` before any `resize` (zero-sized stack).
- `bsp(...)` with `min` below 1, treated as 1; or `split` outside 0-100, clamped (section 6.11).
- `voronoi(...)` with no site cell, writing every cell empty (section 6.12).
- `distance(...)` with no `from` cell, writing every cell empty (section 6.14).
- `noise(...)` with `scale` below 1, treated as 1; `octaves` below 1, treated as 1, or more than `scale` allows, the excess dropped; `persistence` outside 0-100, clamped; or `hi` below `lo`, every cell `lo` (section 6.13).
- `bsp`, `voronoi`, `noise`, or `distance` on a zero-sized stack, writing nothing (sections 6.11-6.14).

---

## 8. Worked example

A complete fill-and-carve dungeon generator (see `tests/golden/programs/` for this and other complete generators, and the other `tests/golden/` folders for single-feature ones):

```ls
tag items     { chest, heart, potion, sword, shield }
tag enemies   { goblin, troll, dragon }
tag algo      { F, W, S }
tag geometry  { wall, floor }

layers {
    level:   grid of geometry
    tiles:   grid of number
    enemies: grid of enemies
    items:   grid of items
    algo:    grid of algo
}

rule rwalk<rotation=all> {
    algo[
        * * *
        * S W
        * * * ]
    =>
    { any
      (weight=2) algo[
          * * *
          * F S
          * * * ]
      (weight=1) algo[
          * S *
          * F *
          * * * ]
    }
}

rule reduce<rotation=all> {
    algo[
        S S
        S S ]
    =>
    algo[
        S F
        F F ]
}

rule reward {
    algo[S]
    =>
    { any
      items[chest]
      items[heart]
      items[potion]
      items[sword]
      items[shield]
    }
}

rule place_enemies {
    algo[F]
    enemies[.]
    =>
    { any
      enemies[goblin]
      enemies[troll]
      enemies[dragon]
    }
}

sequence main {
    resize(60, 40)
    everywhere { algo[.] => algo[W] }
    scatter(5) { algo[W] => algo[S] }
    grow(100)  rwalk
    upscale(2, 2)
    everywhere reduce
    everywhere reward
    everywhere { all
        algo[W] => level[wall]
        algo[F] => level[floor]
        algo[S] => level[floor]
    }
    scatter(10) place_enemies
    everywhere { all
        level[floor] => tiles[1]
        level[wall]  => tiles[2]
    }
}
```

Reading `main`: the first inline rule fills `algo` with `W`, and the second seeds up to five `S` markers into it in one batch; `grow(100)` runs `rwalk` as a drunkard's walk from them, carving `F` through the `W` fill, each step seeing the last (the `rotation=all` variants walk in all four directions); `upscale` doubles the resolution; `reduce` erodes 2x2 seed blocks; then batches convert the `algo` sketch into rewards, geometry, enemies, and tile indices. One-line rules and plain fill passes are written inline; rules with attributes (`rwalk`, `reduce`) or with alternatives (`reward`, `place_enemies`) are named.

A structural-operation companion (`tests/golden/programs/corridor.lvs`): scatter a numeric cost field, place a door and an exit with `where`-pinned rules, then

```ls
path(from=door, to=exit, into=site, write=road,
     passable=((0 == 0)), cost=(1 + rocks))
```

carves the cheapest corridor; equal-cost routes vary by seed, reproducibly (section 6.6).

---

## 9. Future directions

Deferred, in rough priority order:

**Graphs beyond views.** The reason for the language's forward-looking design (and its name making room for more than grids). Graph layers are read-only views extracted from grids (section 4.3), read through node variables and graph names (section 5.12). Graph rules (section 5.13) write node state. Deferred beyond that: rewriting the topology itself, adding or removing nodes and edges (mission graphs generated first and laid out after); edge state, which a connector region shared by several edges makes ambiguous to write; chained edge lines (`?a -- ?b -- ?c`); a bound on graph-block size, whose matching cost grows with it; boundary writes between two nodes, `between(a, b).g = c`, which would let a graph rule write the cells that separate two nodes (opening a wall between two rooms not yet connected); bindable edges, read like nodes (`e.level is door`); directed and labelled edges; and weighted routing over a graph, a per-node `cost` for `path`'s `over=` (section 6.6). Selection by an extreme is limited to `farthest` (section 5.12), over a set given as a target; a set defined by a node condition, such as degree, is not yet an argument, and other extremes, such as the largest room, have no form yet. A whole-graph connectivity query, such as the number of components, is also deferred: with it, a `reset` guard (section 6.10) could test that a level is connected, which today takes a `path` to a marker and a `count` of it.

**The structural-operation family.** `path` was the first of a family conforming to the section 6.0 envelope (predicate/grid arguments in, result written into a grid, seeded, table-resolved); `bsp`, `voronoi`, `noise`, and `distance` (sections 6.11-6.14) followed. Still deferred: flood-fill regions and MST/room-linking. The graph-generalizable members - `path`, MST, `distance` - share the `over` seam: `distance(over=g)` would stamp each node's distance over its region, the field `distance(n, t)` reads one node at a time. `distance` may also gain a signed form, negative inside the `from` region; open are whether the first inside ring is `0` or `-1`, and whether inside distance runs through inside cells only. `bsp`, `voronoi`, and `noise` are grid-native. `noise` may gain a `kind` (simplex) once that algorithm is pinned as exactly as its gradient noise. Each is a table row plus an executor; none needs a grammar change.

**Templates.** Named constant grids stamped by rules (`template Vault3x3 { ... }`). Modules (section 2.6) are their distribution mechanism: a Spelunky-style chunk library is a module of templates.

**Applicability-driven sequences.** The planned answer to data-dependent `if`, in the MarkovJunior style: a statement **succeeds** if it made any change, and an `ordered` sequence runs its first item that succeeds, then restarts from the top. This gives `else if` over grid state with no condition expressions. Branching on params, and on aggregate state through global queries (section 5.12), is already served by `when` guards on sequence applications. Parked.

**Staged runs.** `run(level, entry)`: apply an entry to an existing level instead of an empty stack, so a host can generate in stages and inspect the level between them (carve, assess, then decorate or regenerate). Open: whether a level carries its run state (PRNG stream and bound params), which would make staged runs bit-identical to one sequence applying the stages in order, or whether each stage takes a fresh seed. Parked.

**Position-keyed PRNG.** Rejected for 0.5 (section 7.2) but recorded: hashing (seed, x, y) instead of drawing from one stream would decouple match-side `random` from evaluation order and restore parallel matching (section 10.4). It would change every seeded output; if ever adopted, it is a major-version change.

**Rule attribute extensibility.** `symmetry` and `rotation` are the only attributes specified; the `< >` attribute group (section 5.6) accommodates future ones (e.g. `probability`) without grammar changes. An attribute whose value is an expression would parenthesize it, `<probability=(chance / 2)>`, so that a `>` inside it cannot close the group.

**Parameters beyond values and grids.** Parameters (section 5.14) take numbers, tags, and grids. Deferred: **graph parameters** (`?map: graph of src`), so a library rule could read the graph of a grid it is passed; **rule parameters**, so a sequence could apply a rule it is given (`sequence smooth(?step: rule) { settle step }`); **bool parameters**, which wait for bool literals; **attributes at the call** (`everywhere fill <rotation=all>`), so one rule could be applied with different variants; **number-generic grids**, a type variable that a number grid may bind; and **expression weights**, `(weight=rarity)`, which would let a parameter or param set a weight (section 5.5) and which the parenthesized form keeps open. Recursion stays an error (check 38): with parameters it could terminate on a guard, but instances of grid parameters would no longer be finite.

---

## 10. Implementation guidance

This section is non-normative; it records how the reference implementation is built and which choices are load-bearing for the semantics above.

### 10.1 Architecture

- **One execution core.** The interpreter is a single C++20 coroutine that yields step events at application and statement boundaries. Batch generation (`generator::generate`), progressive generation (`run::step`, with granularity a filter on the event puller), and any debug/visualization UI all pull the same coroutine. There is never a second interpreter to drift from the first.
- **The compiled artifact is self-contained.** Semantic analysis copies everything the runtime and the embedding API need for the whole module closure (section 2.6) - names, tables, compiled rules, the operation schedule - into one immutable object shared by reference counting; the AST is discarded after analysis. Generated levels are likewise self-contained values that outlive their generator (Appendix A).
- **Ids over strings.** Grids, tag values, and rules are integer indices into vectors; names resolve once at the API boundary. Conflict masks are hashed sets keyed by a packed (grid id, flat cell index).
- **Tables over keyword grammar.** Operations (section 6.0) and expression built-ins (section 5.10) resolve by name against schema tables; each layer has one generic call production (`IDENT '(' arg_list? ')'` in expressions, `op_call` in statements), and adding an entry is a table row plus an executor.
- **No faults.** Compilation collects diagnostics; execution degrades with a warning and continues (section 7.4). The embedding API never throws.

### 10.2 Symmetry expansion

Symmetry and rotation are expanded at compile time. `symmetry` contributes up to four dimension-preserving flips (identity, H, V, both-axis); `rotation` contributes turns (identity, 90, 180, 270, or a set). The two are composed and the resulting variant set is **de-duplicated by structural equality of the transformed (match side, write tree) pair, scoped per sub-rule** (so two sub-rules with the same LHS both survive). Structural equality means the same pattern cells and rule guards in the same match-side order (expression cells and guards compared as expression trees, pattern variables by name), the same `{ any }`/`{ all }` nesting in the same item order, and the same weights. The both-axis flip and the 180-degree rotation are the same transform, so `symmetry=all, rotation=all` collapses to the 8 variants of D4 (fewer when the rule is itself symmetric). The runtime treats each surviving variant as an independent pattern (section 6.7). Elimination happens at compile time, but its result is observable, because each variant is a separate candidate weighting its anchor in the shuffle and in the step-mode pick. That is why the key is normative (section 5.6.2).

A graph rule under `symmetry=none` (section 5.13) is de-duplicated over assignments instead of variants, by the comparison up to order of section 5.13. The compiler brings the pair to a canonical form: edge lines as unordered pairs, rule guards split into conjuncts, `>` and `>=` rewritten as `<` and `<=`, and every unordered operand list, conjunct set, `{ all }` item list, and `{ any }` alternative list sorted by its canonical text. It then enumerates the permutations of the block's variables that preserve the block's edge set (the block's automorphisms) and keeps those under which the canonical pair is unchanged. The runtime records each sub-rule's matching assignments and drops one when a kept permutation maps it onto an earlier one, a set lookup per kept permutation.

### 10.3 Snapshot implementation

The per-pass snapshot (section 7.1) is implementable several ways; a pass is the whole statement for a batch mode, one sweep for `settle`, and one application for a step mode. The reference runtime uses a **full copy** (double buffering: matches read the front buffer, writes go to the back, then swap); copy-on-write side tables or per-cell versioning are equivalent and cheaper when few cells are written. A full copy is recommended until profiling says otherwise.

**Empty in number grids.** A `grid of number` stores an **empty sentinel** distinct from every representable integer (a reserved value or a parallel presence bit). Reads coerce the sentinel to `0` for arithmetic and comparison (section 5.8); the `(g == .)` / `(g != .)` tests and the `.` / `!.` cells inspect the sentinel directly, before coercion. Writing `.` stores the sentinel. Tag grids need no sentinel - empty is bit 0 of the mask (section 4.1).

### 10.4 Candidate collection and selection

All modes build from one structure: a vector of **candidate slots**, each a small record of indices - `(anchor_x, anchor_y, sub_rule_idx, variant_idx)`, or, for a graph rule, `(sub_rule_idx, node ids)` (section 5.13). The chosen `{ any }` alternative is **not** stored; it is drawn at application (section 10.6). Slots reference compile-time tables (sub-rules, expanded variants), so a candidate is a few small integers.

**Eager collection.** The reference implementation collects and matches the whole candidate vector per pass (row-major anchors; per candidate, bare cells and then expression cells, with short-circuit (section 5.11); `where`/expression cells and rule guards - including `random` draws - evaluate during this scan). A semi-lazy split (enumerate slots cheaply, match only when pulled, so `once`/`scatter`/`grow` never match the whole grid) is an available optimization - note that it would move match-side `random` draw sites, which the per-implementation-version determinism claim (section 7.2) permits but a golden-output corpus will notice.

**Selection per mode:**
- Batch modes, and each `settle` sweep: collect, seeded-shuffle, pull in shuffle order under the (grid, cell) write mask, stop at count. Shuffling is what gives variants equal priority. In an `any` body, the shuffle is the weighted shuffle of section 10.6: a merge of the sub-rules' shuffled groups, not a permutation of the whole vector.
- Step modes (`once`, `grow`): collect, pick **one** uniformly (a single draw; under `ordered`, uniformly within the highest-priority group; in an `any` body, by the weighted pick of section 10.6), apply, **re-collect** (the write changed the match set); repeat.
- `ordered` is a **sort of the vector**, not a per-anchor short-circuit: the whole vector is shuffled (one Fisher-Yates pass, section 10.6), then **stably** sorted by sub-rule priority - so each priority group keeps its shuffled order - then consumed exactly as the shuffled vector would be by the active mode.

**Parallelism (future).** The split makes the parallelizable phase explicit - independent match-testing over the candidate vector: batch matching is embarrassingly parallel (all vs one snapshot) except when the match side draws (`random` shares the one stream and serializes; a position-keyed PRNG would lift this, section 9); `settle` is parallel within a sweep, serial across sweeps; step modes are inherently sequential.

### 10.5 Match enumeration

For small patterns and small grids (the common case), a per-position brute-force match is adequate: test each pulled slot cell-by-cell against the snapshot - bare cells, then expression cells (section 5.11) - short-circuiting on first mismatch. Binding cells need no fixed order: compare each against its variable's **site**, its first binding cell in the variant's row-major order. The snapshot does not change between collection and application, so the site also supplies the variable's value to expressions and writes; nothing is stored per candidate. Optimization (indexing, bitmap-accelerated scans) is deferred until profiling justifies it.

When a `where` cell, match cell, or rule guard contains `random`, the matcher's expression-cell order, variant-test order, and short-circuit behaviour become **observable** (they determine which draws fire and in what sequence, section 10.6); such a rule cannot have its slots matched in parallel or reordered without changing output. The order of bare cells is never observable, because phase 1 draws nothing (section 5.11). Rules with no `random` on the match side keep that freedom.

### 10.6 Random seeding and draw order

A single PRNG stream (`mt19937_64` in the reference implementation), seeded from the invocation seed, drives all stochastic decisions. Every draw site is ordered by the execution model, so the sequence is fixed per (entry, seed, params):

1. **Param expressions** (section 4.2) evaluate once at startup, in canonical declaration order (section 2.6), an input's default only when the param was not supplied - their draws come first.
2. A statement **`when` guard** (section 6) evaluates once when its statement is reached, in statement order; if it passes, the statement's **count** (section 6), if any, evaluates next - for `place`, its two coordinates, `x` then `y` - or, for an operation call, its `int` arguments (section 6.0), in written order. A call's **value arguments** (section 5.14) follow the count, in written order, then the defaults of its omitted parameters, in signature order. All of these evaluate before the statement runs. Applying the entry evaluates its parameters' defaults, in signature order, right after the params.
3. **Match-cell, `where`-cell, and rule-guard** expressions evaluate during the collection scan (under `place`, at its one anchor only), in row-major anchor order and, within an anchor, in sub-rule/variant declaration order (for a graph rule, in assignment order, section 5.13). For each candidate, bare cells are tested first and draw nothing; only if all of them match do expression cells and rule guards evaluate, item by item in match-side order and row-major within each pattern as the variant lays it out, short-circuiting on the first that fails (section 5.11) - a `random` in a cell not reached does not draw.
4. **Candidate ordering** draws next: the pass's seeded shuffle (batch modes and `settle` sweeps) or the single uniform pick (step modes), per section 10.4; in an `any` body, the weighted shuffle or the weighted pick (below).
5. **At application**: one draw per `{ any }` node on the resolved write path, outer before inner, earlier sibling first (a single-item `{ any }` still draws, section 5.2); then write-cell expressions, row-major per resolved leaf (over the region, for a graph write).
6. **`path` statements** follow the section 6.6 draw contract: predicate passes (`from`, `to`, `passable`), per-cell `cost` (grid routes only), exactly one tie-key draw, then the start-to-goal `write` stamps.
7. **`bsp`, `voronoi`, `noise`, and `distance` statements** follow their draw contracts (sections 6.11-6.14): `bsp`'s per-node draws in pre-order; `voronoi`'s predicate passes (`sites`, `within`), per-cell `cost` under a step metric, then one tie-key draw; `noise`'s one raw draw; `distance`'s predicate passes (`from`, `passable`) and per-cell `cost`, with no draw of its own.

A sequence application (section 6.10) adds no draw sites: its body statements draw per items 2-7 as each one is reached, and the stability check draws nothing. A `reset` draws as any guarded statement does, in its guard and then its count (item 2); restoring the stack draws nothing, and the stream is not rewound.

**Draw primitives.** Every draw site maps the stream to its decision with one of the following, in unsigned 64-bit integer arithmetic. They are part of the determinism contract (section 7.2): an implementation must reproduce them exactly, so it may not substitute library equivalents such as `std::shuffle` or `std::uniform_int_distribution`.

- **Raw draw**: the stream's next 64-bit output. Used once per `path`, `voronoi`, and `noise` statement (sections 6.6, 6.12, 6.13).
- **`uniform_hash(d, i)`**, a 64-bit key from a raw draw `d` and an index `i`, consuming no draw: `mix(d ^ i)`, where `mix(z)` (splitmix64) computes `z = z + 0x9E3779B97F4A7C15`, then `z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9`, then `z = (z ^ (z >> 27)) * 0x94D049BB133111EB`, and returns `z ^ (z >> 31)`, all modulo 2^64. Used for `path` tie keys (by cell index), `voronoi` tie keys (by site index), and `noise` gradients (section 6.13).
- **`uniform(n)`**, an integer in `[0, n)` for `n >= 1`, without bias: let `t = (2^64 - n) mod n` (in 64-bit arithmetic, `(0 - n) % n`); take raw draws until one, `x`, satisfies `x >= t`; the result is `x mod n`. It may consume more than one raw draw, but it counts as one draw for the order above.
- **Shuffle** of a vector of `k` candidates (Fisher-Yates): for `i` from `k - 1` down to `1`, swap the items at `i` and `uniform(i + 1)`.
- **Uniform pick** of one of `k` candidates (step modes): the item at `uniform(k)`.
- **Weighted pick** (step modes, `any` body): over the sub-rules that have candidates, in declaration order, with weights `w1..wm` and total `W`, `r = uniform(W)` chooses a sub-rule as a weighted `{ any }` does; then the candidate at `uniform(k)` among that sub-rule's `k` candidates, in collection order. Two draws, also when one sub-rule has candidates.
- **Weighted shuffle** (batch modes, `any` body): partition the candidate vector by sub-rule, keeping collection order within each group; shuffle each group (Fisher-Yates, above), in sub-rule declaration order; then build the output one position at a time: over the groups not yet exhausted, in declaration order, `r = uniform(W)` with `W` their total weight chooses a group as a weighted `{ any }` does, and that group's next item is appended. One draw per position, the last included.
- **Weighted `{ any }`** over items with integer weights `w1..wm` and total `W > 0`: `r = uniform(W)`; the chosen item is the first whose running weight sum exceeds `r`.
- **`random(lo, hi)`**: `lo + uniform(hi - lo + 1)`. An empty range (`hi < lo`) still draws once, as `uniform(1)`, and yields `lo`.

**Collection order.** The candidate vector that a shuffle or pick works on is built in the order of item 3: anchors in row-major order, and at each anchor every variant whose pattern fits there, in sub-rule and variant declaration order (section 5.6.2). A graph rule's vector holds its assignments in the order of section 5.13. Its order is part of the contract because the shuffle permutes positions.

Determinism is per (entry, seed, params, implementation version), on every platform - section 7.2.

### 10.7 Sequence stability

The reference approach copies the grid stack at the start of an iteration and compares it at the end. That costs one extra stack, the same order of cost as the snapshot double buffer (section 10.3). A cheaper equivalent keeps a per-(grid, cell) set of cells written during the iteration, and compares only those against their start values, plus the dimensions. It must still compare values, because a cell written back to its original value is not a change (section 6.10). Both approaches are unobservable. `once S` never needs the comparison, and neither does applying the entry (section 6).

A sequence whose body holds a `reset` (section 6.10), which the compiler knows statically, needs the iteration's start state under every mode, to restore it. The copy that stability compares against serves, and a fired reset swaps it back in. The written-cell variant restores by writing back the start values of the cells written in the attempt, plus the dimensions. For the entry, the start state is the empty 0 x 0 stack.

### 10.8 Module loading

The reference compiler loads the closure in one depth-first walk from the root. Each `use` calls the resolver with the path and the using module's canonical name. Results are cached by canonical name, so each module is read and parsed once. A module is marked in progress while its own `use` declarations are walked: a `use` that reaches an in-progress module is a cycle (check 40). Appending each module when its walk completes yields the canonical order (section 2.6) with no separate sort.

Names go into closure-wide tables built in canonical order. That one pass assigns layer indices, the param evaluation order, and sequence ids. Visibility is checked after resolution: each module keeps the set of modules it sees (itself plus its direct uses). A name whose declaring module is outside that set is reported as not visible, and the diagnostic names the declaring module, so the fix (`use "..."`) is in the message.

The compiled artifact stays self-contained (section 10.1). It holds the merged closure, the canonical name of each module, and a (module, line) source location for each statement and rule, so diagnostics and a debugger can map steps back to the right file after the AST is discarded. `generator::modules()` lists the closure for hot reload: when any listed module changes, recompile from the root. A failed compile still lists the modules it resolved, so a host can watch a broken file and retry once it is fixed.

### 10.9 Graph extraction

A graph is a pure function of its source grid, so the reference runtime extracts it lazily and caches it. One flood fill over the source yields a node-id grid (each cell's node, or none), per-node cell counts, and the adjacency sets. Connector regions are filled in the same pass, and each adds an edge for every pair of nodes it touches. Each adjacency entry carries its `contact`, summed as the edges are found, so a call is an adjacency-set lookup. The cache is keyed by the source's write version, so every rule, attribute read, and global query that reads the graph between two writes to its source shares one extraction. `path` over a graph is one breadth-first search over the cached adjacency sets from the `from` nodes, and its stamps are the route nodes' regions, read from the node-id grid.

Selector targets are cached per (graph, selector): `distance` to a selector is one multi-source breadth-first search over the adjacency sets from the selected nodes, and `neighbors` one scan of them, each producing a per-node array. Their key also includes the selector grid's write version: `distance(n, rooms[Start])` must be recomputed when `rooms` changes, even if the source did not. A node target is a single-source search, cached per (graph, node) the same way; `adjacent` with a node target is an adjacency-set lookup. An attribute read at a cell costs a node-id lookup, a node attribute an array read, and a call on a cached target an array read. `count(n, s)` is one scan of the selector's grid accumulating per-node counts, cached per (graph, selector) the same way, and `some` compares that count with zero. A region read evaluates its comparison over the node's cells and stops at the first that fails; `n.g is m` equals `count(n, g[m]) == n.size` and may use that cache. The complemented form does not reduce this way: complementing a cell's read is not overlapping `!m` on a cell that holds several values, so `!n.g is m` is evaluated per cell. A global query is cached per snapshot, since its selector and graph are static: `count(s)` is one scan keyed by the selector grid's write version, and under a step mode may instead be updated from each application's writes; `nodes(g)` and `edges(g)` come with the extraction. `farthest` reads `t`'s distance array and `u`'s selection, and caches the greatest distance over the reachable nodes of `u` per (graph, `t`, `u`) the same way.

When extraction happens follows from snapshot semantics (section 7.1): once per batch pass or `settle` sweep, and under a step mode after any application that wrote the source or a selector grid. That is O(cells) per such application. Incremental maintenance is an optimisation the semantics leaves open, since extraction is unobservable.

### 10.10 Parameters

A rule or sequence with grid parameters is **instantiated** at compile time, once per distinct binding of its grid parameters and type variables (section 5.14): semantic analysis checks the body once against its signature, then copies it with every grid parameter replaced by the layer the call binds, and compiles each copy as an ordinary rule. Calls with the same grid binding share one instance. Calls nest, so a sequence's instance instantiates the rules and sequences it calls with its own grids; because sequences cannot recurse (check 38), the set of instances is finite. Every sequence whose parameters all have defaults also gets the instance its grid defaults bind, so that it can be an entry (Appendix A) whether or not a statement applies it. The compiled artifact holds instances only, and the observe channel and diagnostics locate each one by its declaration and its call (section 10.8).

Value parameters are not instantiated. The compiled rule refers to each one as a slot, which the statement fills when it evaluates the call's arguments (section 10.6, item 2) and which stays fixed for the application. An inline rule's slots are its enclosing sequence's, filled when that sequence is applied. A bare cell holding a value parameter is a pure expression over the slots, evaluated with the bare cells of phase 1 (section 5.11); it draws nothing, so a candidate it rejects consumes no draws, as for a literal. An implementation may instead resolve it once per application, before collection, which is unobservable.

---

## Appendix A: The embedding API

The reference implementation is a C++ library first and a CLI second. A game embeds `ls.hpp` and sees exactly five types - `generator`, `level`, `grid`, `graph`, `run` - in namespace `ls`. Nothing throws: a failed compile yields a falsy `generator` carrying `error()`, and every query on an invalid object reads as empty.

```cpp
auto gen   = ls::generator::compile(source, "dungeon.lvs", resolve);  // once, at load
int  wall  = gen.tag("geometry.wall");              // resolve names once
int  entry = gen.sequence("main");                  // any sequence can be the entry
auto level = gen.generate(entry, seed);             // pure in (entry, seed, params)
auto geo   = level["level"];
if (geo.has(x, y, wall)) ...
auto map   = level.graph("map");                    // a graph layer, by name
```

**The factory-vs-value split.** A `generator` is a **stateless, reusable factory**: one per root module and its closure (section 2.6), shareable across threads; each `generate`/`run` call names its entry, is independent, and carries its own run state. A `level` is a **self-contained owned value**: it owns its cells and outlives the generator that made it. A `grid` **shares ownership** of the level data it views, so a grid handed to a garbage-collected scripting host can outlive the `level` object it came from. A `graph` is extracted when `level::graph` returns it and is self-contained too. Internally, one coroutine-backed execution core (section 10.1) serves both `generate` (drain to completion) and `run`/`step` (pull incrementally); they cannot diverge.

### `generator` - one compiled module closure

| member | meaning |
|--------|---------|
| `static generator compile(const std::string& source, const std::string& name = "generator", resolver resolve = {}, warning_handler warn = {})` | Compile `source` as the root module (section 2.6), with canonical name `name`. The game owns file/asset IO: each `use` is mapped to a module by `resolve` (see Module resolution below); with no resolver, every `use` is an unresolved module (section 7.3, check 9). Diagnostics are labelled with canonical module names (`"dungeon.lvs:12:3: error: ..."`). Every warning of the compile and of every run the generator starts goes to `warn` (see Warnings below); with none, to the standard error stream. |
| `explicit operator bool()` | True iff compilation succeeded. |
| `std::string error()` | Formatted diagnostics when compile failed; `""` on success. |
| `std::string warnings()` | Formatted warnings of a successful compile (e.g. the reductivity warning, section 7.4); `""` when none. They also went to the warning handler. |
| `int tag(const std::string& qualified)` | Value mask, qualified by tagset: `tag("geometry.wall")` is that value's bit, and a named mask's name gives its mask. Masks are per tagset, valid for every layer of that tagset. `0` if unknown, so an unknown name ORed into a combined mask adds nothing. |
| `int sequence(const std::string& name)` | Sequence id, for use as an entry (section 6); a sequence is a valid entry if each of its parameters has a default (section 5.14). `-1` if unknown. Ids are `0 .. sequence_count() - 1` in canonical declaration order (section 2.6). |
| `int sequence_count()` | Number of sequences in the closure. |
| `std::string sequence_name(int id)` | Name of a sequence id (`""` if out of range). |
| `std::vector<std::string> modules()` | Canonical names of the closure's modules in canonical order, root last (section 2.6). After a failed compile, the modules resolved before the failure. For hot reload. |
| `level generate(int entry, uint64_t seed, const std::vector<std::pair<std::string, int>>& params = {})` | Run sequence `entry` as the entry (section 6): (entry, seed, params) -> `level`, deterministically (section 7.2). Params override declared defaults; unknown names are ignored. An invalid entry id yields an empty level, and so does an entry with a parameter that has no default (section 5.14), with a warning. |
| `run run(int entry, uint64_t seed, step_mode mode = step_mode::statement, observe obs = observe::off, const std::vector<std::pair<std::string, int>>& params = {})` | Start a progressive run of `entry`; pull it with `run::step()`. With an invalid entry id, or an entry with a parameter that has no default, the first `step()` returns `false`. |
| `int statement_count(int entry)` | Number of statements in the entry's body (progress denominators). Statements inside nested sequences are not counted; a sequence application counts as one. `0` for an invalid id. |

**Module resolution.** `compile` maps each `use` (section 2.6) through a host callback:

```cpp
struct module_source { std::string name; std::string source; };
using resolver = std::function<std::optional<module_source>(const std::string& path, const std::string& from)>;
```

`path` is the string written in the `use`; `from` is the canonical name of the using module (the root's is `compile`'s `name`). The resolver returns the module's canonical name and source text, or `std::nullopt` when it cannot resolve the path (check 9). The canonical name identifies the module within the compile and labels its diagnostics, so the resolver must return the same name for every path that denotes the same file. The CLI's resolver reads the filesystem, relative to the directory of `from`.

**Warnings.** Warnings (section 7.4) go to a host callback, one call per warning:

```cpp
using warning_handler = std::function<void(const std::string& warning)>;
```

Each warning is formatted like a diagnostic, labelled with its module and positioned at its declaration or, at run time, at the statement that raised it: `"dungeon.lvs:14:5: warning: path() found no route from 'from' to 'to'; leaving grids unchanged"`. A run calls the handler from whichever thread drives it.

### `level` - one generated outcome: the stack of co-registered grids

| member | meaning |
|--------|---------|
| `int width()`, `int height()` | Final dimensions. |
| `int layer_count()` | Number of grid layers; graph layers are not counted (section 4.3). |
| `grid operator[](const std::string& layer_name)` | Grid layer by name. |
| `grid layer(int index)` | Grid layer by layer order (section 4). |
| `std::string layer_name(int index)` | Name of the layer at `index`. |
| `graph graph(const std::string& name)` | Graph layer by name, extracted from the level's final grids (section 4.3). Invalid if no graph layer has that name. |

### `grid` - one layer of a generated level

| member | meaning |
|--------|---------|
| `std::string name()` | Name of the layer (`""` if invalid). |
| `bool is_number()` | True for `grid of number` layers. |
| `int at(int x, int y)` | For a tag layer, the stored value mask: a single value bit for a normal cell, several for a union write (section 5.5). For a number layer, the stored number. `-1` when empty, out of range, or invalid - which a number cell may also store, so `is_empty` is the emptiness test. |
| `bool is_empty(int x, int y)` | True iff the cell is empty; also true out of range or on an invalid grid. |
| `bool has(int x, int y, int mask)` | True iff the stored mask overlaps `mask` (section 4.1) - the test that stays correct for a union cell. `false` for number layers. |
| `std::string valueName(int mask)` | Name of a single-bit value mask (`""` if `mask` is not exactly one value bit, or for number layers). |
| `std::string tagName()` | Name of the layer's tagset (`""` for number layers or an invalid grid). |

### `graph` - one graph layer of a generated level

| member | meaning |
|--------|---------|
| `int node_count()` | Number of nodes (`0` when invalid). Node ids are `0 .. node_count() - 1`, numbered as in section 4.3. |
| `int node_at(int x, int y)` | Id of the node whose region covers (x, y); `-1` when no node does (or out of range / invalid). |
| `int node_size(int node)` | Number of cells in the node's region (`0` if out of range). |
| `std::vector<int> neighbors(int node)` | Ids of the adjacent nodes, ascending (empty if out of range). |

A `graph` is extracted once, when `level::graph` returns it, and is a self-contained value: it does not depend on the `level` object afterwards.

### `run` - one in-flight progressive run

| member | meaning |
|--------|---------|
| `bool step()` | Advance by the granularity fixed at `generator::run()`; `false` when done. |
| `void stop_at_begin(bool on)` | Also stop *before* each statement: `step()` then returns at the begin of every statement whose guard passed (a rule application, an operation, or a sequence application), with `stmt_stack()` naming it. Off by default. For debuggers: breaking or stepping to a statement before it changes anything. |
| `bool at_statement_begin()` | Whether the last step is a statement's begin (see `stop_at_begin`). |
| `bool at_statement_boundary()` | Whether the last step completed a statement, rather than one application within it. |
| `level snapshot()` | Copy of the current state - committed statements plus the current batch's applications so far. |
| `level finish()` | Drain whatever remains and return the finished level (the "skip" path). |
| `int statement_index()` | Index, in the entry's body, of the statement the last step worked on (`-1` before the first step). Inside a nested sequence, this is the index of the entry-body statement that applied it. |
| `std::vector<stmt_frame> stmt_stack()` | Position of the last step through nested sequences, outermost first. Frame 0 is a statement of the entry's body (its `index` equals `statement_index()`); each further frame is a statement inside the sequence applied by the frame before it. Empty before the first step. |
| `std::vector<cell_highlight> highlights()` | Matched/written cells of the last application. Observe channel; populated only when started with `observe::on`. |
| `std::vector<var_binding> bindings()` | The pattern variables the last application bound, in slot order. Observe channel, like `highlights()`. |

Supporting types:

- `enum class step_mode { statement, application }` - the pull granularity: one **leaf** statement per `step()`, or one rule application per `step()` (operations and atomic batches still advance whole). A leaf statement is a rule application, an operation, or a reset that fires, in the entry's body or inside a nested sequence. Applying a sequence is not itself a step, and neither is its stability check.
- `enum class observe { off, on }` - whether the run records highlights; off costs nothing.
- `struct stmt_frame { int index; int iteration; int iterations; int attempt; }` - one level of the statement stack. `index` is the statement's position in its enclosing list (the entry's body, or a nested sequence body). `iteration` is the 0-based iteration of the enclosing sequence application (always 0 for frame 0, since the entry runs once); `iterations` is that application's evaluated count, `-1` when it runs until stable. `attempt` is the 0-based attempt of that iteration: the number of resets fired in it so far (section 6.10).
- `struct cell_highlight { enum class kind { match, write }; int layer; int x, y; kind what; }` - one highlighted cell: which layer/cell the last application matched or wrote. A graph-pattern binding cell or an attribute read at a cell highlights that cell in its graph's source layer (section 5.12); a graph rule highlights its assigned nodes' regions in the source layer and every cell its graph writes cover (section 5.13).
- `struct var_binding { std::string name; int layer, x, y; std::string graph; int node; }` - one variable of the last application: its name without the `?`, its site (the binding cell, in a graph pattern its graph's source layer; `x` and `y` are -1 for a graph rule's variable, which binds a node, not a cell) and, for a node variable, the graph it ranges over and the node it bound (`graph` empty and `node` -1 otherwise).

`run` is move-only (it owns the in-flight coroutine state). Dropping it mid-run is safe; `finish()` is the explicit skip-to-end.

---

## Appendix B: Tool directives

Directives are metadata for the tools: the `levelscript` CLI, `levelscript-debugger`, the web editor, and the editor extension. They are not part of the language. A directive never affects compilation, the compiled artifact, the embedding API, or a run's output (section 7.2).

The tools report directive problems as **directive warnings**, separately from compile diagnostics (sections 7.3, 7.4). A directive problem never fails a compile or a run. A tool that does not use a key ignores it.

### B.1 Syntax

A comment is a **directive comment** iff the first non-space character after `//` is `@`. Its whole text is then a list of directives, or one text directive:

```
directive_comment ::= '//' SPACE* (directive (SPACE+ directive)* | text_directive) SPACE*
directive         ::= '@' IDENT '=' directive_value
directive_value   ::= IDENT | '-'? INTEGER | '#' (IDENT | INTEGER)
text_directive    ::= '@' IDENT SPACE+ TEXT
SPACE             ::= ' ' | '\t'
```

There is no space around `=`. Prose does not mix with directives: a directive comment with any other text is malformed, gives a warning, and is ignored as a whole. Write prose in a separate comment. A comment that contains `@` later in its text (`// see @seed`) is an ordinary comment.

A **text directive** is for the test keys (B.7), whose values are free text. Its `TEXT` is the rest of the comment, up to a `//` that starts a note, without trailing spaces. It is the comment's only directive. A key that takes `=` written as a text directive (`// @seed 42`) is a warning, and so is a test key written with `=`.

### B.2 Attachment

Each key accepts one **target kind** (table below). A directive attaches to an item of that kind as follows:

- **File keys.** A file key is written on its own line, before the first `use_decl` or `top_decl`. It is read from the root module only, which is the file the tool was invoked on. In a used module it gives a warning and is ignored.
- **Trailing comment.** A directive comment after code on the same line attaches to the item of the key's kind that **starts on that line**.
- **Own-line comment.** A directive comment on a line of its own attaches to the item of the key's kind that starts on the **next line containing code**. Blank lines and comment lines are skipped, so stacked directive comments attach to the same item.

It is a warning, and the directive is ignored, when:
- no item of the key's kind starts on the line
- more than one does (for example, `F, W // @name=floor` is ambiguous)
- the key is unknown
- the value is malformed

The same key twice on one target is a warning, and the last one applies. `@expect` is repeatable, and every one applies; `@param` counts as one key per param name.

| key | target kind | value | meaning |
|---|---|---|---|
| `@seed` | the file | `INTEGER`, 64-bit unsigned | default invocation seed (B.3) |
| `@name` | a `tag_value` | `IDENT` | display name (B.4) |
| `@color` | a `tag_value` | `'#' HEXDIGIT{6}` | default colour (B.9) |
| `@speed` | a `statement` | `'-'? INTEGER` | steps per frame of the playback clock, or frames per step (B.5) |
| `@hold` | a `statement` | `INTEGER` | frames its result stays on screen while playing (B.6) |
| `@view` | a `layer_entry` | `IDENT` | how the tools first draw the grid (B.8) or the graph (B.10) |
| `@tileset` | a grid `layer_entry` | `IDENT` | the tileset its `tiles` view draws from (B.8) |
| `@ramp` | a `grid of number` `layer_entry` | `IDENT` | the gradient its values are coloured on, in any view (B.8) |
| `@preview` | the file | `IDENT` | the tools' starting view, flat or a 3D stack (B.11) |
| `@entry` | the file | `IDENT` | the sequence the tools run by default (B.12) |
| `@expect` | the file | `TEXT` | a test expectation; repeatable (B.7) |
| `@param` | the file | `TEXT`: `IDENT '=' '-'? INTEGER` | a param value for test runs (B.7) |

A `named_mask`, a rule, and a pattern cell are not targets. A `layer_entry`, grid or graph, starts at its name. `@tileset` or `@ramp` on a graph is a warning, and is ignored; so is `@ramp` on a grid of tags.

### B.3 `@seed`

When the invocation names no seed, the tools use the root file's `@seed`. An invocation names a seed through the CLI's `--seed`, the debugger's seed field, or a web share link. Without `@seed`, the tools use their own default. An explicit seed always wins. The embedding API always takes an explicit seed and never reads `@seed`.

```ls
// @seed=42
// Fill-and-carve dungeon (section 8).
tag items { chest, heart, potion, sword, shield }
```

### B.4 `@name`

`@name` gives a tag value a **display name**, which tools show in legends, the cell inspector, hover text, and cell labels. Short values stay readable in patterns, and the tools still show what they mean.

The source always uses the declared value. A display name is not an identifier in any scope and cannot be written in a pattern.

Two values of one tagset with the same display name give a warning. Equal value names in different tagsets (section 3) have independent display names.

```ls
tag algo {
    F   // @name=floor
    W   // @name=wall
    S   // @name=seed
}
```

### B.5 `@speed`

`@speed` sets how fast the debugger animates a statement while it **plays**. The value is a count of steps per frame of the playback clock (B.6), not per rendered frame, so the pace does not depend on the display's refresh rate. A step is one `step()` in `step_mode::application` (Appendix A); operations and atomic batches advance whole.

- **`@speed=N`, N ≥ 1:** N steps per frame of the playback clock.
- **`@speed=0`:** the statement completes within one frame, without animation.
- **`@speed=-N`, N ≥ 1:** one step every N frames of the playback clock, the clock `@hold` counts in (B.6). This slows a statement below the default pace and scales with the playback speed. `@speed=-1` is a steady one step per frame of that clock, for example on a body statement of a sequence whose application sets a faster pace.
- **No `@speed`:** the tool's default pacing.

On a sequence application, `@speed` also applies to the body statements of the applied sequence that have no `@speed` of their own; the nearest `@speed` wins. Stepping by hand ignores `@speed`.

```ls
sequence main {
    resize(60, 40)
    everywhere { algo[.] => algo[W] }   // @speed=0
    scatter(5) { algo[W] => algo[S] }
    grow(100)  rwalk                    // @speed=1
    grow(12)   carve_room               // @speed=-6
    upscale(2, 2)
    // @speed=100
    everywhere reduce
    everywhere reward
}
```

Here the fill appears at once, the walk is shown one application per frame, each room is carved 6 frames of the playback clock after the last, and `reduce` runs 100 steps per frame. The other statements use the tool's default pacing.

### B.6 `@hold`

`@hold` keeps a statement's result on screen while the debugger **plays**. When the statement completes, playback stays on its result for the given number of frames before the next statement runs. A frame is one tick of the playback clock, so a hold scales with the playback speed.

- **`@hold=N`, N ≥ 1:** the result stays for N frames.
- **`@hold=0`, or no `@hold`:** playback goes straight on.

A statement completes once, when the run leaves it: a sequence application after its last iteration, and a body statement of an applied sequence once in each iteration. Unlike `@speed`, `@hold` on a sequence application does not apply to its body. When several statements complete together, the largest hold applies. A statement skipped by its `when` guard does not complete, so it does not hold. The final statement needs no hold, since its result stays on screen when the run ends. Stepping by hand ignores `@hold`, and stopping playback ends a hold.

```ls
sequence main {
    resize(60, 40)
    everywhere { algo[.] => algo[W] }   // @speed=0 @hold=12
    settle carve_rooms                  // @hold=8
    everywhere decorate
}
```

Here the fill appears at once and stays on screen for 12 frames. Then the rooms are carved at the default pace, and the result stays for 8 frames after the last iteration of `carve_rooms`.

### B.7 `@expect` and `@param`

The test keys state what a file is expected to do, for test tooling: `levelscript --check`, and the golden runner built on it. A test run uses the invocation seed, else `@seed`, else 42; and each `@param` as a param value, which an explicit `--param` overrides. Outside a test run, `@param` is not used.

A test file may also be used by another, so in a used module the test keys are ignored without a warning.

`@expect` takes one of these forms:

| form | holds when |
|---|---|
| `error` | the compile fails |
| `stderr-contains TEXT` | a compile error contains `TEXT`; with `run-ok`, a warning of the compile or the run does |
| `run-ok` | the compile succeeds; also the default without `error` or `stderr-contains` |
| `grid G count(CELL) OP N` | the number of cells of grid `G` holding `CELL` compares to `N` |

In the `grid` form, `CELL` is a value name, `.` for an empty cell, or a number in a `grid of number`. A cell holds a value only when it holds that value alone. `OP` is one of `==`, `!=`, `<`, `<=`, `>`, `>=`.

```ls
// @seed=42
// @param difficulty=5
// @expect run-ok
// @expect grid terrain count(lava) == 9   // difficulty 5 > 3: all lava

params { difficulty: number = 0 }
```

### B.8 `@view`, `@tileset` and `@ramp`

`@view` sets how the tools draw a grid when a program is opened: its shape, while `@ramp` sets the colours of a `grid of number`. The tools draw the views that colour whole cells (`fill`, `tiles`) first, then the marks (`corner`, `shape`, `text`), then the `border` lines, so a mark is never covered by a square. Within each group, grids are drawn in declaration order, the first at the bottom. The view is chosen before the run starts and does not depend on what the grid holds, so it stays the same while the debugger plays. A tool may let the user change a grid's view for a session; the directive sets only the starting view.

| view | draws |
|---|---|
| `fill` | each cell as a square in its value's colour |
| `shape` | a marker in each cell: a shape per value, in its value's colour |
| `corner` | a small triangle in a corner of each cell; each `corner` grid takes the next corner, so up to four stay visible together |
| `text` | the value written in each cell: the number in a `grid of number`, else the start of the value's name (not its `@name`) |
| `border` | a line between neighbouring cells that hold different values, and nothing inside them |
| `tiles` | each cell as a tile from the grid's `@tileset` |
| `hidden` | nothing, until the user shows the grid |

Text needs room: where the cells are too small to read it, a tool leaves a `text` grid out and says so, rather than drawing it in another view.

Without `@view`, a `grid of number` is drawn as `fill`; of the other grids, the first is drawn as `fill` and every other as `shape`.

A value's colour is its tag value's (B.9) in a tag grid. In a `grid of number` it is the value's place on a gradient: the grid's `@ramp`, else the tool's default gradient. `@ramp=none` gives each value a colour of its own instead, as a tag value has, for numbers that are ids rather than amounts, such as the zones of a partition. `@view=ramp`, the view that once coloured a `grid of number` on its gradient, is a warning, and the grid is drawn as `fill`.

`@ramp` names the gradient a `grid of number` is coloured on, in each view that colours a cell by its value: `fill`, `shape`, `corner` and `text`; `none` names no gradient. A value is placed on the gradient from the lowest value the grid has held so far in the run, at its start, to the highest, at its end. The range only widens, so a field written in one operation, such as `noise`, keeps its colours for the rest of the run. Like a tileset, a gradient is a tool setting, kept by the tool under a name: the tools offer at least `heat` (blue, cyan, yellow, red), `grey` (dark to light) and `viridis` (purple, teal, yellow), and a user may add their own. A grid may have a `@ramp` under a view that does not use it, `tiles` or `border`, for the user to switch to. A tool that knows no gradient of the given name colours each value on its own and says so; that is the tool's notice, not a directive warning.

`@tileset` names the tileset a `tiles` view draws from. A tileset is a tool setting, not part of the program: an image, a tile size, and the tile of each tag value, kept by the tool under a name. The program names it and never refers to a file. A grid may have a `@tileset` without `@view=tiles`, for the user to switch to. A tileset's tiles may be larger than a cell, such as characters drawn over a sheet of terrain: such a tileset also gives the size of a cell in its image, and each tile is drawn at that scale, bottom-centred on its cell, over the cells above and beside it. A tileset may also start partway into its image, so one region of a mixed atlas, such as tall sprites below small ones, is a tileset of its own; its tiles are numbered from that origin.

It is a warning, and the grid is drawn as `fill`, when `tiles` is set on a grid without `@tileset`. A tool that knows no tileset of the given name draws the grid as `fill` and says so; that is the tool's notice, not a directive warning, since each tool keeps its own tilesets.

```ls
layers {
    zones: grid of number    // @view=border @ramp=none
    dist:  grid of number    // @view=corner @ramp=viridis
    depth: grid of number    // on the tool's default gradient, as fill
    level: grid of geometry  // @view=tiles @tileset=dungeon
    roles: grid of role      // @view=corner
    items: grid of items     // @view=shape
    algo:  grid of algo      // @view=hidden
}
```

Here the dungeon is drawn in tiles with the room borders on top, each cell's distance and role as corner marks, the distance on a purple-to-yellow gradient, and the items as markers. The working grid `algo` stays hidden until the user shows it.

### B.9 `@color`

`@color` sets the colour the tools draw a tag value in, in every grid of that tagset, as `@view` sets how a grid is drawn. The value is `#` and six hexadecimal digits, `#RRGGBB`, in either case.

```ls
tag terrain {
    floor   // @color=#8a7f6a
    water   // @color=#2e6fd8
    lava    // @color=#e8501a
}
```

Without `@color`, a tool picks the colour of a value itself. A tool that lets the user choose colours keeps the user's choice over `@color`; the directive sets only the starting colour. A colour is not part of the program, and nothing in a run reads it. Two values of one tagset with the same colour are not a warning. A named mask has no colour of its own to set.

### B.10 `@view` on a graph

On a graph `layer_entry` (section 4.3), `@view` sets whether the tools first draw the graph, and how. A graph has views of its own; a grid view on a graph, or a graph view on a grid, is a warning, and is ignored.

| view | draws |
|---|---|
| `nodes` | a node over each region and a line per edge, over the grids |
| `regions` | the same, with each node's region marked: tinted in the flat view, a prism under its node in a stack (B.11) |
| `hidden` | nothing, until the user shows the graph |

Without `@view`, a graph is `hidden` in the flat view: it is read by the program, and drawing every graph over the grids hides them. A stack (B.11) shows every graph without a `@view`, each on a plate of its own, as `nodes`; a graph with `@view=hidden` stays hidden there too. A tool that marks no regions draws `regions` as `nodes`. As with grids, a tool may let the user show, hide or switch a graph for a session; the directive sets only the starting view.

```ls
layers {
    level: grid of geometry
    rooms: graph of level   // @view=regions
    algo:  graph of level   // @view=hidden
}
```

### B.11 `@preview`

`@preview` sets the view a tool opens the program in: `flat`, the grids drawn one over another as B.8 orders them, or `stack`, the grids as plates of a 3D stack in declaration order from the bottom, each shown graph a plate above them. It is a file key (B.2).

```ls
// @preview=stack
```

Without `@preview`, a tool opens in `flat`. The user may switch for a session; the directive sets only the starting view. A tool without a stack view ignores `@preview=stack` and opens in `flat`, without a warning: like a tileset (B.8), what a tool can draw is the tool's, not the program's.

### B.12 `@entry`

When the invocation names no entry, the tools run the sequence the root file's `@entry` names; without `@entry`, the one named `main` (section 6). An invocation names an entry through the CLI's `--entry` or the debugger's Entry box, and an explicit entry always wins. It is a file key (B.2). A name that is no sequence of the closure is a warning, and the directive is ignored. The embedding API always takes an explicit entry and never reads `@entry`.

`@entry` lets a file that uses another run its own sequence, even when the used file declares `main`, since names are unique across the closure and the root cannot declare a second `main` (section 2.6):

```ls
// @entry=main_decorated
use "roguelike.lvs"

sequence main_decorated {
    once main   // the used file's level
    // ... decorate it
}
```
