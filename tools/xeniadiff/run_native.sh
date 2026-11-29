#!/bin/bash
# Native leg: rb3-app (copied out of the build dir first), same walk, same content_a profile,
# TU5 patch ark from rb3-app's default probe (orig/45410914/tu5-package), deterministic clock.
# usage: run_native.sh <tag> <walk> <seconds> [extra env...]   (XD_AUTOPLAY=1 for RB3_APP_AUTOPLAY)
set -uo pipefail
O=${XD_OUT:-/home/free/tmp/xeniadiff}; BIN=${BIN:-$O/bin-app}
TAG=$1; WALK=$(readlink -f "$2"); SECS=$3; shift 3
D=$O/runs/n_$TAG; rm -rf "$D"; mkdir -p "$D"
cp -r --reflink=auto ${XD_SEED:-/home/free/tmp/memcard/content_a} "$D/content"
cp "$WALK" "$D/walk.txt"; sha256sum "$BIN" | cut -c1-16 > "$D/bin.sha"
AP=(); [ "${XD_AUTOPLAY:-0}" = 1 ] && AP=(RB3_APP_AUTOPLAY=1)
(ulimit -d unlimited; cd "$D" && env RB3_CONTENT_DIR=$D/content RB3_APP_RUN=1 RB3_APP_FRAMES=${FRAMES:-200000} \
   RB3_APP_SECONDS=$SECS MILO_INPUT_LOG=1 MILO_INPUT_SCRIPT=$D/walk.txt RB3_APP_DETERMINISTIC=1 \
   RB3_APP_SEED=${SEED:-0} "${AP[@]}" "$@" \
   flock -s -w 900 /home/free/tmp/claude-1000/gpu1.lock /home/free/tmp/claude-1000/rb3-scout/coord/no610m.sh \
   timeout $((SECS + 40)) "$BIN" /home/free/code/milohax/rb3/orig-assets/xbox-zip > run.log 2>&1; echo "rc=$?" >> run.log)
tail -1 "$D/run.log"
