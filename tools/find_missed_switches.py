#!/usr/bin/env python3
"""Find absolute jump tables (lis/addi r12 -> rlwinm -> lwzx -> mtctr -> bctr) that
XenonAnalyse missed, and print [[switch]] entries for config/kfp_switch_tables.toml.
usage: find_missed_switches.py <image.bin> <switch_tables.toml>"""
import re, sys
img, toml = sys.argv[1], sys.argv[2]
d = open(img, 'rb').read(); B = 0x82000000
W = lambda a: int.from_bytes(d[a-B:a-B+4], 'big')
S16 = lambda v: v - 0x10000 if v & 0x8000 else v
known = sorted(int(x, 16) for x in re.findall(r'base\s*=\s*0x([0-9A-Fa-f]+)', open(toml).read()))
def covered(bctr):
    import bisect
    i = bisect.bisect_right(known, bctr)
    return i > 0 and bctr - known[i-1] <= 0x40
out = []; skipped = []
for a in range(0x820F0000, 0x828DEF48, 4):
    if W(a) != 0x4E800420 or covered(a): continue
    mt = W(a-4)
    if (mt & 0xFC1FFFFF) != 0x7C0903A6: continue
    rs = (mt >> 21) & 31
    ld = W(a-8)
    if not (ld >> 26 == 31 and (ld >> 1) & 0x3FF == 23 and (ld >> 21) & 31 == rs): continue
    ra, rb = (ld >> 16) & 31, (ld >> 11) & 31
    # find rlwinm rb, rIdx, 2, 0, 29 and lis/addi of ra
    idx = hi = lo = None
    for k in range(3, 10):
        w = W(a - 4*k); op = w >> 26
        if op == 21 and (w >> 16) & 31 == rb and idx is None: idx = (w >> 21) & 31          # rlwinm rb,rS,...
        if op == 14 and (w >> 21) & 31 == ra and (w >> 16) & 31 == ra and lo is None: lo = S16(w & 0xFFFF)
        if op == 15 and (w >> 21) & 31 == ra and hi is None: hi = (w & 0xFFFF) << 16
    if None in (idx, hi, lo): skipped.append((a, 'pattern')); continue
    table = (hi + lo) & 0xFFFFFFFF
    # bound: the bgt crF guarding the table (just before the table address is built),
    # then the cmplwi crF,rIdx,N that sets it (the compiler may hoist it far up).
    n = dflt = None
    for k in range(3, 16):
        nb = W(a - 4*k)
        if nb >> 26 == 16 and (nb >> 21) & 31 == 12 and ((nb >> 16) & 31) % 4 == 1:   # bgt crF
            crf = ((nb >> 16) & 31) // 4
            dflt = (a - 4*k + S16(nb & 0xFFFC)) & 0xFFFFFFFF
            for j in range(k + 1, k + 200):
                w = W(a - 4*j)
                if w >> 26 == 10 and (w >> 16) & 31 == idx and (w >> 23) & 7 == crf:
                    n = (w & 0xFFFF) + 1; break
                if w == 0x4E800020: break                          # blr: left the block
            break
    if n is None and table == a + 4:
        # Guard lives in another block: the table ends where the first case's code begins.
        # (some cases may jump backwards, so stop at the first address any entry targets)
        seen, i = set(), 0
        while table + 4*i not in seen and i < 512:
            l = W(table + 4*i)
            if not (0x820F0000 <= l < 0x828DEF48) or l & 3: break
            seen.add(l); i += 1
        if table + 4*i in seen: n, dflt = i, 0
    if n is None or not (0 < n <= 512): skipped.append((a, 'bound')); continue
    labels = [W(table + 4*i) for i in range(n)]
    if not all(0x820F0000 <= l < 0x828DEF48 for l in labels): skipped.append((a, 'labels')); continue
    out.append((a, idx, dflt or 0, labels))
print(f'# ---- ABSOLUTE (missed by XenonAnalyse; tools/find_missed_switches.py) : {len(out)} tables ----')
for a, idx, dflt, labels in out:
    print('[[switch]]'); print(f'base = 0x{a:08X}'); print(f'r = {idx}'); print(f'default = 0x{dflt:08X}')
    print('labels = ['); [print(f'    0x{l:08X},') for l in labels]; print(']\n')
print(f'# skipped: {[(hex(a), why) for a, why in skipped]}', file=sys.stderr)
