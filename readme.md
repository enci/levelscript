# <img src="docs/img/levelscript.svg" alt="" width="40" valign="middle"> LevelScript

[![Build](https://github.com/enci/levelscript/actions/workflows/build.yaml/badge.svg?branch=main)](https://github.com/enci/levelscript/actions/workflows/build.yaml)
[![Release](https://img.shields.io/github/v/release/enci/levelscript)](https://github.com/enci/levelscript/releases/latest)

A scripting language for procedural level generation. Programs transform a
stack of correlated grids through pattern-rewrite rules; output is a pure
function of (seed, params).

```
tag geo { wall, floor }

layers {
    level: grid of geo
}

rule fill {
    level[.]
    =>
    level[floor]
}

sequence main {
    resize(8, 4)
    everywhere fill
}
```

```cpp
auto gen   = ls::generator::compile(source, "dungeon.lvs", resolve);  // resolve maps `use` paths
auto level = gen.generate(gen.sequence("main"), seed);
auto geo   = level["level"];
int  wall  = gen.tag("geo.wall");
if (geo.at(x, y) == wall) ...
```

**[Getting started](https://enci.github.io/levelscript/getting-started.html)** ·
[Lab](https://enci.github.io/levelscript/lab.html) (runs in the browser) ·
[Samples](https://enci.github.io/levelscript/samples.html) ·
[Spec](docs/spec.md) ·
[Reference](docs/reference.md)

Installers for Windows and macOS (Apple Silicon) are attached to every
[release](https://github.com/enci/levelscript/releases/latest).

## Build & test

```
cmake -S . -B build
cmake --build build --config Debug --parallel
ctest --test-dir build -C Debug
python tools/run_goldens.py
```

Single-config generators (Makefiles, Ninja) default to `RelWithDebInfo`; pass
`-DCMAKE_BUILD_TYPE=Debug` for an unoptimized build. Generation runs about 10x
slower at `-O0`.

## License

[MIT](license.txt)
