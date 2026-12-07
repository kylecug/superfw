#!/usr/bin/env python3
# Like wikitext.py, but keeps the useful data from tables and from the Mega Man Battle Network
# "Area" / "Boss info" templates (viruses, fixed mystery data, boss HP/element/reward).
# Usage: wikitext2.py <out.txt> <page title> [<page title> ...]
# Each page is written as "#####PAGE <title>" followed by plain text; tables become
# "Header: value; Header: value" lines.
import json, re, sys, time, urllib.parse, urllib.request

UA = {"User-Agent": "Mozilla/5.0 (personal offline guide reading)"}

def wikitext(title):
    url = 'https://strategywiki.org/w/api.php?action=parse&format=json&prop=wikitext&page=' + urllib.parse.quote(title)
    with urllib.request.urlopen(urllib.request.Request(url, headers=UA), timeout=30) as r:
        d = json.load(r)
    return d['parse']['wikitext']['*']

def split_params(s):
    out = {}
    for i, p in enumerate(s.split('|')):
        if '=' in p:
            k, v = p.split('=', 1)
            out[k.strip()] = v.strip()
        else:
            out[i] = p.strip()
    return out

def tmpl(m):
    body = m.group(1)
    name = body.split('|', 1)[0].strip()
    p = split_params(body.split('|', 1)[1]) if '|' in body else {}
    if name.endswith('/Area'):
        virs = [v.strip() for v in p.get('virus', '').split(',') if v.strip()]
        s = 'Area: ' + str(p.get(0, ''))
        if virs:
            s += '. Viruses: ' + ', '.join(virs)
        if p.get('fmd'):
            s += '. Fixed mystery data: ' + p['fmd']
        return '\n' + s + '.\n'
    if name.endswith('/Boss info'):
        parts = [k + ' ' + v for k, v in p.items() if isinstance(k, str) and v]
        return '\nBoss data: ' + '; '.join(parts).replace("'''", '') + '.\n'
    return ''

def cell_text(c):
    c = c.strip()
    if '|' in c:                       # cell attributes before the text
        c = c.split('|', 1)[1]
    return re.sub(r'\s+', ' ', c).strip()

def table(m):
    rows, hdr = [], []
    for raw in re.split(r'\n\|-+[^\n]*', m.group(1)):
        raw = raw.strip()
        if raw.startswith('|+') or not raw:
            continue
        cells = []
        for ln in raw.split('\n'):
            ln = ln.strip()
            if ln.startswith('!'):
                cells += [('h', cell_text(x)) for x in re.split(r'!!', ln[1:])]
            elif ln.startswith('|'):
                cells += [('d', cell_text(x)) for x in ln[1:].split('||')]
            elif cells:
                cells[-1] = (cells[-1][0], cells[-1][1] + ' ' + ln)
        if cells and all(k == 'h' for k, _ in cells):
            hdr = [t for _, t in cells]
        elif cells:
            vals = [t for _, t in cells]
            if hdr and len(hdr) == len(vals):
                rows.append('; '.join('%s: %s' % (h, v) for h, v in zip(hdr, vals) if v))
            else:
                rows.append('; '.join(v for v in vals if v))
    return '\n' + '\n'.join(rows) + '\n'

def plain(w):
    w = re.sub(r'(?s)<!--.*?-->', '', w)
    w = re.sub(r'(?s)<ref[^>]*>.*?</ref>|<ref[^/]*/>', '', w)
    w = re.sub(r'\[\[(?:File|Image):MMBN Enemy ([^|\]]*?)\.png[^\]]*\]\]', r'\1,', w)
    w = re.sub(r'\[\[(?:File|Image|Category):[^\]]*\]\]', '', w)
    w = re.sub(r'\[\[(?:[^|\]]*\|)?([^\]]*)\]\]', r'\1', w)
    w = re.sub(r'\[https?://\S+ ([^\]]*)\]', r'\1', w)
    w = re.sub(r'\{\{(Mega Man Battle Network/(?:Area|Boss info)[^{}]*)\}\}', tmpl, w)
    w = re.sub(r'(?s)\{\|(.*?)\n\|\}', table, w)
    w = re.sub(r'(?m)^(Enemy: [^;]*?),;', r'\1;', w)                 # trailing comma in the enemy column
    for _ in range(6):
        w = re.sub(r'\{\{[^{}]*\}\}', '', w)
    w = re.sub(r"'''?", '', w)
    w = re.sub(r'<br\s*/?>', ' ', w)
    w = re.sub(r'<[^>]+>', '', w)
    w = re.sub(r'__[A-Z]+__', '', w)
    w = re.sub(r'(?m)^=+\s*(.*?)\s*=+\s*$', r'\1', w)       # headings -> plain lines
    w = re.sub(r'(?m)^[*#:]+\s*', '', w)
    w = re.sub(r'[ \t]+\n', '\n', w)
    w = re.sub(r'\n{3,}', '\n\n', w)
    return w.strip()

out = []
for t in sys.argv[2:]:
    try:
        out.append('#####PAGE ' + t + '\n' + plain(wikitext(t)))
    except Exception as e:
        out.append('#####PAGE ' + t + '\nERROR ' + str(e))
    time.sleep(1)
open(sys.argv[1], 'w', encoding='utf-8', newline='\n').write('\n\n'.join(out) + '\n')
print(sum(len(x) for x in out), 'chars')
