import argparse
import sys
from pathlib import Path

from . import install
from .project import Problem, Project

COMMANDS = {
    "dump": "prepare the game folder to write out its disks on the next start",
    "collect": "fetch the disks written by the game",
    "extract": "create the originals and translations folders from the game's data and the saved language",
    "save": "write your translation to the languages folder, without the game's own text",
    "check": "look for mistakes in the translation",
    "build": "make translation.dat",
    "install": "copy the translation into the game folder",
    "uninstall": "remove everything these tools put into the game folder",
}


def main(argv=None):
    ap = argparse.ArgumentParser(prog="uwtl", description="Fan-translation tools for Uncharted Waters 1 & 2 (Steam)")
    sub = ap.add_subparsers(dest="command", required=True)
    for name, text in COMMANDS.items():
        p = sub.add_parser(name, help=text)
        p.add_argument("game", choices=["uw1", "uw2"])
        if name in ("dump", "collect", "install", "uninstall"):
            p.add_argument("folder", type=Path, help="folder that holds the game's EXE")
        if name == "extract":
            p.add_argument("folder", type=Path, nargs="?", help="folder that holds the game's EXE; needed only once")
            p.add_argument("--reload", action="store_true", help="prefer the saved lines over those in translations")
        if name in ("extract", "save"):
            p.add_argument("--language", help='folder name in languages, such as "en"')
    a = ap.parse_args(argv)
    try:
        p = Project(a.game)
        if a.command == "dump":
            print("added", *install.install_dump(p, a.folder))
            print("Now start the game from Steam, quit at the title, and run: collect")
        elif a.command == "collect":
            print("saved", *install.collect_dump(p, a.folder), sep="\n")
            p.store_exe(a.folder)
        elif a.command == "install":
            print("installed", *install.install(p, a.folder))
        elif a.command == "uninstall":
            print("removed", *install.uninstall(p, a.folder))
        elif a.command == "extract":
            if a.folder:
                p.store_exe(a.folder)
            print(*p.extract(a.language, a.reload), sep="\n")
        elif a.command == "save":
            print(*p.save(a.language), sep="\n")
        else:
            return _build(p, a.command == "build")
        return 0
    except (Problem, OSError) as e:
        print("ERROR", e, file=sys.stderr)
        return 1


def _build(p, write):
    if not any(p.csvdir.glob("*.csv")):
        raise Problem(f"no translation in {p.csvdir}; run extract first")
    data, errors, report = p.build()
    print(*report, sep="\n")
    for e in errors:
        print("ERROR", e, file=sys.stderr)
    if errors:
        return 1
    if write:
        out = p.work / "translation.dat"
        out.write_bytes(data)
        print(f"wrote {out} ({len(data)} bytes)")
    return 0
