#!/bin/bash
# micwalk3 run set 1: solo vocals on Expert (walk_d3.txt), seed $S, at 60 Hz (runb.sh doubles F).
# Autoplay, sung on time, sung late/early by +-50/100/200/400 ms (RB3_APP_SUNG_MIC_OFFSET_MS),
# detuned by 0.5/1/1.5/12 semitones (RB3_APP_SUNG_MIC_DETUNE).
cd /home/free/tmp/micwalk3; export BIN=${BIN:-/home/free/tmp/micwalk3/bin-1}
export SECS=${SECS:-420} TMO=${TMO:-460}
F=${F:-8400}; S=${S:-0}; W=${W:-$PWD/walk_d3.txt}; P=${P:-X}
E=(RB3_APP_DETERMINISTIC=1 RB3_APP_DET_HARM=1 RB3_APP_SEED=$S)
M=(RB3_APP_SUNG_MIC=1 RB3_APP_SUNG_MIC_LOG=1)
run() { t=$1; shift; ./runb.sh $P$t $W $F "${E[@]}" "$@" > $P$t.out 2>&1 & }
run A RB3_APP_AUTOPLAY=1
run 0 "${M[@]}"
for o in 50 100 200 400; do run L$o "${M[@]}" RB3_APP_SUNG_MIC_OFFSET_MS=$o; run E$o "${M[@]}" RB3_APP_SUNG_MIC_OFFSET_MS=-$o; done
wait
for d in 0.5 1 1.5 12; do run D$d "${M[@]}" RB3_APP_SUNG_MIC_DETUNE=$d; done
wait
