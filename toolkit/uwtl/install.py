"""Puts the proxy DLL and the translation beside a game's EXE, and takes them away again.

Nothing of the game is modified. Files are only overwritten or deleted if this tool put
them there: their hashes are kept in uwtl_files.json in the same folder.
"""
import hashlib
import json
import shutil
from pathlib import Path

from .project import ROOT, Problem

LIST = "uwtl_files.json"
MADE_BY_PROXY = ("uwtl.log", "uwtl.ini")


def _sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def _owned(folder):
    path = folder / LIST
    return json.loads(path.read_text()) if path.exists() else {}


def _check(cfg, folder):
    exe = folder / cfg["exe"]
    if not exe.is_file():
        raise Problem(f"{exe} not found; give the game's own folder")
    if _sha(exe) != cfg["exe_sha256"]:
        raise Problem(f"{exe.name} is a different version from the one this translation was made for")


def _put(cfg, folder, files):
    """files: {name: source path, or None for an empty file}"""
    _check(cfg, folder)
    owned = _owned(folder)
    for name, src in files.items():
        dst = folder / name
        if src is not None and not src.is_file():
            raise Problem(f"{src} is missing; build it first")
        if dst.exists() and owned.get(name) != _sha(dst):
            raise Problem(f"{dst} already exists and is not ours; move it away first")
    for name, src in files.items():
        dst = folder / name
        shutil.copyfile(src, dst) if src else dst.write_bytes(b"")
        owned[name] = _sha(dst)
        (folder / LIST).write_text(json.dumps(owned, indent=1))
    return list(files)


DLL = ROOT / "proxy" / "build" / "ddraw.dll"


def install(project, folder):
    _remove(folder, ["uwtl_dump.on"])
    return _put(project.cfg, folder, {"ddraw.dll": DLL, "translation.dat": project.work / "translation.dat"})


def install_dump(project, folder):
    return _put(project.cfg, folder, {"ddraw.dll": DLL, "uwtl_dump.on": None})


def collect_dump(project, folder):
    """Move dumped disks into the work folder, once they are all there and readable."""
    from .pc98fs import Disk
    names = project.cfg["disks"]
    found = [folder / f"uwtl_disk{i}.d88" for i in range(len(names))]
    for path in found:
        if not path.exists():
            raise Problem(f"{path} is missing; start the game once in dump mode and look at uwtl.log")
        Disk(path.read_bytes())
    project.work.mkdir(parents=True, exist_ok=True)
    for path, name in zip(found, names):
        shutil.move(path, project.work / name)
    return [str(project.work / n) for n in names]


def _remove(folder, names):
    owned, gone = _owned(folder), []
    for name in names:
        path = folder / name
        if name in owned:
            if path.exists():
                if _sha(path) != owned[name]:
                    raise Problem(f"{path} was changed by something else; not deleting it")
                path.unlink()
                gone.append(name)
            del owned[name]
            (folder / LIST).write_text(json.dumps(owned, indent=1))
    return gone


def uninstall(project, folder):
    if not (folder / LIST).exists():
        raise Problem(f"nothing installed in {folder}")
    gone = _remove(folder, list(_owned(folder)))
    dumps = (f"uwtl_disk{i}.d88" for i in range(len(project.cfg["disks"])))
    for name in (*MADE_BY_PROXY, *dumps, LIST):
        if (folder / name).exists():
            (folder / name).unlink()
            gone.append(name)
    return gone
