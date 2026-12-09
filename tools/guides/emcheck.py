#!/usr/bin/env python3
# Sanity checks for the Emerald translation: numbers dropped/changed, leftover English, town-name mix-ups.
# Usage: emcheck.py <workdir> <gloss.json>
import json, os, re, sys, collections
sys.stdout.reconfigure(encoding='utf-8')
work, gloss = sys.argv[1], sys.argv[2]
G = json.load(open(gloss, encoding='utf-8'))
srcs = sorted(os.listdir(os.path.join(work, 'src')))
miss_total = 0
eng = collections.Counter()
for f in srcs:
    zp = os.path.join(work, 'zh', f)
    if not os.path.exists(zp):
        print(f, 'MISSING'); continue
    src = open(os.path.join(work, 'src', f), encoding='utf-8').read()
    zh = open(zp, encoding='utf-8').read()
    sn = collections.Counter(re.findall(r'\d+', re.sub(r'@@S\d+@@', '', src)))
    zn = collections.Counter(re.findall(r'\d+', re.sub(r'@@S\d+@@', '', zh)))
    miss = {k: v - zn.get(k, 0) for k, v in sn.items() if v > zn.get(k, 0)}
    extra = {k: v - sn.get(k, 0) for k, v in zn.items() if v > sn.get(k, 0)}
    nm = sum(miss.values()); ne = sum(extra.values())
    miss_total += nm
    flag = ''
    if nm > 4 or ne > 4:
        flag = '  <== CHECK'
    print('%s src_nums=%d missing=%d extra=%d %s%s' % (f, sum(sn.values()), nm, ne, dict(list(miss.items())[:8]), flag))
    for w in re.findall(r"[A-Za-z][A-Za-z'’\-]{3,}", zh):
        eng[w] += 1
print('total missing numbers', miss_total)

# names in the output must come from the source chunk
def nrm(x):
    return re.sub(r'[^a-z0-9]', '', x.lower().replace('&', 'and'))
zh2en = {}
for k, v in G.items():
    for zh, cat, en in v:
        if cat in ('宝可梦', '地名', '人名', '训练家职业') and len(zh) >= 2:
            zh2en.setdefault(zh, set()).add(k)
print('--- names in output whose English is not in the source chunk ---')
for f in srcs:
    zp = os.path.join(work, 'zh', f)
    if not os.path.exists(zp):
        continue
    src = open(os.path.join(work, 'src', f), encoding='utf-8').read()
    zh = open(zp, encoding='utf-8').read()
    ns = nrm(src)
    bad = []
    for name, keys in zh2en.items():
        if name in zh and not any(k in ns for k in keys):
            bad.append(name)
    # drop names that are substrings of longer legit names found
    bad = [b for b in bad if not any(b != o and b in o and o in zh and any(k in ns for k in zh2en[o]) for o in zh2en)]
    if bad:
        print(f, ' '.join(sorted(bad)[:25]))
print('most frequent English words left in output:')
print(', '.join('%s:%d' % kv for kv in eng.most_common(150)))
