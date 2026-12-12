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
    // A visitor gets the game: App::Run with no frame cap. Without these the
    // bare URL constructed the app and stopped on a blank canvas, and
    // RB3_APP_RUN=1 alone stopped after the desktop default of 300 frames.
    // ?env=RB3_APP_RUN=0 gives the construct-only check, ?env=RB3_APP_FRAMES=N a cap.
    RB3_APP_RUN: '1',
    RB3_APP_FRAMES: '0',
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
      // Slice 6: each data URL is stamped with the file's mtime from the manifest
      // (?v=), which the server answers `immutable`: a repeat visit takes the small
      // files from the HTTP cache with no request, and rb3xArkFetch keys its
      // persistent chunk cache on the same stamp, so a replaced file is a new key.
      Module.__rb3xVer = {}; Module.__rb3xSize = {};
      for (var mnt in man) man[mnt].forEach(function (ent) {
        var u = 'data/' + mnt + '/' + ent[0];
        Module.__rb3xVer[u] = ent[2] !== undefined ? String(ent[2]) : '';
        Module.__rb3xSize[u] = ent[1];
      });
      if (navigator.storage && navigator.storage.persist) {
        navigator.storage.persist().then(function (ok) {
          return navigator.storage.estimate().then(function (e) {
            console.log('[rb3x-pre] storage persist=' + ok + ' usage=' + Math.round(e.usage / 1048576) + ' MiB quota=' + Math.round(e.quota / 1048576) + ' MiB');
          });
        }).catch(function () {});
      }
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
            var u = 'data/' + mount + '/' + rel, v = Module.__rb3xVer[u];
            jobs.push(fetch(v ? u + '?v=' + v : u).then(function (r) {
              if (!r.ok) throw new Error(path + ' HTTP ' + r.status);
              return r.arrayBuffer();
            }).then(function (ab) {
              FS.writeFile(path, new Uint8Array(ab));
              nFetched++; nBytes += ab.byteLength;
              Module.rb3xStaging = { files: nFetched, of: jobs.length, bytes: nBytes };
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

// Undefined-function stubs, counted and loud (slice 5; the rb3 pattern, rb3
// master native/web/rb3_pre.js). rb3-app links with --allow-undefined, so every
// function the web link never defined becomes a JS import that Emscripten
// fills with `abort("missing function: X")`. The engine's missing_stubs.js
// turns that abort into warn-once + return 0, but only after runtime init (a
// call during static init still aborts) and with no count or caller. Here the
// imports themselves are replaced before the wasm is instantiated:
//   window.__rb3StubHits[sym] = {count, callers, benign}; window.rb3StubReport()
//   ?stubs=warn (release default) logs the first call of each symbol and returns 0;
//   ?stubs=abort (default with ?debug=true) aborts on the first call of any
//   symbol not listed as benign or known below.
// A stub returns 0. (An i64-returning import would need a BigInt; none is
// called on the measured paths.)
(function () {
  var q = new URLSearchParams((typeof location !== 'undefined' && location.search) || '');
  var stubMode = q.get('stubs') || (q.get('debug') === 'true' ? 'abort' : 'warn');
  // 0 is the right answer on the web (read at the call sites; SLICE5.md).
  var BENIGN = {
    // Web debug label for a receiver: its readers (DebugDescribe, the WEBAUDIO
    // receiver log) are HX_WEB-only and libmilo-engine.a is built without HX_WEB.
    '_ZN20StreamReceiverNative13SetDebugLabelEPKc': 1,
  };
  // Called, and wrong, but not fixed here (SLICE5.md says why): logged as an
  // error, never aborts, so abort mode stops only on a NEW symbol.
  var KNOWN = {
    // engine: the web GpuDevice (GpuDevice_Web.cpp) has no RenderScaleRange;
    // Rnd_Wgpu's locals stay 1.0 (needs an engine change, three-game check).
    '_ZNK9GpuDevice16RenderScaleRangeERfS0_': 1,
    // BeatClock.cpp compiles nowhere natively either (SongPos has no Phrase,
    // native/CMakeLists.txt _MILO_FORK_EXCLUDE); a BeatClock in a milo file
    // would be left unconstructed.
    '_ZN9BeatClockC1Ev': 1,
  };
  var hits = {};
  window.__rb3StubHits = hits;
  window.rb3StubReport = function () {
    return Object.keys(hits).map(function (k) {
      return { symbol: k, count: hits[k].count, benign: hits[k].benign,
               callers: Object.keys(hits[k].callers).join(' | ') };
    }).sort(function (a, b) { return b.count - a.count; });
  };
  function caller() {
    var st = '';
    try { st = String(new Error().stack || ''); } catch (e) {}
    var frames = [], lines = st.split('\n');
    for (var i = 0; i < lines.length && frames.length < 3; i++) {
      var l = lines[i];
      if (l.indexOf('wasm') === -1) continue;
      frames.push(l.trim().replace(/^at /, '').replace(/^[\w.-]*\.wasm\./, '')
        .replace(/ \([^()]*wasm-function[^()]*\)$/, ''));
    }
    return frames.join(' <- ');
  }
  function makeStub(sym) {
    return function () {
      var h = hits[sym];
      if (!h) h = hits[sym] = { count: 0, callers: {}, benign: !!BENIGN[sym] };
      h.count++;
      if (h.count === 1 || (h.count & (h.count - 1)) === 0) { // first call, then powers of two
        var c = caller();
        h.callers[c] = (h.callers[c] || 0) + 1;
        if (h.count === 1) {
          var msg = '[rb3-stub] undefined function called: ' + sym +
            (h.benign ? ' (benign)' : (KNOWN[sym] ? ' (known bug)' : ' (NEW)')) + ' from ' + c;
          if (h.benign) console.warn(msg); else console.error(msg);
          if (stubMode === 'abort' && !h.benign && !KNOWN[sym] && typeof abort === 'function')
            abort('rb3 undefined function called: ' + sym + ' from ' + c);
        }
      }
      return 0;
    };
  }
  var origInstantiate = Module.instantiateWasm;
  Module.instantiateWasm = function (imports, successCallback) {
    var n = 0;
    for (var modName in imports) {
      var mod = imports[modName];
      if (!mod || typeof mod !== 'object') continue;
      for (var name in mod) {
        var v = mod[name];
        if (typeof v !== 'function') continue;
        var src = '';
        try { src = String(v); } catch (e) {}
        if (v.stub === true || src.indexOf('missing function') !== -1) { mod[name] = makeStub(name); n++; }
      }
    }
    console.log('[rb3x-pre] replaced ' + n + ' missing-function stubs (stubs=' + stubMode + ')');
    if (origInstantiate) return origInstantiate.call(this, imports, successCallback);
    var wasmPath = Module.locateFile ? Module.locateFile('rb3-app.wasm', '') : 'rb3-app.wasm';
    function viaArrayBuffer() {
      return fetch(wasmPath).then(function (r) { return r.arrayBuffer(); })
        .then(function (b) { return WebAssembly.instantiate(b, imports); })
        .then(function (res) { successCallback(res.instance, res.module); });
    }
    // Download progress for the page's loading overlay (slice 8): a clone of the
    // response is read only to count bytes, so instantiateStreaming still gets the
    // original Response (its URL and the HTTP cache entry, which V8's compiled-code
    // cache is keyed on). Bytes are the DECODED body; the page knows the decoded
    // size from api/version (wasm_bytes) when the server sends it.
    function counted(resp) {
      try {
        var prog = Module.rb3xWasmProgress = { got: 0, done: false, status: resp.status };
        if (resp.ok && resp.body && typeof resp.clone === 'function') {
          var rd = resp.clone().body.getReader();
          (function pump() { rd.read().then(function (r) {
            if (r.done) { prog.done = true; return; }
            prog.got += r.value.byteLength; pump();
          }, function () { prog.done = true; }); })();
        }
      } catch (e) {}
      return resp;
    }
    var p = (typeof WebAssembly.instantiateStreaming === 'function')
      ? WebAssembly.instantiateStreaming(fetch(wasmPath).then(counted), imports)
          .then(function (res) { successCallback(res.instance, res.module); })
          .catch(function (err) {
            console.warn('[rb3x-pre] instantiateStreaming failed (' + err + '); arrayBuffer fallback');
            return viaArrayBuffer();
          })
      : viaArrayBuffer();
    p.catch(function (err) { console.error('[rb3x-pre] instantiateWasm failed: ' + err); });
    return {}; // exports arrive through successCallback
  };
})();

// Gamepad API controllers (lane rbx-web6), the JS half of rb3_app_joypad.cpp's
// ReadWebGamepads: called once per joypad poll with (int32 ptr, float32 ptr, n pads).
// Writes, per pad: ints[2p] = kind (0 none, 1 gamepad, 6 guitar), ints[2p+1] =
// JoypadButton bits; floats[6p..6p+5] = LX LY RX RY LT RT. Returns the bits the
// engine's own web read put into pad 0 from getGamepads()[0] (its standard map),
// so the C++ side can take them back out of the keyboard's pad.
// Classification and guitar families are the Wii web build's
// (../rb3 native/src/rb3_joypad_native.cpp InitWebGuitar); window.rb3GuitarMap
// overrides family fields. A Gamepad keeps its pad (seat) until it disconnects;
// a new one takes the lowest free pad. window.rb3xPads() shows the seats.
// Where the ark bytes went (slice 6): per file, chunks from the network and from the
// persistent cache, and how much of the fetched chunks was actually read (4 KiB pages).
Module.rb3xArkReport = function () {
  var st = Module.__rb3xArk, out = {};
  if (!st) return out;
  for (var u in st.files) {
    var f = st.files[u], pages = 0, chunksRead = 0;
    for (var c in f.used) { chunksRead++; for (var i = 0; i < 256; i++) pages += f.used[c][i]; }
    out[u.split('/').pop()] = { netChunks: f.net.length, pcChunks: f.pc, chunksRead: chunksRead,
                                readMiB: +(pages * 4096 / 1048576).toFixed(2), net: f.net.slice() };
  }
  return out;
};

(function () {
  var FAM = {
    // Xbox 360 RB guitar via xpad / guitar-webusb.js's synthetic pad: standard mapping.
    xinput_rb: { green: 0, red: 1, yellow: 3, blue: 2, orange: 4, start: 9, select: 8,
                 strumMode: 'buttons', whammyAxis: 2, tiltAxis: 3, tiltThreshold: 0.5, tiltButton: null },
    // PS3/Wii RB dongle (12ba:0100) and PS3 GH guitars: HID hat strum on axes[9].
    ps3wii_rb: { green: 1, red: 2, yellow: 0, blue: 3, orange: 4, start: 9, select: 8,
                 strumMode: 'hat', hatAxis: 9, whammyAxis: 0, tiltAxis: null, tiltThreshold: 0.5, tiltButton: 5 },
  };
  FAM.gh_ps3 = FAM.ps3wii_rb;
  // Gamepad standard button i -> JoypadButton bit (the engine's GetWebGamepadButtons /
  // rb3-app's GamepadButtons): A=kPad_X(6) B=Circle(5) X=Square(7) Y=Tri(4) LB=L1(2)
  // RB=R1(3) Back=Select(8) Start(11) L3(9) R3(10) DUp(12) DDown(14) DLeft(15) DRight(13).
  var STD = [6, 5, 7, 4, 2, 3, -1, -1, 8, 11, 9, 10, 12, 14, 15, 13];
  var slots = {};
  var pb = function (b, i) { return i !== null && i !== undefined && b[i] && b[i].pressed; };
  var classify = function (gp) {
    var id = (gp.id || '').toLowerCase();
    if (/guitar|harmonix|santroller/.test(id) || /12ba|1bad|0738|1430/.test(id))
      return gp.mapping === 'standard' ? 'xinput_rb' : (/1430|guitar hero/.test(id) ? 'gh_ps3' : 'ps3wii_rb');
    return '';
  };
  var stdBits = function (gp) {
    var b = gp.buttons, m = 0;
    for (var i = 0; i < 16; i++) if (STD[i] >= 0 && pb(b, i)) m |= 1 << STD[i];
    if (b[6] && b[6].value > 0.3) m |= 1 << 0; // LT -> kPad_L2
    if (b[7] && b[7].value > 0.3) m |= 1 << 1; // RT -> kPad_R2
    return m;
  };
  var hat = function (v) { // Chrome's 8-way hat axis: -1 up .. clockwise .. 1 up-left; neutral > 1
    if (!(v >= -1.01 && v <= 1.01)) return {};
    var s = Math.round((v + 1) * 3.5);
    return { up: s === 0 || s === 1 || s === 7, right: s >= 1 && s <= 3, down: s >= 3 && s <= 5, left: s >= 5 && s <= 7 };
  };
  window.rb3xPads = function () { return JSON.parse(JSON.stringify(slots)); };
  window.rb3xReadPads = function (intsPtr, floatsPtr, n) {
    var I = intsPtr >> 2, Fl = floatsPtr >> 2;
    for (var s = 0; s < n; s++) { HEAP32[I + 2 * s] = 0; HEAP32[I + 2 * s + 1] = 0; for (var j = 0; j < 6; j++) HEAPF32[Fl + 6 * s + j] = 0; }
    var pads = navigator.getGamepads ? navigator.getGamepads() : [];
    var engine0 = (pads[0] && pads[0].connected) ? stdBits(pads[0]) : 0;
    var seen = {};
    for (var i = 0; i < pads.length; i++) {
      var gp = pads[i];
      if (!gp || !gp.connected) continue;
      var key = gp.index + '|' + gp.id, famName = classify(gp);
      seen[key] = 1;
      var slot = slots[key] ? slots[key].pad : undefined;
      if (slot === undefined) {
        var used = {};
        for (var k in slots) used[slots[k].pad] = 1;
        for (slot = 0; slot < n && used[slot]; slot++);
        if (slot >= n) continue; // every pad is taken
        slots[key] = { pad: slot, kind: famName ? 'guitar (' + famName + ')' : 'gamepad' };
        console.log('[rb3x-pad] "' + gp.id + '" (index ' + gp.index + ', mapping "' + gp.mapping + '") -> pad ' + slot + ' as ' + slots[key].kind);
      }
      var b = gp.buttons, a = gp.axes, m = 0, f = Fl + 6 * slot;
      if (!famName) {
        m = stdBits(gp);
        for (var x = 0; x < 4; x++) HEAPF32[f + x] = a.length > x ? a[x] : 0;
        HEAPF32[f + 4] = b[6] ? b[6].value : 0;
        HEAPF32[f + 5] = b[7] ? b[7].value : 0;
        HEAP32[I + 2 * slot] = 1;
      } else {
        var fam = FAM[famName];
        if (window.rb3GuitarMap) { var o = {}; for (var k1 in fam) o[k1] = fam[k1]; for (var k2 in window.rb3GuitarMap) o[k2] = window.rb3GuitarMap[k2]; fam = o; }
        // ReadCrkdGuitar's layout: frets on Xbox A(6) B(5) Y(4) X(7) LB(2).
        if (pb(b, fam.green)) m |= 1 << 6;
        if (pb(b, fam.red)) m |= 1 << 5;
        if (pb(b, fam.yellow)) m |= 1 << 4;
        if (pb(b, fam.blue)) m |= 1 << 7;
        if (pb(b, fam.orange)) m |= 1 << 2;
        if (pb(b, fam.select)) m |= 1 << 8;
        if (pb(b, fam.start)) m |= 1 << 11;
        var d = fam.strumMode === 'hat' ? hat(a.length > fam.hatAxis ? a[fam.hatAxis] : 2)
                                        : { up: pb(b, 12), down: pb(b, 13), left: pb(b, 14), right: pb(b, 15) };
        if (d.up) m |= 1 << 12;
        if (d.down) m |= 1 << 14;
        if (d.left) m |= 1 << 15;
        if (d.right) m |= 1 << 13;
        var w = (fam.whammyAxis !== null && a.length > fam.whammyAxis) ? (a[fam.whammyAxis] + 1) / 2 : 0;
        if (fam.whammyInvert) w = 1 - w;
        w = w < 0 ? 0 : (w > 1 ? 1 : w);
        var tilt = pb(b, fam.tiltButton) ||
                   (fam.tiltAxis !== null && a.length > fam.tiltAxis && a[fam.tiltAxis] > (fam.tiltThreshold || 0.5));
        HEAPF32[f + 1] = -w;          // LY = -whammy
        HEAPF32[f + 2] = 2 * w - 1;   // RX: traditional_whammy_val, rests at -1
        HEAPF32[f + 3] = tilt ? -1 : 0; // RY: tilt
        HEAP32[I + 2 * slot] = 6;
      }
      HEAP32[I + 2 * slot + 1] = m;
      slots[key].bits = m;
    }
    for (var k3 in slots) if (!seen[k3]) { console.log('[rb3x-pad] "' + k3 + '" disconnected, pad ' + slots[k3].pad + ' is free'); delete slots[k3]; }
    return engine0;
  };
})();
