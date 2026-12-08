#!/usr/bin/env python3
"""Write a LevelScript program that draws a QR code: docs/talk/demos/qr.lvs.

The code (version 3, 29x29, error correction L, byte mode: up to 53 bytes) is encoded
here, in plain Python with no dependencies, and stored in the program as one 29x29
pattern that writes a hidden `code` grid. The visible fill is then ordinary rules.

    python tools/make_qr_lvs.py [url]
"""
import sys
from pathlib import Path

URL = sys.argv[1] if len(sys.argv) > 1 else "https://enci.github.io/levelscript/lab.html"
OUT = Path(__file__).resolve().parent.parent / "docs/talk/demos/qr.lvs"

VERSION, SIZE = 3, 29
DATA_CW, EC_CW = 55, 15          # version 3-L: one block of 55 data and 15 EC codewords
ALIGN = [6, 22]                  # alignment pattern centres for version 3
ECL_BITS = 1                     # format bits for level L


# ---------- Reed-Solomon over GF(256), polynomial 0x11D ----------
def gf_mul(x, y):
    z = 0
    for i in reversed(range(8)):
        z = (z << 1) ^ ((z >> 7) * 0x11D)
        z ^= ((y >> i) & 1) * x
    return z


def rs_divisor(degree):
    result = [0] * (degree - 1) + [1]
    root = 1
    for _ in range(degree):
        for j in range(len(result)):
            result[j] = gf_mul(result[j], root)
            if j + 1 < len(result):
                result[j] ^= result[j + 1]
        root = gf_mul(root, 2)
    return result


def rs_remainder(data, divisor):
    result = [0] * len(divisor)
    for b in data:
        factor = b ^ result.pop(0)
        result.append(0)
        for i, coef in enumerate(divisor):
            result[i] ^= gf_mul(coef, factor)
    return result


# ---------- the data codewords ----------
def codewords(text):
    data = text.encode("utf-8")
    if len(data) > DATA_CW - 2:
        sys.exit(f"{len(data)} bytes: too long for a version {VERSION}-L code (max {DATA_CW - 2})")
    bits = [0, 1, 0, 0] + [(len(data) >> i) & 1 for i in reversed(range(8))]
    for b in data:
        bits += [(b >> i) & 1 for i in reversed(range(8))]
    bits += [0] * min(4, DATA_CW * 8 - len(bits))      # terminator
    bits += [0] * (-len(bits) % 8)
    out = [int("".join(map(str, bits[i:i + 8])), 2) for i in range(0, len(bits), 8)]
    pad = [0xEC, 0x11]
    while len(out) < DATA_CW:
        out.append(pad[(len(out) - len(bits) // 8) % 2])
    return out + rs_remainder(out, rs_divisor(EC_CW))


# ---------- the matrix ----------
def build(text):
    m = [[False] * SIZE for _ in range(SIZE)]
    fn = [[False] * SIZE for _ in range(SIZE)]

    def put(x, y, dark):
        m[y][x] = dark
        fn[y][x] = True

    for i in range(SIZE):                               # timing patterns
        put(6, i, i % 2 == 0)
        put(i, 6, i % 2 == 0)
    for cx, cy in [(3, 3), (SIZE - 4, 3), (3, SIZE - 4)]:   # finders and their separators
        for dy in range(-4, 5):
            for dx in range(-4, 5):
                x, y = cx + dx, cy + dy
                if 0 <= x < SIZE and 0 <= y < SIZE:
                    put(x, y, max(abs(dx), abs(dy)) not in (2, 4))
    for cx in ALIGN:                                    # alignment patterns, not over a finder
        for cy in ALIGN:
            if (cx, cy) in [(6, 6), (6, SIZE - 7), (SIZE - 7, 6)]:
                continue
            for dy in range(-2, 3):
                for dx in range(-2, 3):
                    put(cx + dx, cy + dy, max(abs(dx), abs(dy)) != 1)
    draw_format(put, 0)                                 # reserve the format areas

    cw, i = codewords(text), 0
    for right in range(SIZE - 1, 0, -2):                # zigzag, two columns at a time
        if right <= 6:
            right -= 1
        for vert in range(SIZE):
            for j in range(2):
                x = right - j
                upward = ((right + 1) & 2) == 0
                y = SIZE - 1 - vert if upward else vert
                if not fn[y][x] and i < len(cw) * 8:
                    m[y][x] = (cw[i >> 3] >> (7 - (i & 7))) & 1 == 1
                    i += 1

    best = None
    for mask in range(8):
        t = [row[:] for row in m]
        for y in range(SIZE):
            for x in range(SIZE):
                if not fn[y][x] and MASKS[mask](x, y):
                    t[y][x] = not t[y][x]

        def put_t(x, y, dark):
            t[y][x] = dark
        draw_format(put_t, mask)
        score = penalty(t)
        if best is None or score < best[0]:
            best = (score, mask, t)
    return best[2], best[1]


MASKS = [
    lambda x, y: (x + y) % 2 == 0,
    lambda x, y: y % 2 == 0,
    lambda x, y: x % 3 == 0,
    lambda x, y: (x + y) % 3 == 0,
    lambda x, y: (x // 3 + y // 2) % 2 == 0,
    lambda x, y: x * y % 2 + x * y % 3 == 0,
    lambda x, y: (x * y % 2 + x * y % 3) % 2 == 0,
    lambda x, y: ((x + y) % 2 + x * y % 3) % 2 == 0,
]


def draw_format(put, mask):
    data = ECL_BITS << 3 | mask
    rem = data
    for _ in range(10):
        rem = (rem << 1) ^ ((rem >> 9) * 0x537)
    bits = (data << 10 | rem) ^ 0x5412
    bit = lambda i: (bits >> i) & 1 == 1
    for i in range(6):
        put(8, i, bit(i))
    put(8, 7, bit(6))
    put(8, 8, bit(7))
    put(7, 8, bit(8))
    for i in range(9, 15):
        put(14 - i, 8, bit(i))
    for i in range(8):
        put(SIZE - 1 - i, 8, bit(i))
    for i in range(8, 15):
        put(8, SIZE - 15 + i, bit(i))
    put(8, SIZE - 8, True)                              # the dark module


def penalty(t):
    score = 0
    lines = t + [list(col) for col in zip(*t)]
    for line in lines:                                  # runs of 5+ and finder-like patterns
        run = 1
        for a, b in zip(line, line[1:]):
            if a == b:
                run += 1
            else:
                score += run - 2 if run >= 5 else 0
                run = 1
        score += run - 2 if run >= 5 else 0
        s = "".join("1" if c else "0" for c in line)
        score += 40 * (s.count("10111010000") + s.count("00001011101"))
    for y in range(SIZE - 1):                           # 2x2 blocks
        for x in range(SIZE - 1):
            if t[y][x] == t[y][x + 1] == t[y + 1][x] == t[y + 1][x + 1]:
                score += 3
    dark = sum(map(sum, t))                             # balance
    score += 10 * (abs(dark * 20 - SIZE * SIZE * 10) // (SIZE * SIZE))
    return score


def main():
    qr, mask = build(URL)
    rows = ["        " + " ".join("X" if c else "." for c in row) for row in qr]
    empty = ["        " + " ".join("." for _ in row) for row in qr]
    OUT.write_text(f"""// The evaluation slide: a QR code to the lab, drawn by LevelScript.
// Generated by tools/make_qr_lvs.py from "{URL}" (version 3-L, mask {mask}): do not edit.
// The code itself sits in a hidden grid, written by one 29x29 pattern; the visible
// level is then two ordinary rules: ink where the code is dark, paper everywhere else.
tag bit {{ X }}
tag qr {{
    paper   // @color=#cfe8a0
    ink     // @color=#0e1a17
}}

layers {{
    code:  grid of bit  // @view=hidden
    level: grid of qr   // @view=fill
}}

rule store {{
    code[
{chr(10).join(empty)} ]
    =>
    code[
{chr(10).join(rows)} ]
}}

sequence main {{
    resize(29, 29)
    once store                                      // @speed=0
    pad(4)                                          // the quiet zone a scanner needs
    everywhere {{ code[X] level[.] => level[ink] }}   // @speed=4
    everywhere {{ level[.] => level[paper] }}         // @speed=0
}}
""")
    print(f"wrote {OUT.relative_to(Path.cwd()) if OUT.is_relative_to(Path.cwd()) else OUT}: mask {mask}")


if __name__ == "__main__":
    main()
