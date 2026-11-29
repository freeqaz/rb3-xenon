#!/usr/bin/env python3
"""harm3.py run.log...: per run the last det line's p0 score/hit/miss, hstat/dbl/tri/vpc, and per
singer the frames spent assigned to each part (`sK ap A as P`, P = last assigned part)."""
import re, sys, collections
for path in sys.argv[1:]:
    last = None; asg = [collections.Counter() for _ in range(3)]
    for ln in open(path, errors='replace'):
        if not ln.startswith('rb3-app-det: frame') or ' p0 track' not in ln: continue
        last = ln
        for k, p in re.findall(r' s(\d) ap -?\d+ as (-?\d+)', ln): asg[int(k)][int(p)] += 1
    tag = path.split('/')[-2]
    if not last: print(tag, 'no det line'); continue
    p0 = last[last.index(' p0 track'):]
    m = re.search(r'hstat (\S+) dbl (\S+) tri (\S+) vpc (\S+) score (\d+) hit (\d+) miss (\d+)', p0)
    print(f"{tag:6s} frame {last.split()[2]} score {m.group(5)} hit {m.group(6)} miss {m.group(7)} "
          f"hstat {m.group(1)} dbl {m.group(2)} tri {m.group(3)} vpc {m.group(4)} "
          + ' '.join(f"s{k}:" + ','.join(f"{p}x{n}" for p, n in sorted(c.items())) for k, c in enumerate(asg)))
