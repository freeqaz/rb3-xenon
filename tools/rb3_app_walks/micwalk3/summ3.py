#!/usr/bin/env python3
"""summ3.py run.log...: per run, the last det line's p0 score/hit/miss, the vocal parts' judging
windows (rb3-app-mic: part lines), and the detector summary (sung vs detected windows)."""
import re, sys, statistics
for path in sys.argv[1:]:
    last = None; parts = []; sung = det = 0; errs = []
    for ln in open(path, errors='replace'):
        if ln.startswith('rb3-app-det: frame') and ' p0 track' in ln: last = ln
        elif ln.startswith('rb3-app-mic: part '): parts.append(' '.join(ln.split()[1:]))
        elif ln.startswith('rb3-app-mic: ms '):
            f = ln.split(); s = float(f[5]); d = float(f[7])
            if s: sung += 1
            if s and d > 0: det += 1; errs.append(abs(d - s))
    tag = path.split('/')[-2]
    if not last: print(tag, 'no det line'); continue
    fr = last.split()[2]; m = re.search(r'score (\d+) hit (\d+) miss (\d+)', last[last.index(' p0 track'):])
    med = '%.3f' % statistics.median(errs) if errs else '-'
    print(f"{tag:10s} frame {fr} score {m.group(1)} hit {m.group(2)} miss {m.group(3)} sung {sung} det {det} med|err| {med}")
    for p in parts[:3]: print('   ', p)
