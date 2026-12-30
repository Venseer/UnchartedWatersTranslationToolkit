"""Accented letters for the emulator's 8x16 half-width font.

The proxy draws the plain letter with the game's own font and adds these pixels, so
accents match the rest of the text. Each letter takes over a half-width katakana code.
"""
import unicodedata

CODES = [bytes([c]) for c in range(0xA6, 0xE0)]    # 58 letters at most

# rows of pixels, 8 wide
MARKS = {
    "\u0300": ["..#.....", "...#...."],              # grave
    "\u0301": ["....#...", "...#...."],              # acute
    "\u0302": ["...#....", "..#.#..."],              # circumflex
    "\u0303": ["..##.#..", ".#..#..."],              # tilde
    "\u0308": ["..#.#..."],                          # diaeresis
    "\u030A": ["...#....", "..#.#...", "...#...."],  # ring
    "\u030C": ["..#.#...", "...#...."],              # caron
    "\u0306": [".#...#..", "..###..."],              # breve
    "\u0304": ["..###..."],                          # macron
    "\u0307": ["...#...."],                          # dot above
    "\u030B": ["...#..#.", "..#..#.."],              # double acute
}
BELOW = {
    "\u0327": ["...#....", "..##...."],              # cedilla
    "\u0328": ["....#...", "....##.."],              # ogonek
}
TURNED = {"¿": "?", "¡": "!"}
DRAWN = {
    "ß": (5, ["..##....", ".#..#...", ".#..#...", ".#.#....", ".#..#...", ".#...#..", ".#...#..", ".#.##..."]),
    "æ": (7, [".##.#...", "...#.#..", ".###.#..", "#..###..", "#..#....", ".##.##.."]),
    "œ": (7, [".##.#...", "#..#.#..", "#..#.#..", "#..###..", "#..#....", ".##.##.."]),
    "ø": (7, ["..##.#..", ".#..#...", ".#.#.#..", ".##..#..", "..#..#..", ".#.##..."]),
}


def _rows(lines, top):
    rows = bytearray(16)
    for i, line in enumerate(lines):
        rows[top + i] = int(line.replace(".", "0").replace("#", "1"), 2)
    return rows


def glyph(ch):
    """(base character, rows blanked from the top, flags, 16 rows to add)"""
    if ch in TURNED:
        return TURNED[ch], 0, 1, bytes(16)
    if ch in DRAWN:
        top, lines = DRAWN[ch]
        return " ", 0, 0, bytes(_rows(lines, top))
    parts = unicodedata.normalize("NFD", ch)
    if len(parts) == 2 and parts[0].isascii():
        base, mark = parts
        if mark in BELOW:
            return base, 0, 0, bytes(_rows(BELOW[mark], 14))
        if mark in MARKS:
            lines = MARKS[mark]
            top = max(0, (2 if base.isupper() else 5) - len(lines))
            return base, 5 if base in "ij" else 0, 0, bytes(_rows(lines, top))
    raise ValueError(f"no drawing for {ch!r}")


def assign(chars):
    """{character: one-byte code} for the letters listed in the game's configuration."""
    chars = list(dict.fromkeys(chars))
    if len(chars) > len(CODES):
        raise ValueError(f"at most {len(CODES)} extra letters, got {len(chars)}")
    return dict(zip(chars, CODES))
