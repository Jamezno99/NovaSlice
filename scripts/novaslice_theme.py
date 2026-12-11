#!/usr/bin/env python3
"""Applies NovaSlice's theme to the source tree: OrcaSlicer's teal accent becomes NovaSlice green, and the dark
mode's greys become deep blue.

OrcaSlicer hard-codes its colours in hundreds of places (C++, SVG icons, web pages) instead of one palette, so the
theme is a mapping applied to those files. Run it from the repository root after merging an OrcaSlicer update, so
the new code gets the theme too; running it twice changes nothing more:

    python3 scripts/novaslice_theme.py            # rewrite the files
    python3 scripts/novaslice_theme.py --check    # list what would change, change nothing

Only exact colour values are replaced: hex codes, and "r, g, b" triples in the C++ code. A value that is not in the
tables below is left alone.
"""
import argparse
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent

# OrcaSlicer's teal family -> NovaSlice green. Normal, hover, pressed, and the lighter tints.
ACCENT_HEX = {
    "#009688": "#1F9D55",  # accent
    "#26A69A": "#27B363",  # accent, hover
    "#00675B": "#187F45",  # accent in dark mode / pressed
    "#008172": "#1B8A4B",  # accent hover in dark mode
    "#00897B": "#1B8A4B",
    "#4DB6AC": "#4CC27E",
    "#52C7B8": "#5FD08A",
    "#80CBC4": "#8FD9AE",
    "#5EEAD4": "#6EE29A",  # link text on dark web pages
    "#244945": "#1B4436",  # selected row on dark web pages
    "#223C3C": "#1B4436",  # checked dropdown item, dark
    "#283232": "#17303A",  # focused dropdown, dark
    "#293F34": "#183D31",
    "#1F2B27": "#183D31",
}
# rgb triples of the same colours, as the C++ code writes them: wxColour(0, 150, 136), IM_COL32(0, 150, 136, a), ...
ACCENT_RGB = {
    (0, 150, 136): (31, 157, 85),
    (38, 166, 154): (39, 179, 99),
    (0, 137, 123): (27, 138, 75),
    (0, 103, 91): (24, 127, 69),
    (0, 129, 114): (27, 138, 75),
    (77, 182, 172): (76, 194, 126),
}

# The dark mode's greys -> deep blue. These are the values OrcaSlicer's dark palette maps its light colours to, and
# the dark colours some code sets directly.
DARK_HEX = {
    "#2D2D31": "#101C33",  # window background
    "#2D2D30": "#0A1427",  # top bar
    "#242428": "#0D182C",  # side tab bar
    "#36363C": "#15233F",
    "#36363B": "#14223C",
    "#36363D": "#15233F",
    "#333337": "#152442",  # disabled background
    "#3E3E45": "#22355A",  # button background
    "#4D4D54": "#2A4170",  # button background, hover
    "#4C4C55": "#22355A",  # separators
    "#54545B": "#2A3F66",  # sidebar panel
    "#54545A": "#2A3F66",
    "#4A4A51": "#2E4570",  # input borders
    "#3B3B40": "#1A2B4A",
    "#27272A": "#0D182C",  # toggle track
    "#2D2D29": "#0D182C",
    "#53545A": "#3A5280",
    "#65656A": "#4A6290",
    "#2B3340": "#1A2B4A",  # hovered row on dark web pages
    "#B3B3B5": "#B3C2DC",  # secondary text, blue-tinted
    "#B2B3B5": "#B3C2DC",
    "#B3B3B4": "#B3C2DC",
    "#818183": "#7F92B3",
    "#818182": "#7F92B3",
    "#7C8282": "#7F92B3",
}
DARK_RGB = {
    (43, 43, 43): (16, 28, 51),     # default window colour in dark mode
    (84, 84, 91): (42, 63, 102),    # selected button
    (45, 45, 49): (16, 28, 51),
    (57, 60, 66): (26, 43, 74),     # 3D toolbar background, dark
}

SOURCE_GLOBS = ["src/slic3r/**/*.cpp", "src/slic3r/**/*.hpp", "src/slic3r/**/*.h"]
RESOURCE_GLOBS = ["resources/images/*.svg", "resources/web/**/*.css", "resources/web/**/*.html",
                  "resources/web/**/*.js", "resources/web/**/*.svg"]


def hex_pattern(table):
    keys = sorted(table, key=len, reverse=True)
    return re.compile(r"(?i)(" + "|".join(re.escape(k) for k in keys) + r")(?![0-9A-Fa-f])")


def rgb_pattern(table):
    alts = "|".join(r"\b{}\s*,\s*{}\s*,\s*{}\b".format(*k) for k in table)
    return re.compile(r"(?<![\d.])(" + alts + r")(?![\d.])")


HEX_TABLE = {k.upper(): v for k, v in {**ACCENT_HEX, **DARK_HEX}.items()}
RGB_TABLE = {**ACCENT_RGB, **DARK_RGB}
HEX_RE = hex_pattern(HEX_TABLE)
RGB_RE = rgb_pattern(RGB_TABLE)
# The same colours as C++ integers, 0x009688; only six digits, so ABGR values like 0xFF889600 are not touched.
INT_RE = re.compile(r"(?i)\b0x(" + "|".join(k[1:] for k in HEX_TABLE) + r")\b")


def theme_text(text, with_rgb):
    count = 0

    def sub_hex(m):
        nonlocal count
        count += 1
        new = HEX_TABLE[m.group(1).upper()]
        return new.lower() if m.group(1).islower() else new

    text = HEX_RE.sub(sub_hex, text)
    if with_rgb:
        def sub_rgb(m):
            nonlocal count
            count += 1
            key = tuple(int(x) for x in re.findall(r"\d+", m.group(1)))
            sep = ", " if ", " in m.group(1) else ","
            return sep.join(str(v) for v in RGB_TABLE[key])

        text = RGB_RE.sub(sub_rgb, text)

        def sub_int(m):
            nonlocal count
            count += 1
            new = HEX_TABLE["#" + m.group(1).upper()][1:]
            return "0x" + (new.lower() if m.group(1).islower() else new)

        text = INT_RE.sub(sub_int, text)
    return text, count


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--check", action="store_true", help="list what would change, change nothing")
    args = ap.parse_args()
    total_files = total = 0
    for globs, with_rgb in ((SOURCE_GLOBS, True), (RESOURCE_GLOBS, False)):
        for pattern in globs:
            for path in sorted(ROOT.glob(pattern)):
                if path.name.endswith(".test.js"):
                    continue  # tests pin OrcaSlicer's values on purpose
                try:
                    # Bytes, so line endings stay as they are.
                    text = path.read_bytes().decode("utf-8")
                except (UnicodeDecodeError, OSError):
                    continue
                new, count = theme_text(text, with_rgb)
                if count:
                    total_files += 1
                    total += count
                    if args.check:
                        print(f"{count:5d}  {path.relative_to(ROOT)}")
                    else:
                        path.write_bytes(new.encode("utf-8"))
    print(f"{'Would change' if args.check else 'Changed'} {total} colours in {total_files} files.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
