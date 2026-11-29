#!/usr/bin/env python3
"""Install Xbox 360 Rock Band DLC packages (STFS LIVE/CON) into an rb3-app
content store.

    rb3_dlc_import.py install <content_dir> <package>... [--extract] [--copy]
                              [--verify-data] [--force]
    rb3_dlc_import.py list    <content_dir>
    rb3_dlc_import.py remove  <content_dir> <name>...

<content_dir> is what rb3-app reads as $RB3_CONTENT_DIR. Each package lands
as a marketplace package (device 1, content type 2):

    <content_dir>/00000001/00000002/<name>.xcontent   XCONTENT_DATA sidecar
    <content_dir>/00000001/00000002/<name>/            the mounted root

Two layouts for the mounted root:

  packed (default)  the root holds `package` (a symlink to the STFS file, or a
                    copy with --copy), `.rb3-index` (sqlite3: every file's
                    byte spans inside the container, read by
                    native/src/rb3_app_packed_content.cpp), the directory
                    skeleton, and the `*.dta` files extracted (FileEnumerate
                    lists real directory entries, so songs/songs.dta must be
                    on disk). Every other file is read straight out of the
                    container: no extraction, ~no extra disk.
  --extract         every file extracted (works with any rb3-app build).

The package's title id does not matter to the store: RB1 (45410829), RB2
(45410869) and RB3 (45410914) marketplace packages all install the same way.
Only content type 2 (marketplace) is accepted; a saved game (type 1, e.g. an
RB1/RB2 export disc key) is refused, see HANDOFF notes.

The source package is opened read-only and never modified. The hash tree
(top/L2/L1/L0 tables) is always verified; --verify-data also hashes every
data block (reads the whole package), and the extracted *.dta blocks are
always verified.
"""

from __future__ import annotations

import argparse
import os
import shutil
import sqlite3
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from stfs import BLOCK, HashError, Package, StfsError  # noqa: E402

DEVICE_ID = 1
CONTENT_TYPE = 2
FILENAME_LEN = 42       # XCONTENT_MAX_FILENAME_LENGTH
DISPLAY_LEN = 128       # XCONTENT_MAX_DISPLAYNAME_LENGTH
# Native XCONTENT_DATA (src/xdk/xapilibi/xbase.h) on an LP64 host with a
# 4-byte wchar_t: DeviceID, dwContentType, WCHAR[128], CHAR[42], 2 pad = 564.
SIDECAR_SIZE = 564
SAVED_GAME = 1


def sidecar_bytes(name: str, display: str, content_type: int = CONTENT_TYPE) -> bytes:
    disp = display[: DISPLAY_LEN - 1].encode("utf-32-le")
    disp = disp + b"\x00" * (DISPLAY_LEN * 4 - len(disp))
    fn = name.encode("ascii")
    fn = fn + b"\x00" * (FILENAME_LEN - len(fn))
    out = struct.pack("<II", DEVICE_ID, content_type) + disp + fn
    return out + b"\x00" * (SIDECAR_SIZE - len(out))


def store_dir(content_dir: str, content_type: int = CONTENT_TYPE) -> str:
    return os.path.join(content_dir, f"{DEVICE_ID:08X}", f"{content_type:08X}")


def package_name(path: str) -> str:
    name = os.path.basename(path.rstrip("/"))
    if (not name or len(name) > FILENAME_LEN or name in (".", "..")
            or any(c in name for c in "/\\:") or not name.isascii()):
        raise StfsError(f"{path}: file name {name!r} cannot be an XCONTENT szFileName "
                        f"(ASCII, at most {FILENAME_LEN} chars, no / \\ :)")
    return name


def file_spans(p: Package, e) -> list[tuple[int, int]]:
    """(physical offset, length) runs of a file's bytes inside the container."""
    runs: list[tuple[int, int]] = []
    left = e.size
    for blk in p.file_blocks(e):
        off = p.offset(p.real_data_block(blk))
        n = min(BLOCK, left)
        left -= n
        if runs and runs[-1][0] + runs[-1][1] == off:
            runs[-1] = (runs[-1][0], runs[-1][1] + n)
        else:
            runs.append((off, n))
    return runs


def safe_rel(rel: str) -> str:
    if rel.startswith("/") or ".." in rel.split("/") or "\\" in rel:
        raise StfsError(f"refusing unsafe path {rel!r}")
    return rel


def write_index(root: str, p: Package, source_rel: str) -> int:
    tmp = os.path.join(root, ".rb3-index.tmp")
    if os.path.exists(tmp):
        os.unlink(tmp)
    db = sqlite3.connect(tmp)
    db.execute("CREATE TABLE source(path TEXT NOT NULL, bytes INTEGER NOT NULL, hash BLOB NOT NULL)")
    db.execute("CREATE TABLE files(name TEXT PRIMARY KEY COLLATE NOCASE, size INTEGER NOT NULL,"
               " spans BLOB NOT NULL)")
    db.execute("INSERT INTO source VALUES (?,?,?)",
               (source_rel, os.path.getsize(p.path), p.top_hash))
    n = 0
    for e in p.entries():
        if e.directory:
            continue
        rel = safe_rel(p.path_of(e))
        spans = b"".join(struct.pack("<QI", off, ln) for off, ln in file_spans(p, e))
        db.execute("INSERT INTO files VALUES (?,?,?)", (rel, e.size, spans))
        n += 1
    db.commit()
    db.close()
    os.replace(tmp, os.path.join(root, ".rb3-index"))
    return n


def install_one(content_dir: str, src: str, extract: bool, copy: bool, verify_data: bool,
                force: bool, saved_game: bool = False) -> int:
    p = Package(src)
    name = package_name(src)
    if p.content_type == SAVED_GAME and saved_game:
        pass
    elif p.content_type == SAVED_GAME:
        raise StfsError(f"{src}: content type 1 is a saved game (e.g. an RB1 export disc "
                        f"key); pass --saved-game to install it beside the profile saves")
    elif p.content_type != CONTENT_TYPE:
        raise StfsError(f"{src}: content type {p.content_type:#x} is not a marketplace "
                        f"package (2)")
    bad = p.verify_tree()
    if bad:
        raise HashError(f"{src}: hash tree failed: {', '.join(bad[:5])}")
    if verify_data:
        for e in p.entries():
            if not e.directory:
                for blk in p.file_blocks(e):
                    if not p.verify_block(blk):
                        raise HashError(f"{src}: {p.path_of(e)} data block {blk} fails SHA-1")
    base = store_dir(content_dir, p.content_type)
    if name in ("band3", "globaloptions", "songcache"):
        raise StfsError(f"{name} would replace a profile save")
    root = os.path.join(base, name)
    sidecar = root + ".xcontent"
    if os.path.lexists(root) or os.path.lexists(sidecar):
        if not force:
            raise StfsError(f"{root} already installed (use --force to replace)")
        remove_one(content_dir, name, p.content_type)
    os.makedirs(root)
    files = [e for e in p.entries() if not e.directory]
    for e in p.entries():
        if e.directory:
            os.makedirs(os.path.join(root, safe_rel(p.path_of(e))), exist_ok=True)
    n_written = 0
    for e in files:
        rel = safe_rel(p.path_of(e))
        if not extract and not rel.lower().endswith(".dta"):
            continue
        dest = os.path.join(root, rel)
        os.makedirs(os.path.dirname(dest), exist_ok=True)
        with open(dest, "wb") as f:
            f.write(p.read_file(e, verify=True))
        n_written += 1
    mode = "extracted"
    if not extract:
        link = os.path.join(root, "package")
        if copy:
            shutil.copyfile(p.path, link)
        else:
            os.symlink(os.path.abspath(p.path), link)
        write_index(root, p, "package")
        mode = f"packed ({'copy' if copy else 'symlink -> ' + os.path.abspath(p.path)})"
    # The sidecar last: the enumerator only lists a package whose sidecar
    # names an existing directory, so a half-written install stays invisible.
    with open(sidecar + ".tmp", "wb") as f:
        f.write(sidecar_bytes(name, p.display_name or name, p.content_type))
    os.replace(sidecar + ".tmp", sidecar)
    songs = sum(1 for e in p.entries() if e.directory and p.path_of(e).count("/") == 1
                and p.path_of(e).startswith("songs/"))
    print(f"installed {name}: title {p.title_id:08X} '{p.display_name}', {len(files)} files, "
          f"~{songs} song dirs, {n_written} written, {mode}", flush=True)
    return 0


def remove_one(content_dir: str, name: str, content_type: int = CONTENT_TYPE) -> None:
    package_name(name)
    root = os.path.join(store_dir(content_dir, content_type), name)
    for side in (root + ".xcontent", root + ".xcontent.tmp"):
        if os.path.lexists(side):
            os.unlink(side)
    if os.path.lexists(root):
        if os.path.islink(root):
            os.unlink(root)
        else:
            shutil.rmtree(root)   # never follows the `package` symlink


def cmd_list(content_dir: str) -> int:
    for ctype in (CONTENT_TYPE, SAVED_GAME):
        base = store_dir(content_dir, ctype)
        if os.path.isdir(base):
            list_dir(base, ctype)
    return 0


def list_dir(base: str, ctype: int) -> None:
    for ent in sorted(os.listdir(base)):
        if not ent.endswith(".xcontent"):
            continue
        name = ent[:-len(".xcontent")]
        if ctype == SAVED_GAME and name in ("band3", "globaloptions", "songcache"):
            continue
        root = os.path.join(base, name)
        kind = "missing-dir"
        if os.path.isdir(root):
            idx = os.path.join(root, ".rb3-index")
            if os.path.exists(idx):
                db = sqlite3.connect(f"file:{idx}?mode=ro", uri=True)
                n = db.execute("SELECT count(*) FROM files").fetchone()[0]
                src = db.execute("SELECT path FROM source").fetchone()[0]
                db.close()
                target = os.path.realpath(os.path.join(root, src))
                ok = "ok" if os.path.exists(target) else "SOURCE MISSING"
                kind = f"packed, {n} files, {src} -> {target} [{ok}]"
            else:
                kind = "extracted"
        print(f"{ctype:08X}/{name}: {kind}")


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    sub = ap.add_subparsers(dest="cmd", required=True)
    a_in = sub.add_parser("install")
    a_in.add_argument("content_dir")
    a_in.add_argument("packages", nargs="+")
    a_in.add_argument("--extract", action="store_true", help="extract every file")
    a_in.add_argument("--copy", action="store_true",
                      help="packed mode: copy the container instead of symlinking it")
    a_in.add_argument("--verify-data", action="store_true", help="hash every data block")
    a_in.add_argument("--force", action="store_true", help="replace an installed package")
    a_in.add_argument("--saved-game", action="store_true",
                      help="also accept content type 1 (installs under 00000001/00000001)")
    a_ls = sub.add_parser("list")
    a_ls.add_argument("content_dir")
    a_rm = sub.add_parser("remove")
    a_rm.add_argument("content_dir")
    a_rm.add_argument("names", nargs="+")
    a = ap.parse_args(argv)
    if a.cmd == "list":
        return cmd_list(a.content_dir)
    if a.cmd == "remove":
        for n in a.names:
            remove_one(a.content_dir, n)
        return 0
    rc = 0
    for src in a.packages:
        try:
            install_one(a.content_dir, src, a.extract, a.copy, a.verify_data, a.force,
                        a.saved_game)
        except HashError as exc:
            print(f"rb3_dlc_import: {exc}", file=sys.stderr)
            rc = 3
        except (StfsError, OSError) as exc:
            print(f"rb3_dlc_import: {exc}", file=sys.stderr)
            rc = rc or 2
    return rc


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
