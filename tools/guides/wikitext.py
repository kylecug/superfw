#!/usr/bin/env python3
# Gets StrategyWiki pages through the API (wikitext) and turns them into rough plain text.
# Usage: wikitext.py <out.txt> <page title> [<page title> ...]
import json, re, sys, time, urllib.parse, urllib.request

UA = {"User-Agent": "Mozilla/5.0 (personal offline guide reading)"}

def wikitext(title):
    url = 'https://strategywiki.org/w/api.php?action=parse&format=json&prop=wikitext&page=' + urllib.parse.quote(title)
    with urllib.request.urlopen(urllib.request.Request(url, headers=UA), timeout=30) as r:
        d = json.load(r)
    return d['parse']['wikitext']['*']

def plain(w):
    w = re.sub(r'(?s)<!--.*?-->', '', w)
    w = re.sub(r'(?s)<ref[^>]*>.*?</ref>|<ref[^/]*/>', '', w)
    # Drop templates (nested ones too)
    for _ in range(6):
        w = re.sub(r'\{\{[^{}]*\}\}', '', w)
    w = re.sub(r'(?s)\{\|.*?\|\}', '', w)                                   # tables
    w = re.sub(r'\[\[(?:File|Image|Category):[^\]]*\]\]', '', w)
    w = re.sub(r'\[\[(?:[^|\]]*\|)?([^\]]*)\]\]', r'\1', w)
    w = re.sub(r'\[https?://\S+ ([^\]]*)\]', r'\1', w)
    w = re.sub(r"'''?", '', w)
    w = re.sub(r'<[^>]+>', '', w)
    w = re.sub(r'\n{3,}', '\n\n', w)
    return w.strip()

out = []
for t in sys.argv[2:]:
    try:
        out.append('##### ' + t + '\n' + plain(wikitext(t)))
    except Exception as e:
        out.append('##### ' + t + '\nERROR ' + str(e))
    time.sleep(1)
open(sys.argv[1], 'w', encoding='utf-8').write('\n\n'.join(out) + '\n')
print(sum(len(x) for x in out), 'chars')
