#!/usr/bin/env python3
# Translates a source file with an OpenRouter model, using the same system prompt/glossary/chunking as gemtrans.py.
# Usage: ortrans.py <src.txt> <out.txt> --model <id> [--glossary g.txt] [--chunk 6000]
# The key is read from the Openrouter_API_KEY file in the repo root (never printed).
import json, os, re, sys, time, urllib.request, urllib.error
here = os.path.dirname(os.path.abspath(__file__))
g = open(os.path.join(here, 'gemtrans.py'), encoding='utf-8').read()
ns = {'re': re}
exec(g[g.index('SYSTEM = ('):g.index('def call')], ns)
SYSTEM = ns['SYSTEM']
exec(g[g.index('def split'):g.index('def main')], ns)
split = ns['split']
key = [l.strip() for l in open(os.path.join(here, '..', '..', 'Openrouter_API_KEY'), encoding='utf-8').read().splitlines() if l.strip()][0]
a = sys.argv[1:]
opt = {'--model': '', '--glossary': '', '--chunk': '6000', '--reasoning': '', '--max-tokens': '16000'}
for i in range(2, len(a) - 1, 2):
    opt[a[i]] = a[i + 1]
gl = open(opt['--glossary'], encoding='utf-8').read() if opt['--glossary'] else ''
sysm = SYSTEM + (("\n术语表（必须照用）：\n" + gl) if gl else '')
text = open(a[0], encoding='utf-8').read()
res, tin, tout, t00 = [], 0, 0, time.time()
for n, c in enumerate(split(text, int(opt['--chunk'])), 1):
    body = {"model": opt['--model'], "temperature": 0.2, "max_tokens": int(opt['--max-tokens']),
            "messages": [{"role": "system", "content": sysm}, {"role": "user", "content": "请翻译下面的原文：\n\n" + c}]}
    if opt['--reasoning'] == 'off':
        body['reasoning'] = {'enabled': False}
    elif opt['--reasoning']:
        body['reasoning'] = {'effort': opt['--reasoning']}
    for tr in range(6):
        req = urllib.request.Request('https://openrouter.ai/api/v1/chat/completions', data=json.dumps(body).encode(),
                                     headers={'Authorization': 'Bearer ' + key, 'Content-Type': 'application/json'})
        try:
            d = json.load(urllib.request.urlopen(req, timeout=300))
            if 'error' in d:
                raise urllib.error.HTTPError(req.full_url, int(d['error'].get('code', 500)), str(d['error'].get('message'))[:200], None, None)
            m = d['choices'][0]
            o = (m['message'].get('content') or '').strip()
            u = d.get('usage', {})
            tin += u.get('prompt_tokens', 0); tout += u.get('completion_tokens', 0)
            print('chunk %d: %d->%d chars finish=%s' % (n, len(c), len(o), m.get('finish_reason')), file=sys.stderr)
            res.append(o); break
        except urllib.error.HTTPError as e:
            print('  HTTP %s %s' % (e.code, str(e.reason)[:120]), file=sys.stderr); time.sleep(15 * (tr + 1))
        except Exception as e:
            print('  err %s' % e, file=sys.stderr); time.sleep(10)
    else:
        sys.exit('gave up')
open(a[1], 'w', encoding='utf-8', newline='\n').write('\n\n'.join(res) + '\n')
print('done %s in %.0fs tokens in %d out %d' % (opt['--model'], time.time() - t00, tin, tout))
