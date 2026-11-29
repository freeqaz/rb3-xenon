# XENIADIFF: retail (Xenia) vs native (rb3-app) differential (2026-11-29)

Lane xeniadiff, branch `xeniadiff`, worktree `~/tmp/wt-xeniadiff`, base main `d496931a8`.
Xenia side: worktree `~/tmp/xeniadiff/xwt`, Xenia branch **`xeniadiff`** at `3a03935d2`, on top of
`rb3-update-mount-a63` `57c2484bb` (the `--update_root` mount). Landed in Xenia main as merge
`7e8435127` (rebased to `03e6d21ec` + `07884a1a6`; fork-regress S0 PASS, only the two added cvars).
Scratch, run dirs and logs: `~/tmp/xeniadiff/`.

## Goal

Run one input walk on retail RB3 (the unpatched clean TU5 `default.xex` on the Xenia fork) and on
native rb3-app. Compare what both can observe: the screen sequence, and the band score at song end,
read from guest memory. Then classify every difference as a native bug or an emulator/harness artifact.
Scope: one menu walk and one autoplayed song.

## What was built

| file | what |
|---|---|
| `tools/xeniadiff/setup.sh` | private Xenia game dir `~/tmp/xeniadiff/game`: `orig/45410914/default.xex` (sha256 `941ecfde…`, the CHECK TARGET IMAGE file) plus per-file links to `rb3/orig-assets/xbox-zip`, **the disc data rb3-app itself reads**. It also derives the mogg key table from `orig/45410914/rb3dx-archive/band.exe` and refuses anything but sha256 `4321690f…`. |
| `tools/xeniadiff/run_xenia.sh` | retail leg: `--update_root=orig/45410914/tu5-package` (the same TU5 files rb3-app's default probe mounts), profile seeded from `~/tmp/memcard/content_a`, `--scripted_input_file=<walk>`, `--rb3dx_ui_probe`, `--rb3_score_probe`, `XD_AUTOPLAY=1` adds `--rb3_autoplay`; 1 user, pad subtype 1 (gamepad, so the vocals slot, as native). |
| `tools/xeniadiff/run_native.sh` | native leg: a copied rb3-app binary, a fresh reflink of `content_a`, `MILO_INPUT_SCRIPT=<walk>`, `RB3_APP_DETERMINISTIC=1` (seed 0), and `XD_AUTOPLAY=1` adds `RB3_APP_AUTOPLAY=1`. |
| `tools/xeniadiff/walk_song_cg.txt`, `walk_menu.txt` | **one walk file per scenario, fed unchanged to both legs**. Both parsers take the `wait_screen <name>` / `+N <button>` format. |
| `tools/xeniadiff/compare.py` | reduces both logs to the in-order current-screen sequence, then aligns them (difflib). Lists the wait_screen outcomes side by side and compares the final band-score record. rc 0 agree / 1 differ / 2 unusable. |
| Xenia `3a03935d2` | two cvars, default off, on a separate host thread (`DiffProbe`), so the UI probe keeps its read-only contract. `--rb3_autoplay` is a **guest write**: every 100 ms it sets `BandUser::mAutoplay` (+0x7C of each `BandUserMgr::mUsers` element). That is the field rb3-app's `RB3_APP_AUTOPLAY` sets each frame, and the byte retail `GemPlayer::SetAutoplay` 0x826BC690 writes (`stb r4,0x7c(mUser)`). `--rb3_score_probe` is read-only and logs `RB3 SCORE: band acc A score S hit H miss M streak K` on change. |

Guest offsets, all **byte-verified on clean TU5** with `tools/va_disasm.py` (subagent read, field names
from `class_layout_report.py --exact`):

- `TheGame` `0x82E02128` -> `Game+0xDC` Band (the only `lwz r3,0xdc(r3); blr` in `.text`, called with
  TheGame at 0x826D0D70 and 0x825828BC).
- `Band+0x48` mAccumulatedScore (`Band::SetAccumulatedScore` 0x8269A5A0 `stw r4,0x48(r3)`).
- `Band+0x28` band performer (folded getter 0x827BEA30).
- `Performer+0x218` mScore, a float (`Performer::GetScore` 0x8269CB20 `lfs f13,0x218(r31)`).
- `Performer+0x10` Stats hit count (`BuildHitStreak` 0x82697A28) and `+0x14` miss count
  (`BuildMissStreak` 0x82697AA0).
- `Performer+0xDC` current streak (`Stats::SetCurrentStreak` 0x82697538 `stw r4,0xcc(r3)`, Stats at +0x10).

These are exactly the fields of the det record's band performer.

### Choices that make it one walk, and what they cost

- **Same profile bytes on both legs.** Xenia is seeded with rb3-app's own first-boot store
  `content_a` (`globaloptions`, `band3/save.dat`, `songcache`). These files are the same size and format
  as the Xenia seed A63 used (4,434,217 B `save.dat`, 62 B `globaloptions`; `songcache` byte-identical).
  So retail runs the first-time calibration path as native does. Prediction: retail would accept a save
  that native wrote. Confirmed: it boots into `first_time_calibration` with no corrupt-save dialog.
- **Harness autopilots dropped.** `--rb3dx_skip_calibration` and `--rb3dx_autoconfirm_parts` are not
  passed, so only the walk's presses drive the menus. Kept: `--rb3_tu5_app_run_direct`,
  `--rb3_no_char_preview`, `--rb3dx_offline_join` (there is no Live account headless).
- **Tick base differs.** A `+N` tick is one frame in rb3-app (a virtual 30 Hz clock under
  `RB3_APP_DETERMINISTIC`) and 50 ms in Xenia's nop driver. Every offset is relative to a screen, so this
  changes the wall time between presses but not their order.
- **Sampling differs.** Native records the current screen at every frame start. Xenia's probe polls
  every 250 ms. A screen shorter than about 250 ms can therefore be missing or caught on the Xenia
  side only.

## Results

Runs: `~/tmp/xeniadiff/runs/{x,n}_{menu,song}/run.log`. Binaries: xenia-headless sha256 `6a6a77e4d2cc…`
(Checked, branch `xeniadiff`), rb3-app `f0886be9039e…` (this worktree, main `d496931a8`). The four runs
ran concurrently under the shared `gpu1.lock`. Comparer output: `~/tmp/xeniadiff/cmp_{menu,song}.txt`.

Predictions before the runs:
- The screen sequences match through part_difficulty.
- Both song legs reach game_screen and then coop_endgame_screen.
- With autoplay, the final band score and hit count match and misses are 0.
- The likely differences are Xenia's speed and its intro movie.

### Menu walk (`walk_menu.txt`): boot, calibration, hints, hub, song select, part/difficulty, back out to hub

**All 13 waits SATISFIED on both legs, in the same order. 19 of 20 in-order screens match.**

Comparer output `~/tmp/xeniadiff/cmp_menu.txt` (rc 1, for the single row marked `!`):

| # | retail (Xenia) | native | |
|---|---|---|---|
| 1-12 | intro_movie, splash, first_time_calibration, splash, cal_welcome, cal_manual_audio, cal_manual_video, cal_manual_complete, main_hub, meta_loading_main, hint_goalcomplete, meta_loading_main | same | = |
| 13 | **main_hub_screen** | - | ! |
| 14-20 | hint_rb3_welcome, main_hub, song_select_enter, song_select, part_difficulty, song_select, main_hub | same | = |

Predictions held, including native's one-frame `main_hub_screen` / `meta_loading_main_screen` blips
between calibration and the hints, which retail shows too. A first-boot store that native wrote is
accepted by retail.

### Song walk (`walk_song_cg.txt`): same prefix, then 4 x A on part_difficulty, autoplay, endgame

**Native** (`n_song`): `songs/chinagrove/`; screens tv3_a_screen, then game_screen for 10,399+ frames,
then `coop_endgame_screen` at frame 15050 (wait SATISFIED). 0 `FAIL` lines.
Final record: band performer score **22700**, band hit/miss/streak 0/0/0, `band acc 0`. Player p0
(vocals, `auto 1`): score 22700, **25 phrases hit, 0 missed**, 5.0 stars, crowd 1.0.

**Retail** (`x_song`): the same prefix through part_difficulty, then **tv3_b_screen**, then game_screen.
`--rb3_autoplay` armed `mAutoplay` on BandUserMgr users 0-3 at boot. The score probe reads the band
performer rising with hit/miss/streak 0/0/0 and `band acc 0`, the same shape as native's band row.
It read 13,000 after 18 steps when this record was written. **The run was still in progress and is not
finished in this record** (see Classification row 4 and Next step).

Distinct band-score steps (`compare.py`, `score steps`):

```
retail: 700, 900, 1600, 2000, 2600, 3400, 4200, 5000, 5800, 6600, 7400, 8200, 9000, 9800, 10600, ...
native: 200, 600, 1200, 2000, 2800, 3600, 4400, 5200, 6000, 6800, 7600, 8400, 9200, 10000, 10800, ...
```

Native's ramp is 200 per phrase times a multiplier climbing 1x to 4x, then +800 per phrase. Retail
also settles into +800 per phrase, but its opening (700, +200, +700, +400, +600) is not the same
phrase list. **Prediction failed: the two legs did not play the same chart.** The retail frame dump
gives the reason. At swap 7200 (`runs/x_song/frames/frame_7200.ppm`, sheet
`~/tmp/xeniadiff/x_song_sheet.png`) the song-select cursor sits on **Centerfold** (The J. Geils Band),
one row above China Grove. The Xenia log shows all 16 song-select DOWNs delivered
(`DC3 Script: pressing 0x0002`: 17 lines, of which 1 is on hint_rb3_welcome). So retail consumed one DOWN
fewer than native and A'd a different song.

## Classification

| # | difference | class | evidence |
|---|---|---|---|
| 1 | menu: extra `main_hub_screen` between `meta_loading_main_screen` and `hint_rb3_welcome_screen`, in retail `x_menu` only | **harness artifact** (250 ms probe sampling / retail run-to-run variance) | the retail `x_song` leg ran the byte-identical walk prefix on the same binary and does **not** show it; native samples every frame and never shows it there |
| 2 | `song_select_enter_screen` missing from retail `x_song` (present in `x_menu` and native) | **harness artifact** (probe sampling) | native dwell is 10 frames (~0.33 s); the other retail leg caught it |
| 3 | loading screen `tv3_b_screen` (retail) vs `tv3_a_screen` (native) | **harness artifact** (RNG seed) | a random pick: fork-regress S4 records `tv3_a` / `tv3_c` across retail runs of one binary; native is pinned to seed 0 and retail has no seed cvar |
| 4 | song: retail played a different song (Centerfold, one row above) from native (China Grove) | **harness artifact (input pacing under emulator load), pending one confirming rerun** | all 16 DOWNs were delivered, so the game dropped one. A63's Xenia run (`a63/cg_vocals2.txt`, 16 DOWNs 1 s apart) landed on China Grove with the same count, and this walk spaces them 0.6 s apart (12 ticks x 50 ms) while 4 runs shared the box. Native consumes all 16 at 0.4 s spacing. Not attributable to native |
| 5 | band score trajectory and final value differ | **consequence of 4** (different chart), so not classified on its own | the band row has the same shape on both (`band acc 0`, band hit/miss/streak 0, score rising), and both settle into +800 per phrase at 4x |
| 6 | intro movie: about 70 s on retail vs 29 frames on native | **harness config** | rb3-app plays movies only with `RB3_APP_MOVIES`; the walk has no intro press, so the order is unchanged |

**Native bugs found: none.** Every difference in this pair is explained by the instrument (probe
sampling, RNG, press pacing on the emulator). The one observable that could have shown a scoring bug
(the song) is inconclusive because the legs played different charts.

### Rerun at 1 s spacing (coordinator, 2026-11-29)

The 16 song-select DOWNs are now 20 ticks apart (`+52` ... `+352`, then `+380 a`): 1 s in Xenia,
20 frames in rb3-app. Legs were run one at a time (only the xclean A/B queue shared the machine).

| run | retail time cap | retail song | common score steps | retail last score |
|---|---|---|---|---|
| `x_song1s` vs `n_song1s` | 880 s | China Grove | 18 of 18, identical | 13,200 |
| `x_song1sL` vs `n_song1s` | 1,580 s | China Grove | 22 of 22, identical | 16,400 |
| `x_song1sX` vs `n_song1s` | 2,980 s | China Grove | 23 of 23, identical | 17,200 |

Prediction before the rerun: same song, full common prefix, final band fields agree. Result: the
same song (retail's first step is 200, as native's; the Centerfold run's was 700) and every score
step retail reached equals native's. **Final score not compared:** no retail run reached the end of
the song. Not a stall. Native scores 17,200 at song second 126.8, then has no phrase until 21,100 at
179.2 s, and the song ends at 204.8 s (179.2 / 204.8 = 87.5%). Retail's last dumped frame
(`x_song1sX/frames/frame_165600.ppm`) shows 87% song progress, 17,200, and an empty vocal lane. So
retail ran out of time just before native's next step. Native's last three steps (21,100, 21,900,
22,700) remain unchecked on retail.

Why so slow: the Xenia binary is the Checked build, and stock upstream `XELOGAPU` logs every XMA
context kick at Info level (2,043,953 lines in the 2,980 s run; `log_level = 2` does not filter it).
Next try: a Release Xenia build, or a cap near 4,000 s.

Native verdict for this walk: no native bug found. Menus 19/20 screens (the extra row is Xenia's
250 ms poll); song identical over 23 score steps.

### Next step (first thing the next lane should do)

Re-space the 16 song-select DOWNs to 1 s on Xenia, for example `+60 down` ... `+360 down` step 20 as in
`a63/cg_vocals2.txt`. rb3-app is fine with any spacing; keep **one** shared file. Then rerun the song pair
and check `compare.py` `score steps` for a full common prefix and `final band fields AGREE`. Add a check
that refuses a song pair whose retail song-select frame does not show the intended song: either
`--log_level` file opens for `songs/<x>/`, or a guest read of the song-select selection.

## What this instrument cannot see (not done)

- Per-player values on the retail side. The score probe reads the band performer only. The per-player
  values need `Game`'s player list, which was not located. Native prints p0 as well.
- The song's identity on the retail side. At the default log level Xenia logs no `songs/<x>/` path, so the
  retail leg is identified as China Grove only from the same press list, the screen path and the score.
  Native logs `songs/chinagrove/`.
- Timing. The two clocks are not comparable (virtual 30 Hz vs real 50 ms ticks under load). Frame counts
  and wall times are not compared.
- Venue, tv3 screen and other RNG-driven choices. Retail has no seed cvar.
- Multi-instrument "band" play. The walk has one user on one gamepad (the vocals slot). A guitar or drums
  pad (`--scripted_pad_subtypes=1,8` with `--local_user_count=2` on Xenia, `RB3_APP_EXTRA_PADS` /
  `RB3_APP_JOYPAD_KIND` on native) is the next step.
- No repeat runs. There is one run per leg per scenario, so a native-vs-retail difference that is also
  retail-vs-retail variance can only be identified where two retail legs share a walk prefix (they do
  here: the menu and song walks share everything up to part_difficulty).
- `src/` is untouched, so the native gate was not run (it is required only before landing `src/` changes).
  Nothing was landed.

## Reproduce

```bash
W=~/tmp/wt-xeniadiff/tools/xeniadiff
$W/setup.sh
cp ~/tmp/wt-xeniadiff/native/build/rb3-app ~/tmp/xeniadiff/bin-app
# Xenia binary: Xenia fork main >= 7e8435127: make -C ~/code/milohax/xenia/build xenia-headless config=checked_linux -j16
#   (the lane built it in worktree ~/tmp/xeniadiff/xwt, removed after landing)
#   (Xenia worktree made incrementally per a63 HANDOFF §1: symlinked submodules, reflinked build, backdated mtimes)
XD_AUTOPLAY=1 $W/run_xenia.sh song $W/walk_song_cg.txt 900     # sandbox off (Vulkan / GPU lock)
XD_AUTOPLAY=1 $W/run_native.sh song $W/walk_song_cg.txt 600
$W/run_xenia.sh menu $W/walk_menu.txt 420; $W/run_native.sh menu $W/walk_menu.txt 240
cd ~/tmp/xeniadiff/runs && python3 -I $W/compare.py x_song/run.log n_song/run.log
```
