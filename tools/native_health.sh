#!/usr/bin/env bash
# Collected NATIVE health measurement: LINK + RUNTIME + SCATTER, one line.
#
# WHY THIS EXISTS
# ---------------
# Native progress was measured by ONE instrument, `tools/native_build_gate.sh`,
# and that instrument asserts only that 18 targets LINK. Its own header says so:
# it proves targets link, not that they RUN. An executable that segfaults on the
# first instruction passes it.
#
# Real runtime instruments already existed -- rb3-render (~27 Gate() sites),
# rb3-milo (12), rb3-ark (11, with a REAL negative control) -- but they were
# MANUAL, UNSCHEDULED and UNCOLLECTED. Nothing ran them, nothing recorded their
# numbers, and nothing noticed when one stopped being runnable at all. Lane
# S5-NATIVE measured exactly that: rb3-render has been unable to reach 24 of its
# 27 gates on this machine because the host's Vulkan ICD is broken, and no
# artifact anywhere recorded the fact.
#
# ✅ RESOLVED 2026-09-10 (lane N1-GPUGATES): the NVIDIA module was reloaded on a
# package update -- no reboot -- and rb3-render now runs to completion. Verified
# FUNCTIONALLY, not by version string: vkCreateInstance returns VK_SUCCESS and
# enumerates 2 physical devices.
#
# ⛔ And the first run on a working GPU immediately refuted this script's own
# selftest: `render-stale` was being credited as a WORKING CONTROL over a
# PRE-EXISTING RED, because the pair it checked was the WRONG PAIR. See the
# delta-scored handpose block below -- that defect is the single most important
# thing this file has produced, and it was invisible while the GPU was broken.
#
# `tools/scatter_audit.py` had the same disease in the other direction: it still
# RAN, and its headline count had drifted 42 -> 47 unnoticed, because the 42 was
# recorded in a dated plan doc (docs/plans/x10-band-geometry-2026-08-03.md:188)
# that nothing re-reads.
#
# So this script does three things the link gate does not:
#   1. RUNS EVERY native target (all 18 since W16-PE; 19 since health19 added
#      rb3-app's construct-only boot, 2026-11-28) on real data and FAILS on
#      a crash, a hang, a nonzero exit, a [FAIL] line, or a run that exits 0
#      without printing its completion line; counts gate verdicts where the
#      target prints them. (Before W16-PE it ran 4 of 18, which is how
#      rb3-vocal2/rb3-harmony crashed for two months with every check green.)
#   2. Has a --selftest that DEMONSTRATES the negative controls go red.
#      A runtime gate nobody has shown able to FAIL is worth nothing, and this
#      repo's ledger of vacuous gates is long (the native gate itself once
#      counted stale executables off disk and could not fail; report_result's
#      only gate into COMPLETE had never once fired).
#   3. Emits ONE machine-readable line, so the numbers can be diffed against a
#      committed artifact instead of living in a lane's transcript.
#
# WHAT IT DELIBERATELY DOES NOT DO
#   It is NOT wired into CI and NOT wired into the default ninja build. CI has
#   zero native coverage today, and adding a slow (cold: ~6 min) or
#   environment-dependent edge to every build is its own harm. See the cadence
#   recommendation in docs/decomp/NATIVE_HEALTH.md.
#
# USAGE
#     tools/native_health.sh [project_dir] [--selftest] [--skip-link]
#
#     --selftest   additionally exercise every negative control and REQUIRE each
#                  to go red. A control that stays green is a HARD FAIL: it means
#                  the instrument it guards is vacuous.
#     --skip-link  skip the link gate (it dominates runtime on a cold tree).
#                  The verdict then self-labels, exactly like the link gate's own
#                  PARTIAL: it can never report a bare PASS.
#
#     RB3_ASSETS   data dir (default: ~/code/milohax/rb3/orig-assets/xbox-zip)
#     RB3_ARK_REF  independently-extracted reference file for rb3-ark's
#                  byte-exactness gate (default: the extracted-xbox-full copy)
#     RB3_MILOHAX  root for the chart/dta inputs below (default ~/code/milohax)
#     RB3_MID_VICARIOUS / RB3_MID_PILLS / RB3_MID_CENTERFOLD / RB3_SONGS_DTA
#                  per-input overrides; see the RUNTIME section for which target
#                  reads which. An absent input makes that target UNRUNNABLE
#                  (nodata), never a pass.
#     NATIVE_HEALTH_TIMEOUT  per-target wall bound in seconds (default 120);
#                  exceeding it is a FAIL (hang).
#
# EXIT CODES -- deliberately the SAME vocabulary as native_build_gate.sh, so the
# two can be read by one reader:
#     0  everything asked for was measured, and all of it is healthy.
#     1  something is BROKEN: the link gate failed, a runtime target crashed /
#        hung / exited nonzero / failed a gate / stopped before its completion
#        line, or (under --selftest) a negative control did NOT go red.
#     2  the script COULD NOT RUN AT ALL (bad option, no such dir, no native/).
#     3  it RAN and does NOT VOUCH FOR FULL COVERAGE -- a runtime instrument was
#        UNRUNNABLE for a verified environmental reason (no GPU, absent assets),
#        or --skip-link was passed. NOTHING IS KNOWN TO BE BROKEN; something was
#        NOT TESTED. Absence of evidence, and a distinct fact from both.
#
# THE SUMMARY LINE
#     NATIVE_HEALTH_RESULT verdict=... link=... runtime=... selftest=... rc=...
#     Keys, order and spelling are the contract; add fields at the END only.
#     Appended by W16-PE: runtime_crashed=<N targets that died on a signal>
#     runtime_failed=<name:kind,...|none>, kind in
#     crash|hang|exit|gatefail|nocomplete|nogates.
#     Appended by W16-UD: retail_config=<EQUAL>/<expected> -- how many of the
#     SYSCFG_TARGETS (ten at W16-UD, twelve since W16-UG) dumped a system config
#     equal, line for line, to the one tools/retail_boot_config.py rebuilds from
#     the disc's .dtb files.
#     Appended by W16-UG: unhandled_calls=<N> -- "not function or object" lines
#     (a script call with no handler) summed over every run target's log.

set -uo pipefail

emit() {  # verdict link link_ver link_exp link_skip runtime rt_ran rt_tot
          # gates_pass gates_fail unrunnable selftest sc_unlinked sc_b sc_multi rc
    echo "NATIVE_HEALTH_RESULT verdict=$1 link=$2 link_verified=$3 link_expected=$4" \
         "link_skipped=$5 runtime=$6 runtime_ran=$7 runtime_total=$8" \
         "gates_pass=$9 gates_fail=${10} unrunnable=${11} selftest=${12}" \
         "scatter_unlinked=${13} scatter_dirb=${14} scatter_multihost=${15} rc=${16}" \
         "handpose_controls=${17:--} handpose_baseline_fail=${18:--}" \
         "runtime_crashed=${19:--} runtime_failed=${20:--}" \
         "retail_config=${21:--} unhandled_calls=${22:--}"
}

SELFTEST=0
SKIP_LINK=0
DIR=""
for arg in "$@"; do
    case "$arg" in
        --selftest)  SELFTEST=1 ;;
        --skip-link) SKIP_LINK=1 ;;
        -*) echo "native_health: unknown option $arg" >&2
            emit UNRUNNABLE - 0 0 0 - 0 0 0 0 - - - - - 2; exit 2 ;;
        *)  DIR="$arg" ;;
    esac
done
[ -n "$DIR" ] || DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DIR="$(cd "$DIR" 2>/dev/null && pwd)" || {
    echo "native_health: no such dir" >&2
    emit UNRUNNABLE - 0 0 0 - 0 0 0 0 - - - - - 2; exit 2; }
[ -d "$DIR/native" ] || {
    echo "native_health: no native/ under $DIR" >&2
    emit UNRUNNABLE - 0 0 0 - 0 0 0 0 - - - - - 2; exit 2; }

# grep is a shell FUNCTION shimming to `ugrep -I` in interactive shells here and
# is BINARY-BLIND -- false negatives only, shaped exactly like a decisive
# negative. Pin the real one and always pass -a.
G() { command grep -a "$@"; }

LOGDIR="${TMPDIR:-$HOME/tmp}"; mkdir -p "$LOGDIR"
SLUG="$(printf '%s' "$DIR" | cksum | cut -d' ' -f1)"
ASSETS="${RB3_ASSETS:-$HOME/code/milohax/rb3/orig-assets/xbox-zip}"
ARK_REF="${RB3_ARK_REF:-$HOME/code/milohax/rb3/orig-assets/extracted-xbox-full/songs/gen/songs.dtb}"

echo "=== NATIVE HEALTH ==="
echo "tree:    $DIR"
echo "assets:  $ASSETS"

# ------------------------------------------------------------------ LINK ----
link_verdict="SKIPPED"; link_ver=0; link_exp=0; link_skip=0; link_rc=0
if [ $SKIP_LINK -eq 0 ]; then
    echo
    echo "--- link gate (tools/native_build_gate.sh) ---"
    GLOG="$LOGDIR/native_health_link_$SLUG.log"
    "$DIR/tools/native_build_gate.sh" "$DIR" > "$GLOG" 2>&1
    link_rc=$?
    # Parse the CONTRACT line, never the prose verdict. The full-pass prose is
    # `PASS  (rc=0, ...` and the incomplete one is `PASS (INCOMPLETE: ...` --
    # one space apart, and that has been mis-relayed upstream before.
    rline="$(G '^NATIVE_GATE_RESULT ' "$GLOG" | tail -1)"
    if [ -z "$rline" ]; then
        echo "  the link gate emitted NO NATIVE_GATE_RESULT line -- it did not run to"
        echo "  completion. Refusing to report a verdict its own contract does not support."
        echo "  log: $GLOG"
        emit UNRUNNABLE - 0 0 0 - 0 0 0 0 - - - - - 2; exit 2
    fi
    echo "  $rline"
    for kv in $rline; do case "$kv" in
        verdict=*)  link_verdict="${kv#verdict=}" ;;
        expected=*) link_exp="${kv#expected=}" ;;
        verified=*) link_ver="${kv#verified=}" ;;
        skipped=*)  link_skip="${kv#skipped=}" ;;
    esac; done
    echo "  log: $GLOG"
else
    echo
    echo "--- link gate SKIPPED (--skip-link) -- this run does NOT vouch for linkage ---"
fi

# --------------------------------------------------------------- RUNTIME ----
# EVERY native target is RUN here, not just the four that print the house
# `  [PASS]/[FAIL]` contract. (Lane W16-PE, 2026-10-06.)
#
# WHY: until W16-PE this section ran four targets (milo, ark, render, score2).
# The other 14 were linked by the gate and run by NOTHING. rb3-vocal2 and
# rb3-harmony segfaulted on their first frame from f3ec9592d (2026-08-03) until
# W16-PD found it by hand on 2026-10-03 -- two months during which every gate
# and every health run on this box stayed green. A target nobody runs is worth
# nothing, however well it links. The full set costs ~3 s wall on a warm tree
# (measured: render 1.3 s, frame 0.6 s, everything else <0.25 s), so there was
# never a cost reason to leave any of them out.
#
# WHAT EACH RUN MUST DO TO BE GREEN, in the order it is checked:
#   1. not HANG      -- bounded by `timeout` ($NATIVE_HEALTH_TIMEOUT, default
#                       120 s). rc 124 = HANG. (If TERM is ignored, `-k` sends
#                       KILL and the rc is 137, which reads as CRASH SIGKILL --
#                       still a FAIL, just labelled by the signal.)
#   2. not CRASH     -- rc > 128 means death by signal (coreutils timeout
#                       re-raises the child's signal on itself, so a SIGSEGV is
#                       rc 139 through the wrapper as well -- measured).
#   3. exit 0        -- any other nonzero rc is EXIT.
#   4. no `  [FAIL] ` line.
#   5. print its COMPLETION MARKER -- the line each driver prints only after its
#                       last stage. rc 0 is not enough on its own: rb3-midi
#                       `--list` is a real `return 0` that runs no gate at all,
#                       and the selftest below uses exactly that path as the
#                       control for this check.
#   6. --gated targets must also print >=1 `  [PASS] ` line.
#
# ⛔ SEMANTICS CHANGE vs. the pre-W16-PE run_target: a run that printed ZERO gate
# lines used to be classified UNRUNNABLE ("novgates") BEFORE its rc was looked
# at, so a target that segfaulted before its first [PASS] line made the whole
# health run INCOMPLETE (rc=3, "nothing is known to be broken") instead of FAIL.
# A crash is now a FAIL whatever was or was not printed. UNRUNNABLE is reserved
# for VERIFIED environmental reasons checked BEFORE the run: no executable, a
# declared input (--needs) absent from disk, or no GPU (rb3-render rc 2 /
# rb3-frame's adapter-init message).
#
# Inputs are DECLARED here instead of being left to each driver's hardcoded
# default, so a missing file is reported as `nodata` rather than read as a
# driver abort. All of them are real shipped data (the ark, retail songs.dta,
# real RB3/RB3DX charts) except rb3-save (serialization round-trip) and
# rb3-frame (GPU clear), which take none. Since W16-UD the ten SYSCFG_TARGETS
# also need the ark: their config comes off it (rb3-score2's only input).
echo
echo "--- runtime: every native target, run ---"
NB="$DIR/native/build"
MH="${RB3_MILOHAX:-$HOME/code/milohax}"
MID_VICARIOUS="${RB3_MID_VICARIOUS:-$MH/onyx/songs-grinnz/tool/vicarious/notes.mid}"
MID_PILLS="${RB3_MID_PILLS:-$MH/onyx/songs-cort/hurt/pills/notes.mid}"
MID_CENTERFOLD="${RB3_MID_CENTERFOLD:-$MH/rock-band-3-deluxe/_ark/songs/centerfold/centerfold.mid}"
SONGS_DTA="${RB3_SONGS_DTA:-$MH/rb3/orig-assets/extracted/songs/songs.dta}"
RT_TIMEOUT="${NATIVE_HEALTH_TIMEOUT:-120}"
# Every target runs under strace (open-family syscalls only, seccomp-filtered)
# with the engine's file ledger on; the FILE SOURCES section below judges both.
# No strace => that section is UNRUNNABLE (rc 3), never a pass.
FA_RUNS=()
FA_STRACE=()
if command -v strace > /dev/null 2>&1; then
    FA_STRACE=(strace -f -qq --seccomp-bpf -y -s 4096
               -e trace=open,openat,openat2,creat,chdir,fchdir -e signal=none)
fi
gates_pass=0; gates_fail=0; rt_ran=0; rt_total=0; unrunnable=(); green=(); RT_NAMES=()
rt_crashed=0; rt_failed=()

# classify_run LOG MARKER GATED NAME -- cmd...
# Runs cmd under timeout, then sets CL_STATUS (OK|FAIL|UNRUNNABLE), CL_KIND
# (ok|hang|crash|exit|gatefail|nocomplete|nogates|nogpu), CL_WHY, CL_RC, CL_P, CL_F.
# Shared by the real runs AND the selftest controls, so a control that goes red
# proves THIS classifier fires -- not a copy of it.
classify_run() {
    local log="$1" marker="$2" gated="$3" name="$4"; shift 5
    # rc captured DIRECTLY. Never `prog | tail; echo $?` -- that reports TAIL's rc.
    timeout -k 10 "$RT_TIMEOUT" "$@" > "$log" 2>&1
    local rc=$?
    CL_RC=$rc
    CL_P=$(G -c '^  \[PASS\] ' "$log"); CL_P=${CL_P:-0}
    CL_F=$(G -c '^  \[FAIL\] ' "$log"); CL_F=${CL_F:-0}
    if [ "$rc" -eq 124 ]; then
        CL_STATUS=FAIL; CL_KIND=hang; CL_WHY="HANG -- still running after ${RT_TIMEOUT}s"; return
    fi
    if [ "$rc" -gt 128 ]; then
        local sig; sig="$(kill -l $((rc - 128)) 2>/dev/null)" || sig="$((rc - 128))"
        CL_STATUS=FAIL; CL_KIND=crash; CL_WHY="CRASH -- died on SIG$sig (rc=$rc)"; return
    fi
    if [ "$rc" -eq 2 ] && [ "$name" = "rb3-render" ]; then
        # main_render.cpp returns 2 for "NO GPU" specifically, BEFORE the
        # load/pose/draw/png gates. That is the environment, not the code.
        CL_STATUS=UNRUNNABLE; CL_KIND=nogpu; CL_WHY="rc=2 NO GPU; reached only $((CL_P + CL_F)) gates"; return
    fi
    if [ "$rc" -eq 1 ] && [ "$name" = "rb3-frame" ] \
       && G -q 'GpuDevice::Init FAILED\|adapter is the NULL backend' "$log"; then
        CL_STATUS=UNRUNNABLE; CL_KIND=nogpu; CL_WHY="no usable GPU adapter (main_frame.cpp's own message)"; return
    fi
    if [ "$rc" -ne 0 ]; then
        CL_STATUS=FAIL; CL_KIND=exit; CL_WHY="EXIT rc=$rc"; return
    fi
    if [ "$CL_F" -ne 0 ]; then
        CL_STATUS=FAIL; CL_KIND=gatefail; CL_WHY="rc=0 but $CL_F gate(s) FAILED"; return
    fi
    if ! G -Eq "$marker" "$log"; then
        CL_STATUS=FAIL; CL_KIND=nocomplete
        CL_WHY="rc=0 but never printed its completion line /$marker/ -- it stopped early"; return
    fi
    if [ "$gated" = 1 ] && [ "$CL_P" -eq 0 ]; then
        CL_STATUS=FAIL; CL_KIND=nogates; CL_WHY="rc=0 but ZERO gate lines -- it measured nothing"; return
    fi
    CL_STATUS=OK; CL_KIND=ok; CL_WHY="rc=0"
}

# W16-UD: the ten drivers that used to compile their scoring/crowd config in;
# W16-UG added rb3-midi and rb3-song, which used one-entry stand-in configs.
# Each boots retail's post-SystemInit config off the disc
# (native/src/retail_system_config.h) and stops with rc 2 when there is none.
SYSCFG_TARGETS=(rb3-gem rb3-hit rb3-score rb3-score2 rb3-score3 rb3-score4
    rb3-vocal rb3-vocal2 rb3-harmony rb3-crowd rb3-midi rb3-song)
is_syscfg_target() {
    local x; for x in "${SYSCFG_TARGETS[@]}"; do [ "$x" = "$1" ] && return 0; done
    return 1
}
syscfg_dump() { echo "$LOGDIR/native_health_syscfg_full_${1}_$SLUG.txt"; }

# --env K=V         extra environment for this target's run.
# --audit-cwd DIR   the directory the file audit resolves the ledger's RELATIVE
#                   names against, for a target that chdir()s before its first
#                   open (rb3-app: main_app.cpp step 1). Default: this shell's cwd.
# --allow CAT=GLOB  one more file-audit allow-list line for this target only.
run_target() {  # [--gated] NAME MARKER [--needs PATH | --env K=V | --audit-cwd DIR | --allow CAT=GLOB]... -- ARGV...
    local gated=0
    if [ "${1:-}" = "--gated" ]; then gated=1; shift; fi
    local name="$1" marker="$2"; shift 2
    local need missing="" fa_args=() xenv=()
    while :; do
        case "${1:-}" in
        --env)       xenv+=("$2"); shift 2; continue ;;
        --audit-cwd) fa_args+=(--cwd "$2"); shift 2; continue ;;
        --allow)     fa_args+=(--allow-glob "$2"); shift 2; continue ;;
        --needs)     ;;
        *)           break ;;
        esac
        need="$2"; shift 2
        [ -e "$need" ] || missing="${missing:-$need}"
        # File audit (W16-UC): the disc image is the disc, and every other
        # declared input is the only host file this target may read besides it.
        if [ "$need" = "$ASSETS" ]; then fa_args+=(--assets "$ASSETS" --expect-disc)
        else fa_args+=(--input "$need"); fi
    done
    [ "${1:-}" = "--" ] && shift
    rt_total=$((rt_total + 1)); RT_NAMES+=("$name")
    if [ ! -x "$NB/$name" ]; then
        printf '  %-10s %-12s -- no executable (the link gate is the authority on why)\n' UNRUNNABLE "$name"
        unrunnable+=("$name:nobinary"); return
    fi
    if [ -n "$missing" ]; then
        printf '  %-10s %-12s -- input absent: %s\n' UNRUNNABLE "$name" "$missing"
        unrunnable+=("$name:nodata"); return
    fi
    local log="$LOGDIR/native_health_${name}_$SLUG.log"
    local trace="$LOGDIR/native_health_files_${name}_$SLUG.trace"
    local ledger="$LOGDIR/native_health_files_${name}_$SLUG.ledger"
    rm -f "$trace" "$ledger"
    # W16-UD: the drivers that boot retail's config off the disc dump what they
    # installed; the RETAIL CONFIG section below compares each dump with the
    # config rebuilt from the shipped .dtb files.
    local cfgenv=(RB3_ASSETS="$ASSETS" ${xenv[@]+"${xenv[@]}"})
    if is_syscfg_target "$name"; then
        rm -f "$(syscfg_dump "$name")"
        cfgenv+=(RB3_CONFIG_DUMP="$(syscfg_dump "$name")")
    fi
    if [ ${#FA_STRACE[@]} -gt 0 ]; then
        classify_run "$log" "$marker" "$gated" "$name" -- \
            env "${cfgenv[@]}" RB3_FILE_LEDGER="$ledger" "${FA_STRACE[@]}" -o "$trace" -- "$NB/$name" "$@"
    else
        classify_run "$log" "$marker" "$gated" "$name" -- env "${cfgenv[@]}" "$NB/$name" "$@"
    fi
    local IFS=$'\x1f'   # paths may hold spaces; fields are re-split on 0x1f
    FA_RUNS+=("$name|$trace|$ledger|${fa_args[*]+${fa_args[*]}}")
    case "$CL_STATUS" in
    UNRUNNABLE)
        printf '  %-10s %-12s -- %s\n' UNRUNNABLE "$name" "$CL_WHY"
        G '\[FAIL\]' "$log" | head -1 | sed 's/^/             /'
        unrunnable+=("$name:$CL_KIND"); return ;;
    esac
    rt_ran=$((rt_ran + 1))
    gates_pass=$((gates_pass + CL_P)); gates_fail=$((gates_fail + CL_F))
    if [ "$CL_STATUS" = FAIL ]; then
        printf '  %-10s %-12s -- %s; %s gate(s) passed, %s failed\n' FAIL "$name" "$CL_WHY" "$CL_P" "$CL_F"
        G '^  \[FAIL\] ' "$log" | head -5 | sed 's/^/             /'
        echo "             last output: $(G -v "^timeout: " "$log" | tail -n 1 | cut -c1-100)"
        rt_failed+=("$name:$CL_KIND")
        [ "$CL_KIND" = crash ] && rt_crashed=$((rt_crashed + 1))
    else
        if [ "$gated" = 1 ]; then
            printf '  %-10s %-12s -- rc=0, %s gate(s) passed\n' OK "$name" "$CL_P"
        else
            printf '  %-10s %-12s -- rc=0, ran to completion\n' OK "$name"
        fi
        green+=("$name")
    fi
    echo "             log: $log"
}

# Order and membership mirror native_build_gate.sh's KNOWN_TARGETS, so a target
# added there without a row here is visible as a count mismatch (runtime_total
# vs link_expected) on the summary line.
run_target         rb3-dta     '^Done\. Showed [0-9]+ song'  --needs "$SONGS_DTA"      -- "$SONGS_DTA"
run_target --gated rb3-song    '^RESULT: ALL GATES PASSED'   --needs "$ASSETS"         -- "$ASSETS"
run_target --gated rb3-midi    '^RESULT: ALL GATES PASSED'   --needs "$ASSETS"         -- "$ASSETS"
run_target         rb3-gem     '^Done\.$'                    --needs "$ASSETS" --needs "$MID_PILLS"      -- "$MID_PILLS"
run_target         rb3-hit     '^Done\.$'                    --needs "$ASSETS" --needs "$MID_PILLS"      -- "$MID_PILLS"
run_target         rb3-score   '^Done\.$'                    --needs "$ASSETS" --needs "$MID_PILLS"      -- "$MID_PILLS"
run_target --gated rb3-score2  '^RESULT: OK'                 --needs "$ASSETS"         --
# W16-PL: rb3-score3's optional 3rd argument is a band chart; centerfold carries
# four drums/guitar/keys unison phrases, so the REAL CommonPhraseCapturer's unison
# path runs on every health check (the band stage prints MISMATCH + rc=1 if it
# disagrees with the driver's own expectation).
run_target         rb3-score3  '^Done\.$'                    --needs "$ASSETS" --needs "$MID_VICARIOUS" --needs "$MID_CENTERFOLD" -- "$MID_VICARIOUS" "PART DRUMS" "$MID_CENTERFOLD"
run_target         rb3-score4  '^Done\.$'                    --needs "$ASSETS" --needs "$MID_VICARIOUS"  -- "$MID_VICARIOUS"
run_target         rb3-vocal   '^  all-off \(\+6\) '         --needs "$ASSETS" --needs "$MID_VICARIOUS"  -- "$MID_VICARIOUS"
run_target         rb3-vocal2  '^Done\.$'                    --needs "$ASSETS" --needs "$MID_VICARIOUS"  -- "$MID_VICARIOUS"
run_target         rb3-harmony '^Done\.$'                    --needs "$ASSETS" --needs "$MID_CENTERFOLD" -- "$MID_CENTERFOLD"
run_target         rb3-crowd   '^=== M12 complete'           --needs "$ASSETS" --needs "$MID_VICARIOUS"  -- "$MID_VICARIOUS"
run_target         rb3-save    '^=== ALL ROUND-TRIPS OK'                               --
CFG_ARK="$LOGDIR/native_health_syscfg_ark_$SLUG.txt"; rm -f "$CFG_ARK"
run_target --gated rb3-ark     '^RESULT: ALL GATES PASSED'   --needs "$ASSETS" --needs "$ARK_REF" -- "$ASSETS" "$ARK_REF" --config-dump "$CFG_ARK"
run_target         rb3-frame   '^rb3-frame: OK '                                       -- "$LOGDIR/native_health_frame_$SLUG.png"
run_target --gated rb3-milo    '^RESULT: ALL GATES PASSED'   --needs "$ASSETS"         -- "$ASSETS" ui/track/gen/tracksystem_meshes.milo_xbox
CFG_RENDER="$LOGDIR/native_health_render_out_$SLUG/syscfg_preinit.txt"; rm -f "$CFG_RENDER"
run_target --gated rb3-render  '^RESULT: ALL GATES PASSED'   --needs "$ASSETS"         -- "$ASSETS" "$LOGDIR/native_health_render_out_$SLUG"
# rb3-app, the 19th target (health19, 2026-11-28): the real App boot, construct
# only. main_app.cpp runs App::App, every init step printing its own rb3_app_gates
# line, then prints `RESULT: APP CONSTRUCTED` and exits 0; a gate that finds the
# state wrong prints `  [FAIL] ` and `RESULT: GATE FAILED (<what>)`, rc 7, which
# classify_run reads as EXIT (and the [FAIL] count as gates_fail). Until health19
# rb3-app was linked here and run by nothing (runtime_total=18), which is how the
# A34 poll-sorter gate sat at rc 7 on main from 436762d3f to f734e8c9f unseen.
# The title update is passed EXPLICITLY rather than left to the binary's
# auto-detect (compiled-in checkout paths): its two files are declared inputs,
# so a box without them reads `nodata`, and the file audit sees them as INPUT.
# TU5 is the default boot (the bare disc is the degraded mode: TU5's checksum
# tables and patched scripts; 97 gates on TU5, 95 bare, 2026-11-24).
TU5_DIR="${RB3_TU5_DIR:-$DIR/orig/45410914/tu5-package}"
if [ -z "${RB3_TU5_DIR:-}" ] && [ ! -e "$TU5_DIR/gen/patch_xbox.hdr" ]; then
    # orig/ is gitignored; a bare worktree finds the main checkout's copy.
    _gcd="$(git -C "$DIR" rev-parse --path-format=absolute --git-common-dir 2>/dev/null)" \
        && [ -e "${_gcd%/.git}/orig/45410914/tu5-package/gen/patch_xbox.hdr" ] \
        && TU5_DIR="${_gcd%/.git}/orig/45410914/tu5-package"
fi
# The memory-unit store is a fresh empty directory per run (RB3_CONTENT_DIR),
# never the box's default ~/.local/share/rb3-xenon/content, so the boot does not
# depend on whatever saves an earlier walk left there; it is the one host path
# besides the disc and TU5 that the audit admits (category memunit). A construct-
# only boot writes nothing into it, so rmdir (empty dirs only) cleans it up.
APP_CONTENT="$(mktemp -d "$LOGDIR/native_health_app_content_${SLUG}_XXXXXX")"
run_target --gated rb3-app     '^RESULT: APP CONSTRUCTED$'   --needs "$ASSETS" \
    --needs "$TU5_DIR/gen/patch_xbox.hdr" --needs "$TU5_DIR/gen/patch_xbox_0.ark" \
    --env RB3_TITLE_UPDATE_DIR="$TU5_DIR" --env RB3_APP_CONSTRUCT_ONLY=1 \
    --env RB3_CONTENT_DIR="$APP_CONTENT" \
    --audit-cwd "$ASSETS" --allow "memunit=$APP_CONTENT" --allow "memunit=$APP_CONTENT/*" \
    -- "$ASSETS"
rmdir "$APP_CONTENT" 2>/dev/null || echo "             (rb3-app wrote into its content dir: kept at $APP_CONTENT)"

# ---------------------------------------------------- BOOT CONFIG (W16-UA) --
# Retail defines REGION_NA, HX_XBOX, HX_WIN, HX_NG and _SHIP before it reads any
# config (SystemPreInit -> RegionInit, then PreInitSystem), and the shipped .dtb
# files test HX_XBOX and _SHIP with #ifdef/#ifndef. Every native driver that
# reads DTA now defines the same macros first (native/src/retail_boot_macros.h).
# Two checks, both counted as runtime failures:
#   1. every such driver printed `[PASS] boot-macros` (its macro table held
#      exactly the five before its first read). A driver that stops calling
#      Define() prints nothing, so the line's ABSENCE fails too.
#   2. tools/retail_boot_config.py rebuilds the config from the shipped .dtb
#      files and the retail image with no engine code, and the dumps rb3-ark
#      and rb3-render wrote must equal it line for line, macro line included.
#      HX_WIN, HX_NG and REGION_NA gate no shipped content, so that macro line
#      is the only place a missing one shows.
# rb3-frame links only milo-engine and reads no DTA, so it has no row. rb3-app
# has none either: it boots through the real App/SystemPreInit, which defines
# the macros itself, and prints no boot-macros line (its gates cover the boot).
echo
echo "--- boot config: do the native targets read the config the console reads? ---"
BOOT_MACRO_TARGETS=(rb3-dta rb3-song rb3-midi rb3-gem rb3-hit rb3-score rb3-score2
    rb3-score3 rb3-score4 rb3-vocal rb3-vocal2 rb3-harmony rb3-crowd rb3-save
    rb3-ark rb3-milo rb3-render)
bm_ok=0; bm_skip=0; cfg_ark_equal=0
for t in "${BOOT_MACRO_TARGETS[@]}"; do
    if printf '%s\n' ${unrunnable[@]+"${unrunnable[@]}"} | G -q "^$t:"; then
        bm_skip=$((bm_skip + 1)); continue
    fi
    tlog="$LOGDIR/native_health_${t}_$SLUG.log"
    if G -q '^  \[PASS\] boot-macros ' "$tlog" 2>/dev/null; then
        bm_ok=$((bm_ok + 1))
    else
        printf '  %-10s %-12s -- no [PASS] boot-macros line: %s\n' FAIL "$t" \
            "$(G 'boot-macros' "$tlog" 2>/dev/null | head -1 | cut -c1-90)"
        rt_failed+=("$t:boot-macros")
    fi
done
echo "  boot-macros: $bm_ok of ${#BOOT_MACRO_TARGETS[@]} DTA-reading target(s) printed [PASS]" \
     "($bm_skip unrunnable, not checked)"
cfg_check() {  # label dump-path -- sets CC_RC
    local label="$1" dump="$2" out="$LOGDIR/native_health_cfgview_${1}_$SLUG.log"
    python3 "$DIR/tools/retail_boot_config.py" check "$dump" --assets "$ASSETS" > "$out" 2>&1
    CC_RC=$?
    printf '  %-6s %s\n' "$label" "$(head -1 "$out")"
}
for pair in "rb3-ark:$CFG_ARK" "rb3-render:$CFG_RENDER"; do
    t="${pair%%:*}"; dump="${pair#*:}"
    if printf '%s\n' ${unrunnable[@]+"${unrunnable[@]}"} | G -q "^$t:"; then
        echo "  SKIP   $t config view -- $t was unrunnable"; continue
    fi
    if [ ! -s "$dump" ]; then
        printf '  %-10s %-12s -- wrote no config dump at %s\n' FAIL "$t" "$dump"
        rt_failed+=("$t:config-view"); continue
    fi
    cfg_check "$t" "$dump"
    case "$CC_RC" in
    0) [ "$t" = rb3-ark ] && cfg_ark_equal=1 ;;
    1) rt_failed+=("$t:config-view") ;;
    *) unrunnable+=("$t:config-view-norun") ;;
    esac
done

# -------------------------------------------------- RETAIL CONFIG (W16-UD) --
# The SYSCFG_TARGETS take their whole system config -- (beatmatcher ...),
# (scoring ...) with its crowd/solo/coda blocks, everything else -- and the
# macro table (TRACK_SYMBOLS, kDifficulty*) from the disc, through
# native/src/retail_system_config.h: the preinit file, then the real InitSystem
# on config/band_keep.dta. Until W16-UD they compiled hand-written blocks in,
# which W16-UC's file audit cannot see because nothing is read. Three checks,
# each counted as a runtime failure:
#   1. tools/retail_boot_config.py rebuilds the post-SystemInit config and macro
#      table from the shipped .dtb files with no engine code (`view --full`;
#      the SystemInit file name is decoded from App::App in the retail image),
#      and each target's dump must equal it line for line.
#   2. every target printed `[PASS] retail-config` (the boot happened).
#   3. no SYSCFG target's source writes gSystemConfig or the macro table
#      itself, and each calls RetailSystemConfig::Boot() exactly once -- the
#      dump is taken right after Boot(), so a later hand edit to the config is
#      what this check is for.
echo
echo "--- retail config: is each driver's config the one the console holds after SystemInit? ---"
SYSCFG_REF="$LOGDIR/native_health_syscfg_full_retail_$SLUG.txt"
syscfg_ok=0; syscfg_ran=0; syscfg_ref_ok=0; syscfg_src_ok=0; SYSCFG_EQUAL=()
python3 "$DIR/tools/retail_boot_config.py" view --full --assets "$ASSETS" --out "$SYSCFG_REF" \
    > "$SYSCFG_REF.log" 2>&1 && [ -s "$SYSCFG_REF" ] && syscfg_ref_ok=1
if [ $syscfg_ref_ok -eq 1 ]; then
    echo "  reference: $(head -1 "$SYSCFG_REF.log")"
else
    echo "  UNRUNNABLE reference -- retail_boot_config.py view --full failed: $(tail -1 "$SYSCFG_REF.log")"
    unrunnable+=("retail-config:noref")
fi
# syscfg_source_check FILE... -- prints one line per violation; rc 1 if any.
syscfg_source_check() {
    local f bad=0 n
    for f in "$@"; do
        if G -nE '\bgSystemConfig\b|DataSetMacro *\(|crowd_config_dta\.h|scoring_config_dta\.h' "$f" \
             | G -v '^[0-9]*: *//' > "$LOGDIR/native_health_syscfg_src_$SLUG.tmp"; then
            sed "s|^|    $(basename "$f"):|" "$LOGDIR/native_health_syscfg_src_$SLUG.tmp"; bad=1
        fi
        n=$(G -c 'RetailSystemConfig::Boot(' "$f")
        if [ "${n:-0}" -ne 1 ]; then
            echo "    $(basename "$f"): calls RetailSystemConfig::Boot ${n:-0} time(s), want 1"; bad=1
        fi
    done
    return $bad
}
syscfg_src=()
for t in "${SYSCFG_TARGETS[@]}"; do syscfg_src+=("$DIR/native/src/main_${t#rb3-}.cpp"); done
if syscfg_source_check "${syscfg_src[@]}" > "$LOGDIR/native_health_syscfg_src_$SLUG.log"; then
    echo "  source: ${#syscfg_src[@]} driver(s) boot retail's config once and never write it"
    syscfg_src_ok=1
else
    echo "  FAIL   source -- a SYSCFG driver writes its own config:"
    sed 's/^/  /' "$LOGDIR/native_health_syscfg_src_$SLUG.log" | head -8
    rt_failed+=("syscfg:source")
fi
for t in "${SYSCFG_TARGETS[@]}"; do
    if printf '%s\n' ${unrunnable[@]+"${unrunnable[@]}"} | G -q "^$t:"; then continue; fi
    syscfg_ran=$((syscfg_ran + 1))
    tlog="$LOGDIR/native_health_${t}_$SLUG.log"
    dump="$(syscfg_dump "$t")"
    if ! G -q '^  \[PASS\] retail-config ' "$tlog" 2>/dev/null; then
        printf '  %-10s %-12s -- no [PASS] retail-config line\n' FAIL "$t"
        rt_failed+=("$t:retail-config"); continue
    fi
    if [ ! -s "$dump" ]; then
        printf '  %-10s %-12s -- wrote no config dump at %s\n' FAIL "$t" "$dump"
        rt_failed+=("$t:retail-config"); continue
    fi
    [ $syscfg_ref_ok -eq 1 ] || continue
    out="$LOGDIR/native_health_cfgview_full_${t}_$SLUG.log"
    python3 "$DIR/tools/retail_boot_config.py" check "$dump" --full --reference "$SYSCFG_REF" \
        > "$out" 2>&1
    case $? in
    0) syscfg_ok=$((syscfg_ok + 1)); SYSCFG_EQUAL+=("$t") ;;
    1) printf '  %-10s %-12s -- %s\n' FAIL "$t" "$(head -1 "$out" | cut -c1-110)"
       rt_failed+=("$t:retail-config") ;;
    *) printf '  %-10s %-12s -- the comparison could not run: %s\n' UNRUNNABLE "$t" "$(tail -1 "$out")"
       unrunnable+=("$t:retail-config-norun") ;;
    esac
done
echo "  retail config: $syscfg_ok of $syscfg_ran run target(s) EQUAL to the .dtb rebuild" \
     "(${#SYSCFG_TARGETS[@]} expected; per-target: $LOGDIR/native_health_cfgview_full_*_$SLUG.log)"

# ------------------------------------------- UNHANDLED SCRIPT CALLS (W16-UG) --
# DataArray::Execute prints "<name> not function or object (file F, line L)"
# when shipped script calls a name with no C++ function, no script func and no
# object behind it. Retail registers the script functions its config calls
# (tools/retail_script_funcs.py lists them off the image); a native target that
# prints this line reached one it lacks. Counted over EVERY run target's log;
# any line fails that target. Each SYSCFG target must also have printed
# `[PASS] retail-script-funcs` (RetailSystemConfig::RegisterScriptFuncs ran).
unhandled_count() { G -ac ' not function or object (' "$1" 2>/dev/null || true; }
echo
echo "--- unhandled script calls: does any target call a script function it lacks? ---"
unhandled_total=0; unhandled_targets=0
for t in ${RT_NAMES[@]+"${RT_NAMES[@]}"}; do
    if printf '%s\n' ${unrunnable[@]+"${unrunnable[@]}"} | G -q "^$t:\(nobinary\|nodata\)"; then
        continue
    fi
    tlog="$LOGDIR/native_health_${t}_$SLUG.log"
    n=$(unhandled_count "$tlog"); n=${n:-0}
    if [ "$n" -gt 0 ]; then
        unhandled_total=$((unhandled_total + n)); unhandled_targets=$((unhandled_targets + 1))
        printf '  %-10s %-12s -- %s unhandled call line(s), e.g. %s\n' FAIL "$t" "$n" \
            "$(G -a ' not function or object (' "$tlog" | sort | uniq -c | sort -rn | head -1 | sed 's/^ *//' | cut -c1-90)"
        rt_failed+=("$t:unhandled-call")
    fi
    if is_syscfg_target "$t" && ! G -q '^  \[PASS\] retail-script-funcs ' "$tlog" 2>/dev/null; then
        printf '  %-10s %-12s -- no [PASS] retail-script-funcs line\n' FAIL "$t"
        rt_failed+=("$t:script-funcs")
    fi
done
echo "  unhandled calls: $unhandled_total line(s) in $unhandled_targets of ${#RT_NAMES[@]} target log(s)"

# ------------------------------------------------- FILE SOURCES (W16-UC) --
# Retail reads every relative path out of the disc archive; the only host files
# a console opens are main_xbox.hdr and the main_xbox_N.ark parts. Each target
# above ran under strace with the engine's file ledger on, and
# tools/native_file_audit.py puts every host open in one class: DISC, a
# declared INPUT (the --needs paths), OUTPUT (write-only), ALLOW (the
# allow-list, tools/native_file_audit_allow.txt: loader, libc, GPU stack), or
# OUTSIDE. Any OUTSIDE open -- read or failed attempt -- fails the target.
# W16-UA found 16 config files coming from a sibling checkout's host TEXT; this
# is the check that would have caught it.
echo
echo "--- file sources: did every read resolve on the disc image? ---"
fa_ok=0; fa_bad=0; fa_norun=0; FA_PASSED=()
if [ ${#FA_STRACE[@]} -eq 0 ]; then
    echo "  UNRUNNABLE  strace not found -- no target's file opens were checked"
    unrunnable+=("file-audit:nostrace")
fi
for run in ${FA_RUNS[@]+"${FA_RUNS[@]}"}; do
    [ ${#FA_STRACE[@]} -eq 0 ] && break
    t="${run%%|*}"; rest="${run#*|}"
    trace="${rest%%|*}"; rest="${rest#*|}"
    ledger="${rest%%|*}"; args="${rest#*|}"
    if printf '%s\n' ${unrunnable[@]+"${unrunnable[@]}"} | G -q "^$t:\(nobinary\|nodata\)"; then
        continue
    fi
    IFS=$'\x1f' read -r -a fa_argv <<< "$args"
    out="$LOGDIR/native_health_files_${t}_$SLUG.audit"
    python3 "$DIR/tools/native_file_audit.py" check --label "$t" --trace "$trace" \
        --ledger "$ledger" --cwd "$PWD" ${fa_argv[@]+"${fa_argv[@]}"} \
        --allow-glob "self=$NB/$t" --allow-glob "self=$NB/lib*.so*" > "$out" 2>&1
    fa_rc=$?
    case "$fa_rc" in
    0) fa_ok=$((fa_ok + 1)); FA_PASSED+=("$t") ;;
    1) fa_bad=$((fa_bad + 1)); rt_failed+=("$t:file-audit")
       G -E '^FILE-AUDIT .*FAIL|^    OUTSIDE ' "$out" | head -6 | sed 's/^/  /' ;;
    *) fa_norun=$((fa_norun + 1)); unrunnable+=("$t:file-audit-norun")
       printf '  %s\n' "$(G '^FILE-AUDIT ' "$out" | tail -1)" ;;
    esac
done
echo "  file sources: $fa_ok target(s) clean, $fa_bad with reads outside the disc image," \
     "$fa_norun not judgeable (per-target detail: $LOGDIR/native_health_files_*_$SLUG.audit)"

# The PLANT: a real shipped milo copied OUT of the disc image, to two places a
# wrong resolution would read it from. Built here so the escape probe below and
# the selftest's planted-read control use the same file.
#   $PLANT/a/disc                 a data dir whose gen/ is the real disc's gen/
#   $PLANT/system/run/ui/gen/planted.milo_xbox
#                                 = <data dir>/../../system/run/ui/gen/... -- the
#                                 sibling position W16-UA's 16 host reads came
#                                 from (the ark keys system files that way).
#
# The engine lower-cases the paths it is given (the 360's file system ignores
# case), so a plant under a directory with an upper-case letter is never found:
# the escape probe then reads FAIL and the planted-read control cannot fire,
# both blaming the engine for the script's choice of directory. Put the plant
# under the first all-lower-case candidate; with none, say so by name.
PLANT=""
for _pd in "$LOGDIR" "$HOME/tmp"; do
    case "$_pd" in
    *[[:upper:]]*) ;;
    *) PLANT="$_pd/native_health_plant_$SLUG"; break ;;
    esac
done
[ -n "$PLANT" ] && [ "$PLANT" != "$LOGDIR/native_health_plant_$SLUG" ] && \
    echo "  note: TMPDIR has upper-case letters; the plant goes under $PLANT"
PLANTED="$PLANT/system/run/ui/gen/planted.milo_xbox"
plant_ok=0
if [ -z "$PLANT" ]; then
    echo "  no plant: TMPDIR ($LOGDIR) and \$HOME/tmp both contain upper-case" \
         "letters, and the engine lower-cases the paths it is given"
elif [ -d "$ASSETS/gen" ]; then
    mkdir -p "$(dirname "$PLANT")"
    rm -rf "$PLANT"; mkdir -p "$PLANT/a/disc" "$(dirname "$PLANTED")"
    ln -s "$ASSETS/gen" "$PLANT/a/disc/gen"
    python3 "$DIR/native/tools/ark_extract.py" "$ASSETS" \
        --extract ui/track/gen/tracksystem_meshes.milo_xbox --out "$PLANTED" > /dev/null 2>&1 \
        && [ -s "$PLANTED" ] && plant_ok=1
fi
# ESCAPE PROBE (positive): ask rb3-milo for the planted name THROUGH the data
# dir. The ark does not hold it, so retail fails it, and native must too --
# without reading the plant. Before W16-UC the loose-file check stat'ed
# <data>/../../system/run/... and read the host copy (with ALL GATES PASSED).
# Green here = the audit found no outside read AND the ledger shows the name
# was asked of the archive and missed (otherwise the probe proved nothing).
if [ $plant_ok -eq 1 ] && [ ${#FA_STRACE[@]} -gt 0 ] && [ -x "$NB/rb3-milo" ]; then
    etrace="$LOGDIR/native_health_files_escape_$SLUG.trace"
    eledger="$LOGDIR/native_health_files_escape_$SLUG.ledger"
    eout="$LOGDIR/native_health_files_escape_$SLUG.audit"
    rm -f "$etrace" "$eledger"
    timeout -k 10 "$RT_TIMEOUT" env RB3_FILE_LEDGER="$eledger" "${FA_STRACE[@]}" -o "$etrace" -- \
        "$NB/rb3-milo" "$PLANT/a/disc" ../../system/run/ui/gen/planted.milo_xbox \
        > "$LOGDIR/native_health_files_escape_$SLUG.log" 2>&1
    python3 "$DIR/tools/native_file_audit.py" check --label escape-probe --trace "$etrace" \
        --ledger "$eledger" --cwd "$PWD" --assets "$PLANT/a/disc" --expect-disc \
        --allow-glob "self=$NB/rb3-milo" --allow-glob "self=$NB/lib*.so*" > "$eout" 2>&1
    erc=$?
    if [ $erc -eq 0 ] && G -q $'^ARK\t\.\./\.\./system/run/ui/gen/planted\.milo_xbox\tmiss' "$eledger"; then
        echo "  OK    escape-probe -- <data>/../../system/run/... was asked of the archive" \
             "(miss) and the planted host copy was not read"
    elif [ $erc -eq 1 ]; then
        echo "  FAIL  escape-probe -- a name outside the disc image resolved to the host:"
        G '^    OUTSIDE ' "$eout" | head -3 | sed 's/^/  /'
        rt_failed+=("rb3-milo:file-escape")
    else
        echo "  UNRUNNABLE escape-probe -- audit rc=$erc, or the planted name never reached" \
             "the archive (log: $eout)"
        unrunnable+=("rb3-milo:file-escape-norun")
    fi
else
    echo "  UNRUNNABLE escape-probe -- no plant (assets/strace/rb3-milo absent, or no" \
         "lower-case directory for it)"
    unrunnable+=("rb3-milo:file-escape-norun")
fi

# -------------------------------------------------------------- SELFTEST ----
# Does each negative control actually go RED? The PAIR is the control: the
# positive run above must be green FIRST, or a red here proves nothing (it would
# just be the same breakage twice). Same discipline as the house rule "check a
# witness CAN DISCRIMINATE before it BLOCKS work".
selftest="SKIPPED"
hp_ok=0; hp_tot=0; hp_base="-"; hp_ctl="-"
if [ $SELFTEST -eq 1 ]; then
    echo
    echo "--- selftest: do the negative controls GO RED? ---"
    st_ok=0; st_bad=0; st_skip=0
    # THE PAIR IS THE CONTROL, and this has to be ENFORCED rather than merely
    # documented. If the target's POSITIVE run was not green, a red here proves
    # nothing -- it is the same breakage observed twice, and would be scored as
    # "the control works" while the control was never actually the cause. (This
    # is exactly the absent-vs-absent trap ab_measure.py refuses on.)
    was_green() {
        local x; for x in ${green[@]+"${green[@]}"}; do [ "$x" = "$1" ] && return 0; done
        return 1
    }
    probe() {  # label, base-target, then argv
        local label="$1" base="$2"; shift 2
        if ! was_green "$base"; then
            echo "  SKIP  $label -- $base's POSITIVE run was not green, so a red here"
            echo "        would prove nothing (same breakage twice, not the control)."
            st_skip=$((st_skip + 1)); return
        fi
        local log="$LOGDIR/native_health_selftest_${label}_$SLUG.log"
        "$@" > "$log" 2>&1
        local rc=$?
        local f; f=$(G -c '^  \[FAIL\] ' "$log"); f=${f:-0}
        if [ "$rc" -ne 0 ] && [ "$f" -gt 0 ]; then
            echo "  RED   $label -- rc=$rc, $f gate(s) failed (control WORKS)"
            st_ok=$((st_ok + 1))
        else
            echo "  GREEN $label -- rc=$rc, $f gate(s) failed -- THE CONTROL DID NOT FIRE."
            echo "        The instrument it guards is VACUOUS until this is fixed."
            st_bad=$((st_bad + 1))
        fi
        echo "        log: $log"
    }
    if [ -x "$NB/rb3-ark" ] && [ -d "$ASSETS" ] && [ -f "$ARK_REF" ]; then
        probe ark-corrupt rb3-ark "$NB/rb3-ark" "$ASSETS" "$ARK_REF" songs/gen/songs.dtb --corrupt
    else
        echo "  SKIP  ark-corrupt -- binary or assets absent"; st_skip=$((st_skip + 1))
    fi
    if [ -x "$NB/rb3-milo" ] && [ -d "$ASSETS" ]; then
        probe milo-badpath rb3-milo "$NB/rb3-milo" "$ASSETS" ui/track/gen/NO_SUCH_FILE.milo_xbox
    else
        echo "  SKIP  milo-badpath -- binary or assets absent"; st_skip=$((st_skip + 1))
    fi
    # A gate is worth nothing until something has shown it can go red, and this
    # one is newly wired, so it gets its control in the same commit. No assets
    # guard: rb3-score2 needs none. --force-divergent perturbs the M5 side only,
    # so the expected red is 2 of 3 gates with scenB-longest-streak surviving.
    if [ -x "$NB/rb3-score2" ]; then
        probe score2-divergent rb3-score2 "$NB/rb3-score2" --force-divergent
    else
        echo "  SKIP  score2-divergent -- binary absent"; st_skip=$((st_skip + 1))
    fi
    # ---- BOOT MACRO CONTROLS (W16-UA) ------------------------------------
    # Drop ONE of retail's five boot macros (RB3_BOOT_MACRO_DROP) and rerun
    # rb3-ark. RED needs BOTH instruments to fire: rb3-ark's own gates fail
    # (boot-macros always; joypad-controllers for HX_XBOX; ship-dev-blocks-absent
    # and the song count for _SHIP), AND tools/retail_boot_config.py reports the
    # dump DIFFERENT from the retail read. The pair is rb3-ark's positive run
    # being green with its dump EQUAL.
    for m in REGION_NA HX_XBOX HX_WIN HX_NG _SHIP; do
        label="bootmacro-drop-$m"
        if ! was_green rb3-ark || [ "$cfg_ark_equal" -ne 1 ]; then
            echo "  SKIP  $label -- rb3-ark's POSITIVE run was not green with an EQUAL"
            echo "        config view, so a red here would prove nothing."
            st_skip=$((st_skip + 1)); continue
        fi
        log="$LOGDIR/native_health_selftest_${label}_$SLUG.log"
        dump="$LOGDIR/native_health_selftest_${label}_$SLUG.txt"; rm -f "$dump"
        RB3_BOOT_MACRO_DROP="$m" "$NB/rb3-ark" "$ASSETS" "$ARK_REF" --config-dump "$dump" \
            > "$log" 2>&1
        rc=$?
        f=$(G -c '^  \[FAIL\] ' "$log"); f=${f:-0}
        python3 "$DIR/tools/retail_boot_config.py" check "$dump" --assets "$ASSETS" \
            > "$log.view" 2>&1
        vrc=$?
        if [ "$rc" -ne 0 ] && [ "$f" -gt 0 ] && [ "$vrc" -eq 1 ]; then
            echo "  RED   $label -- rc=$rc, $f gate(s) failed ($(G '^  \[FAIL\] ' "$log" \
                | sed 's/^  \[FAIL\] //; s/ .*//' | tr '\n' ' ')); config view: $(head -1 "$log.view" \
                | cut -d' ' -f2,4-7) (control WORKS)"
            st_ok=$((st_ok + 1))
        else
            echo "  GREEN $label -- rc=$rc, $f gate(s) failed, config view rc=$vrc --"
            echo "        THE CONTROL DID NOT FIRE; a missing $m would go unnoticed."
            st_bad=$((st_bad + 1))
        fi
        echo "        log: $log"
    done
    # ---- FILE-SOURCE CONTROLS (W16-UC) -------------------------------------
    #   file-planted   rb3-milo loads the PLANTED milo by its absolute host path.
    #                  That is a real engine read (FileIsLocal -> AsyncFile) of a
    #                  file outside the disc image; the audit must FAIL and name
    #                  it, on both the strace and the ledger record.
    #   file-undeclared  rb3-ark's own positive trace re-judged WITHOUT declaring
    #                  ARK_REF as an input: the same reads, one fewer --input, and
    #                  the audit must FAIL on exactly that file. Proves the
    #                  declaration is load-bearing, i.e. inputs are not waved
    #                  through because they were on the command line.
    # Pair: the base target's run was green AND its own audit was clean.
    fa_passed() {
        local x; for x in ${FA_PASSED[@]+"${FA_PASSED[@]}"}; do [ "$x" = "$1" ] && return 0; done
        return 1
    }
    if was_green rb3-milo && fa_passed rb3-milo && [ $plant_ok -eq 1 ]; then
        label=file-planted
        log="$LOGDIR/native_health_selftest_${label}_$SLUG.log"
        ptrace="$log.trace"; pledger="$log.ledger"; rm -f "$ptrace" "$pledger"
        timeout -k 10 "$RT_TIMEOUT" env RB3_FILE_LEDGER="$pledger" "${FA_STRACE[@]}" -o "$ptrace" -- \
            "$NB/rb3-milo" "$ASSETS" "$PLANTED" > "$log" 2>&1
        python3 "$DIR/tools/native_file_audit.py" check --label "$label" --trace "$ptrace" \
            --ledger "$pledger" --cwd "$PWD" --assets "$ASSETS" --expect-disc \
            --allow-glob "self=$NB/rb3-milo" --allow-glob "self=$NB/lib*.so*" > "$log.audit" 2>&1
        arc=$?
        if [ $arc -eq 1 ] && G -qF "OUTSIDE [strace] $PLANTED" "$log.audit" \
           && G -qF "OUTSIDE [ledger HOST] $PLANTED" "$log.audit"; then
            echo "  RED   $label -- audit rc=1, the planted read named on both records (control WORKS)"
            st_ok=$((st_ok + 1))
        else
            echo "  GREEN $label -- audit rc=$arc; THE CONTROL DID NOT FIRE: a read outside the"
            echo "        disc image went unnoticed. log: $log.audit"
            st_bad=$((st_bad + 1))
        fi
        echo "        log: $log"
    else
        echo "  SKIP  file-planted -- rb3-milo's positive run/audit was not clean, or no plant"
        st_skip=$((st_skip + 1))
    fi
    #   file-namemap   rb3-milo's own ledger with ONE `.milo` request rewritten
    #                  to have opened the unmapped name (what native did before
    #                  W16-UC whenever ObjectDir::Init ran with UsingCD() off: no
    #                  cache mode, so "foo.milo" was asked of the archive as-is).
    #                  The audit recomputes retail's CachedPath and must FAIL.
    if was_green rb3-milo && fa_passed rb3-milo \
       && G -q $'^MAP\tmilo\t[^\t]*\\.milo\t' "$LOGDIR/native_health_files_rb3-milo_$SLUG.ledger"; then
        label=file-namemap
        log="$LOGDIR/native_health_selftest_${label}_$SLUG.log"
        awk -F'\t' 'BEGIN{OFS="\t"} !done && $1=="MAP" && $2=="milo" && $3 ~ /\.milo$/ {$4=$3; done=1} {print}' \
            "$LOGDIR/native_health_files_rb3-milo_$SLUG.ledger" > "$log.ledger"
        python3 "$DIR/tools/native_file_audit.py" check --label "$label" \
            --trace "$LOGDIR/native_health_files_rb3-milo_$SLUG.trace" --ledger "$log.ledger" \
            --cwd "$PWD" --assets "$ASSETS" --expect-disc \
            --allow-glob "self=$NB/rb3-milo" --allow-glob "self=$NB/lib*.so*" > "$log" 2>&1
        arc=$?
        if [ $arc -eq 1 ] && G -q '^    OUTSIDE \[name map milo\] ' "$log"; then
            echo "  RED   $label -- audit rc=1: $(G -m1 '^    OUTSIDE \[name map milo\] ' "$log" \
                | sed 's/^ *OUTSIDE //' | cut -c1-90)... (control WORKS)"
            st_ok=$((st_ok + 1))
        else
            echo "  GREEN $label -- audit rc=$arc; a .milo opened under its unmapped name went unnoticed."
            st_bad=$((st_bad + 1))
        fi
        echo "        log: $log"
    else
        echo "  SKIP  file-namemap -- rb3-milo's positive run/audit was not clean, or it mapped no .milo"
        st_skip=$((st_skip + 1))
    fi
    if was_green rb3-ark && fa_passed rb3-ark; then
        label=file-undeclared
        log="$LOGDIR/native_health_selftest_${label}_$SLUG.log"
        python3 "$DIR/tools/native_file_audit.py" check --label "$label" \
            --trace "$LOGDIR/native_health_files_rb3-ark_$SLUG.trace" \
            --ledger "$LOGDIR/native_health_files_rb3-ark_$SLUG.ledger" --cwd "$PWD" \
            --assets "$ASSETS" --expect-disc \
            --allow-glob "self=$NB/rb3-ark" --allow-glob "self=$NB/lib*.so*" > "$log" 2>&1
        arc=$?
        if [ $arc -eq 1 ] && { G -qF "OUTSIDE [strace] $ARK_REF" "$log" \
                               || G -qF "OUTSIDE [strace] $(realpath "$ARK_REF")" "$log"; }; then
            echo "  RED   $label -- audit rc=1 on rb3-ark's own trace, naming ARK_REF (control WORKS)"
            st_ok=$((st_ok + 1))
        else
            echo "  GREEN $label -- audit rc=$arc; an undeclared host input was waved through."
            st_bad=$((st_bad + 1))
        fi
        echo "        log: $log"
    else
        echo "  SKIP  file-undeclared -- rb3-ark's positive run/audit was not clean"
        st_skip=$((st_skip + 1))
    fi
    # ---- RETAIL CONFIG CONTROLS (W16-UD) -----------------------------------
    #   syscfg-edit      rb3-crowd's own dump with ONE float in its
    #                    (scoring (crowd ...)) block changed: the comparison
    #                    must say DIFFERENT. Proves the comparator reads the
    #                    values, not just the shape.
    #   syscfg-drop-xbox rb3-score4 rerun with HX_XBOX left out of the boot
    #                    macros: the driver reads a different config off the
    #                    disc, so its dump must differ in CONTENT (more than the
    #                    macro header line's two diff lines). Proves the dump is
    #                    the live read. (Not _SHIP: without it the config
    #                    #includes ui/dev_only/*.dta, which the disc does not
    #                    ship, and the read crashes before any dump.)
    #   syscfg-nodisc    rb3-crowd with RB3_ASSETS at an empty dir: rc 2 and
    #                    `[FAIL] retail-config`. Proves there is no compiled-in
    #                    fallback to run on.
    #   syscfg-source    the source check over a copy of main_crowd.cpp with a
    #                    hand-written config assignment added: it must flag it.
    # Pair: the base target's positive run was green with an EQUAL dump (for the
    # source control: the positive source check passed).
    syscfg_equal() {
        local x; for x in ${SYSCFG_EQUAL[@]+"${SYSCFG_EQUAL[@]}"}; do [ "$x" = "$1" ] && return 0; done
        return 1
    }
    if was_green rb3-crowd && syscfg_equal rb3-crowd; then
        label=syscfg-edit
        log="$LOGDIR/native_health_selftest_${label}_$SLUG.log"
        awk '/^  s scoring$/ {sc=1} sc && !c && /^    s crowd$/ {c=1} c && !d && /^ *f / {sub(/f .*/, "f 99"); d=1} {print}' \
            "$(syscfg_dump rb3-crowd)" > "$log.dump"
        python3 "$DIR/tools/retail_boot_config.py" check "$log.dump" --full --reference "$SYSCFG_REF" \
            > "$log" 2>&1
        arc=$?
        if [ $arc -eq 1 ] && ! cmp -s "$log.dump" "$(syscfg_dump rb3-crowd)"; then
            echo "  RED   $label -- check rc=1: $(head -1 "$log" | cut -d' ' -f2,4-6) (control WORKS)"
            st_ok=$((st_ok + 1))
        else
            echo "  GREEN $label -- check rc=$arc; a changed (scoring (crowd ...)) value went unnoticed."
            st_bad=$((st_bad + 1))
        fi
        echo "        log: $log"
    else
        echo "  SKIP  syscfg-edit -- rb3-crowd's positive run was not green with an EQUAL config"
        st_skip=$((st_skip + 1))
    fi
    if was_green rb3-score4 && syscfg_equal rb3-score4; then
        label=syscfg-drop-xbox
        log="$LOGDIR/native_health_selftest_${label}_$SLUG.log"
        rm -f "$log.dump"
        timeout -k 10 "$RT_TIMEOUT" env RB3_ASSETS="$ASSETS" RB3_BOOT_MACRO_DROP=HX_XBOX \
            RB3_CONFIG_DUMP="$log.dump" "$NB/rb3-score4" "$MID_VICARIOUS" > "$log" 2>&1
        python3 "$DIR/tools/retail_boot_config.py" check "$log.dump" --full --reference "$SYSCFG_REF" \
            > "$log.view" 2>&1
        vrc=$?
        nd=$(head -1 "$log.view" | sed -n 's/.* -- \([0-9]*\) differing lines.*/\1/p')
        if [ $vrc -eq 1 ] && [ "${nd:-0}" -gt 2 ] && G -q '^  \[FAIL\] boot-macros ' "$log"; then
            echo "  RED   $label -- [FAIL] boot-macros, and the dump differs on $nd lines (control WORKS)"
            st_ok=$((st_ok + 1))
        else
            echo "  GREEN $label -- view rc=$vrc, ${nd:-0} differing lines; the dump did not follow"
            echo "        what the driver read off the disc."
            st_bad=$((st_bad + 1))
        fi
        echo "        log: $log"
    else
        echo "  SKIP  syscfg-drop-xbox -- rb3-score4's positive run was not green with an EQUAL config"
        st_skip=$((st_skip + 1))
    fi
    if was_green rb3-crowd && syscfg_equal rb3-crowd; then
        label=syscfg-nodisc
        log="$LOGDIR/native_health_selftest_${label}_$SLUG.log"
        nodisc="$LOGDIR/native_health_nodisc_$SLUG"; rm -rf "$nodisc"; mkdir -p "$nodisc"
        timeout -k 10 "$RT_TIMEOUT" env RB3_ASSETS="$nodisc" "$NB/rb3-crowd" "$MID_VICARIOUS" \
            > "$log" 2>&1
        rc=$?
        if [ $rc -eq 2 ] && G -q '^  \[FAIL\] retail-config ' "$log"; then
            echo "  RED   $label -- rc=2, [FAIL] retail-config: no disc, no run (control WORKS)"
            st_ok=$((st_ok + 1))
        else
            echo "  GREEN $label -- rc=$rc; a driver ran with no disc to read its config from."
            st_bad=$((st_bad + 1))
        fi
        echo "        log: $log"
    else
        echo "  SKIP  syscfg-nodisc -- rb3-crowd's positive run was not green with an EQUAL config"
        st_skip=$((st_skip + 1))
    fi
    # ---- UNHANDLED SCRIPT CALL CONTROLS (W16-UG) ---------------------------
    #   scriptfunc-drop-ui        rb3-vocal2 rerun with (ui (init ...))'s {func}
    #                             commands skipped: retail's player handlers
    #                             call {frac ...}, so the run must print
    #                             "frac not function or object" again.
    #   scriptfunc-drop-stagekit  rb3-gem rerun without StageKitInit: config/
    #                             midi_parsers.dta asks {stagekit_present}.
    # Pair: the base target's positive run was green with 0 unhandled lines.
    for ctl in "scriptfunc-drop-ui:rb3-vocal2:ui_init:frac:$MID_VICARIOUS" \
               "scriptfunc-drop-stagekit:rb3-gem:stagekit:stagekit_present:$MID_PILLS"; do
        IFS=: read -r label base drop want input <<< "$ctl"
        blog="$LOGDIR/native_health_${base}_$SLUG.log"
        if was_green "$base" && [ "$(unhandled_count "$blog")" = 0 ]; then
            log="$LOGDIR/native_health_selftest_${label}_$SLUG.log"
            timeout -k 10 "$RT_TIMEOUT" env RB3_ASSETS="$ASSETS" RB3_SCRIPT_FUNC_DROP="$drop" \
                "$NB/$base" "$input" > "$log" 2>&1
            n=$(unhandled_count "$log")
            if [ "${n:-0}" -gt 0 ] && G -aq "^$want not function or object (" "$log"; then
                echo "  RED   $label -- $n unhandled line(s), $want among them (control WORKS)"
                st_ok=$((st_ok + 1))
            else
                echo "  GREEN $label -- ${n:-0} unhandled line(s) with $drop dropped; the gate"
                echo "        cannot see a missing script function."
                st_bad=$((st_bad + 1))
            fi
            echo "        log: $log"
        else
            echo "  SKIP  $label -- $base's positive run was not green with 0 unhandled calls"
            st_skip=$((st_skip + 1))
        fi
    done
    if [ $syscfg_src_ok -eq 1 ]; then
        label=syscfg-source
        log="$LOGDIR/native_health_selftest_${label}_$SLUG.log"
        cp "$DIR/native/src/main_crowd.cpp" "$log.main_crowd.cpp"
        printf '%s\n' 'static void Planted() { gSystemConfig = DataReadString("(scoring)"); }' \
            >> "$log.main_crowd.cpp"
        if ! syscfg_source_check "$log.main_crowd.cpp" > "$log" 2>&1 && G -q 'Planted' "$log"; then
            echo "  RED   $label -- the planted config write was flagged (control WORKS)"
            st_ok=$((st_ok + 1))
        else
            echo "  GREEN $label -- a hand-written config in a driver went unnoticed."
            st_bad=$((st_bad + 1))
        fi
        echo "        log: $log"
    else
        echo "  SKIP  syscfg-source -- the positive source check did not pass"
        st_skip=$((st_skip + 1))
    fi
    # ---- RUNTIME CLASSIFIER CONTROLS (W16-PE) ------------------------------
    # The all-targets runtime section above is only worth something if its
    # classifier is shown to go red on each failure class it claims to catch.
    # Each control runs a REAL target binary through the SAME classify_run and
    # must land in the SPECIFIC class named -- "it went red somehow" is not
    # enough, because a crash misread as e.g. `nocomplete` would hide the
    # signal. Same pair rule as above: the target's positive run must be green.
    #   crash-segv    rb3-harmony with an 16 KiB stack limit -> a real SIGSEGV
    #                 in the real process (5/5 deterministic, rc 139 through
    #                 timeout). It dies before main prints anything, so it proves
    #                 signal death is classified CRASH regardless of output; the
    #                 mid-run case was demonstrated by source injection in W16-PE
    #                 (docs/decomp/W16PE_NATIVE_RUNTIME_ALL_TARGETS_2026-10-06.md).
    #   exit-nonzero  rb3-crowd asked for a part the chart lacks -> its real
    #                 "track not found; abort." path, rc 1.
    #   nocomplete    rb3-midi --list -> a real `return 0` that runs no gate and
    #                 never prints RESULT. Without the completion-marker check
    #                 this run would read as healthy.
    ctl() {  # label base expect-kind marker gated -- cmd...
        local label="$1" base="$2" expect="$3" marker="$4" gated="$5"; shift 5
        if ! was_green "$base"; then
            echo "  SKIP  $label -- $base's POSITIVE run was not green, so a red here"
            echo "        would prove nothing (same breakage twice, not the control)."
            st_skip=$((st_skip + 1)); return
        fi
        local log="$LOGDIR/native_health_selftest_${label}_$SLUG.log"
        classify_run "$log" "$marker" "$gated" "$base" "$@"
        if [ "$CL_STATUS" = FAIL ] && [ "$CL_KIND" = "$expect" ]; then
            echo "  RED   $label -- classified $CL_KIND: $CL_WHY (control WORKS)"
            st_ok=$((st_ok + 1))
        else
            echo "  GREEN $label -- expected class '$expect', got $CL_STATUS/$CL_KIND ($CL_WHY)."
            echo "        THE CONTROL DID NOT FIRE as specified; the runtime classifier is suspect."
            st_bad=$((st_bad + 1))
        fi
        echo "        log: $log"
    }
    if [ -x "$NB/rb3-harmony" ] && [ -e "$MID_CENTERFOLD" ]; then
        ctl crash-segv rb3-harmony crash '^Done\.$' 0 -- \
            bash -c 'ulimit -s 16; exec "$@"' _ "$NB/rb3-harmony" "$MID_CENTERFOLD"
    else
        echo "  SKIP  crash-segv -- binary or chart absent"; st_skip=$((st_skip + 1))
    fi
    if [ -x "$NB/rb3-crowd" ] && [ -e "$MID_VICARIOUS" ]; then
        ctl exit-nonzero rb3-crowd exit '^=== M12 complete' 0 -- \
            "$NB/rb3-crowd" "$MID_VICARIOUS" "PART NOSUCH"
    else
        echo "  SKIP  exit-nonzero -- binary or chart absent"; st_skip=$((st_skip + 1))
    fi
    if [ -x "$NB/rb3-midi" ] && [ -d "$ASSETS" ]; then
        ctl nocomplete rb3-midi nocomplete '^RESULT: ALL GATES PASSED' 1 -- \
            "$NB/rb3-midi" "$ASSETS" --list
    else
        echo "  SKIP  nocomplete -- binary or assets absent"; st_skip=$((st_skip + 1))
    fi
    # ---- THE THREE RB3_HANDPOSE_* CONTROLS, DELTA-SCORED -------------------
    # ⛔⛔ `rc != 0 && failures > 0` IS NOT A VALID CREDIT FOR THESE, and scoring
    # them that way reported a WORKING CONTROL over a PRE-EXISTING RED for the
    # whole life of this script. Measured the first time the box had a working
    # GPU (lane N1-GPUGATES, 2026-09-10): `render-stale` was credited on rc=1
    # with 7 failures while the UNPERTURBED --hand-audit baseline was ALREADY
    # rc=1 with 5. The control was scored on breakage it did not cause.
    #
    # Two independent defects produced that, both now measured:
    #  1. The positive rb3-render run above does NOT pass --hand-audit, so it
    #     contains ZERO handpose gates. `was_green` therefore compared two
    #     DIFFERENT CONFIGURATIONS -- the absent-vs-absent trap wearing the
    #     pair-check as a costume. The pair rule was right; its subject was not.
    #  2. The DEFAULT cell set cannot host this control at all:
    #     ui/track/gen/tracksystem_meshes is 130 STATIC meshes with no skeleton,
    #     so four handpose gates are structurally vacuous there (4 of those 5
    #     baseline failures). Only a cell with a real figure can be a baseline.
    #
    # So: baseline on a cell that HAS a figure, and credit a control ONLY for
    # failures it ADDS OVER that baseline. Measured on crowd_female01:
    #     PERTURB +0  re-composes by construction -- INERT BY DESIGN
    #     PUBLISH +1  the bone LEAVES the COMPOSED population (6 -> 5)
    #     STALE   +2  stale-but-COMPOSED; worst dev == the injected 1.0 on
    #                 bone_L-hand.mesh, which is X18's entire reason to exist
    HP_CELL="char/crowd/gen/crowd_female01.milo_xbox"
    if [ -x "$NB/rb3-render" ] && [ -d "$ASSETS" ] \
       && ! printf '%s\n' "${unrunnable[@]+"${unrunnable[@]}"}" | G -q 'rb3-render:nogpu'; then
        hp_blog="$LOGDIR/native_health_hp_baseline_$SLUG.log"
        "$NB/rb3-render" "$ASSETS" "$LOGDIR/native_health_hp_baseline_out_$SLUG" \
            "$HP_CELL" --hand-audit > "$hp_blog" 2>&1
        hp_base=$(G -c '^  \[FAIL\] ' "$hp_blog"); hp_base=${hp_base:-0}
        hp_bp=$(G -c '^  \[PASS\] ' "$hp_blog"); hp_bp=${hp_bp:-0}
        if [ "$hp_bp" -eq 0 ]; then
            # Same anti-vacuity rule as run_target: a run that emitted no verdict
            # measured NOTHING, and every delta taken against it is meaningless.
            echo "  SKIP  handpose controls -- the --hand-audit baseline emitted NO gate"
            echo "        lines; it measured nothing, so no delta against it can mean anything."
            st_skip=$((st_skip + 3)); hp_tot=3
        else
            echo "  handpose baseline ($HP_CELL): $hp_bp pass / $hp_base KNOWN-RED"
            G '^  \[FAIL\] ' "$hp_blog" | cut -c1-96 | sed 's/^/          known-red: /'
            hp_probe() {   # label, ENV VAR, expectation: RED | INERT
                local label="$1" var="$2" expect="$3"
                local log="$LOGDIR/native_health_hp_${label}_$SLUG.log"
                # ⚠ argv written out in full. main_render.cpp:4965's loop ends in a
                # bare `else pos.push_back(argv[i])`, so a misspelled flag becomes a
                # POSITIONAL arkPath and the renderer draws the WRONG THING at rc=0.
                env "$var=1.0" "$NB/rb3-render" "$ASSETS" \
                    "$LOGDIR/native_health_hp_${label}_out_$SLUG" "$HP_CELL" \
                    --hand-audit > "$log" 2>&1
                local f d act
                f=$(G -c '^  \[FAIL\] ' "$log"); f=${f:-0}; d=$((f - hp_base))
                act=$(G -c "$var=.* ACTIVE" "$log"); act=${act:-0}
                hp_tot=$((hp_tot + 1))
                if [ "$expect" = "RED" ]; then
                    if [ "$d" -gt 0 ]; then
                        echo "  RED   $label ($var) -- +$d gate(s) OVER BASELINE (control WORKS)"
                        hp_ok=$((hp_ok + 1)); st_ok=$((st_ok + 1))
                    else
                        echo "  GREEN $label ($var) -- delta $d over baseline: THE CONTROL DID NOT FIRE."
                        echo "        The gate it guards is VACUOUS until this is fixed."
                        st_bad=$((st_bad + 1))
                    fi
                else
                    # INERT BY DESIGN -- and "nothing happened" is ALSO what a
                    # silently-ignored env var looks like, so delta==0 alone would
                    # pass for a DELETED feature. The activation line is the
                    # witness that the perturbation was actually APPLIED.
                    if [ "$act" -gt 0 ] && [ "$d" -eq 0 ]; then
                        echo "  INERT $label ($var) -- APPLIED (activation line present) and delta 0:"
                        echo "        the DOCUMENTED prediction (main_render.cpp:2821-2833). SetLocalXfm"
                        echo "        re-composes, so the tag stays COMPOSED. A control on the"
                        echo "        MEASUREMENT, not on the verdict."
                        hp_ok=$((hp_ok + 1)); st_ok=$((st_ok + 1))
                    elif [ "$act" -eq 0 ]; then
                        echo "  GREEN $label ($var) -- NO activation line: the env var never reached the"
                        echo "        code. VACUOUS -- this arm would pass for a DELETED feature."
                        st_bad=$((st_bad + 1))
                    else
                        echo "  GREEN $label ($var) -- delta $d, but the documented prediction is 0."
                        echo "        The mechanism has CHANGED; re-derive it before trusting either."
                        st_bad=$((st_bad + 1))
                    fi
                fi
                echo "        log: $log"
            }
            hp_probe render-perturb RB3_HANDPOSE_PERTURB INERT
            hp_probe render-publish RB3_HANDPOSE_PUBLISH RED
            hp_probe render-stale   RB3_HANDPOSE_STALE   RED
        fi
    else
        echo "  SKIP  handpose controls (PERTURB/PUBLISH/STALE) -- rb3-render cannot"
        echo "        reach its pose gates here. NOT a pass: these are UNDEMONSTRATED."
        st_skip=$((st_skip + 3)); hp_tot=3
    fi
    hp_ctl="$hp_ok/$hp_tot"
    if   [ $st_bad -gt 0 ]; then selftest="FAIL"
    elif [ $st_ok -eq 0 ];  then selftest="VACUOUS"   # nothing was demonstrated
    elif [ $st_skip -gt 0 ]; then selftest="PARTIAL"
    else                         selftest="PASS"; fi
    echo "  selftest: $selftest ($st_ok red, $st_bad stuck-green, $st_skip skipped)"
fi

# --------------------------------------------------------------- SCATTER ----
echo
echo "--- scatter audit (tools/scatter_audit.py) ---"
sc_unlinked="-"; sc_b="-"; sc_multi="-"
SJ="$LOGDIR/native_health_scatter_$SLUG.json"
if python3 "$DIR/tools/scatter_audit.py" > "$SJ" 2>"$SJ.err"; then
    read -r sc_unlinked sc_b sc_multi < <(python3 - "$SJ" <<'PY'
import json, sys, collections
r = json.load(open(sys.argv[1]))
T = set(r["targets"])
c = collections.defaultdict(set)
for row in r["direction_a"]:
    c[row["file"]].add(row["target"])
# "reaches NO native target at all" = flagged in DIRECTION A for EVERY target.
# This is the strictly-weaker decidable predictor x10 reported; the raw
# direction_a row count (~2100) is per-target and is NOT the headline.
unlinked = [f for f, ts in c.items() if ts >= T]
print(len(unlinked), len(r["direction_b"]), len(r["multi_host"]))
PY
)
    echo "  unlinked scatter guests (reach NO target): $sc_unlinked"
    echo "  direction B (excluded-but-emitted):        $sc_b"
    echo "  multi-host guests:                         $sc_multi"
    echo "  json: $SJ"
else
    echo "  scatter_audit.py FAILED -- $(tail -1 "$SJ.err" 2>/dev/null)"
fi

# --------------------------------------------------------------- VERDICT ----
echo
runtime_verdict="PASS"
[ ${#unrunnable[@]} -gt 0 ] && runtime_verdict="INCOMPLETE"
[ "$gates_fail" -ne 0 ] && runtime_verdict="FAIL"
[ ${#rt_failed[@]} -gt 0 ] && runtime_verdict="FAIL"   # crash / hang / exit / nocomplete
[ "$rt_ran" -eq 0 ] && runtime_verdict="UNRUNNABLE"

rc=0; verdict="PASS"
if [ "$link_verdict" = "FAIL" ] || [ "$runtime_verdict" = "FAIL" ] \
   || [ "$selftest" = "FAIL" ] || [ "$selftest" = "VACUOUS" ]; then
    verdict="FAIL"; rc=1
elif [ $SKIP_LINK -eq 1 ] || [ "$link_verdict" = "INCOMPLETE" ] \
     || [ "$link_verdict" = "PARTIAL" ] || [ "$runtime_verdict" != "PASS" ] \
     || [ "$selftest" = "PARTIAL" ]; then
    verdict="INCOMPLETE"; rc=3
fi

case "$verdict" in
FAIL)
    echo "NATIVE HEALTH: FAIL -- something is BROKEN (rc=1)"
    for u in ${rt_failed[@]+"${rt_failed[@]}"}; do echo "    - runtime FAILED: $u"; done ;;
INCOMPLETE)
    echo "NATIVE HEALTH: INCOMPLETE -- ran, but does NOT vouch for full coverage (rc=3)"
    echo "  NOTHING IS KNOWN TO BE BROKEN; something was NOT TESTED:"
    [ $SKIP_LINK -eq 1 ] && echo "    - link gate skipped (--skip-link)"
    for u in ${unrunnable[@]+"${unrunnable[@]}"}; do echo "    - runtime UNRUNNABLE: $u"; done
    [ "$selftest" = "PARTIAL" ] && echo "    - a negative control could not be demonstrated" ;;
PASS)
    echo "NATIVE HEALTH: PASS  (rc=0, link $link_ver/$link_exp, $gates_pass runtime gate(s), selftest=$selftest)" ;;
esac

emit "$verdict" "$link_verdict" "$link_ver" "$link_exp" "$link_skip" \
     "$runtime_verdict" "$rt_ran" "$rt_total" "$gates_pass" "$gates_fail" \
     "$(if [ ${#unrunnable[@]} -gt 0 ]; then IFS=,; echo "${unrunnable[*]}"; else echo none; fi)" \
     "$selftest" "$sc_unlinked" "$sc_b" "$sc_multi" "$rc" "$hp_ctl" "$hp_base" \
     "$rt_crashed" \
     "$(if [ ${#rt_failed[@]} -gt 0 ]; then IFS=,; echo "${rt_failed[*]}"; else echo none; fi)" \
     "$syscfg_ok/${#SYSCFG_TARGETS[@]}" "$unhandled_total"
exit $rc
