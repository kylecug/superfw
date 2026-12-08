#!/usr/bin/env python3
# Usage: pgtrans.py <workdir> <key-line> <ids...>   translate src/cNN.txt -> zh/cNN.txt (retries chunks the model leaves in English)
import os, re, sys
here = os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0, here)
import gemtrans as G
work, kl = sys.argv[1], int(sys.argv[2]); key = G.get_key(kl)
g = open(os.environ.get('PG_GLOSS', os.path.join(here, 'pg_glossary.txt')), encoding='utf8').read()
for n in sys.argv[3:]:
    out_p = os.path.join(work, 'zh', 'c%s.txt' % n)
    if os.path.exists(out_p) and os.path.getsize(out_p) > 0: continue
    src = open(os.path.join(work, 'src', 'c%s.txt' % n), encoding='utf8').read(); out = []
    for p in G.split(src, int(os.environ.get('PG_CHUNK', '1800'))):
        for a in range(4):
            t = G.call(key, 'gemini-3.5-flash-lite', '【强制】以下英文必须全部翻译为简体中文，不得原样输出英文句子：\n' + p, g)[0]
            if len(re.findall(r'[\u4e00-\u9fff]', t)) > len(re.findall(r'[A-Za-z]', t)) * 0.25: break
        out.append(t.strip() + '\n')
    open(out_p, 'w', encoding='utf8', newline='\n').write('\n'.join(out)); print(n, 'ok', flush=True)
