#!/usr/bin/env python3
"""rb3-xenon web dev server (rb3x-web, 2026-12-12). Loopback only.

Serves the rb3-app web build and the game data READ-ONLY, so the wasm can read
the retail .ark archives by HTTP Range instead of loading 5.5 GB into memory.

  /                      page (native/web/index.html, rb3x_pre.js)
  /build/<f>             the build dir (rb3-app.js, rb3-app.wasm, audio-worklet.js)
  /data/<mount>/<path>   a data root, Range-capable (206), e.g. /data/disc/gen/main_xbox_3.ark
  /zdata/<mount>/<path>?o=&n=  that byte range as a whole gzip-encoded 200 (the ark reader's chunks)
  /api/manifest          JSON {mount: [[relpath, size, mtime], ...]} of every data root
  /api/version           JSON {version, wasm_bytes, debug_wasm_bytes}: the release build's cache-bust
                         token and the decoded wasm sizes (loading progress)

Caching (slice 6, rb3's policy plus the data): /release/* and /data/* with a ?v= token are
`immutable` for a year (index.html stamps release URLs with /api/version, rb3x_pre.js stamps
data URLs with the file's mtime from the manifest, so a rebuilt or replaced file is a new URL);
/debug/* and /api/version are no-store; everything else (page, pre-js, worklet, manifest,
unstamped URLs) is `no-cache` with an ETag, so a reload revalidates with a 304.

Mounts (defaults are where the native rb3-app reads them on the owner's box):
  disc = --disc (the Xbox disc tree, holds gen/main_xbox.hdr + main_xbox_N.ark)
  tu5  = --tu   (the TU5 package, gen/patch_xbox.hdr + patch_xbox_0.ark)

The game data is copyrighted: this server refuses to bind anything but a
loopback address. Behind a reverse proxy (nginx at /rb3/xenon/: rb3x-web.service and
rb3-xenon.nginx.conf next to this file) every peer is loopback, so a request that carries the
proxy's X-Real-IP (or X-Forwarded-For) is also checked against --allow
(default: loopback + the tailnet 100.64.0.0/10) and refused with 403 otherwise.
Every URL the page and the wasm use is relative, so it runs under a sub-path.
"""
import argparse, http.server, ipaddress, json, os, re, socketserver, sys, urllib.parse, zlib

HERE = os.path.dirname(os.path.abspath(__file__))
MOUNTS = {}
BUILD = None
ALLOW = []  # networks a proxied client (X-Real-IP / X-Forwarded-For) must be in
TYPES = {'.html': 'text/html; charset=utf-8', '.js': 'text/javascript', '.wasm': 'application/wasm',
         '.json': 'application/json', '.png': 'image/png', '.map': 'application/json'}


def manifest():
    out = {}
    for name, root in MOUNTS.items():
        files = []
        for d, _, fs in os.walk(root, followlinks=True):
            for f in fs:
                p = os.path.join(d, f)
                try:
                    st = os.stat(p)
                    files.append([os.path.relpath(p, root), st.st_size, int(st.st_mtime)])
                except OSError:
                    pass
        files.sort()
        out[name] = files
    return out


def safe_join(root, rel):
    p = os.path.realpath(os.path.join(root, rel))
    r = os.path.realpath(root)
    return p if p == r or p.startswith(r + os.sep) else None


def build_version():
    # Opaque token: changes whenever the deployed release js or wasm changes.
    parts = []
    for f in ('rb3-app.js', 'rb3-app.wasm'):
        for cand in (os.path.join(BUILD, 'release', f), os.path.join(BUILD, f)):
            if os.path.isfile(cand):
                st = os.stat(cand)
                parts.append('%x%x' % (st.st_mtime_ns // 1000000, st.st_size))
                break
    return '-'.join(parts) or 'nobuild'


def version_info():
    # The decoded wasm sizes let the page's loading overlay show download progress as a
    # fraction (the body arrives br/gzip-encoded, so Content-Length is not that size).
    info = {'version': build_version()}
    for key, sub in (('wasm_bytes', 'release'), ('debug_wasm_bytes', 'debug')):
        f = os.path.join(BUILD, sub, 'rb3-app.wasm')
        if os.path.isfile(f):
            info[key] = os.path.getsize(f)
    return info


def current_token(path):
    """The ?v= token that names what this path serves now, or None (rb3x-web10).

    /release/*: the build token (build_version, what /api/version gives index.html);
    /data/ and /zdata/: the file's whole-second mtime, which rb3x_pre.js takes from the
    manifest."""
    if path.startswith('/release/'):
        return build_version()
    m = re.match(r'^/z?data/([^/]+)/(.+)$', path)
    if m and m.group(1) in MOUNTS:
        p = safe_join(MOUNTS[m.group(1)], m.group(2))
        try:
            return str(int(os.stat(p).st_mtime)) if p else None
        except OSError:
            return None
    return None


def cache_control(path, query):
    v = urllib.parse.parse_qs(query).get('v')
    if path.startswith('/debug/') or path == '/api/version':
        return 'no-store'
    if v and v[0] == current_token(path):
        # The URL names the content (build token / file mtime): never revalidate. Only
        # the CURRENT token: any other ?v= (an old build's, a typo, ?v=bogus) used to be
        # cached for a year too, under a URL that would then never change again.
        return 'public, max-age=31536000, immutable'
    return 'no-cache'



def page_file(name):
    """A page file from the DEPLOYED build dir when build.sh put one there, else
    from this source tree (a dev server pointed at a bare build dir). The page
    must come from the build: served from the git tree, a merge into the checkout
    changed the live page under an old build and an old server process (2026-12-12:
    two 404s per load until the rebuild)."""
    deployed = os.path.join(BUILD, name)
    return deployed if os.path.isfile(deployed) else os.path.join(HERE, name)

class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'

    def end_headers(self):
        # Cross-origin isolation: the engine's AudioWorklet ring is a
        # SharedArrayBuffer, which a page only gets with COOP + COEP.
        self.send_header('Cross-Origin-Opener-Policy', 'same-origin')
        self.send_header('Cross-Origin-Embedder-Policy', 'require-corp')
        super().end_headers()

    def log_message(self, fmt, *args):
        if os.environ.get('RB3X_SERVER_QUIET') != '1':
            sys.stderr.write('%s\n' % (fmt % args))

    def send_bytes(self, code, body, ctype, cache='no-store'):
        self.send_response(code)
        self.send_header('Content-Type', ctype)
        self.send_header('Content-Length', str(len(body)))
        self.send_header('Cache-Control', cache)
        self.end_headers()
        if self.command != 'HEAD':
            self.wfile.write(body)

    def do_HEAD(self):
        self.do_GET()

    def client_allowed(self):
        # The bind is loopback-only, so the TCP peer is this box. A proxy in
        # front (nginx) names the real client; refuse anyone outside ALLOW.
        fwd = self.headers.get('X-Real-IP') or self.headers.get('X-Forwarded-For')
        if not fwd:
            return True
        try:
            ip = ipaddress.ip_address(fwd.split(',')[0].strip())
        except ValueError:
            return False
        return any(ip in net for net in ALLOW)

    def do_GET(self):
        if not self.client_allowed():
            return self.send_bytes(403, b'forbidden', 'text/plain')
        split = urllib.parse.urlsplit(self.path)
        path = urllib.parse.unquote(split.path)
        self.cache = cache_control(path, split.query)
        if path == '/api/manifest':
            return self.send_bytes(200, json.dumps(manifest()).encode(), 'application/json', 'no-cache')
        if path == '/api/version':
            return self.send_bytes(200, json.dumps(version_info()).encode(), 'application/json')
        if path in ('/', '/index.html'):
            return self.send_file(page_file('index.html'))
        if path in ('/rb3x_pre.js', '/guitar-webusb.js'):
            return self.send_file(page_file(path[1:]))
        if path == '/audio-worklet.js':  # the engine loads it relative to the page
            return self.send_file(os.path.join(BUILD, 'audio-worklet.js'))
        for pre in ('/release/', '/debug/'):  # index.html asks release/ or debug/
            if path.startswith(pre):
                # --build native/web/build (scripts/web/build.sh's deploy dir) has
                # release/ and debug/; a bare emcc build dir serves both names.
                sub = pre.strip('/')
                rest = path[len(pre):]
                path = '/build/' + (sub + '/' + rest if os.path.isdir(os.path.join(BUILD, sub)) else rest)
                break
        if path.startswith('/build/'):
            p = safe_join(BUILD, path[len('/build/'):])
            return self.send_file(p, precompressed=True) if p else self.send_bytes(403, b'no', 'text/plain')
        m = re.match(r'^/zdata/([^/]+)/(.+)$', path)
        if m and m.group(1) in MOUNTS:
            # A byte range as a whole gzip-encoded 200 (?o=<offset>&n=<length>): the ark
            # reader's 1 MiB chunks shrink ~11% (gzip -6 over the chunks read to the main
            # hub), and a Range response cannot carry a Content-Encoding a browser undoes.
            p = safe_join(MOUNTS[m.group(1)], m.group(2))
            q = urllib.parse.parse_qs(split.query)
            try:
                off, n = int(q['o'][0]), int(q['n'][0])
            except (KeyError, ValueError):
                return self.send_bytes(400, b'need o and n', 'text/plain')
            if not p or not os.path.isfile(p) or off < 0 or not 0 < n <= (16 << 20):
                return self.send_bytes(404, b'not found', 'text/plain')
            with open(p, 'rb') as f:
                f.seek(off)
                body = f.read(n)
            gz = 'gzip' in self.headers.get('Accept-Encoding', '')
            if gz:
                c = zlib.compressobj(6, zlib.DEFLATED, 31)
                body = c.compress(body) + c.flush()
            self.send_response(200)
            self.send_header('Content-Type', 'application/octet-stream')
            self.send_header('Content-Length', str(len(body)))
            self.send_header('Cache-Control', self.cache)
            self.send_header('Vary', 'Accept-Encoding')
            if gz:
                self.send_header('Content-Encoding', 'gzip')
            self.end_headers()
            if self.command != 'HEAD':
                self.wfile.write(body)
            return
        m = re.match(r'^/data/([^/]+)/(.+)$', path)
        if m and m.group(1) in MOUNTS:
            p = safe_join(MOUNTS[m.group(1)], m.group(2))
            return self.send_file(p) if p else self.send_bytes(403, b'no', 'text/plain')
        self.send_bytes(404, b'not found', 'text/plain')

    def send_file(self, p, precompressed=False):
        if not p or not os.path.isfile(p):
            return self.send_bytes(404, b'not found', 'text/plain')
        ctype = TYPES.get(os.path.splitext(p)[1], 'application/octet-stream')
        rng = self.headers.get('Range')
        encoding = None
        if precompressed and not rng:
            # scripts/web/build.sh deploys .br/.gz next to rb3-app.{js,wasm}
            # (10 MB wasm -> 2.3 MB br): worth it off loopback.
            accept = self.headers.get('Accept-Encoding', '')
            for enc, ext in (('br', '.br'), ('gzip', '.gz')):
                if enc in accept and os.path.isfile(p + ext):
                    p, encoding = p + ext, enc
                    break
        st = os.stat(p)
        size = st.st_size
        # Validator: the served file's mtime + size (a .br/.gz variant is its own file).
        etag = '"%x-%x"' % (st.st_mtime_ns // 1000000, size)
        if etag in [t.strip() for t in self.headers.get('If-None-Match', '').split(',')]:
            self.send_response(304)
            self.send_header('ETag', etag)
            self.send_header('Cache-Control', self.cache)
            if encoding or precompressed:
                self.send_header('Vary', 'Accept-Encoding')
            self.end_headers()
            return
        start, end, code = 0, size - 1, 200
        if rng:
            m = re.match(r'bytes=(\d*)-(\d*)$', rng.strip())
            if not m:
                return self.send_bytes(416, b'bad range', 'text/plain')
            if m.group(1):
                start = int(m.group(1))
                end = int(m.group(2)) if m.group(2) else size - 1
            else:  # suffix range
                start = max(0, size - int(m.group(2)))
            end = min(end, size - 1)
            if start > end or start >= size:
                self.send_response(416)
                self.send_header('Content-Range', 'bytes */%d' % size)
                self.send_header('Content-Length', '0')
                self.end_headers()
                return
            code = 206
        n = end - start + 1
        self.send_response(code)
        self.send_header('Content-Type', ctype)
        self.send_header('Content-Length', str(n))
        self.send_header('Accept-Ranges', 'bytes')
        self.send_header('Cache-Control', self.cache)
        self.send_header('ETag', etag)
        self.send_header('Last-Modified', self.date_time_string(int(st.st_mtime)))
        if encoding:
            self.send_header('Content-Encoding', encoding)
        if precompressed:
            self.send_header('Vary', 'Accept-Encoding')
        if code == 206:
            self.send_header('Content-Range', 'bytes %d-%d/%d' % (start, end, size))
        self.end_headers()
        if self.command == 'HEAD':
            return
        with open(p, 'rb') as f:
            f.seek(start)
            left = n
            while left > 0:
                chunk = f.read(min(left, 1 << 20))
                if not chunk:
                    break
                self.wfile.write(chunk)
                left -= len(chunk)


class Server(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True
    allow_reuse_address = True


def main():
    global BUILD
    ap = argparse.ArgumentParser()
    ap.add_argument('--port', type=int, default=8463)
    ap.add_argument('--bind', default='127.0.0.1')
    ap.add_argument('--build', default=os.path.join(HERE, '..', 'build-web'))
    ap.add_argument('--disc', default='/home/free/code/milohax/rb3/orig-assets/xbox-zip')
    ap.add_argument('--tu', default='/home/free/code/milohax/rb3-xenon/orig/45410914/tu5-package')
    ap.add_argument('--allow', default='127.0.0.0/8,::1/128,100.64.0.0/10',
                    help='comma-separated networks a proxied client may come from (default loopback + tailnet)')
    a = ap.parse_args()
    ALLOW[:] = [ipaddress.ip_network(n.strip()) for n in a.allow.split(',') if n.strip()]
    if not ipaddress.ip_address(a.bind).is_loopback:
        sys.exit('refusing to bind %s: the game data may only be served on loopback' % a.bind)
    BUILD = os.path.realpath(a.build)
    MOUNTS['disc'] = os.path.realpath(a.disc)
    if a.tu and a.tu != 'none':
        MOUNTS['tu5'] = os.path.realpath(a.tu)
    print('rb3x web server on http://%s:%d/ build=%s mounts=%s allow=%s' %
          (a.bind, a.port, BUILD, MOUNTS, ','.join(map(str, ALLOW))), flush=True)
    Server((a.bind, a.port), Handler).serve_forever()


if __name__ == '__main__':
    main()
