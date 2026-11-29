#!/usr/bin/env python3
"""Retail (Xenia) vs native (rb3-app) differential over one shared walk.

usage: compare.py <xenia run.log> <native run.log> [--json]

Observables both legs expose:
  * the current-screen sequence (UIManager mCurrentScreen). Native: the per-frame
    `rb3-app-det: frame N ... screen X transition Y` record (RB3_APP_DETERMINISTIC=1).
    Xenia: `RB3DX UI PROBE[n]: transState=.. curScreen=0x..'X' ..` (--rb3dx_ui_probe; polled
    every 250 ms, so a screen current for < 250 ms can be missing on that side only).
  * the walk's wait_screen outcomes (SATISFIED / TIMEOUT) on each side.
  * band score state while a Game exists. Native: the det record's `band acc A .. score S hit H
    miss M streak K` (the band performer). Xenia: `RB3 SCORE: band acc A score S hit H miss M
    streak K` (--rb3_score_probe, same fields read from guest memory).
Exit 0 when screen sequences and final band scores agree, 1 otherwise, 2 on unusable input.
"""
import difflib
import json
import re
import sys

NONE = {"(none)", "<null>", "none", ""}
NAT_FRAME = re.compile(r"^rb3-app-det: frame (\d+) .*? screen (\S+) transition (\S+)(.*)$")
NAT_BAND = re.compile(r" band acc (-?\d+) stars \S+ mult \S+ score (-?\d+) hit (\d+) miss (\d+) streak (\d+)")
XEN_UI = re.compile(r"^.*?(\d{2}:\d{2}:\d{2}\.\d+)?.*RB3DX UI PROBE\[\d+\]: transState=(\d+) curScreen=0x[0-9A-F]+'([^']*)'")
XEN_SCORE = re.compile(r"RB3 SCORE: band acc (-?\d+) score (-?\d+) hit (\d+) miss (\d+) streak (\d+) screen=(\S*)")
WAIT = re.compile(r"wait_screen '([^']+)' (SATISFIED|TIMEOUT|TIMED OUT)", re.I)
FIELDS = ("acc", "score", "hit", "miss", "streak")


def dedupe(seq):
    out = []
    for name, t in seq:
        if name in NONE:
            continue
        if out and out[-1][0] == name:
            continue
        out.append((name, t))
    return out


def parse_native(path):
    screens, band, last_band_in_game = [], [], None
    for line in open(path, errors="replace"):
        m = NAT_FRAME.match(line)
        if not m:
            continue
        frame, scr = int(m.group(1)), m.group(2)
        screens.append((scr, frame))
        b = NAT_BAND.search(m.group(4))
        if b:
            rec = dict(zip(FIELDS, map(int, b.groups())), at=frame, screen=scr)
            if not band or any(band[-1][k] != rec[k] for k in FIELDS):
                band.append(rec)
    return screens, band


def parse_xenia(path):
    screens, band, n = [], [], 0
    for line in open(path, errors="replace"):
        m = XEN_UI.match(line)
        if m:
            n += 1
            screens.append((m.group(3), n))
            continue
        s = XEN_SCORE.search(line)
        if s:
            rec = dict(zip(FIELDS, map(int, s.groups()[:5])), at=n, screen=s.group(6))
            band.append(rec)
    return screens, band


def waits(path):
    out = []
    for line in open(path, errors="replace"):
        m = WAIT.search(line)
        if m:
            out.append((m.group(1), m.group(2).upper().replace('TIMED OUT', 'TIMEOUT')))
    return out


def final(band):
    """Last band record of the last Game (records are change-only on both sides)."""
    return band[-1] if band else None


def main():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    if len(args) != 2:
        print(__doc__)
        return 2
    xs, xb = parse_xenia(args[0])
    ns, nb = parse_native(args[1])
    if not xs or not ns:
        print(f"unusable: xenia screen rows {len(xs)}, native screen rows {len(ns)}")
        return 2
    xd, nd = dedupe(xs), dedupe(ns)
    # native per-screen dwell (frames) to judge whether Xenia's 250 ms poll could miss it
    dwell = {}
    for i, (name, f) in enumerate(nd):
        nxt = nd[i + 1][1] if i + 1 < len(nd) else ns[-1][1]
        dwell.setdefault(name, []).append(nxt - f)
    xn, nn = [a for a, _ in xd], [a for a, _ in nd]
    rc = 0
    print(f"screens: xenia {len(xn)} distinct-in-order, native {len(nn)}")
    sm = difflib.SequenceMatcher(a=xn, b=nn, autojunk=False)
    rows = []
    for op, a0, a1, b0, b1 in sm.get_opcodes():
        if op == "equal":
            for k in range(a1 - a0):
                rows.append(("=", xn[a0 + k], nn[b0 + k], ""))
            continue
        rc = 1
        for k in range(max(a1 - a0, b1 - b0)):
            xa = xn[a0 + k] if a0 + k < a1 else "-"
            nb_ = nn[b0 + k] if b0 + k < b1 else "-"
            note = ""
            if xa == "-" and nb_ != "-":
                d = min(dwell.get(nb_, [0]))
                note = f"native-only, native dwell {d} frames"
            rows.append(("!", xa, nb_, note))
    for tag, a, b, note in rows:
        print(f"  {tag} {a:<34} {b:<34} {note}")
    print("waits (xenia | native):")
    xw, nw = waits(args[0]), waits(args[1])
    for i in range(max(len(xw), len(nw))):
        a = xw[i] if i < len(xw) else ("-", "")
        b = nw[i] if i < len(nw) else ("-", "")
        flag = " " if a == b else "!"
        print(f"  {flag} {a[0]:<28} {a[1]:<9} | {b[0]:<28} {b[1]}")
    # the in-order sequence of distinct band score values (each phrase/gem bumps it): a
    # stronger check than the final value, and usable while one leg is still running
    sx = [r["score"] for r in xb if r["score"]]
    sn = [r["score"] for r in nb if r["score"]]
    sx = [v for i, v in enumerate(sx) if not i or v != sx[i - 1]]
    sn = [v for i, v in enumerate(sn) if not i or v != sn[i - 1]]
    k = 0
    while k < min(len(sx), len(sn)) and sx[k] == sn[k]:
        k += 1
    print(f"score steps: xenia {len(sx)}, native {len(sn)}, common prefix {k}")
    if k < min(len(sx), len(sn)):
        rc = 1
        print(f"  first differing step {k}: xenia {sx[k]} native {sn[k]}")
    print(f"  xenia : {sx}")
    print(f"  native: {sn}")
    fx, fn = final(xb), final(nb)
    print(f"band score records: xenia {len(xb)}, native {len(nb)}")
    print(f"  final xenia : {fx}")
    print(f"  final native: {fn}")
    if fx and fn:
        diff = [k for k in FIELDS if fx[k] != fn[k]]
        print("  final band fields " + ("AGREE" if not diff else "DIFFER: " + ",".join(diff)))
        if diff:
            rc = 1
    elif fx or fn:
        rc = 1
    if "--json" in sys.argv:
        print(json.dumps({"xenia": xn, "native": nn, "final_xenia": fx, "final_native": fn}))
    return rc


if __name__ == "__main__":
    sys.exit(main())
