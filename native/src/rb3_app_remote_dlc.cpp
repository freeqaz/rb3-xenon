// Remote DLC packs: Rock Band DLC streamed from tools/rb3_dlc/dlc_server.py
// (macOS and Linux, libcurl).
//
// Opt-in with RB3_DLC_URL (e.g. https://home.freeqaz.com/rb3/dlc/). Unset, no
// function here does anything and no network is touched.
//
// On the first content refresh NativeRemoteDlcSync() fetches <url>catalog.tsv
// and materialises every pack in the content store the way
// tools/rb3_dlc/rb3_dlc_import.py installs a packed one:
//   <content>/00000001/<type %08X>/<pack>/            the directory skeleton,
//                                                    every *.dta fetched
//   <content>/00000001/<type %08X>/<pack>/.rb3-index  sqlite3: remote(base,
//                                                    pack, version, license) +
//                                                    files(name, size)
//   <content>/00000001/<type %08X>/<pack>.xcontent    the sidecar, written last
// so the XContent enumerator, the mount table and FileEnumerate see it as any
// other package. A pack already installed locally (an .rb3-index without a
// remote table, or no index) is never touched. A remote pack whose version
// (the package's STFS top hash) is unchanged is kept as is; one the catalog no
// longer lists is removed. With the server unreachable the store is left as it
// is, so the cached songs keep playing offline.
//
// Every other file is read on demand by NativeOpenPackedContent through
// NativeRemoteOpen(): a FILE* whose reads fetch 1 MiB Range chunks into a disk
// cache ($RB3_DLC_CACHE_DIR, else $XDG_CACHE_HOME/rb3-app/dlc, else
// ~/.cache/rb3-app/dlc), capped at $RB3_DLC_CACHE_GB (default 20) with
// least-recently-used eviction. Reading chunk k queues chunks k+1..k+2 on a
// prefetch thread, so a mogg streams ahead of the audio.
#include <curl/curl.h>
#include <sqlite3.h>
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <dirent.h>
#include <fcntl.h>
#include <limits.h>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <vector>

// xdk_shims.cpp: writes an XCONTENT_DATA sidecar for a host package.
bool NativeWriteContentSidecar(const std::string &path, uint32_t contentType, const std::string &display,
                               const std::string &name);

namespace {
const int64_t kChunk = 1 << 20;
const char *kTag = "rb3-app: dlc";

std::atomic<int64_t> gBytesFetched{0};
std::atomic<int64_t> gRequests{0};
std::atomic<int64_t> gCacheHits{0};

bool LogOn() {
    static const bool on = [] {
        const char *v = getenv("RB3_DLC_LOG");
        return v && *v && strcmp(v, "0") != 0;
    }();
    return on;
}

std::string BaseUrl() {
    const char *u = getenv("RB3_DLC_URL");
    if (!u || !*u) return std::string();
    std::string s(u);
    if (s.back() != '/') s += '/';
    return s;
}

void CurlInit() {
    static std::once_flag once;
    std::call_once(once, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });
}

size_t Collect(char *ptr, size_t size, size_t n, void *user) {
    static_cast<std::string *>(user)->append(ptr, size * n);
    return size * n;
}

// GET url (bytes [start, start+len) when len > 0) into out. One easy handle
// per thread keeps the connection alive between chunk requests.
bool HttpGet(const std::string &url, int64_t start, int64_t len, std::string &out, long timeoutSec) {
    CurlInit();
    thread_local std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> handle(curl_easy_init(),
                                                                           curl_easy_cleanup);
    CURL *c = handle.get();
    if (!c) return false;
    curl_easy_reset(c);
    out.clear();
    char range[64];
    curl_easy_setopt(c, CURLOPT_URL, url.c_str());
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 3L);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, timeoutSec);
    curl_easy_setopt(c, CURLOPT_ACCEPT_ENCODING, "");
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, Collect);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &out);
    curl_easy_setopt(c, CURLOPT_USERAGENT, "rb3-app-dlc/1");
    if (len > 0) {
        snprintf(range, sizeof(range), "%lld-%lld", (long long)start, (long long)(start + len - 1));
        curl_easy_setopt(c, CURLOPT_RANGE, range);
    }
    CURLcode rc = curl_easy_perform(c);
    long code = 0;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
    gRequests++;
    if (rc != CURLE_OK || (code != 200 && code != 206)) {
        fprintf(stderr, "%s: GET %s%s%s failed: %s (HTTP %ld)\n", kTag, url.c_str(), len > 0 ? " range " : "",
                len > 0 ? range : "", rc != CURLE_OK ? curl_easy_strerror(rc) : "status", code);
        return false;
    }
    if (len > 0 && code == 200) {
        // The server ignored the range: keep the requested slice.
        if ((int64_t)out.size() < start + len) return false;
        out = out.substr(start, len);
    }
    if (len > 0 && (int64_t)out.size() != len) return false;
    gBytesFetched += (int64_t)out.size();
    return true;
}

std::string UrlEscape(const std::string &s) {
    static const char *hex = "0123456789ABCDEF";
    std::string out;
    for (unsigned char ch : s) {
        if (isalnum(ch) || ch == '/' || ch == '-' || ch == '_' || ch == '.' || ch == '~') {
            out += (char)ch;
        } else {
            out += '%';
            out += hex[ch >> 4];
            out += hex[ch & 15];
        }
    }
    return out;
}

std::string FileUrl(const std::string &base, const std::string &pack, const std::string &path) {
    return base + "packs/" + UrlEscape(pack) + "/files/" + UrlEscape(path);
}

void Mkdirs(const std::string &path) {
    for (size_t i = 1; i <= path.size(); i++)
        if (i == path.size() || path[i] == '/') mkdir(path.substr(0, i).c_str(), 0755);
}

void RemoveTree(const std::string &dir) {
    if (DIR *d = opendir(dir.c_str())) {
        while (struct dirent *ent = readdir(d)) {
            if (!strcmp(ent->d_name, ".") || !strcmp(ent->d_name, "..")) continue;
            std::string p = dir + "/" + ent->d_name;
            struct stat st;
            if (lstat(p.c_str(), &st) == 0 && S_ISDIR(st.st_mode))
                RemoveTree(p);
            else
                unlink(p.c_str());
        }
        closedir(d);
    }
    rmdir(dir.c_str());
}

bool WriteFileAtomic(const std::string &path, const std::string &data) {
    std::string tmp = path + ".tmp";
    FILE *f = fopen(tmp.c_str(), "wb");
    if (!f) return false;
    bool ok = fwrite(data.data(), 1, data.size(), f) == data.size();
    ok = fclose(f) == 0 && ok;
    if (!ok || rename(tmp.c_str(), path.c_str()) != 0) {
        unlink(tmp.c_str());
        return false;
    }
    return true;
}

// ---- the disk cache ---------------------------------------------------------
std::string CacheDir() {
    if (const char *d = getenv("RB3_DLC_CACHE_DIR"); d && *d) return d;
    if (const char *x = getenv("XDG_CACHE_HOME"); x && *x) return std::string(x) + "/rb3-app/dlc";
    const char *home = getenv("HOME");
    return std::string(home ? home : ".") + "/.cache/rb3-app/dlc";
}

int64_t CacheCap() {
    double gb = 20;
    if (const char *v = getenv("RB3_DLC_CACHE_GB"); v && *v) gb = atof(v);
    if (gb <= 0) gb = 20;
    return (int64_t)(gb * 1024 * 1024 * 1024);
}

uint64_t Fnv64(const std::string &s) {
    uint64_t h = 1469598103934665603ull;
    for (unsigned char ch : s) {
        h ^= (unsigned char)tolower(ch);
        h *= 1099511628211ull;
    }
    return h;
}

struct ChunkKey {
    std::string url;    // the file's URL
    std::string file;   // cache file path of this chunk
    int64_t offset, len;
};

std::mutex gCacheMutex;
std::condition_variable gCacheCv;
std::set<std::string> gInFlight;  // cache files being fetched
int64_t gCacheBytes = -1;          // -1: not scanned yet

void ScanCache(const std::string &dir, std::vector<std::pair<timespec, std::pair<std::string, int64_t>>> *files,
               int64_t &total) {
    DIR *d = opendir(dir.c_str());
    if (!d) return;
    while (struct dirent *ent = readdir(d)) {
        if (!strcmp(ent->d_name, ".") || !strcmp(ent->d_name, "..")) continue;
        std::string p = dir + "/" + ent->d_name;
        struct stat st;
        if (lstat(p.c_str(), &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            ScanCache(p, files, total);
        } else if (S_ISREG(st.st_mode)) {
            total += st.st_size;
#ifdef __APPLE__
            timespec m = st.st_mtimespec;
#else
            timespec m = st.st_mtim;
#endif
            if (files) files->push_back({m, {p, (int64_t)st.st_size}});
        }
    }
    closedir(d);
}

// Called with gCacheMutex held after a chunk was added.
void EvictLocked(const std::string &keep) {
    const int64_t cap = CacheCap();
    if (gCacheBytes <= cap) return;
    std::vector<std::pair<timespec, std::pair<std::string, int64_t>>> files;
    int64_t total = 0;
    ScanCache(CacheDir(), &files, total);
    std::sort(files.begin(), files.end(), [](const auto &a, const auto &b) {
        return a.first.tv_sec != b.first.tv_sec ? a.first.tv_sec < b.first.tv_sec : a.first.tv_nsec < b.first.tv_nsec;
    });
    int64_t target = cap - cap / 10;
    int n = 0;
    for (auto &f : files) {
        if (total <= target) break;
        if (f.second.first == keep || gInFlight.count(f.second.first)) continue;
        if (unlink(f.second.first.c_str()) == 0) {
            total -= f.second.second;
            n++;
        }
    }
    gCacheBytes = total;
    if (LogOn()) fprintf(stderr, "%s: cache evicted %d chunks, now %lld bytes\n", kTag, n, (long long)total);
}

bool ReadWhole(const std::string &path, int64_t expect, std::string &out) {
    int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    out.resize(expect);
    int64_t got = 0;
    while (got < expect) {
        ssize_t n = pread(fd, &out[got], expect - got, got);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        got += n;
    }
    struct stat st;
    bool ok = got == expect && fstat(fd, &st) == 0 && st.st_size == expect;
    if (ok) futimens(fd, nullptr);  // LRU: a read is a use
    close(fd);
    return ok;
}

// The chunk's bytes, from the cache or the server.
bool GetChunk(const ChunkKey &k, std::string *out) {
    std::string local;
    std::string &buf = out ? *out : local;
    {
        std::unique_lock<std::mutex> lock(gCacheMutex);
        gCacheCv.wait(lock, [&] { return !gInFlight.count(k.file); });
        if (ReadWhole(k.file, k.len, buf)) {
            gCacheHits++;
            return true;
        }
        gInFlight.insert(k.file);
    }
    bool ok = HttpGet(k.url, k.offset, k.len, buf, 30);
    if (ok) {
        size_t slash = k.file.rfind('/');
        Mkdirs(k.file.substr(0, slash));
        WriteFileAtomic(k.file, buf);
    }
    std::lock_guard<std::mutex> lock(gCacheMutex);
    gInFlight.erase(k.file);
    if (ok) {
        if (gCacheBytes < 0) {
            int64_t total = 0;
            ScanCache(CacheDir(), nullptr, total);
            gCacheBytes = total;
        } else {
            gCacheBytes += k.len;
        }
        EvictLocked(k.file);
    }
    gCacheCv.notify_all();
    if (ok && LogOn())
        fprintf(stderr, "%s: fetched %s @%lld+%lld (total %lld bytes, %lld requests)\n", kTag, k.url.c_str(),
                (long long)k.offset, (long long)k.len, (long long)gBytesFetched.load(),
                (long long)gRequests.load());
    return ok;
}

// One prefetch thread, a deduplicated FIFO.
std::mutex gPrefetchMutex;
std::condition_variable gPrefetchCv;
std::deque<ChunkKey> gPrefetch;
std::set<std::string> gPrefetchQueued;

void QueuePrefetch(const ChunkKey &k) {
    static std::once_flag started;
    std::call_once(started, [] {
        std::thread([] {
            for (;;) {
                ChunkKey k;
                {
                    std::unique_lock<std::mutex> lock(gPrefetchMutex);
                    gPrefetchCv.wait(lock, [] { return !gPrefetch.empty(); });
                    k = gPrefetch.front();
                    gPrefetch.pop_front();
                }
                struct stat st;
                if (stat(k.file.c_str(), &st) != 0 || st.st_size != k.len) GetChunk(k, nullptr);
                std::lock_guard<std::mutex> lock(gPrefetchMutex);
                gPrefetchQueued.erase(k.file);
            }
        }).detach();
    });
    struct stat st;
    if (stat(k.file.c_str(), &st) == 0 && st.st_size == k.len) return;
    std::lock_guard<std::mutex> lock(gPrefetchMutex);
    if (!gPrefetchQueued.insert(k.file).second) return;
    if (gPrefetch.size() > 16) {
        gPrefetchQueued.erase(gPrefetch.front().file);
        gPrefetch.pop_front();
    }
    gPrefetch.push_back(k);
    gPrefetchCv.notify_one();
}

// ---- the FILE* --------------------------------------------------------------
struct RemoteStream {
    std::string url, cachePrefix;
    int64_t size = 0, pos = 0, curIndex = -1;
    std::string cur;

    ChunkKey Key(int64_t index) const {
        int64_t off = index * kChunk;
        char suffix[32];
        snprintf(suffix, sizeof(suffix), ".%lld", (long long)index);
        return {url, cachePrefix + suffix, off, std::min(kChunk, size - off)};
    }
};

int StreamRead(void *cookie, char *dest, int count) {
    auto &s = *static_cast<RemoteStream *>(cookie);
    int done = 0;
    while (done < count && s.pos < s.size) {
        int64_t index = s.pos / kChunk;
        if (index != s.curIndex) {
            if (!GetChunk(s.Key(index), &s.cur)) {
                s.curIndex = -1;
                if (!done) errno = EIO;
                return done ? done : -1;
            }
            s.curIndex = index;
            for (int64_t ahead = index + 1; ahead <= index + 2 && ahead * kChunk < s.size; ahead++)
                QueuePrefetch(s.Key(ahead));
        }
        int64_t off = s.pos - index * kChunk;
        int n = (int)std::min<int64_t>(count - done, (int64_t)s.cur.size() - off);
        memcpy(dest + done, s.cur.data() + off, n);
        s.pos += n;
        done += n;
    }
    return done;
}

#ifdef __APPLE__
typedef fpos_t SeekPos;
#else
typedef int64_t SeekPos;
#endif
SeekPos StreamSeek(void *cookie, SeekPos amount, int from) {
    auto &s = *static_cast<RemoteStream *>(cookie);
    int64_t base = from == SEEK_SET ? 0 : from == SEEK_CUR ? s.pos : s.size;
    if ((from != SEEK_SET && from != SEEK_CUR && from != SEEK_END) || amount < -base ||
        amount > INT64_MAX - base) {
        errno = EINVAL;
        return -1;
    }
    return s.pos = base + amount;
}
int StreamClose(void *cookie) {
    delete static_cast<RemoteStream *>(cookie);
    return 0;
}
#ifndef __APPLE__
ssize_t CookieRead(void *cookie, char *dest, size_t count) {
    return StreamRead(cookie, dest, (int)std::min<size_t>(count, INT_MAX));
}
int CookieSeek(void *cookie, off64_t *offset, int from) {
    SeekPos pos = StreamSeek(cookie, *offset, from);
    if (pos < 0) return -1;
    *offset = pos;
    return 0;
}
#endif

void PrintTotals() {
    if (gRequests.load() || gCacheHits.load())
        fprintf(stderr, "%s: totals: %lld bytes fetched in %lld requests, %lld chunk cache hits\n", kTag,
                (long long)gBytesFetched.load(), (long long)gRequests.load(), (long long)gCacheHits.load());
}

// ---- the catalog ------------------------------------------------------------
struct CatFile {
    std::string path;
    int64_t size;
};
struct CatPack {
    std::string id, version, display;
    uint32_t type = 0, license = 0;
    int64_t bytes = 0;
    std::vector<CatFile> files;
};

bool ParseCatalog(const std::string &text, std::vector<CatPack> &packs) {
    size_t pos = 0;
    bool header = false;
    while (pos < text.size()) {
        size_t eol = text.find('\n', pos);
        if (eol == std::string::npos) eol = text.size();
        std::string line = text.substr(pos, eol - pos);
        pos = eol + 1;
        if (line.empty()) continue;
        if (!header) {
            if (line != "rb3-dlc-catalog 1") return false;
            header = true;
            continue;
        }
        std::vector<std::string> f;
        size_t a = 2;
        if (line.size() < 2 || line[1] != ' ') return false;
        for (;;) {
            size_t t = line.find('\t', a);
            f.push_back(line.substr(a, t == std::string::npos ? std::string::npos : t - a));
            if (t == std::string::npos) break;
            a = t + 1;
        }
        if (line[0] == 'P' && f.size() >= 6) {
            CatPack p;
            p.id = f[0];
            p.type = (uint32_t)strtoul(f[1].c_str(), nullptr, 10);
            p.version = f[2];
            p.license = (uint32_t)strtoul(f[3].c_str(), nullptr, 10);
            p.bytes = strtoll(f[4].c_str(), nullptr, 10);
            p.display = f[5];
            packs.push_back(p);
        } else if (line[0] == 'F' && f.size() == 2 && !packs.empty()) {
            packs.back().files.push_back({f[1], strtoll(f[0].c_str(), nullptr, 10)});
        } else {
            return false;
        }
    }
    return header;
}

bool SafeName(const std::string &n) {
    if (n.empty() || n.size() > 42 || n == "." || n == ".." || n == "band3" || n == "globaloptions" ||
        n == "songcache")
        return false;
    for (unsigned char ch : n)
        if (ch < 0x21 || ch > 0x7e || ch == '/' || ch == '\\' || ch == ':') return false;
    return true;
}
bool SafePath(const std::string &p) {
    if (p.empty() || p[0] == '/' || p.find('\\') != std::string::npos) return false;
    size_t a = 0;
    for (;;) {
        size_t s = p.find('/', a);
        std::string part = p.substr(a, s == std::string::npos ? std::string::npos : s - a);
        if (part.empty() || part == "." || part == "..") return false;
        if (s == std::string::npos) return true;
        a = s + 1;
    }
}

// Remote table of an index: base and version; false for a local install.
bool ReadRemote(const std::string &root, std::string *base, std::string *version, std::string *pack,
                uint32_t *license) {
    sqlite3 *conn = nullptr;
    int rc = sqlite3_open_v2((root + "/.rb3-index").c_str(), &conn, SQLITE_OPEN_READONLY, nullptr);
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db(conn, sqlite3_close);
    if (rc != SQLITE_OK) return false;
    sqlite3_stmt *stmt = nullptr;
    rc = sqlite3_prepare_v2(conn, "SELECT base,version,pack,license FROM remote", -1, &stmt, nullptr);
    std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> q(stmt, sqlite3_finalize);
    if (rc != SQLITE_OK || sqlite3_step(stmt) != SQLITE_ROW) return false;
    auto col = [&](int i) {
        const char *t = reinterpret_cast<const char *>(sqlite3_column_text(stmt, i));
        return std::string(t ? t : "");
    };
    if (base) *base = col(0);
    if (version) *version = col(1);
    if (pack) *pack = col(2);
    if (license) *license = (uint32_t)sqlite3_column_int64(stmt, 3);
    return true;
}

bool WriteIndex(const std::string &root, const std::string &base, const CatPack &p) {
    std::string tmp = root + "/.rb3-index.tmp";
    unlink(tmp.c_str());
    sqlite3 *conn = nullptr;
    if (sqlite3_open(tmp.c_str(), &conn) != SQLITE_OK) {
        sqlite3_close(conn);
        return false;
    }
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db(conn, sqlite3_close);
    if (sqlite3_exec(conn,
                     "CREATE TABLE remote(base TEXT NOT NULL, pack TEXT NOT NULL, version TEXT NOT NULL,"
                     " license INTEGER NOT NULL);"
                     "CREATE TABLE files(name TEXT PRIMARY KEY COLLATE NOCASE, size INTEGER NOT NULL);"
                     "BEGIN;",
                     nullptr, nullptr, nullptr) != SQLITE_OK)
        return false;
    sqlite3_stmt *stmt = nullptr;
    sqlite3_prepare_v2(conn, "INSERT INTO remote VALUES (?,?,?,?)", -1, &stmt, nullptr);
    sqlite3_bind_text(stmt, 1, base.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, p.id.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 3, p.version.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(stmt, 4, p.license);
    bool ok = sqlite3_step(stmt) == SQLITE_DONE;
    sqlite3_finalize(stmt);
    sqlite3_prepare_v2(conn, "INSERT OR IGNORE INTO files VALUES (?,?)", -1, &stmt, nullptr);
    for (const auto &f : p.files) {
        sqlite3_reset(stmt);
        sqlite3_bind_text(stmt, 1, f.path.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(stmt, 2, f.size);
        ok = sqlite3_step(stmt) == SQLITE_DONE && ok;
    }
    sqlite3_finalize(stmt);
    ok = sqlite3_exec(conn, "COMMIT;", nullptr, nullptr, nullptr) == SQLITE_OK && ok;
    db.reset();
    if (!ok || rename(tmp.c_str(), (root + "/.rb3-index").c_str()) != 0) {
        unlink(tmp.c_str());
        return false;
    }
    return true;
}

bool EndsWithDta(const std::string &p) {
    if (p.size() < 4) return false;
    std::string e = p.substr(p.size() - 4);
    for (char &c : e) c = (char)tolower((unsigned char)c);
    return e == ".dta";
}

// Install (or keep) one pack. Returns "kept"/"installed"/"local"/"failed".
const char *Materialise(const std::string &store, const std::string &base, const CatPack &p) {
    char sub[32];
    snprintf(sub, sizeof(sub), "/00000001/%08X", (unsigned)p.type);
    std::string dir = store + sub;
    std::string root = dir + "/" + p.id;
    std::string sidecar = root + ".xcontent";
    struct stat st;
    if (lstat(root.c_str(), &st) == 0) {
        std::string oldBase, oldVersion;
        if (!ReadRemote(root, &oldBase, &oldVersion, nullptr, nullptr)) return "local";
        if (oldBase == base && oldVersion == p.version && stat(sidecar.c_str(), &st) == 0) return "kept";
        unlink(sidecar.c_str());
        RemoveTree(root);
    } else if (lstat(sidecar.c_str(), &st) == 0) {
        return "local";  // a sidecar with no package: not ours to replace
    }
    std::string tmp = dir + "/." + p.id + ".rb3-remote-tmp";
    RemoveTree(tmp);
    Mkdirs(tmp);
    for (const auto &f : p.files) {
        size_t slash = f.path.rfind('/');
        if (slash != std::string::npos) Mkdirs(tmp + "/" + f.path.substr(0, slash));
        if (!EndsWithDta(f.path)) continue;
        std::string data;
        if (!HttpGet(FileUrl(base, p.id, f.path), 0, 0, data, 60) || (int64_t)data.size() != f.size ||
            !WriteFileAtomic(tmp + "/" + f.path, data)) {
            RemoveTree(tmp);
            return "failed";
        }
    }
    if (!WriteIndex(tmp, base, p) || rename(tmp.c_str(), root.c_str()) != 0) {
        RemoveTree(tmp);
        return "failed";
    }
    // The sidecar last: the enumerator lists only a package whose sidecar
    // names an existing directory.
    if (!NativeWriteContentSidecar(sidecar, p.type, p.display, p.id)) {
        RemoveTree(root);
        return "failed";
    }
    return "installed";
}

// Remove remote packs (of this base) the catalog no longer lists.
int Prune(const std::string &store, const std::string &base, const std::set<std::string> &listed) {
    int n = 0;
    for (uint32_t type : {1u, 2u}) {
        char sub[32];
        snprintf(sub, sizeof(sub), "/00000001/%08X", (unsigned)type);
        std::string dir = store + sub;
        DIR *d = opendir(dir.c_str());
        if (!d) continue;
        std::vector<std::string> names;
        while (struct dirent *ent = readdir(d)) names.push_back(ent->d_name);
        closedir(d);
        for (const auto &name : names) {
            if (name[0] == '.' || listed.count(name)) continue;
            std::string root = dir + "/" + name, oldBase;
            struct stat st;
            if (lstat(root.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) continue;
            if (!ReadRemote(root, &oldBase, nullptr, nullptr, nullptr) || oldBase != base) continue;
            unlink((root + ".xcontent").c_str());
            RemoveTree(root);
            n++;
        }
    }
    return n;
}
}  // namespace

// Once per process, before the first content refresh reads the store.
void NativeRemoteDlcSync(const std::string &store) {
    static std::once_flag once;
    std::call_once(once, [&] {
        const std::string base = BaseUrl();
        if (base.empty()) return;
        atexit(PrintTotals);
        std::string text;
        if (!HttpGet(base + "catalog.tsv", 0, 0, text, 20)) {
            fprintf(stderr, "%s: catalog %scatalog.tsv unreachable; remote packs already in the store stay"
                            " (cached songs play offline)\n", kTag, base.c_str());
            return;
        }
        std::vector<CatPack> packs;
        if (!ParseCatalog(text, packs)) {
            fprintf(stderr, "%s: catalog from %s is not an rb3-dlc-catalog 1, ignored\n", kTag, base.c_str());
            return;
        }
        const char *only = getenv("RB3_DLC_PACKS");  // optional comma-separated allowlist
        std::set<std::string> listed;
        std::map<std::string, int> outcome;
        int64_t files = 0;
        for (const auto &p : packs) {
            if (!SafeName(p.id) || (p.type != 1 && p.type != 2)) continue;
            bool safe = std::all_of(p.files.begin(), p.files.end(), [](const CatFile &f) { return SafePath(f.path); });
            if (!safe) continue;
            if (only && *only) {
                std::string list = std::string(",") + only + ",";
                if (list.find("," + p.id + ",") == std::string::npos) continue;
            }
            listed.insert(p.id);
            const char *what = Materialise(store, base, p);
            outcome[what]++;
            files += (int64_t)p.files.size();
            if (LogOn() || !strcmp(what, "failed"))
                fprintf(stderr, "%s: pack %s (%s): %s\n", kTag, p.id.c_str(), p.display.c_str(), what);
        }
        int pruned = Prune(store, base, listed);
        fprintf(stderr, "%s: %s: %zu packs (%lld files): %d installed, %d kept, %d local, %d failed, %d removed;"
                        " %lld bytes fetched\n",
                kTag, base.c_str(), listed.size(), (long long)files, outcome["installed"], outcome["kept"],
                outcome["local"], outcome["failed"], pruned, (long long)gBytesFetched.load());
    });
}

// The license mask a remote pack's index records (the server read it from the
// package header); false when the index is not a remote one.
bool NativeRemoteLicenseMask(const std::string &dir, uint32_t *mask) {
    return ReadRemote(dir, nullptr, nullptr, nullptr, mask);
}

// A FILE* over a remote pack's file, or nullptr when the index is not a
// remote one or does not list the file.
FILE *NativeRemoteOpen(const std::string &dir, const char *name) {
    std::string base, version, pack;
    if (!ReadRemote(dir, &base, &version, &pack, nullptr)) return nullptr;
    sqlite3 *conn = nullptr;
    int rc = sqlite3_open_v2((dir + "/.rb3-index").c_str(), &conn, SQLITE_OPEN_READONLY, nullptr);
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db(conn, sqlite3_close);
    if (rc != SQLITE_OK) return nullptr;
    sqlite3_stmt *stmt = nullptr;
    rc = sqlite3_prepare_v2(conn, "SELECT name,size FROM files WHERE name=?", -1, &stmt, nullptr);
    std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> q(stmt, sqlite3_finalize);
    if (rc != SQLITE_OK || sqlite3_bind_text(stmt, 1, name, -1, SQLITE_TRANSIENT) != SQLITE_OK ||
        sqlite3_step(stmt) != SQLITE_ROW)
        return nullptr;
    const char *canon = reinterpret_cast<const char *>(sqlite3_column_text(stmt, 0));
    auto s = std::make_unique<RemoteStream>();
    s->url = FileUrl(base, pack, canon ? canon : name);
    s->size = sqlite3_column_int64(stmt, 1);
    char hash[24];
    snprintf(hash, sizeof(hash), "%016llx", (unsigned long long)Fnv64(canon ? canon : name));
    s->cachePrefix = CacheDir() + "/" + pack + "/" + version.substr(0, 16) + "/" + hash;
    if (LogOn()) fprintf(stderr, "%s: open %s/%s (%lld bytes)\n", kTag, pack.c_str(), name, (long long)s->size);
#ifdef __APPLE__
    FILE *fp = funopen(s.get(), StreamRead, nullptr, StreamSeek, StreamClose);
#else
    cookie_io_functions_t io = {CookieRead, nullptr, CookieSeek, StreamClose};
    FILE *fp = fopencookie(s.get(), "rb", io);
#endif
    if (fp) s.release();
    return fp;
}
