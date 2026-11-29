#!/bin/bash
# micwalk3: copy this directory to ~/tmp/micwalk3 (the run sets cd there); hits.py, walk_d3.txt and walk_harm.txt are micwalk2's, walk_harm_d3.txt is walk_harm.txt plus walk_d3.txt's three DOWNs.
# A23 rb3-app run: run.sh <tag> <script> [frames] [extra env...]. Fresh reflink copy of memcard's
# first-boot store per run. Log: a19/r_<tag>/run.log, last line rc=N.
# walk60 (2026-11-23): runs at RB3_APP_HZ=60, retail's rate. The walk scripts in this directory are
# 60 Hz frames (converted by ../hz60.py; legacy originals at main 82ff40429). The frames, SECS and
# TMO a caller passes keep the legacy 30 Hz values the dated record quotes; they are doubled here.
A=/home/free/tmp/micwalk3; C=/home/free/tmp/claude-1000/rb3-scout/coord
X=${X:-/home/free/tmp/wt-micwalk3}
tag=$1; script=$2; frames=${3:-900}; shift 3 2>/dev/null
D=$A/r_$tag; rm -rf $D; mkdir -p $D
cp -r --reflink=auto /home/free/tmp/memcard/content_a $D/content
(ulimit -d unlimited; cd $D && env \
   RB3_CONTENT_DIR=$D/content RB3_APP_RUN=1 RB3_APP_FRAMES=$((frames*2)) RB3_APP_HZ=60 RB3_APP_SECONDS=$((2*${SECS:-130})) \
   MILO_INPUT_LOG=1 MILO_INPUT_SCRIPT=$script "$@" \
   flock -s -w 900 /home/free/tmp/claude-1000/gpu1.lock $C/no610m.sh timeout $((2*${TMO:-150})) $WRAP ${BIN:-$X/native/${BD:-build}/rb3-app} $HOME/code/milohax/rb3/orig-assets/xbox-zip > run.log 2>&1; echo "rc=$?" >> run.log)
command grep -a -E "^rb3-app: frame|DC3 Input|No screen to pop|A16|RESULT|rc=" $D/run.log | tail -${TAILN:-60}
