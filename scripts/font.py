#!/usr/bin/env python3
"""The stats panel's font: src/platform/font.txt (drawings) -> font.h (what the programs use).

    scripts/font.py              writes font.h
    scripts/font.py --check      only says whether font.h is up to date
    scripts/font.py --sheet PNG  a picture of all of it (needs Pillow)
"""
import pathlib, sys

HERE = pathlib.Path(__file__).resolve().parent.parent / "src/platform"
ROWS, COLS, UP = 7, 5, 5        # 5 rows on the line, 2 below it


def read(path=HERE / "font.txt"):
    glyphs, name = {}, None
    for n, line in enumerate(path.read_text().splitlines(), 1):
        if line.startswith("= "):
            name = {"degree": "\x01", "other": "\x02"}.get(line[2:], line[2:])
            assert len(name) == 1 and name not in glyphs, f"line {n}: {line}"
            glyphs[name] = []
        elif name and line and not line.startswith("//"):
            assert set(line) <= {".", "#"} and len(line) <= COLS, f"line {n}: {line}"
            glyphs[name].append(line)
    for c, rows in glyphs.items():
        assert len(rows) in (UP, ROWS) and len({len(r) for r in rows}) == 1, f"{c!r}: {rows}"
        rows += ["." * len(rows[0])] * (ROWS - len(rows))
        columns = [any(r[i] == "#" for r in rows) for i in range(len(rows[0]))]
        assert c == " " or (columns[0] and columns[-1]), f"{c!r}: an empty column at its side"
    wanted = {chr(c) for c in range(32, 127)} | {"\x01", "\x02"}
    assert set(glyphs) == wanted, f"missing {wanted - set(glyphs)}, too many {set(glyphs) - wanted}"
    return glyphs


def header(glyphs):
    def row(c):
        name = {"\x01": "a degree sign", "\x02": "any other", "\\": "backslash"}.get(c, f"'{c}'")
        bits = [sum(0x80 >> i for i, p in enumerate(r) if p == "#") for r in glyphs[c]]
        return "    { %d, { %s } },  /* %s */" % (len(glyphs[c][0]), ", ".join(f"0x{b:02X}" for b in bits), name)
    table = "\n".join(row(c) for c in [chr(c) for c in range(32, 127)] + ["\x01", "\x02"])
    return (HERE / "font.h.in").read_text().replace("@TABLE@", table)


def sheet(glyphs, out):
    from PIL import Image
    scale, chars = 6, [chr(c) for c in range(32, 127)] + ["\x01", "\x02"]
    im = Image.new("RGB", (16 * 8 * scale, (len(chars) + 15) // 16 * 10 * scale), (11, 12, 15))
    for n, c in enumerate(chars):
        for y, r in enumerate(glyphs[c]):
            for x, p in enumerate(r):
                if p == "#":
                    X, Y = (n % 16 * 8 + 1 + x) * scale, (n // 16 * 10 + 1 + y) * scale
                    im.paste((235, 235, 235), (X, Y, X + scale, Y + scale))
    im.save(out)


if __name__ == "__main__":
    font = read()
    if sys.argv[1:2] == ["--sheet"]:
        sheet(font, sys.argv[2])
    elif sys.argv[1:] == ["--check"]:
        same = (HERE / "font.h").read_text() == header(font)
        print("font.h is up to date" if same else "font.h is out of date: run scripts/font.py")
        sys.exit(not same)
    else:
        (HERE / "font.h").write_text(header(font))
