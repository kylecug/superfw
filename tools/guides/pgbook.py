#!/usr/bin/env python3
# pixelguides.org game -> fetch pages -> dedupe -> Gemini translate (forced, retried) -> assembled book.
# Usage: pgbook.py <slug> <workdir> <key-line> <中文标题>
import html, json, os, re, sys, urllib.request
here = os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0, here)
import swbook
H = {'User-Agent': 'Mozilla/5.0'}
slug, work, kl, title = sys.argv[1], sys.argv[2], int(sys.argv[3]), sys.argv[4]
B = 'https://pixelguides.org/%s/' % slug
def get(u): return urllib.request.urlopen(urllib.request.Request(u, headers=H), timeout=30).read().decode('utf8', 'replace')
for d in ('raw', 'src', 'zh'): os.makedirs(os.path.join(work, d), exist_ok=True)
sm = get('https://pixelguides.org/sitemap-0.xml')
pages = [l[len(B):].strip('/') for l in re.findall(r'<loc>([^<]+)</loc>', sm) if l.startswith(B) and l.strip('/') != B.strip('/')]
idx = get(B)
order = [s for s in dict.fromkeys(re.findall(r'href="(?:https://pixelguides.org)?/%s/([a-z0-9-]+)/"' % slug, idx)) if s in pages]
order += [p for p in pages if p not in order and not p.startswith('treasure-') and not p.startswith('puzzle-')]
def clean(t):
    a = t.find('</h1>'); m = re.search(r'(?s)<h1[^>]*>(.*?)</h1>', t)
    ti = html.unescape(re.sub(r'<[^>]+>', '', m.group(1))).strip() if m else ''
    b = t[a:] if a > 0 else t
    b = re.sub(r'(?s)<(script|style|nav|header|footer|aside|form)[^>]*>.*?</\1>', '', b)
    b = re.sub(r'</t[dh]>', '；', b); b = re.sub(r'</(p|h\d|li|div|tr|section)>', '\n', b)
    b = html.unescape(re.sub(r'<[^>]+>', '', b)).replace('�', '’')
    b = re.sub(r'[ \t]+', ' ', b); b = re.sub(r'\n\s*\n+', '\n', b)
    b = re.split(r'\n ?Next →|\n Sources\n|\nRelated walkthrough|\n ?← Previous', b)[0]
    seen = set(); out = []
    for l in b.split('\n'):
        k = l.strip()
        if len(k) >= 40:
            if k in seen: continue
            seen.add(k)
        out.append(l)
    return ti, '\n'.join(out).strip()
names = []
for i, s in enumerate(order, 1):
    p = os.path.join(work, 'src', 'c%02d.txt' % i)
    if not os.path.exists(p):
        ti, b = clean(get(B + s + '/'))
        ti = re.sub(r'^.*? [—-]+ ?', '', ti) if ' — ' in ti or '��' in ti else ti
        open(p, 'w', encoding='utf8', newline='\n').write('【%s】\n%s\n' % (ti or s, b))
    names.append(open(p, encoding='utf8').read().split('\n')[0].strip('【】'))
    print(i, s, os.path.getsize(p))
json.dump(names, open(os.path.join(work, 'names.json'), 'w', encoding='utf8'), ensure_ascii=False)
