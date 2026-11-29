# bootasserts: rb3-app construct-only FAIL lines (2026-11-29)

Branch `bootasserts`, worktree `~/tmp/wt-bootasserts`. Not landed.

## Question

rb3-app's construct-only boot passed every gate but printed two FAIL lines
(`~/tmp/symempty_app/f1128_tu5.log`, from `~/tmp/symempty_app/run.sh`):

1. `SyncGameStartPanel.cpp Line: 119 Error: mState == kStartingSession` (log line 4076, inside gate A23 "offline game start")
2. `NetCacheMgr attempted to move straight from kNCMS_Nil to kNCMS_Unload!` (log line 4085, inside gate A28 "music library on_exit")

Does retail TU5 reach the same state on these paths? If it does not, fix native. If it does, prove from the retail bytes that the behaviour is retail's.

## Instrument note: fail strings prove nothing

Neither string exists in `orig/45410914/band.exe`, but that check cannot discriminate. The same scan found **all 12** MILO_FAIL format strings in NetCacheMgr.cpp, MusicLibraryStore.cpp, StorePanel.cpp and `band3/game/*.cpp` absent too. Retail compiles MILO_FAIL and MILO_ASSERT to no code (`src/system/os/Debug.h:194`: `((void)(args))` in the match build). So retail bytes cannot show whether either check existed in the source. They can only show what retail *does* on each path, and everything below rests on that.

## 1. SyncGameStartPanel: same state as retail; the FAIL is the gate's

**Mechanism.** A23 starts a game on TheNetSession from a fake sink. `NetSession::Poll` then sends `SyncStartGameMsg` to every session sink. That includes the boot's own SyncGameStartPanel, which is a sink from construction and sits idle in state 5 because it was never loaded. The panel's native `MILO_ASSERT(mState == kStartingSession)`, which is live under HX_NATIVE, fired.

**Retail bytes:**
- ctor `0x826A9180`: `lis r10,0x82CC; lwz r10,-0x508(r10)` is `TheNetSession` (0x82CBFAF8, per W16OR 2026-10-03 and NATIVE_STUB_GLOBALS 2026-11-22). Then `addi r3,r10,4` and `bl 0x82767BA0` (`MsgSource::AddSink`) at 0x826A9264. So retail's panel is a session sink before it is ever loaded, exactly as in native.
- `OnMsg(SyncStartGameMsg)` `0x826A97A0` (60 B): `bl 0x825BE2F0` (`IsLeaderLocal`), result unused. Then `li r10,5; stw r10,0x3c(r29)` at 0x826A97D0, and it returns DataNode 1. There is no compare and no branch. The match build scores this row fuzzy 100 / mpn 100.

**Conclusion.** On this path retail delivers the same message to the same idle panel and leaves `mState` = 5. That is the same state as native, with no diagnostic. Native's state does not differ. Only the native-only assert reports that the panel did not start this game.

**Change (gate hygiene, not a behaviour fix).** A23 now splices any SyncGameStartPanel sinks out of `TheNetSession->mSinks` for its synthetic start. The nodes, refs and order are unchanged, and the gate splices them back at their original indices afterwards. It reports `idle SyncGameStartPanel sinks parked N, restored with state kept N` and fails if any parked panel's state changed. This keeps a line-119 FAIL in a boot log meaning a real protocol break.

## 2. NetCacheMgr: native differed (a gate load-count leak); fixed

**Retail bytes:**
- `MusicLibraryStore` ctor `0x825BD458` calls `NetCacheMgr::Load` once (`bl 0x827CEA48` at 0x825BD4F0).
- The dtor `0x825BD618` calls neither Load nor Unload.
- `ClearPreview` `0x825BC908` calls `Unload` unconditionally (`bl 0x827CEA88` at 0x825BC98C) and stores `mState = 3` (0x825BC9C4).
- `Load` `0x827CEA48`: `++mLoadCount@0x60`. It enters kNCMS_Load only when the count is 1 and `mState@0x28 == -1`.
- `Unload` `0x827CEA88`: `--mLoadCount; SetState(2)`.
- `SetState` `0x827CE820`: no Nil->UnloadWaitForWrite test; Nil re-enters Load only while `mLoadCount > 0`.

Native's Load, Unload and SetState have the same transitions. Native's extra MILO_FAIL compiles to no code in the match build.

**Mechanism.** Gates A21 and A28 each run the store's ClearPreview (OnExit, or Handle(on_exit)), whose Unload balances the ctor's Load. Each gate then called `TheNetCacheMgr->Unload()` once more by hand. A21 left `mLoadCount` = -1. A28's ctor Load then brought it only to 0, so the state stayed kNCMS_Nil, and its ClearPreview Unload went Nil -> UnloadWaitForWrite. Retail would make the same silent transition if its count were -1. But retail's own Load and Unload pairs are balanced, so the -1 is native-only state, made by the gates. After A28 the count was -2, so any later Load would never have reached kNCMS_Load.

**Change.** A21 and A28 call the compensating Unload only when ClearPreview did not run (`store->mState != 3`, which is A28's unhandled path). Both now read `mLoadCount` before and after through the existing `Rb3AppNetCacheProbe` and fail unless the two are equal.

## Measurements (all from `~/tmp/wt-bootasserts/native/build/rb3-app`, same no610m wrapper and xbox-zip assets as run.sh)

| run | rc | `^FAIL` lines | `[PASS]` | notes |
|---|---|---|---|---|
| original f1128_tu5 (wt-absent2) | 0 | 2 | 97 | the two lines above |
| after (`~/tmp/bootasserts_run/final.log`) | 0 | 0 | 97 | same 97 gate names in the same order as the original; loads 0 -> 0 in A21 and A28; parked 1, kept 1 |
| control A: A21 `cleared = false` (old unconditional Unload) | 7 | 0 | – | `[FAIL] music library exit ... net cache loads 0 -> -1` |
| control B: A23 parking disabled | 0 | 1 | 97 | line-119 FAIL returns at line 4076; `parked 0` |

Predictions, made before each run: after = 0 FAIL lines (held); A = rc 7 with -1 (held); B = the FAIL returns while the gate passes (held).

## Not done

- The `NetCacheMgr::SetState` match row stays at fuzzy 96.13% (124 B); I did not look into it. Native's Nil->Unload MILO_FAIL is left in place: it is a no-code dev check, and it is what caught this leak.
- `tools/native_health.sh --selftest` was not run, because nothing under `src/` changed and this lane does not land. Run it before landing.
- The DTA instance count of SyncGameStartPanel was not established (the assets are packed). One instance was measured at runtime in this boot.
