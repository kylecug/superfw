#!/usr/bin/env python3
# Second pass after gemtrans.py: short lines that stayed in English (headings, "Drops: ...", "EXP: ...")
# are translated in one request and replaced in the chapter files. Proper names are left unchanged.
# Usage: gemfixlines.py <zhdir> <glossary.txt> [--key-line N]
import glob, json, os, re, sys, urllib.request
sys.argv_backup = sys.argv
here = os.path.dirname(os.path.abspath(__file__))

def key(line):
    ls = [l.strip() for l in open(os.path.join(here, '..', '..', 'Gemini_API_KEY'), encoding='utf-8').read().splitlines() if l.strip()]
    return ls[line - 1]

zh, gl = sys.argv[1], open(sys.argv[2], encoding='utf-8').read()
kl = int(sys.argv[sys.argv.index('--key-line') + 1]) if '--key-line' in sys.argv else 1
files = sorted(glob.glob(os.path.join(zh, '*.txt')))
lines = set()
for f in files:
    for l in open(f, encoding='utf-8').read().split('\n'):
        l = l.strip()
        if l and l.isascii() and len(l) < 60 and not l.startswith('【') and re.search(r'[A-Za-z]', l):
            lines.add(l)
lines = sorted(lines)
print(len(lines), 'English-only short lines')
prompt = ("下面是游戏攻略里的一组英文短行（JSON 数组）。请把其中的普通英文词译成简体中文，人名、地名、道具名、敌人名、技能名等专有名词保持英文原样不变；"
          "「Drops:」译成「掉落：」，「EXP:」译成「经验值：」，「Boss Battle:」译成「BOSS 战：」，「Basement 1」译成「地下 1 层」，「Outside the Cave」译成「洞窟外」这样，"
          "纯专有名词的行原样返回。只输出一个 JSON 对象：键是原行，值是译文。\n术语表：\n" + gl + "\n\n" + json.dumps(lines, ensure_ascii=False))
body = {"contents": [{"role": "user", "parts": [{"text": prompt}]}],
        "generationConfig": {"temperature": 0.1, "responseMimeType": "application/json", "maxOutputTokens": 32000}}
req = urllib.request.Request('https://generativelanguage.googleapis.com/v1beta/models/gemini-3.5-flash-lite:generateContent',
                             data=json.dumps(body).encode(), headers={'Content-Type': 'application/json', 'x-goog-api-key': key(kl)})
d = json.load(urllib.request.urlopen(req, timeout=300))
m = json.loads(d['candidates'][0]['content']['parts'][0]['text'])
n = 0
for f in files:
    t = open(f, encoding='utf-8').read().split('\n')
    for i, l in enumerate(t):
        k = l.strip()
        if k in m and m[k] and m[k] != k:
            t[i] = m[k]; n += 1
    open(f, 'w', encoding='utf-8', newline='\n').write('\n'.join(t))
print('replaced', n, 'lines')
