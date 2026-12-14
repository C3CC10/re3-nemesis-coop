"""Offline check of the ghost smoothing rule (re3coop.cpp: CountNewStates +
ApplyPeerState). Simulates partner packet arrival times (calm link with
occasional late packets, plus stretches where packets come in clumps of 4),
plays them out with a fixed reserve of 1-2 and with the adaptive reserve, and
prints how often the ghost stood still / skipped and its delay in frames.
Run: python tools/sim_smoothing.py
"""
import random
F = 1000/30
def arrivals(frames, seed, bursty_ranges, clump=4):
    random.seed(seed); out = []
    for k in range(frames):
        t = k*F + random.gauss(0, 1.5)
        if any(a <= k < b for a, b in bursty_ranges):
            # sender/network releases packets in clumps: held until the next clump boundary
            t = (k//clump + 1)*clump*F + 0.5 + (k % clump) * 0.6
        elif random.random() < 0.025:
            t += random.uniform(3, 30)
        out.append((t, k))
    return sorted(out)

def run(arr, frames, adaptive, phase=16):
    q = []; i = 0; still = skip = 0; shown = -1; lag = []
    t = 1; calm = 0; empty = 0; deep = 0; stillrun = 0
    for j in range(5, frames - 5):
        poll = j*F + phase; new = 0
        while i < len(arr) and arr[i][0] <= poll:
            if arr[i][1] > shown and (not q or arr[i][1] > q[-1]): q.append(arr[i][1]); new += 1
            i += 1
        # target from waits (CountNewStates)
        if new == 0: empty += 1
        else:
            if adaptive and 0 < empty < 15:
                if empty > t: t = min(empty, 6); calm = 0
                elif empty == t: calm = 0
            empty = 0
        if adaptive:
            calm += 1
            if calm >= 150:
                if t > 1: t -= 1
                calm = 90
        # playout
        n = len(q); take = 0
        if n > 0:
            keep = t + 1
            take = n - keep if n > keep + 1 else 1
            if n - take > t:
                deep += 1
                if deep >= 60: take += 1; deep = 0
            else: deep = 0
        if take == 0:
            if shown >= 0: still += 1
        else:
            if take > 1: skip += take - 1
            shown = q[take-1]; q = q[take:]
        if shown >= 0: lag.append(j - shown)
    return still, skip, sum(lag)/len(lag), max(lag)

frames = 6000
cases = {"calm (like test 1)": [], "two 9 s clump stretches": [(1500, 1770), (3600, 3870)],
         "clumps half the time": [(500, 1400), (2000, 2900), (3500, 4400), (5000, 5900)]}
for name, br in cases.items():
    arr = arrivals(frames, 3, br)
    a = run(arr, frames, False); b = run(arr, frames, True)
    print(f"{name:26}: fixed  still {a[0]:4} skip {a[1]:4} avg lag {a[2]:.1f} | adaptive still {b[0]:4} skip {b[1]:4} avg lag {b[2]:.1f} max {b[3]}")
