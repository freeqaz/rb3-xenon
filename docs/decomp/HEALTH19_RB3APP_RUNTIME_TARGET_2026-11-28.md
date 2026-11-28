# health19 (2026-11-28): rb3-app's construct-only boot is the 19th runtime target

Branch `health19`, worktree `~/tmp/wt-health19`, off main `f734e8c9f`. Tool change only
(`tools/native_health.sh`); no `src/` or `native/src/` edit, so the X360 match build and every
native binary are unchanged by construction.

## Why

`rb3-app` (the real `App` boot) joined the link gate on 2026-11-22 as its 19th target, but
`native_health.sh` never ran it: `runtime_total=18`. So when 436762d3f gave `ChangedBy` retail's
roles and left the A34 poll-sorter gate calling it with the old ones, every construct-only boot
on main stopped at `RESULT: GATE FAILED (poll sorter search id)`, rc 7, 75 PASS. Every
`--selftest` stayed green until f734e8c9f fixed the gate by hand.

## What changed

One new `--gated` row after `rb3-render` (KNOWN_TARGETS order):

| piece | value | why |
|---|---|---|
| mode | `RB3_APP_CONSTRUCT_ONLY=1` | the A1 milestone: `App::App`, every init gate, then exit |
| completion marker | `^RESULT: APP CONSTRUCTED$` | printed only after the constructor returns |
| failure path | a gate prints `  [FAIL] ` + `RESULT: GATE FAILED (...)`, `_exit(7)` | `classify_run` reads rc 7 as `exit`, and the `[FAIL]` line counts in `gates_fail` |
| title update | `RB3_TITLE_UPDATE_DIR=$TU5_DIR`, both `gen/patch_xbox.hdr` and `gen/patch_xbox_0.ark` declared `--needs` | explicit rather than the binary's auto-detect (compiled-in checkout paths); a box without TU5 reads `rb3-app:nodata` (rc 3), never a pass. `$TU5_DIR` = `$RB3_TU5_DIR`, else `<tree>/orig/45410914/tu5-package`, else the main checkout's copy (orig/ is gitignored) |
| memory unit | `RB3_CONTENT_DIR` = a fresh `mktemp -d` under `$LOGDIR`, allow-listed as `memunit` | the default is `~/.local/share/rb3-xenon/content`, i.e. whatever saves an earlier walk left. A construct-only boot writes nothing there; `rmdir` removes the empty dir afterwards |
| file audit cwd | `--audit-cwd "$ASSETS"` | `main_app.cpp` chdir()s into the data dir before its first open, so the engine ledger's relative names (`gen/main_xbox.hdr`, `charnames.zbm`) resolve there. Without it the audit reported 2 false OUTSIDE reads |

`run_target` gains three options for this: `--env K=V`, `--audit-cwd DIR`, `--allow CAT=GLOB`.
rb3-app is not in `BOOT_MACRO_TARGETS` (it boots through the real `SystemPreInit` and prints no
`boot-macros` line) or `SYSCFG_TARGETS`. Its log is still scanned for unhandled script calls (0).

Why TU5 rather than the bare disc: TU5 is retail's shipped state and the default boot
(`rb3_app_native_glue.cpp`); the bare disc is the degraded mode. Measured on this branch's build:
TU5 97 PASS; the bare disc was 95 on 2026-11-24 (`~/tmp/symempty_app/d1124_bare.log`).

## Measured

Standalone, before wiring it in (the row's exact env, under the same strace):
rc 0, 5 s wall, 97 `[PASS]`, 0 `[FAIL]`, 0 unhandled calls, `RESULT: APP CONSTRUCTED`. The first
file audit FAILed with 7 OUTSIDE reads: 2 were the cwd mismatch above, 5 were the box's
default content dir. With a private content dir the gate list is identical apart from one poll
count (`content refresh ... after 5` vs `after 2 PollRefresh`), and the audit PASSes.

### Positive leg — `~/tmp/wt-health19`, `tools/native_health.sh --selftest`

Run with `NATIVE_HEALTH_TIMEOUT=600` (see the rb3-render note below), 4deed1197:

```
  OK         rb3-render   -- rc=0, 417 gate(s) passed
  OK         rb3-app      -- rc=0, 97 gate(s) passed
  selftest: PASS (23 red, 0 stuck-green, 0 skipped)
NATIVE HEALTH: PASS  (rc=0, link 19/19, 711 runtime gate(s), selftest=PASS)
NATIVE_GATE_RESULT verdict=PASS expected=19 verified=19 skipped=0 partial=0 failed=0 rc=0
NATIVE_HEALTH_RESULT verdict=PASS link=PASS link_verified=19 link_expected=19 link_skipped=0 runtime=PASS runtime_ran=19 runtime_total=19 gates_pass=711 gates_fail=0 unrunnable=none selftest=PASS scatter_unlinked=10 scatter_dirb=1 scatter_multihost=10 rc=0 handpose_controls=3/3 handpose_baseline_fail=1 runtime_crashed=0 runtime_failed=none retail_config=12/12 unhandled_calls=0
```

`runtime_total` 18 -> **19**. The control leg's `gates_pass=689` is exactly 711 - 22, and
22 = 97 - 75, so the only difference between the two legs is the reversed gate.

### Control — a deliberately broken gate in a scratch build

Scratch worktree `~/tmp/wt-health19-ctl` (branch `health19-ctl` at this branch's 4deed1197), with
the A34 fix reversed, uncommitted: `git show 3eedfab80 -- native/src/rb3_app_gates.cpp | git apply -R`.
That is the exact defect that reached main: the gate calls `Changed(a, &target)` with the pre-436762d3f
roles. Then a cold `tools/native_health.sh --selftest` on that tree.

Predicted before the run: link 19/19 PASS, rb3-app FAIL `exit` rc 7 with ~75 PASS and 1 FAIL,
`runtime_failed=rb3-app:exit`, verdict FAIL rc 1. Observed, all as predicted:

```
  FAIL       rb3-app      -- EXIT rc=7; 75 gate(s) passed, 1 failed
               [FAIL] rb3-app poll sorter search id: fresh deps over bytes = next id 965 read 0 0 (want 0 0); ChangedBy(a, target) through a -> f -> target found 0, search id 1, both stamped 0; second search found 0; fresh mDeps node 0 (want 1 1 1 1 0)
             last output: RESULT: GATE FAILED (poll sorter search id)
NATIVE HEALTH: FAIL -- something is BROKEN (rc=1)
    - runtime FAILED: rb3-app:exit
NATIVE_GATE_RESULT verdict=PASS expected=19 verified=19 skipped=0 partial=0 failed=0 rc=0
NATIVE_HEALTH_RESULT verdict=FAIL link=PASS link_verified=19 link_expected=19 link_skipped=0 runtime=FAIL runtime_ran=19 runtime_total=19 gates_pass=689 gates_fail=1 unrunnable=none selftest=PASS scatter_unlinked=10 scatter_dirb=1 scatter_multihost=10 rc=1 handpose_controls=3/3 handpose_baseline_fail=1 runtime_crashed=0 runtime_failed=rb3-app:exit retail_config=12/12 unhandled_calls=0
```

The red is targeted: `runtime_failed` names rb3-app alone, the other 18 targets and all 23 selftest
controls stay as on the positive leg, and the link gate passes, so the link gate could not have
caught this. The pair is the control: the same tree minus the reversal (the positive leg) reads
rb3-app `OK ... 97 gate(s) passed`.

## The first positive run timed out rb3-render under load (not this change)

The first positive `--selftest` (run concurrently with the scratch tree's cold build; load average
59-71 on the box) read `runtime_failed=rb3-render:hang`. rb3-render had reached 370 `[PASS]` / 46k
log lines when the 120 s `NATIVE_HEALTH_TIMEOUT` hit; a healthy run prints 417 / 61.8k
(2026-11-24 logs). In the same window the control tree's rb3-render finished inside 120 s. The
positive leg above was re-run with `NATIVE_HEALTH_TIMEOUT=600`. rb3-app itself read `OK ... 97` in
both positive runs. The 120 s default is tight for rb3-render on a saturated box; not changed here.

## Deliberately not done

- **No in-script rb3-app control in `--selftest`.** rb3-app has no env hook that turns a
  construct-only gate red, and adding a test hook to `native/src/` was out of this lane's scope.
  The one existing negative path, `RB3_TITLE_UPDATE_DIR=<dir without patch_xbox.hdr>` (lane A2),
  does not fail a gate: it HANGS in a `DISK ERROR` loop until the timeout (measured: rc 124 at
  120 s, 4 PASS, 0 FAIL), so it would test the hang class at two minutes per selftest. rb3-app's
  rc 7 goes through the same `classify_run` EXIT branch the `exit-nonzero` control proves on every
  selftest; the scratch-build control above proves the end-to-end case once. A
  `RB3_APP_GATE_BREAK=<step>`-style hook in `rb3_app_gate()` would make it a standing control.
- **Construct-only only.** `RB3_APP_RUN=1` (the frame loop: `APP RAN N FRAMES`, 53 PASS) and the
  joypad gate (`RB3_APP_JOYPAD_GATE=1`) are not in the health run.
- Did not raise the 120 s default, touch `MILO_ENGINE_PIN`, or edit `NATIVE_HEALTH.md`'s older
  sections (one appended pointer only). Not landed.
