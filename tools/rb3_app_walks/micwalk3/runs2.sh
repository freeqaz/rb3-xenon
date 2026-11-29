#!/bin/bash
# micwalk3 run set 2: 3-part harmony (walk_harm.txt Easy, walk_harm_d3.txt Expert), seed $S (a
# 3-part song from run set 0), three sung mics (mic k sings part k), at 60 Hz.
# A autoplay; S on time; D mic 1 detuned by $DT semitones (RB3_APP_SUNG_MIC_DETUNE_PART=1);
# L all mics late by 200 ms; E all mics early by 200 ms.
cd /home/free/tmp/micwalk3; export BIN=${BIN:-/home/free/tmp/micwalk3/bin-1}
export SECS=${SECS:-420} TMO=${TMO:-460}
F=${F:-8400}; S=${S:-0}; DT=${DT:-3}
E=(RB3_APP_DETERMINISTIC=1 RB3_APP_DET_HARM=1 RB3_APP_SEED=$S)
M=(RB3_APP_SUNG_MIC=1 RB3_APP_SUNG_MIC_COUNT=3 RB3_APP_SUNG_MIC_LOG=1)
for P in H:walk_harm.txt HX:walk_harm_d3.txt; do
  p=${P%%:*}; W=$PWD/${P##*:}
  ./runb.sh ${p}A $W $F "${E[@]}" RB3_APP_AUTOPLAY=1 > ${p}A.out 2>&1 &
  ./runb.sh ${p}S $W $F "${E[@]}" "${M[@]}" > ${p}S.out 2>&1 &
  ./runb.sh ${p}D $W $F "${E[@]}" "${M[@]}" RB3_APP_SUNG_MIC_DETUNE=$DT RB3_APP_SUNG_MIC_DETUNE_PART=1 > ${p}D.out 2>&1 &
  ./runb.sh ${p}L $W $F "${E[@]}" "${M[@]}" RB3_APP_SUNG_MIC_OFFSET_MS=200 > ${p}L.out 2>&1 &
  ./runb.sh ${p}E $W $F "${E[@]}" "${M[@]}" RB3_APP_SUNG_MIC_OFFSET_MS=-200 > ${p}E.out 2>&1 &
done
wait
