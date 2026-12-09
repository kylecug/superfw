#!/usr/bin/env python3
# Lists capitalised phrases of the source text that are not in the glossary (candidates for missing names).
# Usage: emcover.py <workdir> <gloss.json>
import collections, json, os, re, sys
sys.stdout.reconfigure(encoding='utf-8')
work, gloss = sys.argv[1:3]
G = json.load(open(gloss, encoding='utf-8'))
def norm(s):
    return re.sub(r'[^a-z0-9]', '', s.lower().replace('&', 'and'))
cnt = collections.Counter()
for f in sorted(os.listdir(os.path.join(work, 'src'))):
    t = open(os.path.join(work, 'src', f), encoding='utf-8').read()
    for line in t.split('\n'):
        for m in re.finditer(r"\b(?:[A-Z][A-Za-z'.\-]*)(?: (?:[A-Z][A-Za-z'.\-]*|of|the|and|&))*", line):
            ph = m.group(0).strip()
            words = ph.split()
            if len(words) < 2 or len(ph) < 6:
                continue
            if norm(ph) in G:
                continue
            # skip phrases where every sub-phrase is known (e.g. trainer class + name)
            cnt[ph] += 1
for ph, c in cnt.most_common(400):
    print('%3d %s' % (c, ph))
