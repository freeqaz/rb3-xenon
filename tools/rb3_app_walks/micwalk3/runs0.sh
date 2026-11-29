#!/bin/bash
# micwalk3 run set 0: seed sweep on walk_harm (harmony part list) at 60 Hz, sung mic x3, to find a
# 3-part song (`rb3-app-det: vocal part 2 notes N` with N > 0) and a solo song for the timing matrix.
cd /home/free/tmp/micwalk3; export BIN=${BIN:-/home/free/tmp/micwalk3/bin-1}
for s in 0 1 2 3 5 6 7 8; do
  SECS=150 TMO=190 ./runb.sh SW$s $PWD/walk_harm.txt 1500 RB3_APP_DETERMINISTIC=1 RB3_APP_DET_HARM=1 RB3_APP_SEED=$s RB3_APP_SUNG_MIC=1 RB3_APP_SUNG_MIC_COUNT=3 > SW$s.out 2>&1 &
done
wait
for s in 0 1 2 3 5 6 7 8; do echo "seed $s: $(command grep -a -m1 -o 'songs/[a-z0-9_]*' r_SW$s/run.log) $(command grep -a 'rb3-app-det: vocal part' r_SW$s/run.log | awk '{print $5":"$7}' | tr '\n' ' ') $(tail -1 r_SW$s/run.log)"; done
