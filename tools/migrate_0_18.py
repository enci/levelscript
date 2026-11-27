#!/usr/bin/env python3
"""Rewrite LevelScript sources from the 0.17 to the 0.18 attribute syntax.

Rule attributes moved from parentheses to angle brackets (spec section 5.6):

    rule walk(rotation=all) { ... }          ->  rule walk<rotation=all> { ... }
    scatter(15%)(rotation=all) { ... }       ->  scatter(15%)<rotation=all> { ... }

Weights keep their parentheses, `(weight=3)`. Any file type works: .lvs
sources, and C++ tests or Markdown that quote LevelScript.

    python tools/migrate_0_18.py FILE...        # rewrite in place
    python tools/migrate_0_18.py --check FILE...   # list what would change
"""
import re
import sys
from pathlib import Path

VALUE = r"(?:\{[^{}()]*\}|[A-Za-z0-9_]+)"
ATTR = r"\s*[A-Za-z_]\w*\s*=\s*" + VALUE + r"\s*"
GROUP = r"\((" + ATTR + r"(?:," + ATTR + r")*)\)"

# An attribute group before a rule body, whatever its names (an unknown one
# stays unknown, now in angle brackets). `(weight=N)` before an `{ all }` item
# is a weight, not an attribute.
BEFORE_BODY = re.compile(GROUP + r"(?=\s*\{)")
# `rotation=` and `symmetry=` groups anywhere else, e.g. a rule header whose
# '{' a C++ test writes in the next string literal.
NAMED = re.compile(r"\(((?:\s*(?:rotation|symmetry)\s*=\s*" + VALUE +
                   r"\s*,?)+)\)")


def migrate(text: str) -> str:
    def angle(m: re.Match) -> str:
        inner = m.group(1)
        if re.match(r"\s*weight\s*=", inner):
            return m.group(0)
        return "<" + inner.strip() + ">"

    text = BEFORE_BODY.sub(angle, text)
    return NAMED.sub(angle, text)


def main() -> None:
    args = sys.argv[1:]
    check = "--check" in args
    files = [Path(a) for a in args if a != "--check"]
    changed = 0
    for f in files:
        old = f.read_text(encoding="utf-8")
        new = migrate(old)
        if new == old:
            continue
        changed += 1
        if check:
            print(f)
        else:
            f.write_text(new, encoding="utf-8")
    print(f"{changed} file(s) {'would change' if check else 'changed'}", file=sys.stderr)


if __name__ == "__main__":
    main()
