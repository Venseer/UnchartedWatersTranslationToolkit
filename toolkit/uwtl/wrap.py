"""Word wrap. The games break lines after a fixed number of columns, even inside words,
so the build puts the line breaks at spaces instead. Existing \\n breaks are kept."""
import re

# columns taken by things whose text is only known in the game
GUESS = {"$n": 12, "$s": 12, "%s": 12}
_PIECE = re.compile(r"\{[^}]*\}|\$[a-z][0-9]*|%[-+0#]*[0-9]*(?:\.[0-9]+)?[lh]?[a-zA-Z]|.", re.S)


def columns(text):
    n = 0
    for p in _PIECE.findall(text):
        if p[0] == "{":
            continue
        if p[0] in "$%" and len(p) > 1:
            digits = re.search(r"%[-+0#]*([0-9]+)", p)
            n += GUESS.get(p[:2]) or (int(digits.group(1)) if digits else 6 if p[1] in "du" else 12)
        elif ord(p) < 0x250 or p in "¿¡":
            n += 1
        else:
            n += 2
    return n


def wrap(text, width):
    out = []
    for line in text.split("\\n"):
        cur = ""
        for word in re.findall(r" *[^ ]+| +$", line):
            if cur.strip() and columns(cur + word) > width:
                out.append(cur)
                cur = word.lstrip()
            else:
                cur += word
        out.append(cur)
    return "\\n".join(out)
