#!/usr/bin/env python3
"""Serve Xbox 360 Rock Band DLC packages (STFS LIVE/CON) to rb3-app over HTTP.

    dlc_server.py [--root DIR]... [--bind 127.0.0.1] [--port 8423]
                  [--allow CIDR]... [--prefix /rb3/dlc] [--cache DIR] [--rescan]

The packages are opened read-only and never modified. Each one is decoded on
the server (tools/rb3_dlc/stfs.py), so a client sees plain files:

    GET /catalog.json                    every pack, its files and its songs
    GET /packs/<id>/files/<path>         one file of a pack; Range, ETag,
                                         Last-Modified, HEAD
    GET /health                          "ok"

<id> is the package's file name (also the XCONTENT szFileName rb3-app mounts
it under). Paths are percent-encoded and matched case-insensitively (the 360's
file system ignores case). Every request also answers under --prefix (default
/rb3/dlc), so nginx may proxy with or without stripping it.

A pack is any STFS file under a --root (one level deep, plus the root itself)
whose title is Rock Band 1/2/3 (45410829, 45410869, 45410914) and whose
content type is 2 (marketplace) or 1 (saved game: an RB1/RB2 export disc
key). The parsed index of each package is cached under --cache keyed by its
path, size and mtime, so a restart does not re-read the slow archive disk.

Only clients inside --allow (default: loopback, 192.168.8.0/24, 100.64.0.0/10)
are served; anything else gets 403. Behind nginx the peer is loopback.

The hash tree is NOT verified at scan time (it would seek through every hash
table of a 4 GB package on the cold disk); a file read checks nothing either.
`stfs.py verify <package>` is the offline check.
"""

from __future__ import annotations

import argparse
import email.utils
import gzip
import hashlib
import ipaddress
import json
import os
import re
import sys
import threading
import time
import urllib.parse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from stfs import BLOCK, Package, StfsError  # noqa: E402

INDEX_VERSION = 2
RB_TITLES = {0x45410829: "Rock Band", 0x45410869: "Rock Band 2", 0x45410914: "Rock Band 3"}
DEFAULT_ROOTS = [
    "/srv/torrents/cold-archive/games/arbys/rb3-dlc",
    "/srv/torrents/cold-archive/games/arbys/rb1-dlc",
    "/srv/torrents/cold-archive/games/arbys/rb2",
    "/srv/torrents/cold-archive/games/arbys/rb3-n-dlc",
    "/srv/torrents/cold-archive/games/arbys/rb3-pro",
    "/srv/torrents/cold-archive/games/arbys/rb1-export",
    "/srv/torrents/cold-archive/games/arbys/rb2-export",
]
DEFAULT_ALLOW = ["127.0.0.0/8", "::1/128", "192.168.8.0/24", "100.64.0.0/10"]
MAX_NAME = 42


# --------------------------------------------------------------------------- DTA

_TOKEN = re.compile(rb'\s*(?:;[^\n]*|(\()|(\))|"((?:[^"\\]|\\.)*)"|([^\s()"]+))', re.S)


def parse_songs_dta(data: bytes) -> list[dict]:
    """Top-level (shortname (name "..") (artist "..") ...) entries of a songs.dta."""
    songs = []
    depth = 0
    cur: dict | None = None
    want: str | None = None   # "name"/"artist"/"song_id" awaiting its value at depth 2
    first = False
    pos = 0
    n = len(data)
    while pos < n:
        m = _TOKEN.match(data, pos)
        if not m or m.end() == pos:
            break
        pos = m.end()
        if m.group(1):
            depth += 1
            if depth == 1:
                cur = {"id": None, "name": None, "artist": None}
                first = True
            elif depth == 2:
                want = "?"
            continue
        if m.group(2):
            if depth == 1 and cur is not None and cur["id"]:
                songs.append(cur)
                cur = None
            depth = max(0, depth - 1)
            want = None
            continue
        tok = m.group(3) if m.group(3) is not None else m.group(4)
        if tok is None:
            continue
        text = tok.decode("utf-8", errors="replace")
        if depth == 1 and first and cur is not None:
            cur["id"] = text.strip("'")
            first = False
        elif depth == 2 and cur is not None:
            if want == "?":
                want = text if text in ("name", "artist", "song_id") else None
            elif want:
                if cur.get(want) is None:
                    cur[want] = text
                want = None
    return songs


# ------------------------------------------------------------------------- index

def file_spans(p: Package, e) -> list[list[int]]:
    """[physical offset, length] runs of a file's bytes inside the container."""
    runs: list[list[int]] = []
    left = e.size
    for blk in p.file_blocks(e):
        off = p.offset(p.real_data_block(blk))
        n = min(BLOCK, left)
        left -= n
        if runs and runs[-1][0] + runs[-1][1] == off:
            runs[-1][1] += n
        else:
            runs.append([off, n])
    return runs


def license_mask(p: Package) -> int:
    """The package's unrestricted license records (same rule as rb3_app_packed_content.cpp)."""
    mask = 0
    for i in range(16):
        r = bytes(p.mm[0x22C + i * 16:0x22C + (i + 1) * 16])
        if r[:8] != b"\xff" * 8 or any(r[12:16]):
            continue
        mask |= int.from_bytes(r[8:12], "big")
    return mask


def index_package(path: str) -> dict | None:
    try:
        p = Package(path)
    except (StfsError, OSError, ValueError):
        return None
    if p.title_id not in RB_TITLES or p.content_type not in (1, 2):
        return None
    name = os.path.basename(path)
    if len(name) > MAX_NAME or not name.isascii() or any(c in name for c in "/\\: "):
        print(f"dlc_server: skip {path}: name is not a valid XCONTENT file name", file=sys.stderr)
        return None
    files = []
    songs: list[dict] = []
    for e in p.entries():
        if e.directory:
            continue
        rel = p.path_of(e)
        if rel.startswith("/") or ".." in rel.split("/") or "\\" in rel:
            continue
        # Spans are computed on first request (Library.spans): walking every
        # file's block chain reads each level-0 hash table, ~2 min per 4 GB
        # package on the archive disk; the entries themselves are one read.
        files.append({"path": rel, "size": e.size, "entry": e.index})
        if rel.lower() == "songs/songs.dta":
            try:
                songs = parse_songs_dta(p.read_file(e, verify=False))
            except StfsError:
                songs = []
    st = os.stat(path)
    return {
        "id": name,
        "display_name": p.display_name or name,
        "title_id": f"{p.title_id:08X}",
        "game": RB_TITLES[p.title_id],
        "content_type": p.content_type,
        "size": st.st_size,
        "mtime": int(st.st_mtime),
        "version": p.top_hash.hex(),
        "license_mask": license_mask(p),
        "files": files,
        "songs": songs,
    }


class Library:
    def __init__(self, roots: list[str], cache_dir: str, rescan: bool):
        self.roots = roots
        self.cache_dir = cache_dir
        self.rescan = rescan
        self.packs: dict[str, dict] = {}
        self.paths: dict[str, str] = {}
        self.lookup: dict[str, dict[str, dict]] = {}
        self.catalog_raw = b""
        self.catalog_gz = b""
        self.catalog_etag = ""
        self.catalog_tsv = b""
        self.catalog_tsv_gz = b""
        self._pkgs: dict[str, Package] = {}
        self._spans: dict[tuple[str, str], list[list[int]]] = {}
        self._spans_lock = threading.Lock()

    def spans(self, pid: str, f: dict) -> list[list[int]]:
        key = (pid, f["path"])
        with self._spans_lock:
            got = self._spans.get(key)
            if got is not None:
                return got
            p = self._pkgs.get(pid)
            if p is None:
                p = self._pkgs[pid] = Package(self.paths[pid])
            e = p.entries()[f["entry"]]
            if p.path_of(e) != f["path"] or e.size != f["size"]:
                raise StfsError(f"{pid}: index is stale for {f['path']}")
            got = self._spans[key] = file_spans(p, e)
            return got

    def candidates(self) -> list[str]:
        out = []
        for root in self.roots:
            if not os.path.isdir(root):
                print(f"dlc_server: root {root} missing", file=sys.stderr)
                continue
            for ent in sorted(os.listdir(root)):
                full = os.path.join(root, ent)
                if ent.startswith(".") or not os.path.isfile(full):
                    continue
                try:
                    if os.path.getsize(full) < 0xC000:
                        continue
                    with open(full, "rb") as f:
                        if f.read(4) not in (b"LIVE", b"PIRS", b"CON "):
                            continue
                except OSError:
                    continue
                out.append(full)
        return out

    def cache_path(self, path: str) -> str:
        key = hashlib.sha1(os.path.realpath(path).encode()).hexdigest()[:16]
        return os.path.join(self.cache_dir, f"{os.path.basename(path)}-{key}.json")

    def load(self) -> None:
        os.makedirs(self.cache_dir, exist_ok=True)
        t0 = time.time()
        for path in self.candidates():
            st = os.stat(path)
            cp = self.cache_path(path)
            ent = None
            cached = False
            if not self.rescan and os.path.exists(cp):
                try:
                    with open(cp) as f:
                        c = json.load(f)
                    if (c.get("index_version") == INDEX_VERSION and c.get("bytes") == st.st_size
                            and c.get("mtime_ns") == st.st_mtime_ns):
                        ent = c["pack"]
                        cached = True
                except (OSError, ValueError, KeyError):
                    ent = None
            if not cached:
                t = time.time()
                ent = index_package(path)
                with open(cp + ".tmp", "w") as f:
                    json.dump({"index_version": INDEX_VERSION, "bytes": st.st_size,
                               "mtime_ns": st.st_mtime_ns, "pack": ent}, f)
                os.replace(cp + ".tmp", cp)
                print(f"dlc_server: indexed {path} in {time.time() - t:.1f}s"
                      f"{'' if ent else ' (not a Rock Band pack, skipped)'}", flush=True)
            if not ent:
                continue
            if ent["id"] in self.packs:
                print(f"dlc_server: duplicate pack id {ent['id']} at {path}, skipped", file=sys.stderr)
                continue
            self.packs[ent["id"]] = ent
            self.paths[ent["id"]] = path
            self.lookup[ent["id"]] = {f["path"].lower(): f for f in ent["files"]}
        cat = {"version": 1, "packs": []}
        for pid in sorted(self.packs):
            ent = self.packs[pid]
            cat["packs"].append({
                "id": pid,
                "display_name": ent["display_name"],
                "title_id": ent["title_id"],
                "game": ent["game"],
                "content_type": ent["content_type"],
                "size": ent["size"],
                "version": ent["version"],
                "license_mask": ent["license_mask"],
                "song_count": len(ent["songs"]),
                "songs": [{"id": s["id"], "name": s.get("name"), "artist": s.get("artist")}
                          for s in ent["songs"]],
                "files": [{"path": f["path"], "size": f["size"]} for f in ent["files"]],
            })
        cat["song_count"] = sum(p["song_count"] for p in cat["packs"])
        self.catalog_raw = json.dumps(cat, separators=(",", ":")).encode()
        self.catalog_gz = gzip.compress(self.catalog_raw, 6)
        self.catalog_etag = '"' + hashlib.sha1(self.catalog_raw).hexdigest()[:20] + '"'
        # The line format rb3-app parses (no JSON parser in the native tree):
        #   rb3-dlc-catalog 1
        #   P <id> TAB <content type> TAB <version> TAB <license mask> TAB <bytes> TAB <display name>
        #   F <size> TAB <path>          (the pack's files, after its P line)
        clean = lambda t: str(t).replace("\t", " ").replace("\n", " ").replace("\r", " ")
        lines = ["rb3-dlc-catalog 1"]
        for p in cat["packs"]:
            lines.append(f"P {p['id']}\t{p['content_type']}\t{p['version']}\t{p['license_mask']}"
                         f"\t{p['size']}\t{clean(p['display_name'])}")
            lines.extend(f"F {f['size']}\t{f['path']}" for f in p["files"])
        self.catalog_tsv = ("\n".join(lines) + "\n").encode()
        self.catalog_tsv_gz = gzip.compress(self.catalog_tsv, 6)
        print(f"dlc_server: {len(self.packs)} packs, {cat['song_count']} songs, catalog "
              f"{len(self.catalog_raw)} B ({len(self.catalog_gz)} B gzip), {time.time() - t0:.1f}s",
              flush=True)


_fd_lock = threading.Lock()
_fds: dict[str, int] = {}


def pack_fd(path: str) -> int:
    with _fd_lock:
        fd = _fds.get(path)
        if fd is None:
            fd = os.open(path, os.O_RDONLY | getattr(os, "O_CLOEXEC", 0))
            _fds[path] = fd
        return fd


def read_range(path: str, spans: list[list[int]], start: int, length: int):
    """Yield the bytes [start, start+length) of a file given its container runs."""
    fd = pack_fd(path)
    pos = 0
    end = start + length
    for off, n in spans:
        if pos + n <= start:
            pos += n
            continue
        if pos >= end:
            break
        a = max(start, pos)
        b = min(end, pos + n)
        phys = off + (a - pos)
        while a < b:
            k = min(b - a, 1 << 20)
            data = os.pread(fd, k, phys)
            if not data:
                raise OSError("short read")
            yield data
            a += len(data)
            phys += len(data)
        pos += n


def parse_range(header: str | None, size: int):
    """(start, length) or None for the whole file; 'bad' for an unsatisfiable range."""
    if not header:
        return None
    m = re.fullmatch(r"\s*bytes=(\d*)-(\d*)\s*", header)
    if not m or (not m.group(1) and not m.group(2)):
        return None  # multi-range or junk: serve the whole file (RFC 9110 allows ignoring)
    if m.group(1):
        a = int(m.group(1))
        b = int(m.group(2)) if m.group(2) else size - 1
        if a >= size:
            return "bad"
        b = min(b, size - 1)
        if b < a:
            return "bad"
        return a, b - a + 1
    n = int(m.group(2))
    if n == 0:
        return "bad"
    n = min(n, size)
    return size - n, n


class Handler(BaseHTTPRequestHandler):
    server_version = "rb3-dlc-server/1"
    protocol_version = "HTTP/1.1"
    lib: Library
    allow: list
    prefix: str
    quiet: bool

    def log_message(self, fmt, *args):
        if not self.quiet:
            sys.stderr.write("%s %s\n" % (self.address_string(), fmt % args))

    def allowed(self) -> bool:
        try:
            ip = ipaddress.ip_address(self.client_address[0])
        except ValueError:
            return False
        if ip.version == 6 and ip.ipv4_mapped:
            ip = ip.ipv4_mapped
        return any(ip in net for net in self.allow if net.version == ip.version)

    def send_small(self, code: int, body: bytes, ctype="text/plain; charset=utf-8", head=False):
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        if not head:
            self.wfile.write(body)

    def do_HEAD(self):
        self.handle_get(head=True)

    def do_GET(self):
        self.handle_get(head=False)

    def handle_get(self, head: bool):
        if not self.allowed():
            return self.send_small(403, b"forbidden\n", head=head)
        path = urllib.parse.urlsplit(self.path).path
        if self.prefix and (path == self.prefix or path.startswith(self.prefix + "/")):
            path = path[len(self.prefix):] or "/"
        if path in ("/health", "/healthz"):
            return self.send_small(200, b"ok\n", head=head)
        if path in ("/catalog.json", "/"):
            return self.send_catalog(head)
        if path == "/catalog.tsv":
            return self.send_catalog(head, tsv=True)
        m = re.fullmatch(r"/packs/([^/]+)/files/(.+)", path)
        if not m:
            return self.send_small(404, b"not found\n", head=head)
        pid = urllib.parse.unquote(m.group(1))
        rel = urllib.parse.unquote(m.group(2))
        files = self.lib.lookup.get(pid)
        f = files.get(rel.lower()) if files else None
        if not f:
            return self.send_small(404, b"no such file\n", head=head)
        self.send_file(pid, f, head)

    def send_catalog(self, head: bool, tsv: bool = False):
        lib = self.lib
        if self.headers.get("If-None-Match") == lib.catalog_etag:
            self.send_response(304)
            self.send_header("ETag", lib.catalog_etag)
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        gz = "gzip" in (self.headers.get("Accept-Encoding") or "")
        if tsv:
            body = lib.catalog_tsv_gz if gz else lib.catalog_tsv
        else:
            body = lib.catalog_gz if gz else lib.catalog_raw
        self.send_response(200)
        self.send_header("Content-Type", "text/plain; charset=utf-8" if tsv else "application/json")
        if gz:
            self.send_header("Content-Encoding", "gzip")
        self.send_header("Vary", "Accept-Encoding")
        self.send_header("ETag", lib.catalog_etag)
        self.send_header("Cache-Control", "no-cache")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        if not head:
            self.wfile.write(body)

    def send_file(self, pid: str, f: dict, head: bool):
        pack = self.lib.packs[pid]
        size = f["size"]
        etag = '"' + hashlib.sha1((pack["version"] + "/" + f["path"]).encode()).hexdigest()[:20] + '"'
        last_mod = email.utils.formatdate(pack["mtime"], usegmt=True)
        inm = self.headers.get("If-None-Match")
        if inm and inm == etag:
            self.send_response(304)
            self.send_header("ETag", etag)
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        rng = parse_range(self.headers.get("Range"), size)
        if_range = self.headers.get("If-Range")
        if rng is not None and if_range and if_range != etag and if_range != last_mod:
            rng = None
        if rng == "bad":
            self.send_response(416)
            self.send_header("Content-Range", f"bytes */{size}")
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        start, length = rng if rng else (0, size)
        self.send_response(206 if rng else 200)
        self.send_header("Content-Type", "application/octet-stream")
        self.send_header("Accept-Ranges", "bytes")
        self.send_header("ETag", etag)
        self.send_header("Last-Modified", last_mod)
        self.send_header("Cache-Control", "public, max-age=86400")
        if rng:
            self.send_header("Content-Range", f"bytes {start}-{start + length - 1}/{size}")
        self.send_header("Content-Length", str(length))
        self.end_headers()
        if head or length == 0:
            return
        try:
            spans = self.lib.spans(pid, f)
            for chunk in read_range(self.lib.paths[pid], spans, start, length):
                self.wfile.write(chunk)
        except (BrokenPipeError, ConnectionResetError):
            pass
        except (StfsError, OSError) as exc:
            print(f"dlc_server: {pid}/{f['path']}: {exc}", file=sys.stderr)
            self.close_connection = True


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--root", action="append", help="package directory (repeatable)")
    ap.add_argument("--bind", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=8423)
    ap.add_argument("--allow", action="append", help="client CIDR (repeatable; replaces the default)")
    ap.add_argument("--prefix", default="/rb3/dlc")
    ap.add_argument("--cache", default=os.path.join(
        os.environ.get("XDG_CACHE_HOME") or os.path.expanduser("~/.cache"), "rb3-dlc-server"))
    ap.add_argument("--rescan", action="store_true", help="ignore the cached package index")
    ap.add_argument("--quiet", action="store_true", help="no per-request log lines")
    ap.add_argument("--scan-only", action="store_true", help="index, print the summary, exit")
    a = ap.parse_args(argv)
    lib = Library(a.root or DEFAULT_ROOTS, a.cache, a.rescan)
    lib.load()
    if a.scan_only:
        return 0
    Handler.lib = lib
    Handler.allow = [ipaddress.ip_network(c, strict=False) for c in (a.allow or DEFAULT_ALLOW)]
    Handler.prefix = a.prefix.rstrip("/")
    Handler.quiet = a.quiet
    ThreadingHTTPServer.daemon_threads = True
    srv = ThreadingHTTPServer((a.bind, a.port), Handler)
    print(f"dlc_server: listening on http://{a.bind}:{a.port}/ (prefix {Handler.prefix or '-'}),"
          f" allow {', '.join(str(n) for n in Handler.allow)}", flush=True)
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
