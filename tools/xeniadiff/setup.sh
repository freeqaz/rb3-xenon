#!/bin/bash
# xeniadiff setup: private Xenia game dir + mogg key table under ~/tmp/xeniadiff (never /tmp,
# never inside a git tree). Game dir = unpatched clean retail TU5 default.xex (the build's
# CHECK TARGET IMAGE file) + per-file links to the disc data rb3-app itself reads
# (rb3/orig-assets/xbox-zip). The TU5 patch ark is not copied: both runners mount
# orig/45410914/tu5-package directly (Xenia --update_root, rb3-app's default probe).
set -euo pipefail
R=${RB3_XENON:-/home/free/code/milohax/rb3-xenon}
DISC=${RB3_DISC:-/home/free/code/milohax/rb3/orig-assets/xbox-zip}
O=${XD_OUT:-/home/free/tmp/xeniadiff}
G=$O/game
mkdir -p "$G/gen"
[ -f "$G/default.xex" ] || { cp --reflink=auto "$R/orig/45410914/default.xex" "$G/default.xex"; chmod a-w "$G/default.xex"; }
sha256sum "$G/default.xex" | cut -c1-16
for f in "$DISC"/gen/*; do b=$(basename "$f"); [ -L "$f" ] && continue
  case "$b" in patch_xbox*) continue;; esac; ln -sfn "$f" "$G/gen/$b"; done
for b in AvatarAwards nxeart charnames.zbm; do ln -sfn "$DISC/$b" "$G/$b"; done
# Mogg key table: 64 B at VA 0x82C76258 of the DELUXE-lineage image. Since 2026-10-06
# orig/45410914/band.exe is clean TU5, which ships the table obscured, so read the archived
# Deluxe band.exe; refuse anything but the known table (no key byte is written to the repo).
KEY=$O/mogg_key_table.hex
if [ ! -f "$KEY" ]; then
  python3 -I - "$R/orig/45410914/rb3dx-archive/band.exe" "$KEY.new" <<'PY'
import struct, sys
d = open(sys.argv[1], 'rb').read(); pe = struct.unpack_from('<I', d, 0x3C)[0]
n = struct.unpack_from('<H', d, pe + 6)[0]; osz = struct.unpack_from('<H', d, pe + 20)[0]
base = struct.unpack_from('<I', d, pe + 24 + 28)[0]; va = 0x82C76258
for i in range(n):
    s = pe + 24 + osz + i * 40
    vsz, sva, rsz, rp = struct.unpack_from('<IIII', d, s + 8)
    if base + sva <= va < base + sva + max(vsz, rsz):
        open(sys.argv[2], 'w').write(d[rp + va - base - sva:][:64].hex() + '\n'); break
else: raise SystemExit('VA not in any section')
PY
  [ "$(sha256sum "$KEY.new" | cut -d' ' -f1)" = 4321690f541eb89b71dbd94f43385919a439acb6afbc4674dd1881a68b302fb4 ] \
    || { rm -f "$KEY.new"; echo "key table hash mismatch" >&2; exit 1; }
  mv "$KEY.new" "$KEY"; chmod 400 "$KEY"
fi
echo "game=$G key=$(sha256sum "$KEY" | cut -c1-16)"
