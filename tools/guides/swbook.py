#!/usr/bin/env python3
# One-stop pipeline for a StrategyWiki game: fetch pages -> chapter source files -> (translate with gemtrans.py) -> assemble.
#   swbook.py fetch    <workdir> "<Game title on StrategyWiki>"
#   swbook.py assemble <workdir> "<中文标题>" "<说明行>" <out.txt>
# fetch writes <workdir>/src/cNN.txt (pages grouped to ~22 KB, each page starts with a 【Page】 line) and groups.json.
# After fetch run, per key:   cd <workdir>; ./run.sh <key-line>   (see tools/guides/gemtrans.py)
# assemble reads <workdir>/zh/cNN.txt (and applies the same clean-up as the hand-written assemblers).
import json, os, re, subprocess, sys, time, urllib.parse, urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))
UA = {"User-Agent": "Mozilla/5.0 (personal offline guide reading)"}
GROUP = 22000
CN = '一二三四五六七八九十'

def api(**p):
    p['format'] = 'json'
    u = 'https://strategywiki.org/w/api.php?' + urllib.parse.urlencode(p)
    return json.load(urllib.request.urlopen(urllib.request.Request(u, headers=UA), timeout=60))

def toc(game):
    try:
        w = api(action='parse', prop='wikitext', page=game + '/Table of Contents')['parse']['wikitext']['*']
    except Exception:
        w = ''
    ts = []
    for m in re.finditer(r'\[\[([^\]|#]+)(?:\|[^\]]*)?\]\]', w):
        t = m.group(1).strip().replace('_', ' ')
        if t.startswith(game + '/') and 'Table of Contents' not in t and t not in ts:
            ts.append(t)
    if len(ts) < 3:                                   # no usable TOC: fall back to prefix search
        r = api(action='query', list='prefixsearch', pssearch=game + '/', pslimit=200)['query']['prefixsearch']
        ts = [x['title'] for x in r if 'Table of Contents' not in x['title']]
    return ts

def fetch(work, game):
    os.makedirs(os.path.join(work, 'src'), exist_ok=True)
    os.makedirs(os.path.join(work, 'zh'), exist_ok=True)
    titles = toc(game)
    print(len(titles), 'pages in TOC')
    out = os.path.join(work, 'all.txt')
    with open(out, 'w', encoding='utf-8') as f:
        pass
    parts = []
    for i in range(0, len(titles), 30):
        tmp = os.path.join(work, 'part%d.txt' % i)
        subprocess.run([sys.executable, '-I', os.path.join(HERE, 'wikitext2.py'), tmp] + titles[i:i + 30], check=True, stdout=subprocess.DEVNULL)
        parts.append(open(tmp, encoding='utf-8').read())
        os.remove(tmp)
    pages = []
    for blob in '\n\n'.join(parts).split('#####PAGE ')[1:]:
        h, b = blob.split('\n', 1)
        b = b.strip()
        if b.startswith('ERROR') or len(b) < 300:
            print('  skip (empty/stub):', h, len(b))
            continue
        pages.append((h.replace(game + '/', '').strip(), b))
    groups, cur, size = [], [], 0
    for name, b in pages:
        if cur and size + len(b) > GROUP:
            groups.append(cur); cur, size = [], 0
        cur.append((name, b)); size += len(b)
    if cur:
        groups.append(cur)
    meta = []
    for i, g in enumerate(groups, 1):
        s = '\n\n'.join('【%s】\n%s' % (n, b) for n, b in g) + '\n'
        open(os.path.join(work, 'src', 'c%02d.txt' % i), 'w', encoding='utf-8', newline='\n').write(s)
        meta.append([n for n, _ in g])
        print('c%02d' % i, len(s), meta[-1][0], '...', meta[-1][-1])
    json.dump(meta, open(os.path.join(work, 'groups.json'), 'w', encoding='utf-8'), ensure_ascii=False)
    # default glossary + runner
    open(os.path.join(work, 'g.txt'), 'w', encoding='utf-8').write(
        "人名、地名、角色名、道具名、装备名、技能名、敌人名一律保留英文原文，不翻译不音译，不加括号注释；但如果你确定它有该游戏通行的官方简体中文译名（如宝可梦名称），可以使用。\n"
        "原文中用【】括起来的一行是页面标题，必须原样保留（不要翻译，也不要去掉括号）。\n"
        "普通名词必须译成中文：door=门，chest=宝箱，stairs=楼梯，switch=开关，boss=BOSS，battle=战斗，enemy=敌人，item=道具，weapon=武器，armor=防具，save=存档，north/south/east/west=北/南/东/西。\n"
        "表格行里的「；」是列分隔符，译文里也用「；」分隔各列，不要出现竖线。\n")
    open(os.path.join(work, 'run.sh'), 'w', encoding='utf-8', newline='\n').write(
        '#!/bin/bash\ncd "$(dirname "$0")"\nKL=$1\nfor f in src/*.txt; do\n  n=$(basename $f .txt)\n  [ -s zh/$n.txt ] && continue\n  echo "== $n"\n'
        '  python -I %s/gemtrans.py $f zh/$n.txt --glossary g.txt --chunk 6000 --key-line $KL 2>&1 | tail -n 3\ndone\necho ALLDONE\n' % HERE.replace('\\', '/'))

def cn(i):
    return CN[i - 1] if i <= 10 else ('十' + CN[i - 11] if i < 20 else '二十' + (CN[i - 21] if i > 20 else ''))

def fix(t):
    t = t.replace('\r\n', '\n')
    t = re.sub(r'(?m)^(\s*\d+)）', r'\1)', t)
    t = re.sub(r'(?m)^[ \t]*(?:Image|File|图像|文件|图片)[:：].*?\.(?:gif|png|jpg)[ \t]*[|；][ \t]*(.*)$', r'\1', t)
    t = re.sub(r'(?m)^[*\s]+$', '', t)
    t = re.sub(r'(?m)^\s*[#*]+\s*', '', t).replace('**', '')
    t = t.replace('|', '；')
    t = re.sub(r'\n{3,}', '\n\n', t)
    return t.strip()

def assemble(work, title, note, out):
    meta = json.load(open(os.path.join(work, 'groups.json'), encoding='utf-8'))
    o = [title, '', '来源（个人离线阅读，英文翻译为中文）：', 'https://strategywiki.org/ （英文，翻译为中文）', '',
         '说明：' + note + ' 每个地点或页面的标题用【】括起；人名、地名、道具名等多保留英文原名。', '']
    for i, names in enumerate(meta, 1):
        p = os.path.join(work, 'zh', 'c%02d.txt' % i)
        if not os.path.exists(p):
            print('MISSING', p); continue
        head = names[0] if len(names) == 1 else '%s 至 %s' % (names[0], names[-1])
        o += ['第%s章　%s' % (cn(i), head), '', fix(open(p, encoding='utf-8').read()), '']
    s = '\n'.join(o).rstrip() + '\n'
    open(out, 'w', encoding='utf-8', newline='\n').write(s)
    print(out, len(s.encode('utf-8')), 'bytes', len(meta), 'chapters')

if __name__ == '__main__':
    if sys.argv[1] == 'fetch':
        fetch(sys.argv[2], sys.argv[3])
    else:
        assemble(sys.argv[2], sys.argv[3], sys.argv[4], sys.argv[5])
