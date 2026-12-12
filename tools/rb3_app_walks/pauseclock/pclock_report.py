#!/usr/bin/env python3
"""pclock_report.py <run.log>: per pause, what each clock did and how far the song is off after.
sync = song - raw: the gem/scoring clock (TaskMgr kRealTime) minus the song stream's device position
(what was rendered to the audio device). A pause must leave it unchanged. pre = mean over the last 5
playing ticks before the pause; post = mean over the playing ticks 3..10 s of wall after the unpause
(after the 2 s rollback animation)."""
import re, sys
rx = re.compile(r'frame (\d+) pclock (\w+) wall=([\d.]+) dev=(\d) paused=(\d) song=(-?[\d.]+) delayed=(-?[\d.]+) '
                r'beat=(-?[\d.]+) audio=(-?[\d.]+) raw=(-?[\d.]+) timer=(-?[\d.]+) run=(\d) st=(\d) fb=(\d) wall=([\d.]+)/(\d)')
rows = []
for line in open(sys.argv[1], errors='replace'):
    m = rx.search(line)
    if m:
        g = m.groups()
        rows.append(dict(frame=int(g[0]), why=g[1], t=float(g[2]), paused=int(g[4]), song=float(g[5]),
                         audio=float(g[8]), raw=float(g[9]), timer=float(g[10]), st=int(g[12]), fb=int(g[13]),
                         det=float(g[14])))
ev = [i for i, r in enumerate(rows) if r['why'] in ('PAUSE', 'UNPAUSE')]
n = 0
for k, i in enumerate(ev):
    if rows[i]['why'] != 'PAUSE' or rows[i]['st'] != 5:  # st 5 = kStopped by a user pause (6 = finished, endgame)
        continue
    j = next((e for e in ev[k + 1:] if rows[e]['why'] == 'UNPAUSE'), None)
    if j is None: continue
    n += 1
    p, u = rows[i], rows[j]
    last_paused = rows[j - 1]
    pre = [r for r in rows[:i] if r['why'] == 'tick' and not r['paused'] and r['st'] == 3][-5:]
    post = [r for r in rows[j:] if r['why'] == 'tick' and not r['paused'] and r['st'] == 3 and 3 <= r['t'] - u['t'] <= 10]
    mean = lambda xs: sum(xs) / len(xs) if xs else float('nan')
    spre = mean([r['song'] - r['raw'] for r in pre]); spost = mean([r['song'] - r['raw'] for r in post])
    apre = mean([r['song'] - r['audio'] for r in pre]); apost = mean([r['song'] - r['audio'] for r in post])
    print(f"pause {n}: frames {p['frame']}..{u['frame']}, wall {u['t'] - p['t']:.1f} s, song at pause {p['song'] / 1000:.2f} s")
    print(f"  moved while paused (last paused tick - PAUSE line): song {last_paused['song'] - p['song']:+.1f} ms, "
          f"audio {last_paused['audio'] - p['audio']:+.1f}, raw {last_paused['raw'] - p['raw']:+.1f}, "
          f"timer {last_paused['timer'] - p['timer']:+.1f}, fallback-detector wall {last_paused['det'] - p['det']:+.1f}")
    print(f"  fallback flag: before {p['fb']} -> after resume {post[-1]['fb'] if post else '?'}")
    print(f"  song-raw  pre {spre:9.1f} ms  post {spost:9.1f} ms  shift {spost - spre:+9.1f} ms  (n {len(pre)}/{len(post)})")
    print(f"  song-audio pre {apre:8.1f} ms  post {apost:9.1f} ms  shift {apost - apre:+9.1f} ms")
