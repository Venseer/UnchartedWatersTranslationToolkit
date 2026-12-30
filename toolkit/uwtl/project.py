"""Extract, check and build for one game."""
import csv
import hashlib
import re
import shutil
import tomllib
from pathlib import Path

from . import font, patch, tags
from .exe import Exe, find_fixed
from .ls11 import Archive, repack
from .pc98fs import Disk
from .table import Records, Table
from .wrap import wrap

ROOT = Path(__file__).resolve().parents[1]
FIELDS = ["id", "file", "offset", "max_bytes", "original", "translation", "notes"]
WINDOW_FIELDS = ["id", "original", "translation", "notes"]
SAVED_FIELDS = ["id", "check", "translation", "notes"]
JAPANESE = re.compile("[\u3040-\u30ff\u3400-\u9fff\uff66-\uff9f]")


def fingerprint(text):
    """Tells whether a saved translation still belongs to a line, without giving the line away."""
    return hashlib.sha256(text.encode("utf-8")).hexdigest()[:8]


class Problem(Exception):
    pass


class Names:
    """Raw data with zero-padded names in it."""

    def __init__(self, data):
        self.data = data

    def texts(self):
        return find_fixed(self.data, 0, len(self.data), lambda a, b: False)

    insert = Records.insert


class Project:
    def __init__(self, game, work=None, translations=None, originals=None, languages=None):
        self.game = game
        self.cfg = tomllib.loads((ROOT / "games" / f"{game}.toml").read_text("utf-8"))
        self.work = Path(work or ROOT.parent / "work" / game)
        self.csvdir = Path(translations or ROOT / "translations" / game)
        self.origdir = Path(originals or ROOT / "originals" / game)
        self.languages = Path(languages or ROOT / "languages")
        self.charmap = font.assign(self.cfg.get("letters", ""))
        self._disks = {}

    def disk(self, i):
        if i not in self._disks:
            path = self.work / self.cfg["disks"][i]
            if not path.exists():
                raise Problem(f"{path} is missing; dump the disks first (see README)")
            self._disks[i] = Disk(path.read_bytes())
        return self._disks[i]

    @staticmethod
    def key(f):
        return f"d{f['disk']}_{f['name'].replace('.', '_').lower()}" + (f"_{f['entry']}" if "entry" in f else "")

    def _texts(self, f):
        data = self.disk(f["disk"]).read(f["name"])
        if "entry" in f:
            data = Archive(data).read(f["entry"])
        mode = f["mode"]
        if mode == "exe":
            box = Exe(data, f.get("records", (0, 0)))
        elif mode == "table":
            box = Table(data, f["width"], f.get("lists", False))
        elif mode == "records":
            box = Records(data, f["stride"], f.get("fields"))
        elif mode == "names":
            box = Names(data)
        else:
            raise Problem(f"unknown mode {mode!r}")
        return box, box.texts()

    def store_exe(self, folder):
        """Keep a copy of the game's EXE with the disks: it holds the texts of the window."""
        src = Path(folder) / self.cfg["exe"]
        if not src.is_file():
            raise Problem(f"{src} not found; give the game's own folder")
        self._check_exe(src)
        self.work.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(src, self.work / self.cfg["exe"])

    def _check_exe(self, path):
        data = path.read_bytes()
        if hashlib.sha256(data).hexdigest() != self.cfg["exe_sha256"]:
            raise Problem(f"{path} is a different version from the one this toolkit was made for")
        return data

    def window_texts(self):
        """[(id, original, note)] of the game's window: title, menus, dialogs and our own additions."""
        path, out = self.work / self.cfg["exe"], []
        if not path.exists():
            raise Problem(f"{path} is missing; name the game's folder once: extract {self.game} \"<game folder>\"")
        exe = self._check_exe(path)
        for w in self.cfg["window"]:
            if "disk" in w:
                rid, text = f"disk{w['disk']}", bytes(self.disk(w["disk"]).img.data[:17]).split(b"\0")[0].decode("cp932")
            else:
                rid, at = f"{w['at']:06x}", w["at"]
                if w.get("wide"):
                    end = next(i for i in range(at, len(exe), 2) if exe[i:i + 2] == b"\0\0")
                    text = exe[at:end].decode("utf-16-le")
                else:
                    text = exe[at:exe.index(b"\0", at)].decode("cp932")
                if "number" in w:
                    rid, text = f"{rid}_{w['number']}", text.replace("%d", str(w["number"]))
                text = text.replace(*w.get("replace", ("", "")))
            out.append((rid, text.replace("\n", "\\n"), w["note"]))
        return out + [(f"added{i}", text, note) for i, (text, note) in enumerate(self.cfg["added"], 1)]

    def language(self):
        """The language in the translations folder, or None if there is none yet."""
        path = self.csvdir / "language.txt"
        return path.read_text("utf-8").strip() if path.exists() else None

    def _saved(self, language, name):
        path = self.languages / language / self.game / name
        return {r["id"]: r for r in self._read(path)} if path.exists() else {}

    def _sheets(self):
        """Everything there is to translate: (file name, columns, rows without translation)."""
        for f in self.cfg["file"]:
            _, texts = self._texts(f)
            yield f"{self.key(f)}.csv", FIELDS, [
                {"id": f"{t.offset:06x}", "file": f["name"], "offset": f"0x{t.offset:x}",
                 "max_bytes": "" if t.refs else t.room, "original": t.text, "translation": "", "notes": ""} for t in texts]
        yield "window.csv", WINDOW_FIELDS, [
            {"id": rid, "original": text, "translation": "", "notes": note} for rid, text, note in self.window_texts()]

    def extract(self, language=None, reload=False):
        """Write originals/ and translations/ from the game's data. The translation is what is
        already in translations/, and for the other lines (with `reload`: first) what is saved in languages/."""
        now = self.language()
        if now and language and now != language:
            raise Problem(f"{self.csvdir} holds the language \"{now}\"; save it, then move that folder away to start \"{language}\"")
        language = language or now or "en"
        if not re.fullmatch(r"[A-Za-z0-9_-]+", language):
            raise Problem("a language name may have letters, digits, - and _ only")
        todo, report, kept = [], [], 0
        for name, fields, rows in self._sheets():       # first look at everything, then write
            path = self.csvdir / name
            old = {r["original"] if name == "window.csv" else r["id"]: r for r in self._read(path)} if path.exists() else {}
            saved, done = self._saved(language, name), []
            for row in rows:
                prev = old.pop(row["original"] if name == "window.csv" else row["id"], None)
                if prev and prev["original"] != row["original"] and prev["translation"]:
                    raise Problem(f"{path} {row['id']}: the original text no longer matches")
                have = saved.pop(row["id"], None)
                if have and have["check"] != fingerprint(row["original"]):
                    raise Problem(f"languages/{language}/{self.game}/{name} {row['id']}: belongs to a different original text")
                a, b = prev and prev["translation"], have and have["translation"]
                kept += bool(a and b and a != b and not reload)
                src = have if b and (reload or not a) else prev or have or {}
                done.append({**row, "translation": src.get("translation", ""), "notes": src.get("notes") or row["notes"]})
            lost = [k for k, r in (*old.items(), *saved.items()) if r["translation"]]
            if lost:
                raise Problem(f"{name}: translated rows no longer found: {lost}")
            todo.append((name, fields, rows, done))
            report.append(f"{name}: {len(done)} texts, {sum(1 for r in done if r['translation'])} translated")
        for name, fields, rows, done in todo:
            path = self.origdir / name
            if path.exists():
                path.chmod(0o644)
            self._write(path, fields, rows)
            path.chmod(0o444)
            self._write(self.csvdir / name, fields, done)
        (self.csvdir / "language.txt").write_text(language + "\n", "utf-8")
        if kept:
            report.append(f"{kept} lines differ from languages/{language} and were left alone; use --reload to take the saved ones")
        return report

    def save(self, language=None):
        """Write the translation to languages/, without any of the game's own text."""
        now = self.language()
        if not (self.csvdir / "window.csv").exists():
            raise Problem(f"nothing to save in {self.csvdir}; run extract first")
        if now and language and now != language:
            raise Problem(f"{self.csvdir} holds the language \"{now}\", not \"{language}\"")
        language, report, todo = language or now or "en", [], []
        for path in sorted(self.csvdir.glob("*.csv")):
            rows = self._read(path)
            if rows and "id" not in rows[0]:
                raise Problem(f"{path} comes from an older version of the toolkit; run extract first")
            own = {rid: note for rid, _, note in self.window_texts()} if path.name == "window.csv" else {}
            out = []
            for r in rows:
                note = "" if r["notes"] == own.get(r["id"]) else r["notes"]
                if r["translation"] or note:
                    out.append({"id": r["id"], "check": fingerprint(r["original"]), "translation": r["translation"], "notes": note})
            japanese = sum(1 for r in out if JAPANESE.search(r["translation"] + r["notes"]))
            todo.append((self.languages / language / self.game / path.name, out))
            report.append(f"{path.name}: {len(out)} texts" + (f" (careful: {japanese} contain Japanese)" if japanese else ""))
        for path, out in todo:
            if out:
                self._write(path, SAVED_FIELDS, out, "utf-8", "\n")
            else:
                path.unlink(missing_ok=True)
        return report + [f"saved to {self.languages / language / self.game}"]

    @staticmethod
    def _write(path, fields, rows, encoding="utf-8-sig", end="\r\n"):
        path.parent.mkdir(parents=True, exist_ok=True)
        with open(path, "w", encoding=encoding, newline="") as fh:
            w = csv.DictWriter(fh, fields, lineterminator=end)
            w.writeheader()
            w.writerows(rows)

    @staticmethod
    def _read(path):
        with open(path, encoding="utf-8-sig", newline="") as fh:
            return list(csv.DictReader(fh))

    def _translated(self, f, texts, errors):
        """{offset: new bytes} from the CSV, with every rule checked."""
        path, out = self.csvdir / f"{self.key(f)}.csv", {}
        if not path.exists():
            return out
        by_id = {f"{t.offset:06x}": t for t in texts}
        for n, r in enumerate(self._read(path), 2):
            if not r["translation"]:
                continue
            where, t = f"{path.name} line {n} ({r['id']})", by_id.get(r["id"])
            if t is None or t.text != r["original"]:
                errors.append(f"{where}: id/original changed; only edit translation and notes")
                continue
            try:
                text = r["translation"]
                if "wrap" in f:
                    text = wrap(text, f["wrap"])
                    rows = text.count("\\n") + 1
                    if rows > f.get("rows", rows):
                        errors.append(f"{where}: takes {rows} rows, the text box holds {f['rows']}")
                        continue
                raw = tags.encode(text, self.charmap)
            except tags.TextError as e:
                errors.append(f"{where}: {e}")
                continue
            if f.get("even") and len(raw) & 1 and (t.refs or len(raw) < t.room == len(t.raw)):
                raw += b" "
            a, b = tags.signature(t.text), tags.signature(r["translation"])
            if a != b:
                errors.append(f"{where}: placeholders must stay in the same order: {a} but got {b}")
            elif tags.variables(r["translation"]) - tags.variables(t.text):
                extra = sorted(tags.variables(r["translation"]) - tags.variables(t.text))
                errors.append(f"{where}: {', '.join(extra)} is not in the original line")
            elif not t.refs and len(raw) > t.room:
                errors.append(f"{where}: {len(raw)} bytes, only {t.room} fit")
            else:
                out[t.offset] = raw
        return out

    def _window(self, errors):
        """[(original, translation)] of window.csv: title, menus and dialogs of the game's window."""
        path, out = self.csvdir / "window.csv", []
        if not path.exists():
            return out
        for n, r in enumerate(self._read(path), 2):
            a, b = (r[k].replace("\\n", "\n") for k in ("original", "translation"))
            if not b:
                continue
            if a.count("%d") != b.count("%d") or a.count("%") != b.count("%"):
                errors.append(f"{path.name} line {n}: %d must stay, and no other % is possible")
            elif max(len(a), len(b)) > 200:
                errors.append(f"{path.name} line {n}: longer than 200 characters")
            else:
                out.append((a, b))
        return out

    def build(self):
        """Returns (translation.dat bytes or None, errors, per-file report)."""
        errors, report, disks, archives = [], [], {}, {}
        for f in self.cfg["file"]:
            box, texts = self._texts(f)
            new = self._translated(f, texts, errors)
            if not new:
                continue
            data, free, short = box.insert(texts, new)
            report.append(f"{self.key(f)}: {len(new)}/{len(texts)} translated, {free} spare bytes")
            if short:
                errors.append(f"{self.key(f)}: translations are {short} bytes too long in total; shorten some lines")
            elif "entry" in f:
                archives.setdefault((f["disk"], f["name"]), {})[f["entry"]] = data
            else:
                disks.setdefault(f["disk"], {})[f["name"]] = data
        for (d, name), changes in archives.items():
            disks.setdefault(d, {})[name] = repack(Archive(self.disk(d).read(name)), changes)
        window = self._window(errors)
        if window:
            report.append(f"window: {len(window)} texts translated")
        pairs = []
        for d, files in sorted(disks.items()):
            old = bytes(self.disk(d).img.data)
            disk = Disk(old)
            for name, data in files.items():
                try:
                    disk.write(name, data)
                except ValueError as e:
                    errors.append(str(e))
            pairs.append((old, bytes(disk.img.data)))
        if errors:
            return None, errors, report
        glyphs = [(code[0], *font.glyph(ch)) for ch, code in self.charmap.items()]
        return patch.build(pairs, glyphs, window), errors, report
