# MICWALK3: the sung mic late, early, off pitch, and in 3-part harmony (2026-11-29)

Lane micwalk3, branch `micwalk3` (rebased onto main `4a6402d4f` after the 2026-11-28 reboot),
worktree `~/tmp/wt-micwalk3`. Scratch, logs and binaries: `~/tmp/micwalk3/`. Scripts are committed
in `tools/rb3_app_walks/micwalk3/`. Every run: `RB3_APP_HZ=60` (`runb.sh` doubles the legacy frame
cap it is given), `RB3_APP_DETERMINISTIC=1 RB3_APP_DET_HARM=1`, system NVIDIA driver (main's
nvenv runner, no nv615 env), a fresh reflink copy of `memcard/content_a`, shared `gpu1.lock`.
Binary `bin-1` sha256 `c91530475e32` (tip `a8c7fe259`). Not landed.

## Goal

MICWALK2 left the mic's timing, pitch error and 3-part harmony open: its synthetic singer always
sang on time and on pitch, and its song had two parts. This lane makes the singer late, early and
off pitch, sings a 3-part song with three mics, and checks every scoring function those runs go
through against the clean TU5 bytes.

## What changed

| commit | what |
|---|---|
| `a8c7fe259` | `RB3_APP_SUNG_MIC_OFFSET_MS`, `RB3_APP_SUNG_MIC_DETUNE_PART`, per-part judging-window line |
| this one | walk scripts and this record |

- `RB3_APP_SUNG_MIC_OFFSET_MS=<ms>`: at song time t the mic sings what an on-time singer sang at
  t − ms (positive is late, negative early). Notes, taps and freestyle tones all move.
- `RB3_APP_SUNG_MIC_DETUNE_PART=<k>`: `_DETUNE` applies to mic k only (default every mic).
- Once per note list, per part: `rb3-app-mic: part K notes N slop S pitch_margin M pitch_sigma Σ
  phrase_value V`, read from the VocalPart (`SetDifficultyVariables`).

Only `native/src/rb3_app_mic_native.cpp` (an rb3-app harness file) changed; no X360 TU is touched,
so nothing was priced with `ab_measure.py`.

## Judging windows (the new `rb3-app-mic: part` line)

| difficulty | slop | pitch_margin | pitch_sigma | phrase_value |
|---|---|---|---|---|
| Easy (harmony walk) | 180 ms | 3.80 | 6.2712 | 200 |
| Expert (`walk_d3.txt`) | 120 ms | 1.20 | 0.6254 | 1000 |

`pitch_sigma` = −margin²/ln 0.1 (`SetDifficultyVariables`): 3.8²/2.3026 = 6.271, 1.2²/2.3026 =
0.6254, as printed.

## Songs (det RNG moved on main `9d0a07794`; run set 0, `walk_harm.txt`, 3 mics, 1,500 legacy frames)

Seeds 0, 1, 2, 3, 6 give 3-part songs. Seed 0 is `coldasice` in the harmony walk (parts 332 / 85 /
72 notes, harmony in 19 and 23 of 32 phrases). The same seed in `walk_d3.txt` (Expert solo) is a
356-note, 34-phrase solo song with no unpitched notes and no tambourine gems.

## Predictions (written before the matrix ran, from the matched source)

- Timing: `GetNoteRange` keeps a note in range over [start − slop, end + slop], and
  `GetSloppyPitch` accepts any pitch the note has inside [t − slop, t + slop]. `ScoreNote` zeroes a
  frame whose `GetNoteSliceWeight` is 0, and that weight is **0 before the note's start, a √ ramp
  over the first 150 ms, and 1 after the note's end**. So a late singer within slop should lose
  little (the ramp frames) and win the tail back. An early singer loses the tail (it has moved
  on) and gets nothing for the frames it sings before the onset. Past slop, both fall off.
- Pitch: exp(−d²/σ) for |d| ≤ margin, else 0, with octave folding when the pitch-class distance
  is ≤ 2.5. Expert: 0.5 st → 0.67 per frame, 1.0 → 0.20, 1.5 → 0 (past 1.2), 12 → full.

I predicted late and early would be roughly symmetric inside slop. **That was wrong**: late is
tolerated and early is not (below), which is what the slice-weight asymmetry says once it is read
whole.

## Results

Binary `bin-1`, seed 0, 60 Hz. Runs were cut at 5,000 legacy frames (10,000 at 60 Hz) for time.
The five Expert harmony runs (HX*) were stopped at about frame 4,800, before their first harmony
phrase, to free CPU, and are not used.

### Expert solo, late and early (run set 1), at frame 7,200 (11 phrases)

| run | offset | hit / miss | score |
|---|---|---|---|
| XA | autoplay | 11 / 0 | 38,000 |
| X0 | on time | 11 / 0 | 38,000 |
| XL50 | late 50 ms | 11 / 0 | 38,000 |
| XL100 | late 100 ms | 11 / 0 | 38,000 |
| XE50 | early 50 ms | 10 / 1 | 31,952 |
| XE100 | early 100 ms | 4 / 7 | 14,003 |
| XL200 | late 200 ms (> slop) | 2 / 9 | 11,457 |
| XE200 | early 200 ms | 1 / 7 (at frame 5,475) | 6,728 |
| XL400 / XE400 | ±400 ms | 0 / 5, 0 / 4 (at 4,786 / 4,535) | 2,997 / 2,058 |

X0, XL50 and XL100 have the hit timeline of autoplay frame for frame (`hits.py`: 12 identical
change rows). One caveat: the "on time" mic is already somewhat late, by the detector's window.
`GetRecentBuf` is the 0x600 samples (96 ms) ending now, so the analysed pitch is centred about
48 ms in the past. Retail's tolerance for lateness absorbs that, and "early 50 ms" is roughly a
singer exactly on the beat as the detector sees it. That is the first offset that costs a phrase.

### Easy 3-part harmony, three mics (run set 2), to song frame 10,000 (18 phrases)

| run | input | score | hit / miss | hstat | dbl | tri | vpc |
|---|---|---|---|---|---|---|---|
| HA | autoplay | 14,720 | 18 / 0 | 380 | 10/10 | 9/9 | 1/1/1 |
| HS | 3 mics on time | 14,720 | 18 / 0 | 380 | 10/10 | 9/9 | 1/1/1 |
| HL | 3 mics late 200 ms | 14,720 | 18 / 0 | 380 | 10/10 | **8/9** | 1/0.9989/1 |
| HE | 3 mics early 200 ms | 14,720 | 18 / 0 | 380 | 10/10 | 9/9 | 1/1/1 |
| HD | mic 1 3 st flat | **14,336** | 18 / 0 | **284** | 9/10 | **0/9** | 1/**0.5766**/**0.9393** |

HS, HL and HE share autoplay's hit timeline (`hits.py` md5 `7f50c936` for all four). HL's lost
triple is part 1's short phrase 5: 396.4 of its 429.3 cap at the phrase boundary (autoplay and
HE reach 429.3). The late singer's last 200 ms falls after the boundary
`VocalPlayer::HandlePhraseEnd` scores at. On Easy, early singing loses only frames that the
180 ms slop and the cap growth absorb.

HD: singer 1 (3 semitones flat, inside Easy's 3.8 margin, about 0.24 per frame) is reassigned by
`VocalPlayer::FindBestPart`. Singer 1 spent 1,476 frames on part 1, 231 on part 2 and 70 on
part 0. Singer 2 spent 229 frames on part 1. A part sung a minor third flat sits near the
harmony line below it, so the greedy assignment swaps the two singers. Part 2's percentage drops
to 0.9393 although mic 2 sang it perfectly.

### Expert solo, off pitch (detune runs, started after the HX* stop), at frame 7,200

| run | detune | hit / miss | score | end state |
|---|---|---|---|---|
| X0 | 0 | 11 / 0 | 38,000 | playing |
| XD0.5 | 0.5 st (0.67 per frame) | 10 / 1 | 34,987 | playing |
| XD1 | 1.0 st (0.20 per frame) | 0 / 3 | 1,198 | crowd 0.0 by frame 4,400, `lose_screen` by 7,000 |
| XD1.5 | 1.5 st (past the 1.2 margin, 0) | 0 / 3 | 501 | band fails, as XD1 |
| XD12 | +12 st (octave) | 11 / 0 | 38,000 | identical to X0's hit timeline |

The prediction held: half a semitone costs one phrase, a semitone or more fails the band out on
Expert, and an octave is folded by `ScoreNote` (pitch-class distance ≤ 2.5) and scores exactly
like on-pitch. XD1.5's 501 points with a 1.5 st error that is past the margin come from
`GetSloppyPitch` picking a neighbouring pitch inside ±slop (glides and adjacent notes within
1.2 st of the sung pitch); not traced frame by frame.

## Retail-byte proofs (clean TU5, `bin/objdiff-cli diff` at the graded ruler, `orig/45410914/band.exe`)

Every function that decides a late, early, off-pitch or harmony score:

| function | report.json fuzzy | proof |
|---|---|---|
| `VocalPart::GetNoteRange`, `GetSloppyPitch`, `ScoreNote`, `CalculateScore`, `CouldScoreAgainstPart`, `AddPhrasePoints`, `CalcNoteWeights`, `PitchBetween`, `VocalNote::PitchAt`, `VocalNoteList::PitchAt` | 100 | byte-matched |
| `Singer::Poll_`, `Singer::HandlePhraseEnd`, `VocalPlayer::GetCompensatedTime`, `FindBestPart`, `HandlePhraseEnd` | 100 | byte-matched |
| `VocalPart::GetNoteSliceWeight` 0x826F2148 | 98.76 | 121/121 opcodes equal; the 28 differing args are FPR numbers and placeholder labels. Every constant read from band.exe through the section table equals ours: 150.0 (0x820F3A50), 0.0, 1.0, double 0.5, 4/7 as float (0x820F3A44) and as double (0x820F3A48), 0.5, 2.0, and `kFrameTimeMs` 0x82C75B1C = 16.666668 (`.data`; its only two users are this function) |
| `VocalPart::HandlePhraseEnd` | 99.96 | one `mullw` with commuted operands |
| `VocalPart::GetBestHit` | 96.97 | 130 equal; one `stfs` and one `mr` moved (2 insert + 2 delete of the same instructions) |
| `PitchDetector::AnalyzeBlock` | 96.27 | scheduling: the same loads, `divw` and `fcfid` reordered, one `li`/`mr` pair swapped |
| `ShiftedDotProduct` (SndAnalysis) | 80.56 | hand-traced: the same `n/2` and `n/4` trip counts, the same splat-to-permute pairing (splat1×perm0, splat2×perm1, splat3×perm2), the same accumulator copy-and-reset and slow path. Retail's permute table 0x8219B0E0 (48 B) is byte-identical to our `sShiftPerm` |
| `VocalPart::CalcPhraseScoreMax` | 76.96 | not re-traced; MICWALK2 and HARMWALK traced it to retail reloading the phrase bounds each iteration (register allocation) |
| `Singer::ResolveAmbiguity` | 99.47 | HARMWALK: commuted `lfsx`/`stfsx` operands and one commuted `fadds` |

Native-only arms (read-only audit of every `HX_NATIVE`/`RB3_NATIVE_APP` arm in VocalPart, Singer,
VocalPlayer, GameMic, GameMicManager, VoiceBeat, PitchDetector): none that is live in rb3-app
changes the range, pitch, slice-weight, hit/miss, part-choice or compensated-time math. Three
live arms zero state that retail leaves uninitialized, and none of them showed in these runs:
`VocalPart` ctor `unk38 = 0` (`VocalPart.cpp:21`, the phrase cap before the first phrase
boundary), `FindBestPart`'s hoisted `fTargetPitch = 0` (`VocalPlayer.cpp:1021`, talky notes in
harmony; does not choose the part), and `VoiceBeat`'s energies set to 0 (`VoiceBeat.cpp:19`,
converges within milliseconds).

## No native bug found

Late, early, off-pitch and 3-mic harmony scoring all behave as the retail bytes say. The
late/early asymmetry, the phrase-end cut-off and the singer swap in a detuned harmony all follow
from byte-matched or hand-proven functions. No fix landed.

Side finding: micwalk2's `tools/rb3_app_walks/micwalk2/rd.py` reads a VA at its RVA as a file
offset. That is correct for `.rdata` (VA 0x400 = file 0x400) and wrong for `.data` (VA 0xC64400,
file 0xC52000): it read `kFrameTimeMs` as 0.0. micwalk2's quoted `.rdata` reads stand. Use
`tools/va_disasm.py` or a section-table read for `.data`.

## Not done

- Expert 3-part harmony (HX*): started, stopped before the first harmony phrase (time).
- Runs cut at 10,000 frames at 60 Hz (song not finished), seed 0 only, no repeat-determinism pass,
  no Xenia/retail run. `tools/native_health.sh --selftest` not run (no `src/` change).
- Late/early tambourine taps (`_TAMB` with `_OFFSET_MS`) not run.
