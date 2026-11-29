#!/bin/bash
# Retail leg: unpatched clean TU5 default.xex on the Xenia fork (branch xeniadiff), TU5 patch ark
# mounted as update:, profile seeded from rb3-app's content_a, input from the shared walk.
# usage: run_xenia.sh <tag> <walk> <timeout-s> [extra xenia args]   (XD_AUTOPLAY=1 for --rb3_autoplay)
# Harness flags kept: rb3_tu5_app_run_direct, rb3_no_char_preview, rb3dx_offline_join (no Live).
# Deliberately NOT passed: rb3dx_skip_calibration, rb3dx_autoconfirm_parts (the walk drives menus).
set -uo pipefail
R=${RB3_XENON:-/home/free/code/milohax/rb3-xenon}; O=${XD_OUT:-/home/free/tmp/xeniadiff}
# Needs a Xenia fork build at or after main 7e8435127 (--rb3_autoplay, --rb3_score_probe).
XENIA=${XENIA:-/home/free/code/milohax/xenia/build/bin/Linux/Checked/xenia-headless}
TAG=$1; WALK=$(readlink -f "$2"); TMO=$3; shift 3
RD=$O/runs/x_$TAG; rm -rf "$RD"; mkdir -p "$RD/frames" "$RD/storage/content/45410914/00000001"
for d in globaloptions band3 songcache; do
  cp -r --reflink=auto ${XD_SEED:-/home/free/tmp/memcard/content_a}/00000001/00000001/$d "$RD/storage/content/45410914/00000001/"; done
chmod -R u+w "$RD/storage/content"
cp /home/free/code/milohax/xenia/tools/fork-regress/config/shared-2026-08-29.toml "$RD/config.toml"
cp "$WALK" "$RD/walk.txt"
ARGS=( "--storage_root=$RD/storage" "--config=$RD/config.toml"
  "--target=$O/game/default.xex" "--update_root=$R/orig/45410914/tu5-package" --gpu=vulkan
  --protect_zero=false --break_on_debugbreak=false "--headless_timeout_ms=$(( (TMO - 20) * 1000 ))"
  --rb3_tu5_app_run_direct=true --rb3_no_char_preview=true --rb3dx_offline_join=true
  --rb3dx_ui_probe=true --local_user_count=1 --scripted_pad_subtypes=1
  "--rb3_autoplay=$([ "${XD_AUTOPLAY:-0}" = 1 ] && echo true || echo false)" --rb3_score_probe=true
  "--rb3_mogg_key_table=$(tr -d ' \n' < $O/mogg_key_table.hex)"
  "--dump_frames_path=$RD/frames" "--headless_capture_interval=${XD_CAP:-600}"
  "--scripted_input_file=$RD/walk.txt" "$@" )
printf '%q ' "$XENIA" "${ARGS[@]}" | sed -E 's/(rb3_mogg_key_table=)[0-9a-f]+/\1<key>/' > "$RD/cmd.txt"; echo >> "$RD/cmd.txt"
sha256sum "$XENIA" | cut -c1-16 > "$RD/bin.sha"
cd "$RD"
flock -s -w 900 /home/free/tmp/claude-1000/gpu1.lock /home/free/tmp/claude-1000/rb3-scout/coord/no610m.sh \
  timeout -k 10 "$TMO" "$XENIA" "${ARGS[@]}" > "$RD/run.log" 2>&1
echo "rc=$?" >> "$RD/run.log"; tail -1 "$RD/run.log"
