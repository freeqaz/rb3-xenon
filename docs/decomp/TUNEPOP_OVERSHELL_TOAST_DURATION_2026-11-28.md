# TUNEPOP: how long the "Tune Up Unlocked" toast stays up (retail TU5 vs rb3-app), 2026-11-28

Question (from the walk60 A81 handoff, `~/tmp/claude-1000/rb3-scout/a81/HANDOFF.md` §5):
the toast on rb3-app's main hub is up about 6.9 s in a legacy 30 Hz deterministic walk
and about 4.65 s at `RB3_APP_HZ=60`. What times it in retail, and which native length is wrong?

## Answer

- **Retail times the toast with the overshell slot's `PassiveMessageQueue`: 5000 ms of real
  time** from `show_message` to `hide_message`, then the `hide.trg` fade. It is not the
  `PassiveMessagesPanel` queue (6000 ms) that the handoff pointed at.
- **The 60 Hz native run matches retail**: the toast was held for 5017 ms of Timer and
  5.007 s of UI clock.
- **The legacy 30 Hz length is a harness-clock artifact, not game code.** The Timer held
  5007 ms, but over that window the fixed-step UI clock and the frame count advanced
  7.13 s, because the virtual Timer started 2.09 s ahead of the 30 Hz grid and stood still
  while the grid caught up.
- **No source fix:** native game code already does what retail does. Legacy mode is the
  pre-framerate harness clock. It was already known to freeze the Timer after long frames
  (`native/src/rb3_app_determinism.cpp`, the framerate-lane comment in
  `rb3_app_determinism_frame`), and harness runs default to 60 Hz on main now.

## Retail evidence (clean TU5 `band.exe`, `tools/va_disasm.py`)

- `OvershellSlot::Poll` 0x825D85B0 calls `PassiveMessageQueue::Poll` 0x825CEAE8
  (`bl 0x825ceae8` at 0x825D85C8).
- `PassiveMessageQueue::Poll` 0x825CEAE8 tests `mTimer` running (`this+0x3c`, i.e. Timer at
  `+0x18`, `mRunning` at `+0x24` of it), calls `Timer::SplitMs` 0x82270188 and compares
  against the float at `this+8` (`mMessageDuration`). It then stops the timer inline with
  `mftb` and sends `hide_message`. `SplitMs` reads `mftb` (the hardware time base), so the
  hold is real time and does not depend on the frame rate. Our `src/band3/meta_band/PassiveMessenger.cpp` matches it.
- `OvershellSlot::SetTypeDef` 0x825D8498 does `DataArray::FindData(msg_duration, float&)`
  0x8274C848 and, if it is found, passes the value to the queue at `this+0x98` through 0x822737D0. That is
  the same setter `PassiveMessagesPanel::SetTypeDef` 0x82628DA0 calls.
- Data: TU5's patch ark overrides `ui/overshell/gen/overshell.dtb` (the 52-entry
  `orig/45410914/tu5-package` ark also carries `overshell_dir.dtb` and `slot_states.dtb`).
  Decrypted and loaded with `tools/retail_boot_config.py`'s `Loader` (macros `HX_XBOX HX_NG _SHIP
  REGION_NA`), both the base-game file and the TU5 one have the slot type-def lines:
  - `(msg_duration 5000)`
  - `(show_message {{overshell_player_message find show.trg} trigger} {overshell_player_message set_showing TRUE})`
  - `(hide_message {{overshell_player_message find hide.trg} trigger})`
  - `(is_message_hiding {> {{overshell_player_message find hide.trg} end_time} {taskmgr ui_seconds}})`

  The handler blocks in the two files are identical (diff empty). The 6000 ms value is
  `ui/gen/meta.dtb`'s `passive_messages_panel` (`msg_duration 6000`, `meter_anim_delay 500`),
  which drives the other queue.
- So on retail the toast is visible for the `show.trg` fade-in, plus 5.0 s of `mftb` time
  measured from `show_message`, plus the `hide.trg` fade-out on the UI clock (which also reads
  a Timer, `UIManager::Poll` 0x82803F00). The next message waits until `hide.trg` ends.

## Native measurement (gdb on the A81 binary)

- Binary: `~/tmp/claude-1000/rb3-scout/a81/bin/rb3-app`, sha256 `ae487635…`, built at
  f25eee490 before the 2026-11-28 reboot. Walks: seed 4 and `RB3_APP_DETERMINISTIC=1`,
  `a54/walk_cg.txt` with `RB3_APP_HZ=legacy` and `a81/walk_cg60.txt` with `RB3_APP_HZ=60`.
  These are the peer's `tl`/`t60` runs: frame 1 det state is `c47fc380` in both.
- gdb logged `SetMessageDuration`, `HandlePassiveMessage` and `EventTrigger::Trigger`,
  with `gFramesStarted` and `gVirtNs`. Script and logs:
  `~/tmp/tunepop_scratch/gdbrun/{cmds.gdb,run.sh,r_gl/run.log,r_g60/run.log}`.
  - **Not reusable as is:** `run.sh` uses the nv615-userspace Vulkan env, which has
    found no drivers since the reboot.
- Durations at boot, in both modes: one `PassiveMessagesPanel` queue gets 6000.0, and four
  `OvershellSlot` queues get 5000.0. The toast's show call (`HandlePassiveMessage`) runs on
  one slot queue, and its `show.trg` backtrace runs through `OvershellSlot::Handle` and
  `PassiveMessageQueue::Poll`.
- The hide was identified by timing, not by a full backtrace: the gdb backtraces stop at
  12 frames, before the caller. It is the single `UITrigger` fired on the first frame whose
  Timer passed show + 5000 ms, about 19 frames before the toast vanishes in the peer's shots.

| leg | show (frame, virt ms) | hide (frame, virt ms) | Timer show→hide | frames | UI clock show→hide (det `ui`) | peer's on-screen window |
|---|---|---|---|---|---|---|
| legacy 30 Hz | 315, 1012592.656 | 528, 1017600.023 | **5007 ms** | 213 (7.10 s at 1/30) | 9.4667 → 16.6001 = **7.133 s** | ~339–~547 = 6.9 s |
| 60 Hz | 560, 1021019.227 | 854, 1026036.063 | **5017 ms** | 294 (4.90 s at 1/60) | 10.9665 → 15.9730 = **5.007 s** | ~593–~872 = 4.65 s |

- **Legacy mechanism:** the legacy grid starts frame N at `1e12 ns + N × 33,333,333 ns`.
  - At the show (frame 315) the grid read 1010500.000 ms and the Timer 1012592.656 ms,
    **2092.7 ms ahead** of the grid. Earlier loads, at 1 µs per clock read, had pushed it there.
  - At the hide (frame 528) the grid reads 1017600.000 ms and the Timer 1017600.023, so the
    Timer is pinned to the frame start.
  - In between, the Timer advanced only by clock reads until the grid caught up. The queue's
    5000 ms crossed exactly when the grid reached show + 5000 ms, while the fixed-step UI
    clock (and every UI animation) ran 7.13 s.
  - Real hardware can't do this: there `mftb` and the UI Timer are one clock.
- **60 Hz:** the frame start never lags the Timer, because a long frame presents at the next
  1/60 boundary. The Timer and the UI clock agree (5017 vs 5007 ms; they are sampled at
  different points in the frame). The frame count reads 117 ms short, which is the vsync
  boundaries the load frames skipped. Retail would skip them too.
- **Why the peer's 4.65 s is shorter than 5 s:** it counts frames / 60 over the fully
  visible part. It leaves out the 33-frame fade-in after the show (560→593, 0.54 s UI) and
  the skipped vsyncs. Show to disappearance reads 10.9665 → 16.2730 = 5.31 s of UI clock:
  5.0 s of hold plus the hide fade.

## Not done / open

- **Fade lengths not measured precisely.**
  - The legacy fade-in looks longer: show 315 → visible 339 is 0.80 s of UI clock, against
    0.54 s at 60 Hz.
  - So does the fade-out: hide 528 → gone ~547 is ~0.63 s, against ~0.30–0.38 s at 60 Hz
    (shot 875 still shows a faint toast).
  - The end markers come from the peer's 3- and 5-frame sweeps and visual thresholds. I did
    not read `show.trg`/`hide.trg` out of `overshell_player_message.milo`, and I did not
    re-run with a 1-frame sweep (PIL is gone from the post-reboot Python, and the runner env
    is dead).
  - This does not affect the hold, which is set by the 5000 ms Timer and is right in both modes.
- No re-run on main 4a6402d4f. The det RNG moved (9d0a07794), so frame numbers will
  differ there, but the clock mechanism above does not depend on the RNG.
- No code change. Making the legacy clock keep the Timer and the fixed-step UI clock together
  would change every legacy det baseline, and legacy is being retired in favour of 60 Hz.
