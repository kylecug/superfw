#!/usr/bin/env python3
# Downloads guide web pages and extracts their text (personal offline reading).
# Usage: fetchguide.py <out.txt> <title> <url> [<url> ...]   (several URLs are appended in order)
import html, re, sys, time, urllib.request

UA = {"User-Agent": "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/120 Safari/537.36"}

def get(url):
    with urllib.request.urlopen(urllib.request.Request(url, headers=UA), timeout=30) as r:
        d = r.read()
    m = re.search(rb'charset=["\']?([\w-]+)', d[:3000])
    enc = m.group(1).decode().lower() if m else 'utf-8'
    if enc in ('gb2312', 'gbk', 'gb18030'):
        enc = 'gb18030'
    return d.decode(enc, 'replace')

def clean(fragment):
    fragment = re.sub(r'(?is)<script.*?</script>|<style.*?</style>|<!--.*?-->', '', fragment)
    fragment = re.sub(r'(?i)<br\s*/?>|</p>|</h\d>|</li>|</tr>|</div>', '\n', fragment)
    fragment = re.sub(r'(?i)<img[^>]*>', '', fragment)
    t = html.unescape(re.sub(r'<[^>]+>', '', fragment))
    lines = [re.sub(r'[ \t ]+', ' ', l).strip() for l in t.split('\n')]
    out, blank = [], False
    for l in lines:
        if not l:
            if not blank and out:
                out.append('')
            blank = True
        else:
            out.append(l)
            blank = False
    return '\n'.join(out).strip()

def extract(url, t):
    if 'bilibili.com' in url:
        # Article body: the opus / read content blocks
        for pat in (r'(?s)<div class="opus-module-content[^"]*">(.*?)<div class="opus-module-(?:bottom|extend)',
                    r'(?s)<div id="read-article-holder"[^>]*>(.*?)</div>\s*<div class="article-footer',
                    r'(?s)<div class="article-content"[^>]*>(.*?)<div class="article-footer'):
            m = re.search(pat, t)
            if m:
                return clean(m.group(1))
        ps = re.findall(r'(?s)<p[^>]*>(.*?)</p>', t)
        return clean('\n'.join(p + '</p>' for p in ps))
    if 'gamersky.com' in url:
        i = t.find('Mid2L_con')
        j = t.find('Mid2L_con end', i)
        if i > 0:
            return clean(t[t.find('>', i) + 1:j if j > 0 else None])
    # Generic: all paragraphs
    ps = re.findall(r'(?s)<p[^>]*>(.*?)</p>', t)
    return clean('\n'.join(p + '</p>' for p in ps))

out, title, urls = sys.argv[1], sys.argv[2], sys.argv[3:]
parts = [title, '（以下内容整理自网上的攻略，仅供个人离线阅读；来源见每部分开头）', '']
for u in urls:
    t = get(u)
    body = extract(u, t)
    parts += ['=' * 30, '来源：' + u, '=' * 30, '', body, '']
    print('%6d chars  %s' % (len(body), u))
    time.sleep(1)
open(out, 'w', encoding='utf-8', newline='\n').write('\n'.join(parts) + '\n')
