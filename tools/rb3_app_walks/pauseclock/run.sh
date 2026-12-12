#!/bin/bash
# Lane rbx-pause harness (scratch paths: S= and the walk/bin args). run.sh <tag> <rb3-app> <walk> [extra env...]: headless rb3-app song walk, guitar autoplay, 60 Hz,
# empty content dir (content_a is gone), TU5 title update. Real time unless the caller passes
# RB3_APP_DETERMINISTIC=1. Deluxe: pass RB3_DELUXE_DIR=... (the save dir is made per run).
S=/home/free/tmp/claude-1000/rbx-pause/runs; C=/home/free/tmp/claude-1000/rb3-scout/coord
tag=$1; bin=$2; walk=$3; shift 3
D=$S/r_$tag; rm -rf "$D"; mkdir -p "$D/content" "$D/dxsave"
TU=/home/free/code/milohax/rb3-xenon/orig/45410914/tu5-package
(ulimit -d unlimited; cd "$D" && env RB3_CONTENT_DIR="$D/content" RB3_DELUXE_SAVE_DIR="$D/dxsave" RB3_TITLE_UPDATE_DIR=$TU \
   RB3_APP_RUN=1 RB3_APP_FRAMES=${NF:-26000} RB3_APP_SECONDS=${SECS:-560} RB3_APP_HZ=60 \
   RB3_APP_JOYPAD_KIND=guitar RB3_APP_AUTOPLAY=1 MILO_INPUT_LOG=1 MILO_INPUT_SCRIPT="$walk" \
   RB3_APP_PAUSE_CLOCK_LOG=${PCL:-1} "$@" \
   flock -s -w 900 /home/free/tmp/claude-1000/gpu1.lock $C/no610m.sh timeout -k 10 ${TMO:-580} nice -n 10 "$bin" $HOME/code/milohax/rb3/orig-assets/xbox-zip > run.log 2>&1; echo "rc=$?" >> run.log)
grep -a "screen=.*transition=none" "$D/run.log" | grep -a -E "game_screen|endgame" | head -4; tail -2 "$D/run.log"
