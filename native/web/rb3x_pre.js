// rb3-xenon web pre-js (rb3x-web, 2026-12-12).
//
// Before main() runs this stages the game data in MEMFS the way the native
// rb3-app finds it on disk, so the unmodified file layer (open/stat/access on
// gen/main_xbox.hdr, Rb3AppResolveTitleUpdate's probes, Archive::Read) works:
//
//   /disc  <- server /data/disc  (Xbox disc tree)
//   /tu5   <- server /data/tu5   (TU5 package)
//
// Small files (headers, txt) are fetched whole into MEMFS. Every .ark, and any
// file over SMALL_MAX, becomes a ZERO-LENGTH placeholder: its bytes are read on
// demand by ArkRead_Native.cpp's web arm (HTTP Range to /data/<abs path>, see
// rb3xArkFetch there), which treats an empty MEMFS file as "remote".
//
// argv/env: Module.arguments = ['/disc', ...?args]; ENV gets fixed defaults
// plus ?env=NAME=V;NAME2=V2 (RB3_*/MILO_* names only).
(function () {
  var SMALL_MAX = 2 * 1024 * 1024;
  var q = new URLSearchParams((typeof location !== 'undefined' && location.search) || '');
  var defaults = {
    RB3_TITLE_UPDATE_DIR: '/tu5',
    RB3_CONTENT_DIR: '/content',
    RB3_APP_SECONDS: '0',
    // No web route serves the movies' .webm sidecars yet, so movies are off
    // (the native movies-off model: each ends on its first poll). ?env=RB3_APP_MOVIES=1 tries them.
    RB3_APP_MOVIES: '0',
  };
  var envFromUrl = {};
  var envParam = q.get('env');
  if (envParam) {
    envParam.split(';').forEach(function (pair) {
      if (!pair) return;
      var eq = pair.indexOf('=');
      var name = (eq < 0 ? pair : pair.slice(0, eq)).trim();
      var val = eq < 0 ? '1' : pair.slice(eq + 1);
      if (!/^(RB3|MILO)_[A-Z0-9_]+$/.test(name)) { console.warn('[rb3x-pre] ignoring env ' + name); return; }
      envFromUrl[name] = val;
    });
  }
  var extraArgs = q.get('args') ? q.get('args').split(' ').filter(Boolean) : [];
  Module.arguments = ['/disc'].concat(extraArgs);
  Module.preRun = Module.preRun || [];
  if (typeof Module.preRun === 'function') Module.preRun = [Module.preRun];
  Module.preRun.push(function () {
    var k;
    for (k in defaults) ENV[k] = defaults[k];
    for (k in envFromUrl) { ENV[k] = envFromUrl[k]; console.log('[rb3x-pre] env ' + k + '=' + envFromUrl[k]); }
    addRunDependency('rb3x-data');
    var t0 = performance.now();
    (async function () {
      var man = await (await fetch('api/manifest', { cache: 'no-store' })).json();
      var nFetched = 0, nBytes = 0, nRemote = 0, jobs = [];
      // Saves: RB3_CONTENT_DIR=/content (xdk_shims.cpp's host content store)
      // is an IDBFS mount, loaded from IndexedDB before main and written back
      // every 5 s and when the page hides. ?env=... cannot turn this off;
      // clear the site's storage to start from a fresh save.
      FS.mkdirTree('/content');
      try {
        FS.mount(IDBFS, {}, '/content');
        await new Promise(function (res) { FS.syncfs(true, function (e) {
          if (e) console.warn('[rb3x-pre] IDBFS load failed: ' + e);
          res(); }); });
        var nSaved = 0;
        (function walk(d) { FS.readdir(d).forEach(function (n) { if (n === '.' || n === '..') return;
          var p = d + '/' + n; if (FS.isDir(FS.stat(p).mode)) walk(p); else nSaved++; }); })('/content');
        console.log('[rb3x-pre] /content restored from IndexedDB: ' + nSaved + ' files');
        var syncing = false;
        var save = function () { if (syncing) return; syncing = true;
          FS.syncfs(false, function (e) { syncing = false; if (e) console.warn('[rb3x-pre] IDBFS save failed: ' + e); }); };
        setInterval(save, 5000);
        addEventListener('visibilitychange', function () { if (document.visibilityState === 'hidden') save(); });
        Module.rb3xSaveNow = save;
      } catch (e) { console.warn('[rb3x-pre] IDBFS unavailable, saves are per-session: ' + e); }
      for (var mount in man) {
        man[mount].forEach(function (ent) {
          var rel = ent[0], size = ent[1];
          var path = '/' + mount + '/' + rel;
          FS.mkdirTree(path.slice(0, path.lastIndexOf('/')));
          if (/\.ark$/i.test(rel) || size > SMALL_MAX) {
            FS.writeFile(path, new Uint8Array(0));
            nRemote++;
          } else {
            jobs.push(fetch('data/' + mount + '/' + rel, { cache: 'no-store' }).then(function (r) {
              if (!r.ok) throw new Error(path + ' HTTP ' + r.status);
              return r.arrayBuffer();
            }).then(function (ab) {
              FS.writeFile(path, new Uint8Array(ab));
              nFetched++; nBytes += ab.byteLength;
            }));
          }
        });
      }
      await Promise.all(jobs);
      console.log('[rb3x-pre] data staged: ' + nFetched + ' files (' + nBytes + ' B) in MEMFS, ' +
                  nRemote + ' remote (Range) placeholders, ' + Math.round(performance.now() - t0) + ' ms');
    })().catch(function (e) {
      console.error('[rb3x-pre] data staging FAILED: ' + e);
    }).finally(function () { removeRunDependency('rb3x-data'); });
  });
})();

// Output level tap (lane rbx-web3, diagnostic only, changes nothing audible):
// every node connected to an AudioContext's destination is also connected to
// one AnalyserNode, sampled every 100 ms, so a driver can read whether the
// samples reaching the speakers are non-silent instead of assuming it.
// window.rb3xAudioLevel() -> {state, ctxTime, rms, peak, windows, loudWindows, maxRms}.
(function () {
  if (typeof AudioNode === 'undefined' || typeof AudioDestinationNode === 'undefined') return;
  var orig = AudioNode.prototype.connect;
  var tap = null, ctxRef = null, stats = { windows: 0, loudWindows: 0, maxRms: 0, rms: 0, peak: 0 };
  AudioNode.prototype.connect = function (dest) {
    var r = orig.apply(this, arguments);
    try {
      if (dest instanceof AudioDestinationNode && this.context) {
        if (!tap) {
          ctxRef = this.context;
          tap = ctxRef.createAnalyser();
          tap.fftSize = 2048;
          var buf = new Float32Array(tap.fftSize);
          setInterval(function () {
            if (ctxRef.state !== 'running') return;
            tap.getFloatTimeDomainData(buf);
            var s = 0, pk = 0;
            for (var i = 0; i < buf.length; i++) { var v = buf[i]; s += v * v; if (v < 0) v = -v; if (v > pk) pk = v; }
            stats.rms = Math.sqrt(s / buf.length); stats.peak = pk; stats.windows++;
            if (stats.rms > 1e-4) stats.loudWindows++;
            if (stats.rms > stats.maxRms) stats.maxRms = stats.rms;
          }, 100);
        }
        if (this.context === ctxRef) orig.call(this, tap);
      }
    } catch (e) { console.warn('[rb3x-pre] audio tap: ' + e); }
    return r;
  };
  window.rb3xAudioLevel = function () {
    if (!tap) return null;
    return { state: ctxRef.state, ctxTime: ctxRef.currentTime, rms: stats.rms, peak: stats.peak,
             windows: stats.windows, loudWindows: stats.loudWindows, maxRms: stats.maxRms };
  };
})();
