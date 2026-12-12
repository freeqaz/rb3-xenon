// rb3-xenon native — mount the real .ark archive.
//
// The engine's ArkFile::Read (src/system/os/ArkFile.cpp, HX_NATIVE branch)
// deliberately delegates the raw byte fetch to this ONE function so the native
// port can bypass BlockMgr's overlapped/async disc pipeline. Everything else in
// the ark stack is real, unmodified engine code:
//
//   Archive::Read        — .hdr open + Rand2 stream decryption + v6 parse
//   ArkHash              — the string heap / hash table
//   Archive::GetFileInfo — the cumulative multi-ark offset walk (u64!)
//   ArkFile              — File subclass, Seek/Tell/Size/Eof
//
// ⚠ Unlike dc3-decomp's native port, we must NOT also define CDRead /
// CDReadExternal / CDReadDone here. rb3-xenon compiles the REAL
// src/system/os/CDReader.cpp natively (it is picked up by the ENGINE_OS glob in
// native/CMakeLists.txt and is not filtered out), so a second definition is a
// duplicate-symbol link error. dc3's CDReader_Native.cpp replaces a file that
// dc3 does not compile; ours would collide. NativeArkRead is the only genuinely
// missing symbol — it is weak-stubbed in native/src/dta_link_stubs.s.
//
// Format facts this relies on (verified against RB3 retail main_xbox.hdr):
//   * archive version 6
//   * every file entry is stored UNCOMPRESSED, so a straight byte copy is correct
//   * no file entry straddles an ark-part boundary, so one pread range suffices
// If a future archive violates either, this function is NOT sufficient on its
// own — Archive::GetFileInfo would still hand us a single (ark, offset) pair and
// the tail of the file would silently be wrong. See the boundary check below.

#include "os/Archive.h"
#include "os/Debug.h"
#include "os/File.h"
#include "utl/Str.h"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

#ifdef __EMSCRIPTEN__
#include <emscripten/em_js.h>
#include <string>
// rb3x-web: the arks are not in the browser. The page (native/web/rb3x_pre.js)
// stages each .ark as a ZERO-LENGTH MEMFS placeholder at the same path the
// native app would open (/disc/gen/main_xbox_N.ark, /tu5/gen/patch_xbox_0.ark),
// and the dev server serves the real file at /data<abs path> with HTTP Range.
// A read suspends main() under JSPI (main is JSPI-exported by the engine's
// milo_engine_apply_web_target_options), so NativeArkRead stays synchronous to
// its caller, exactly as pread is. Chosen over the engine's WebAssetsRangeFetch
// because that one is poll-based (a caller has to come back next frame) and
// takes a `long` offset, 32-bit on wasm32 (the largest part, main_xbox_8.ark,
// is 1.97 GB, just under that; a Deluxe or DLC ark need not be). Bytes are cached JS-side in 1 MiB chunks (LRU, 96 MiB): the
// engine reads many small pieces of the same region (hdr walks, milo blocks).
// rb3x-web slice 4: (1) READAHEAD. A sequential stream (the song's mogg) used to
// block a frame on every new MiB: the read suspends main, PumpAudio is not
// called while it waits, and the audio ring drains (the song clock lost up to
// ~10% in such windows). After each read the next RB3_WEB_ARK_READAHEAD chunks
// (default 0 = off) are fetched without awaiting; a later read of a chunk
// already in flight awaits that request instead of issuing a second one.
// OPT-IN: over three song walks the song clock read 0.9907 and 0.9750 with 2
// chunks vs 0.9762 without, i.e. no established gain, for ~60% more bytes.
// (2) A read that waited >= 40 ms logs one `rb3xArkFetch: slow read` line.
EM_ASYNC_JS(int, rb3xArkFetch, (const char *urlC, double offset, int length, void *dst), {
    var url = UTF8ToString(urlC);
    var st = Module.__rb3xArk || (Module.__rb3xArk = { lru: new Map(), pend: new Map(), reqs: 0, bytes: 0, waits: 0, waitMs: 0, ra: 0, raHits: 0,
                                                      pcHits: 0, pcBytes: 0, pcPuts: 0, pcPending: 0, pcEvicted: 0, files: {} });
    var envOr = function (n, d) { return (typeof ENV !== 'undefined' && ENV[n] !== undefined) ? ENV[n] : d; };
    if (st.raN === undefined) st.raN = Math.max(0, parseInt(envOr('RB3_WEB_ARK_READAHEAD', '0'), 10) || 0);
    // Chunk size (RB3_WEB_ARK_CHUNK_KB, default 256: to the main hub 1 MiB chunks fetched 141 MiB
    // to read 101.5, 256 KiB chunks 113 MiB in 2.9x the requests, slice 6) and the gzip route (RB3_WEB_ARK_GZIP, default
    // 1: chunks come from zdata/... as gzip-encoded 200s, else plain Range requests to data/...).
    if (st.C === undefined) {
        st.C = Math.max(64, parseInt(envOr('RB3_WEB_ARK_CHUNK_KB', '256'), 10) || 256) * 1024;
        st.gz = envOr('RB3_WEB_ARK_GZIP', '1') !== '0';
    }
    var C = st.C, MAXCHUNKS = Math.floor(96 * 1048576 / C);
    if (st.pc === undefined) {
        // Persistent chunk cache (slice 6): every 1 MiB chunk fetched is also put in the
        // Cache API store 'rb3x-ark-v1', keyed by the file's manifest-stamped URL + chunk,
        // so a later visit reads it from disk instead of the network. RB3_WEB_ARK_CACHE_MB
        // caps it (default 2048; 0 = off, the HTTP cache then holds the stamped Range
        // responses as best it can). Oldest-inserted chunks are evicted first.
        st.pcCap = Math.max(0, parseInt(envOr('RB3_WEB_ARK_CACHE_MB', '2048'), 10) || 0);
        st.pc = (st.pcCap > 0 && typeof caches !== 'undefined') ? caches.open('rb3x-ark-v1').then(function (cache) {
            return cache.keys().then(function (ks) { st.pcKeys = ks.map(function (r) { return r.url; }); st.pcStart = st.pcKeys.length; return cache; });
        }).catch(function (e) { console.warn('rb3xArkFetch: no persistent cache: ' + e); return null; }) : Promise.resolve(null);
    }
    var pc = await st.pc;
    var ver = (Module.__rb3xVer && Module.__rb3xVer[url]) || '';
    var fsize = (Module.__rb3xSize && Module.__rb3xSize[url]) || 0;
    var vurl = ver ? url + '?v=' + ver : url;
    var fst = st.files[url] || (st.files[url] = { net: [], pc: 0, used: {} });
    var c0 = Math.floor(offset / C), c1 = Math.floor((offset + length - 1) / C);
    var key = function (c) { return url + '#' + c; };
    var pkey = function (c) { return new URL(vurl + (ver ? '&' : '?') + 'c=' + c + '&cs=' + C, location.href).href; };
    var chunkLen = function (c) { return fsize ? Math.min(C, fsize - c * C) : -1; };
    var persist = function (c, piece) {
        if (!pc || chunkLen(c) !== piece.length) return;
        var k = pkey(c);
        st.pcPending++;
        pc.put(k, new Response(piece.slice())).then(function () {
            st.pcPuts++; st.pcKeys.push(k);
            while (st.pcKeys.length > st.pcCap * 1048576 / C) { st.pcEvicted++; pc.delete(st.pcKeys.shift()); }
        }).catch(function (e) { if (!st.pcWarned) { st.pcWarned = 1; console.warn('rb3xArkFetch: cache put failed: ' + e); } })
          .finally(function () { st.pcPending--; });
    };
    var put = function (k, piece) {
        st.lru.set(k, piece);
        while (st.lru.size > MAXCHUNKS) st.lru.delete(st.lru.keys().next().value);
    };
    // One Range request for chunks [a, b]; resolves to the bytes, fills the LRU.
    var fetchRun = function (a, b) {
        var from = a * C, to = (b + 1) * C - 1;
        // With the persistent cache on, keep the bytes out of the HTTP cache (no second copy on disk).
        var z = st.gz && fsize > 0, req; // zdata/<mount>/... ('z' + the data/ URL)
        if (z) {
            if (to >= fsize) to = fsize - 1;
            req = fetch('z' + vurl + (ver ? '&' : '?') + 'o=' + from + '&n=' + (to - from + 1), { cache: pc ? 'no-store' : 'default' });
        } else {
            req = fetch(vurl, { headers: { Range: 'bytes=' + from + '-' + to }, cache: pc ? 'no-store' : 'default' });
        }
        return req.then(function (r) {
            if (r.status !== 206 && r.status !== 200) throw new Error('HTTP ' + r.status);
            return r.arrayBuffer().then(function (ab) {
                var buf = new Uint8Array(ab);
                if (r.status === 200 && !z) buf = buf.subarray(from, to + 1);
                st.reqs++; st.bytes += buf.length;
                for (var k = a; k <= b; k++) {
                    var piece = buf.subarray((k - a) * C, Math.min(buf.length, (k - a + 1) * C));
                    put(key(k), piece); persist(k, piece); fst.net.push(k);
                }
                return buf;
            });
        });
    };
    var startRun = function (a, b) {
        var p = fetchRun(a, b), mine = [];
        for (var k = a; k <= b; k++) {
            (function (kk) {
                var pk = p.then(function (buf) { return buf.subarray((kk - a) * C, Math.min(buf.length, (kk - a + 1) * C)); });
                pk.catch(function () {});
                st.pend.set(key(kk), pk);
                mine.push(pk);
                pk.finally(function () { if (st.pend.get(key(kk)) === pk) st.pend.delete(key(kk)); }).catch(function () {});
            })(k);
        }
        return mine; // per-chunk promises; the pend entries can be gone by the time a caller looks
    };
    var t0 = performance.now(), fetched = 0;
    var have = {};
    for (var c = c0; c <= c1; c++) {
        var b = st.lru.get(key(c));
        if (b) { st.lru.delete(key(c)); st.lru.set(key(c), b); have[c] = b; }
    }
    var c = c0;
    try {
        if (pc) {
            for (c = c0; c <= c1; c++) {
                if (have[c] || st.pend.has(key(c))) continue;
                var hit = await pc.match(pkey(c));
                if (!hit) continue;
                var hb = new Uint8Array(await hit.arrayBuffer());
                if (hb.length !== chunkLen(c)) continue;
                have[c] = hb; put(key(c), hb); st.pcHits++; st.pcBytes += hb.length; fst.pc++;
            }
            c = c0;
        }
        while (c <= c1) {
            if (have[c]) { c++; continue; }
            var pk = st.pend.get(key(c));
            if (pk) { have[c] = await pk; st.raHits++; c++; continue; }
            var e = c;
            while (e + 1 <= c1 && !have[e + 1] && !st.pend.has(key(e + 1))) e++;
            var ps = startRun(c, e);
            for (var k = c; k <= e; k++) have[k] = await ps[k - c];
            fetched += e - c + 1;
            c = e + 1;
        }
    } catch (err) { console.error('rb3xArkFetch: ' + err + ' ' + url); return -1; }
    var waited = performance.now() - t0;
    if (waited >= 1) { st.waits++; st.waitMs += waited; }
    if (waited >= 40) console.warn('rb3xArkFetch: slow read ' + waited.toFixed(1) + ' ms ' + url.split('/').pop() + ' @' + offset + ' +' + length + ' (' + fetched + ' chunk(s) fetched, ' + (c1 - c0 + 1) + ' spanned)');
    if (st.raN > 0) {
        var a = -1;
        for (var k = c1 + 1; k <= c1 + st.raN + 1; k++) {
            var need = k <= c1 + st.raN && !st.lru.has(key(k)) && !st.pend.has(key(k));
            if (need && a < 0) a = k;
            if (!need && a >= 0) { st.ra += k - a; startRun(a, k - 1); a = -1; }
        }
    }
    var out = 0;
    for (var c = c0; c <= c1; c++) {
        var b = have[c];
        var lo = c === c0 ? offset - c * C : 0;
        var hi = Math.min(b.length, c === c1 ? offset + length - c * C : C);
        if (hi <= lo) break;
        var u = fst.used[c] || (fst.used[c] = new Uint8Array(256)); // 4 KiB pages read, for rb3xArkReport
        for (var pg = lo >> 12; pg <= (hi - 1) >> 12; pg++) u[pg] = 1;
        HEAPU8.set(b.subarray(lo, hi), dst + out);
        out += hi - lo;
    }
    return out;
});
#endif

namespace {
    // Lazily opened, indexed by ark part number. Empty == not yet initialized.
    std::vector<int> gArkFds;
#ifdef __EMSCRIPTEN__
    // Per part: the server URL of a remote (zero-length placeholder) ark, or
    // empty when MEMFS holds the real bytes and pread serves it.
    std::vector<std::string> gArkUrls;
#endif
    bool gArkInitFailed = false;

    void CloseAll() {
        for (size_t i = 0; i < gArkFds.size(); i++) {
            if (gArkFds[i] >= 0) close(gArkFds[i]);
        }
        gArkFds.clear();
    }

    bool ArkFdsInit() {
        if (!gArkFds.empty()) return true;
        if (gArkInitFailed) return false;

        if (!TheArchive) {
            MILO_LOG("NativeArkRead: TheArchive is null — ArchiveInit()/"
                     "NativeArchiveInit() has not run\n");
            gArkInitFailed = true;
            return false;
        }

        int numArks = TheArchive->NumArkFiles();
        if (numArks <= 0) {
            MILO_LOG("NativeArkRead: archive reports %d ark files\n", numArks);
            gArkInitFailed = true;
            return false;
        }

        gArkFds.assign((size_t)numArks, -1);
        for (int i = 0; i < numArks; i++) {
            const char *arkFileName = TheArchive->GetArkfileName(i);
            String fullPath;
            // Route through the engine's path qualifier so the native data-dir
            // prefix (File_Native.cpp's gNativeDataDir) is applied exactly as it
            // is for every other file open.
            FileQualifiedFilename(fullPath, arkFileName);
            int fd = open(fullPath.c_str(), O_RDONLY);
            if (fd < 0) {
                MILO_LOG(
                    "NativeArkRead: failed to open ark part %d '%s': %s\n", i,
                    fullPath.c_str(), strerror(errno)
                );
                CloseAll();
                gArkInitFailed = true;
                return false;
            }
            gArkFds[i] = fd;
#ifdef __EMSCRIPTEN__
            gArkUrls.resize((size_t)numArks);
            struct stat st;
            if (fstat(fd, &st) == 0 && st.st_size == 0) {
                std::string abs = fullPath.c_str();
                if (abs.empty() || abs[0] != '/') {
                    char cwd[512];
                    if (getcwd(cwd, sizeof(cwd))) abs = std::string(cwd) + "/" + abs;
                }
                gArkUrls[i] = "data" + abs; // relative to the page, so the app can sit under a sub-path
                MILO_LOG("NativeArkRead: ark part %d '%s' is remote: %s\n", i,
                         fullPath.c_str(), gArkUrls[i].c_str());
            }
#endif
        }
        return true;
    }
}

// Read `bytes` bytes at `byteOffset` (an offset WITHIN ark part `arkFile` —
// Archive::GetFileInfo has already subtracted the cumulative size of the
// preceding parts). Returns false on any short read; the caller (ArkFile::Read)
// latches mFail, so a silent truncation cannot masquerade as success.
bool NativeArkRead(int arkFile, long long byteOffset, void *buffer, int bytes) {
    if (bytes < 0 || !buffer) return false;
    if (bytes == 0) return true;
    if (byteOffset < 0) return false;
    if (!ArkFdsInit()) return false;

    if (arkFile < 0 || arkFile >= (int)gArkFds.size()) {
        MILO_LOG("NativeArkRead: ark index %d out of range (%d parts)\n", arkFile,
                 (int)gArkFds.size());
        return false;
    }
    int fd = gArkFds[arkFile];
    if (fd < 0) return false;
#ifdef __EMSCRIPTEN__
    if (arkFile < (int)gArkUrls.size() && !gArkUrls[arkFile].empty()) {
        int got = rb3xArkFetch(gArkUrls[arkFile].c_str(), (double)byteOffset, bytes, buffer);
        if (got != bytes) {
            MILO_LOG("NativeArkRead: remote read ark=%d off=%lld want=%d got=%d (%s)\n",
                     arkFile, byteOffset, bytes, got, gArkUrls[arkFile].c_str());
            return false;
        }
        return true;
    }
#endif

    // pread, not lseek+read: no shared file-position state, so this stays correct
    // if the engine ever reads two ArkFiles in the same part concurrently.
    char *out = (char *)buffer;
    long long pos = byteOffset;
    long long remaining = bytes;
    while (remaining > 0) {
        ssize_t got = pread(fd, out, (size_t)remaining, (off_t)pos);
        if (got < 0) {
            if (errno == EINTR) continue;
            MILO_LOG("NativeArkRead: pread failed ark=%d off=%lld: %s\n", arkFile,
                     pos, strerror(errno));
            return false;
        }
        if (got == 0) {
            // EOF before satisfying the request. Either the entry straddles an
            // ark-part boundary (which this single-range read cannot serve) or
            // the ark file on disk is truncated. Both are real errors, not
            // something to paper over.
            MILO_LOG(
                "NativeArkRead: short read ark=%d off=%lld want=%d missing=%lld"
                " (entry may span an ark boundary, or the .ark is truncated)\n",
                arkFile, byteOffset, bytes, remaining
            );
            return false;
        }
        out += got;
        pos += got;
        remaining -= got;
    }
    return true;
}
