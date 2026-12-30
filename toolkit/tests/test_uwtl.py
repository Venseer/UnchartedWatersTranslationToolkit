import random
import struct

import pytest

from uwtl import ls11, patch, tags
from uwtl.exe import Exe
from uwtl.pc98fs import Disk
from uwtl.project import Problem, Project


def sjis(s):
    return s.encode("cp932")


@pytest.mark.parametrize("raw", [
    b"\x1bC7\x01" + sjis("どれ") + b"\x1bB0\n%s", b"\x1b=\x32\x3e" + sjis("マウス"), b"\x1bW\x1bW", b"\x1b*", b"{}\\\x7f",
])
def test_tags_round_trip(raw):
    assert tags.encode(tags.decode(raw)) == raw


@pytest.mark.parametrize("text", ["{", "oops}", "ã", "a\tb", "a\\b", "{@999,1}"])
def test_bad_text_is_refused(text):
    with pytest.raises(tags.TextError):
        tags.encode(text)


def test_charmap():
    assert tags.encode("ã", {"ã": b"\x84\x40"}) == b"\x84\x40"


def test_signature():
    assert tags.signature("%sは金貨%d枚 100%%") == ["%s", "%d"]


def apply(old, dat):
    """What the proxy does with one disk."""
    assert dat[:8] == b"UWTLPAT3" and struct.unpack_from("<I", dat, 8)[0] == patch.fnv(dat[12:])
    img, (disks, size, h, n), pos = bytearray(old), struct.unpack_from("<4I", dat, 12), 28
    assert (disks, size, h) == (1, len(old), patch.fnv(old))
    for _ in range(n):
        off, ln = struct.unpack_from("<2I", dat, pos)
        img[off:off + ln] = dat[pos + 8:pos + 8 + ln]
        pos += 8 + ln
    assert dat[pos:] == bytes(8)    # no glyphs, no window texts
    return bytes(img)


def test_patch_file():
    old = bytes(random.Random(1).randbytes(5000))
    new = bytearray(old)
    new[0] ^= 1; new[70:90] = bytes(20); new[4999] ^= 1
    assert apply(old, patch.build([(old, bytes(new))])) == bytes(new)


ALL = []
for g in ("uw1", "uw2"):
    try:
        p = Project(g)
        ALL += [pytest.param(p, f, id=f"{g}-{p.key(f)}") for f in p.cfg["file"] if p.disk(f["disk"])]
    except (Problem, FileNotFoundError):
        pass


GAMES = [x for x in ALL if x.values[1]["mode"] == "exe"]


def resolve(exe, data, texts):
    """Every movable string as the program would see it: through each of its pointers."""
    out = []
    for t in texts:
        for ref in t.refs:
            o = exe.dseg + struct.unpack_from("<H", data, ref)[0]
            out.append(data[o:data.index(b"\0", o)])
    return out


@pytest.mark.parametrize("p,f", GAMES)
def test_insert(p, f):
    exe, texts = p._texts(f)
    mv = [t for t in texts if t.refs]
    assert exe.insert(texts, {t.offset: t.raw for t in texts})[0] == exe.data
    # longer in places, shorter in others
    rnd = random.Random(2)
    new = {t.offset: (b"x" * rnd.randint(1, 2 * len(t.raw)) if rnd.random() < .5 else t.raw) for t in mv}
    while True:
        data, _, short = exe.insert(texts, new)
        if not short:
            break
        for k in new:
            new[k] = new[k][:max(1, len(new[k]) * 9 // 10)] if new[k][:1] == b"x" else new[k]
    assert resolve(exe, data, texts) == [new[t.offset] for t in mv for _ in t.refs]
    # nothing else may change
    allowed = set()
    for t in mv:
        allowed.update(range(t.offset, t.offset + len(t.raw) + 2))
        for r in t.refs:
            allowed.update((r, r + 1))
    assert all(a == b or i in allowed for i, (a, b) in enumerate(zip(exe.data, data)))


@pytest.mark.parametrize("p,f", GAMES)
def test_too_long_is_reported(p, f):
    exe, texts = p._texts(f)
    assert exe.insert(texts, {t.offset: b"y" * 5000 + bytes([65 + i % 26]) * (i + 1) for i, t in enumerate(x for x in texts if x.refs)})[2] > 0


def test_every_configured_letter_has_a_drawing():
    from uwtl import font
    for p, _ in {id(x.values[0]): x.values for x in GAMES}.values():
        for ch in p.charmap:
            base, clear, flags, rows = font.glyph(ch)
            assert len(rows) == 16 and base.isascii() and (flags or any(rows))


@pytest.mark.parametrize("p,f", ALL)
def test_unchanged_text_gives_unchanged_file(p, f):
    box, texts = p._texts(f)
    assert box.insert(texts, {t.offset: tags.encode(t.text) for t in texts})[0] == box.data


@pytest.mark.parametrize("p,f", [x for x in ALL if x.values[1]["mode"] == "table"])
def test_table(p, f):
    box, texts = p._texts(f)
    new = {t.offset: t.raw[: len(t.raw) // 4 * 2] or b"z" for t in texts[::2]}
    new[texts[1].offset] = texts[1].raw + b" longer than before"
    data, _, short = box.insert(texts, new)
    assert not short and len(data) == len(box.data)
    fmt = {2: ">H", 4: ">I"}[f["width"]]
    for i, o in enumerate(box.offs):
        want = new.get(o, box.raw[o]) + b"\0"
        at = struct.unpack_from(fmt, data, i * f["width"])[0]
        assert data[at:at + len(want)] == want
    assert box.insert(texts, {texts[0].offset: bytes([65]) * len(box.data)})[2] > 0


def archives():
    return sorted({(p.values[0].game, p.values[1]["disk"], p.values[1]["name"]) for p in ALL if "entry" in p.values[1]})


@pytest.mark.parametrize("game,disk,name", archives())
def test_repack(game, disk, name):
    a = ls11.Archive(Project(game).disk(disk).read(name))
    changes = {len(a) - 1: b"English text, over and over. " * 500 + bytes(range(256))}
    b = ls11.Archive(ls11.repack(a, changes))
    assert [b.read(i) for i in range(len(b))] == [changes.get(i, a.read(i)) for i in range(len(a))]
    assert b.names == a.names
    # The game never expects an entry to change between packed and stored (see ls11.repack).
    assert [n == len(r) for n, r in a.entries] == [n == len(r) for n, r in b.entries]
    print(name, len(a.data), "->", len(ls11.repack(a, {0: a.read(0)})))


@pytest.mark.parametrize("game,disk,name", archives())
def test_disk_write(game, disk, name):
    old = bytes(Project(game).disk(disk).img.data)
    d = Disk(old)
    others = {n: d.read(n) for n in d.files if n != name}
    d.write(name, d.read(name))
    assert bytes(d.img.data) == old
    grown = d.read(name) + b"more" * 2000
    d.write(name, grown)
    again = Disk(bytes(d.img.data))
    assert again.read(name) == grown and {n: again.read(n) for n in others} == others
    with pytest.raises(ValueError):
        d.write(name, bytes(1300000))


def test_wrap():
    from uwtl.wrap import columns, wrap
    assert wrap("Change the name, or choose {C2}No{C0} to keep it.", 20) == "Change the name, or\\nchoose {C2}No{C0} to keep\\nit."
    assert wrap("  Kept indent\\nand break", 30) == "  Kept indent\\nand break"
    assert wrap("nospacesatallinthisline", 5) == "nospacesatallinthisline"
    assert columns("João 中断 %3d{C0}") == 13
    assert wrap("Hello $n my friend", 14) == "Hello\\n$n\\nmy friend"


def test_install_and_uninstall(tmp_path):
    import hashlib
    from types import SimpleNamespace
    from uwtl import install
    game, work = tmp_path / "game", tmp_path / "work"
    game.mkdir(); work.mkdir()
    (game / "g.exe").write_bytes(b"exe"); (work / "translation.dat").write_bytes(b"one")
    p = SimpleNamespace(work=work, cfg={"exe": "g.exe", "exe_sha256": hashlib.sha256(b"exe").hexdigest(), "disks": ["disk0.d88"]})
    if not install.DLL.exists():
        pytest.skip("proxy not built")
    install.install_dump(p, game)
    assert (game / "uwtl_dump.on").exists()
    install.install(p, game)
    assert not (game / "uwtl_dump.on").exists()
    (work / "translation.dat").write_bytes(b"two")
    install.install(p, game)
    assert (game / "translation.dat").read_bytes() == b"two"
    (game / "uwtl.log").write_text("x"); (game / "uwtl_disk0.d88").write_text("left behind by a dump")
    install.uninstall(p, game)
    assert [f.name for f in game.iterdir()] == ["g.exe"]
    (game / "ddraw.dll").write_bytes(b"someone else's")
    with pytest.raises(Problem):
        install.install(p, game)
    assert (game / "ddraw.dll").read_bytes() == b"someone else's" and len(list(game.iterdir())) == 2
    (game / "g.exe").write_bytes(b"new version")
    with pytest.raises(Problem):
        install.install(p, game)


def test_intro_lines_have_even_length(tmp_path):
    p = Project("uw1", translations=tmp_path)
    f = next(f for f in p.cfg["file"] if f.get("even"))
    box, texts = p._texts(f)
    lines = [t for t in texts if t.refs][:20]
    for n, t in enumerate(lines):
        # placeholders have to survive, so keep them behind the new words
        t.new = "x" * (5 + n % 2) + "".join(tags.signature(t.text))
    with open(tmp_path / f"{p.key(f)}.csv", "w", encoding="utf-8", newline="") as fh:
        import csv
        w = csv.writer(fh)
        w.writerow(["id", "original", "translation"])
        w.writerows([f"{t.offset:06x}", t.text, t.new] for t in lines)
    errors = []
    new = p._translated(f, texts, errors)
    assert not errors and len(new) == len(lines)
    assert all(len(raw) % 2 == 0 for raw in new.values())


@pytest.mark.parametrize("game", ["uw1", "uw2"])
def test_numbers_in_code_are_not_taken_for_text(game):
    """Sizes, message ids and the video segment equal some text addresses; they must never change."""
    from uwtl.project import Project, Problem
    p = Project(game)
    try:
        boxes = [p._texts(f) for f in p.cfg["file"] if f["mode"] == "exe"]
    except Problem:
        pytest.skip("no dumped disks")
    for box, texts in boxes:
        assert not [hex(t.offset) for t in texts if t.refs and min(t.refs) < box.dseg and (t.offset - box.dseg) & 0xFF == 0]
        for t in texts:
            assert not t.refs or all(r < box.dseg for r in t.refs) or all(r >= box.dseg for r in t.refs)


def test_window_texts(tmp_path):
    p = Project("uw1", translations=tmp_path)
    (tmp_path / "window.csv").write_text("original,translation,notes\n確認,¿Seguro?\\n,\nSize x%d,Tamaño x%d,\n終了,,\n", "utf-8-sig")
    errors = []
    texts = p._window(errors)
    assert texts == [("確認", "¿Seguro?\n"), ("Size x%d", "Tamaño x%d")] and not errors
    dat = patch.build([], (), texts)
    assert dat[20:24] == struct.pack("<I", (len(dat) - 24) // 2) and dat[24:].decode("utf-16-le").split("\0")[0] == "確認"
    (tmp_path / "window.csv").write_text("original,translation,notes\nSize x%d,Size x%s,\n", "utf-8-sig")
    assert not p._window(errors) and "%d" in errors[0]


@pytest.mark.parametrize("game", ["uw1", "uw2"])
def test_extract_and_save(game, tmp_path):
    """A saved language brings back the same folders, and holds none of the game's text."""
    from uwtl.project import JAPANESE, fingerprint
    def project(name):
        return Project(game, translations=tmp_path / name, originals=tmp_path / "orig", languages=tmp_path / "lang")
    p = project("a")
    try:
        p.extract()
    except Problem as e:
        pytest.skip(str(e))
    name = f"{p.key(p.cfg['file'][0])}.csv"
    rows = p._read(p.csvdir / name)
    rows[0]["translation"], rows[1]["notes"] = "Hello", "a note"
    p._write(p.csvdir / name, list(rows[0]), rows)
    window = p._read(p.csvdir / "window.csv")
    window[0]["translation"] = "Title"
    p._write(p.csvdir / "window.csv", list(window[0]), window)
    p.save()
    saved = sorted((tmp_path / "lang" / "en" / game).iterdir())
    assert [f.name for f in saved] == sorted([name, "window.csv"])
    assert not any(JAPANESE.search(f.read_text("utf-8")) for f in saved)
    assert not any(r["translation"] for f in (tmp_path / "orig").iterdir() for r in p._read(f))

    q = project("b")
    q.extract()
    for f in p.csvdir.iterdir():
        assert f.read_bytes() == (q.csvdir / f.name).read_bytes()
    rows[0]["translation"] = "Mine"
    q._write(q.csvdir / name, list(rows[0]), rows)
    assert "--reload" in q.extract()[-1] and q._read(q.csvdir / name)[0]["translation"] == "Mine"
    q.extract(reload=True)
    assert q._read(q.csvdir / name)[0]["translation"] == "Hello"
    with pytest.raises(Problem):
        q.extract("pt")

    lines = saved[0 if saved[0].name == name else 1]
    lines.write_text(lines.read_text("utf-8").replace(fingerprint(rows[0]["original"]), "00000000", 1), "utf-8")
    with pytest.raises(Problem):
        project("c").extract()
    assert not (tmp_path / "c").exists()
