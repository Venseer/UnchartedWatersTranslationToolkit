r"""Game bytes <-> editable text.

Line breaks are written \n. Escape codes become tags: ESC 'W' -> {W}, ESC 'C' '7' -> {C7},
cursor position ESC '=' row col -> {@row,col}. {/} separates the items of a menu.
Any other control byte becomes {xNN}. %s, %d etc. are left as they are.
"""
import re

ESC_ARG = b"BCFM"  # escape letters followed by one digit


class TextError(ValueError):
    pass


def decode(raw):
    out, i = [], 0
    while i < len(raw):
        b = raw[i]
        if b == 0x1B and i + 1 < len(raw) and 0x41 <= raw[i + 1] <= 0x5A:
            n = 2 if raw[i + 1] in ESC_ARG and raw[i + 2:i + 3].isdigit() else 1
            out.append("{" + raw[i + 1:i + 1 + n].decode() + "}")
            i += 1 + n
        elif b == 0:
            out.append("{/}")
            i += 1
        elif raw[i:i + 2] == b"\x1b=" and len(raw) >= i + 4 and min(raw[i + 2:i + 4]) >= 0x20:
            out.append("{@%d,%d}" % (raw[i + 2] - 32, raw[i + 3] - 32))
            i += 4
        elif b == 0x0A:
            out.append("\\n")
            i += 1
        elif b < 0x20 or b in b"{}\\" or b == 0x7F:
            out.append(f"{{x{b:02X}}}")
            i += 1
        else:
            n = 2 if 0x81 <= b <= 0x9F or 0xE0 <= b <= 0xFC else 1
            out.append(raw[i:i + n].decode("cp932"))
            i += n
    text = "".join(out)
    if encode(text) != raw:
        raise UnicodeDecodeError("cp932", raw, 0, len(raw), "does not round-trip")
    return text


_TOKEN = re.compile(r"\{x([0-9A-F]{2})\}|\{([A-Z][0-9]?)\}|\{@(\d+),(\d+)\}|(\\n)|(\{/\})|([{}\\])|([^{}\\]+)")


def encode(text, charmap=None):
    out = bytearray()
    for m in _TOKEN.finditer(text):
        hx, esc, row, col, nl, sep, bad, plain = m.groups()
        if hx:
            out.append(int(hx, 16))
        elif esc:
            out += b"\x1b" + esc.encode()
        elif row:
            if max(int(row), int(col)) > 200:
                raise TextError(f"cursor position out of range: {m.group()}")
            out += b"\x1b=" + bytes((int(row) + 32, int(col) + 32))
        elif nl:
            out.append(0x0A)
        elif sep:
            out.append(0)
        elif bad:
            raise TextError(f"stray {bad!r} at position {m.start()}")
        else:
            for ch in plain:
                if charmap and ch in charmap:
                    out += charmap[ch]
                    continue
                try:
                    enc = ch.encode("cp932")
                except UnicodeEncodeError:
                    raise TextError(f"character {ch!r} is not in the font or charmap") from None
                if enc == b"\0" or (len(enc) == 1 and enc[0] < 0x20):
                    raise TextError(f"raw control character {ch!r}; use a tag")
                out += enc
    return bytes(out)


_FMT = re.compile(r"%[-+0#]*[0-9]*(?:\.[0-9]+)?[lh]?[a-zA-Z%]")


def signature(text):
    """What a translation must keep, in order: printf placeholders and menu separators."""
    return [f for f in re.findall(r"\{/\}|" + _FMT.pattern, text) if f != "%%"]


def variables(text):
    """UW2 story variables such as $n or $r35. They may move or be left out."""
    return set(re.findall(r"\$[a-z][0-9]*", text))
