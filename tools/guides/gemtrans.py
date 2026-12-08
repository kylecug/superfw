#!/usr/bin/env python3
# Translates an English guide text into Simplified Chinese with the Gemini API, chunk by chunk.
# Usage: gemtrans.py <src.txt> <out.txt> [--model gemini-3.5-flash-lite] [--chunk 6000] [--glossary g.txt]
# The API key is read from the GEMINI_API_KEY environment variable (user scope on Windows).
import json, os, re, sys, time, urllib.request, urllib.error

def get_key(keyline=0):
    if keyline:
        ls = [l.strip() for l in open(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'Gemini_API_KEY'), encoding='utf-8').read().splitlines() if l.strip()]
        return ls[keyline - 1]
    k = os.environ.get('GEMINI_API_KEY')
    if not k and sys.platform == 'win32':
        import winreg
        try:
            with winreg.OpenKey(winreg.HKEY_CURRENT_USER, 'Environment') as h:
                k = winreg.QueryValueEx(h, 'GEMINI_API_KEY')[0]
        except OSError:
            pass
    if not k:
        sys.exit('GEMINI_API_KEY not set')
    return k.strip()

SYSTEM = (
    "你是游戏攻略翻译。把用户给的英文攻略原文完整翻译成通顺自然的简体中文，供掌机离线阅读。\n"
    "规则：\n"
    "1. 必须逐句完整翻译，不得省略、合并、缩写或改写成梗概，原文每个细节（房间、位置、数量、道具、BOSS 招式）都要保留。\n"
    "2. 只翻译，不要添加原文没有的内容，不要评论，不要加前言或总结。\n"
    "3. 术语表里有的词必须严格照用术语表的译名，并且不要在后面再括号附原文。术语表里没有的人名、地名、道具、芯片、程序、病毒、敌人名一律保留英文原文，不要自己翻译或音译，也不要加括号注释。\n"
    "4. 输出纯文本：不要 Markdown（不要 #、**、表格竖线、项目符号 -），保留原文的段落划分，段落之间空一行。\n"
    "5. 原文常是按固定宽度硬换行的纯文本：行尾换行不代表段落结束，请把被拆开的句子合并成通顺的段落；编号步骤（1) 2) 3) 或 1. 2.）和列表项各占一行；形如「A >>> B >>> C」的路线保留箭头；形如「HP: 600 | Element: Wood」的数据行译成「HP：600；属性：Wood」这样的一行。\n"
    "6. 原文里的小标题（如 Level 3-1）译成单独一行的短标题，例如「关卡 3-1」。\n"
)

def call(key, model, text, glossary, tries=6):
    url = 'https://generativelanguage.googleapis.com/v1beta/models/%s:generateContent' % model
    sysm = SYSTEM + (("\n术语表（必须照用）：\n" + glossary) if glossary else '')
    body = {"systemInstruction": {"parts": [{"text": sysm}]},
            "contents": [{"role": "user", "parts": [{"text": "请翻译下面的原文：\n\n" + text}]}],
            "generationConfig": {"temperature": 0.2, "maxOutputTokens": 32000}}
    data = json.dumps(body).encode('utf-8')
    for i in range(tries):
        req = urllib.request.Request(url, data=data, headers={'Content-Type': 'application/json', 'x-goog-api-key': key})
        try:
            with urllib.request.urlopen(req, timeout=300) as r:
                d = json.load(r)
            c = d['candidates'][0]
            out = ''.join(p.get('text', '') for p in c['content']['parts'])
            return out, c.get('finishReason'), d.get('usageMetadata', {})
        except urllib.error.HTTPError as e:
            msg = e.read().decode('utf-8', 'replace')[:300]
            if e.code in (429, 500, 503):
                w = 20 * (i + 1)
                print('  HTTP %d, wait %ds: %s' % (e.code, w, msg), file=sys.stderr)
                time.sleep(w)
                continue
            sys.exit('HTTP %d: %s' % (e.code, msg))
        except Exception as e:
            print('  error %s, retry' % e, file=sys.stderr)
            time.sleep(10)
    sys.exit('gave up')

def split(text, size):
    paras = re.split(r'\n\s*\n', text)
    chunks, cur = [], ''
    for p in paras:
        if cur and len(cur) + len(p) > size:
            chunks.append(cur); cur = ''
        cur += p + '\n\n'
    if cur.strip():
        chunks.append(cur)
    return chunks

def main():
    a = sys.argv[1:]
    if len(a) < 2:
        sys.exit(__doc__)
    src, out = a[0], a[1]
    opt = {'--model': 'gemini-3.5-flash-lite', '--chunk': '6000', '--glossary': '', '--key-line': '0'}
    for i in range(2, len(a) - 1, 2):
        opt[a[i]] = a[i + 1]
    glossary = open(opt['--glossary'], encoding='utf-8').read() if opt['--glossary'] else ''
    key = get_key(int(opt['--key-line']))
    text = open(src, encoding='utf-8').read()
    chunks = split(text, int(opt['--chunk']))
    print('%d chars -> %d chunks, model %s' % (len(text), len(chunks), opt['--model']))
    res, tin, tout = [], 0, 0
    for n, c in enumerate(chunks, 1):
        t0 = time.time()
        o, fin, u = call(key, opt['--model'], c, glossary)
        o = o.replace('\r\n', '\n').strip()
        tin += u.get('promptTokenCount', 0); tout += u.get('candidatesTokenCount', 0)
        print('chunk %d/%d: %d->%d chars, finish=%s, %.0fs' % (n, len(chunks), len(c), len(o), fin, time.time() - t0))
        res.append(o)
    open(out, 'w', encoding='utf-8', newline='\n').write('\n\n'.join(res) + '\n')
    print('tokens in %d out %d; wrote %s' % (tin, tout, out))

if __name__ == "__main__":
    main()
