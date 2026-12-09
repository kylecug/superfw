#!/usr/bin/env python3
# Pipeline for the Pokemon Emerald (dmon2) GameFAQs walkthrough -> Simplified Chinese guide using the names of a
# Chinese-translated pokeemerald build (see emglossary.py).
#   emguide.py prep     <faq.txt> <workdir>             clean text, cut into sections/chunks  (workdir/src/cNNN.txt, secs.json)
#   emguide.py trans    <workdir> <gloss.json> [keyline] [threads]   translate missing chunks (workdir/zh/cNNN.txt)
#   emguide.py titles   <workdir> <gloss.json> [keyline]            translate section titles  (workdir/titles.json)
#   emguide.py assemble <workdir> <out.txt>
import json, os, re, sys, time, threading, urllib.request, urllib.error
from concurrent.futures import ThreadPoolExecutor

HERE = os.path.dirname(os.path.abspath(__file__))
SKIP = {'0', '1', '2b', '2c', '2g', '23d', '25', '31', '32'}
CHUNK = 5000

def norm(s):
    s = s.replace('♀', 'f').replace('♂', 'm').replace('&', 'and')
    return re.sub(r'[^a-z0-9]', '', s.lower())

# ---------------------------------------------------------------- prep
BORDER = re.compile(r'^(\s*)(o[-o]{2,}o)(.*)$')
HDR = re.compile(r'^(\d+[a-z]?\d?)\. (\S.*?)\s*(\[[^\]]+\])?\s*$')

def cells(s):
    return [re.sub(r'\.{3,}', ': ', c.strip()) for c in s.strip().strip('|').split('|') if c.strip()]

KEYED = re.compile(r'^(Moveset|Type|Ability|Appeal|Jam)')

def starter_pass(lines):
    """May/Brendan rival tables: one column per starter -> explicit sentences."""
    out, i = [], 0
    while i < len(lines):
        l = lines[i]
        if "Which one's your starter" in l:
            hdr = [c.strip() for c in l.split('<-')[0].strip().strip('|').split('|') if c.strip()]
            rows, money, j = [], '', i + 1
            while j < len(lines) and (lines[j].lstrip().startswith(('o-', '|'))):
                if lines[j].lstrip().startswith('|'):
                    mm = re.match(r'^\s*\|(.*?\|)\s*(Money:.*)?$', lines[j].rstrip())
                    body = lines[j].strip()
                    mo = re.search(r'Money:\s*\S+', body)
                    if mo:
                        money = mo.group(0)
                    cs = [c.strip() for c in re.sub(r'\s{2,}Money:.*$', '', body).strip('|').split('|')]
                    rows.append(cs)
                j += 1
            for ci, h in enumerate(hdr):
                mons = []
                for r in rows:
                    if ci < len(r) and r[ci]:
                        m2 = re.match(r'^([A-Za-z\- ]+?)\.+\s*(\d+)$', r[ci])
                        mons.append('%s Lv.%s' % (m2.group(1).strip(), m2.group(2)) if m2 else r[ci])
                out.append("If your starter is %s, the rival's team is: %s." % (h, ', '.join(mons)))
            if money:
                out.append(money)
            out.append('')
            i = j
            continue
        out.append(l)
        i += 1
    # drop the explanation line that precedes the table
    t = '\n'.join(out)
    t = re.sub(r"\n[ \t]*Find your starter\.[^\n]*\n[^\n]*column below it\.\n", '\n', t)
    return t.split('\n')

def box_pass(lines):
    lines = starter_pass(lines)
    out, edge, left, right, spans = [], None, [], [], []
    def emit(rows_in):
        if rows_in[0] and re.fullmatch(r'(Name,Lvl,?)+', ','.join(rows_in[0]).replace(' ', '')):
            for r in rows_in[1:]:
                out.append(', '.join('%s Lv.%s' % (r[k], r[k + 1]) for k in range(0, len(r) - 1, 2) if r[k]))
        else:
            rows = ['；'.join(r) if all(len(c) < 60 for c in r) and len(r) == 1 else ' / '.join(r) for r in rows_in]
            if len(rows) <= 14 and max(len(x) for x in rows) <= 80:
                out.append('；'.join(rows))
            else:
                out.extend(rows)
    def flush():
        nonlocal edge, left, right, spans, pl
        if pl:
            out.append(' '.join(pl))
        for ci in sorted({c for c, _ in left}):
            emit([r for c, r in left if c == ci])
        if right:
            out.append(('\n' if any(KEYED.match(x) for x in right) else ' ').join(right))
        left, right, edge, spans, pl = [], [], None, [], []
    pl = []     # prose standing to the left of a box
    def outside(s, spl):
        """text before the first / after the last box column of a line"""
        pre = s[:spl[0][0]].strip()
        post = s[spl[-1][1] + 1:].strip()
        mids = ' '.join(s[spl[i][1] + 1:spl[i + 1][0]].strip() for i in range(len(spl) - 1))
        return pre, (mids + ' ' + post).strip()
    for raw in lines:
        s = raw.rstrip()
        sp = [(x.start(), x.end() - 1) for x in re.finditer(r'o[-o]{3,}o', s)]
        if sp:
            edge = sp[-1][1]
            spans = sp
            pre, post = outside(s, sp)
            if pre:
                pl.append(pre)
            post = re.sub(r'\s+', ' ', post.replace('|', ' ')).strip()
            if post:
                right.append(post)
            continue
        st = s.lstrip()
        if spans and len(s) > spans[0][1] and s[spans[0][0]] == '|' and s[spans[0][1]] == '|':
            ok = [(ci, a, b) for ci, (a, b) in enumerate(spans) if len(s) > b and s[a] == '|' and s[b] == '|']
            okspans = [(a, b) for _, a, b in ok]
            for ci, a, b in ok:
                c = cells(s[a:b + 1])
                if c:
                    left.append((ci, c))
            pre, post = outside(s, okspans)
            if pre:
                if re.fullmatch(r'\(.*\)', pre) and left:
                    left[-1][1][0] += ' ' + pre
                else:
                    pl.append(pre)
            post = re.sub(r'\s+', ' ', post.replace('|', ' ')).strip()
            if post:
                right.append(post)
            continue
        if st.startswith('|'):
            if edge is not None and len(s) > edge and s[edge] == '|':
                L, R = s[:edge + 1], s[edge + 1:]
            else:
                j = s.rfind('|')
                L, R = s[:j + 1], s[j + 1:]
            c = cells(L)
            if c:
                left.append((0, c))
            r = R.replace('|', ' ').strip()
            if r:
                right.append(re.sub(r'\s+', ' ', r))
            if edge is None:
                flush()
            continue
        if edge is not None:
            if not st:
                flush(); out.append(''); continue
            mm = re.match(r'^[/\\]\s?(.*?)\s*[/\\]?$', st)
            if mm and s.startswith(' '):
                right.append(mm.group(1)); continue
            if len(s) - len(st) > 20:
                right.append(st); continue
            flush()
        mm = re.match(r'^\s*[/\\]\s(.*?)\s*[/\\]?\s*$', s)
        if mm and s.startswith(' '):
            out.append(mm.group(1)); continue
        out.append(re.sub(r'\.{4,}', ': ', s))
    flush()
    return out

def split_columns(run):
    w = max(len(x) for x in run)
    pad = [x.ljust(w) for x in run]
    occ = [any(p[i] != ' ' for p in pad) for i in range(w)]
    first = next((i for i, o in enumerate(occ) if o), None)
    if first is None:
        return None
    last = max(i for i, o in enumerate(occ) if o)
    bounds, i = [], first
    segs, start = [], first
    while i <= last:
        if not occ[i]:
            j = i
            while j <= last and not occ[j]:
                j += 1
            if j - i >= 3:
                segs.append((start, i)); start = j
            i = j
        else:
            i += 1
    segs.append((start, last + 1))
    if len(segs) < 2:
        return None
    cols = [[p[a:b].strip() for p in pad] for a, b in segs]
    if any(sum(1 for c in col if c) < max(1, len(run) // 2) for col in cols):
        return None
    return cols

def col_pass(lines):
    out, run = [], []
    def flush():
        nonlocal run
        if len(run) >= 2 and 'Team Battle' in run[0] and max(len(x) for x in run) <= 100:
            c1 = re.split(r'\s{2,}', run[0].strip())
            if len(c1) >= 3:
                A, B, money = [c1[0]], [c1[-1]], ''
                for x in run[1:]:
                    cs = re.split(r'\s{2,}', x.strip())
                    mo = [c for c in cs if c.startswith('Money')]
                    cs = [c for c in cs if not c.startswith('Money')]
                    if mo:
                        money = mo[0]
                    if len(cs) >= 2:
                        A.append(cs[0]); B.append(cs[-1])
                    elif cs:
                        A.append(cs[0])
                out.append('\n'.join(A) + '\n\n' + '\n'.join(B) + '\n\n（上面两人一起双打对战）' + money)
                run = []
                return
        if len(run) >= 2 and all(re.search(r'\S {3,}\S', x) for x in run[:1]) and max(len(x) for x in run) <= 90:
            cols = split_columns(run)
            if not cols:
                parts = [re.split(r'\s{3,}', x.strip()) for x in run]
                if len(parts[0]) >= 2 and len({len(p) for p in parts}) == 1:
                    cols = [[p[k] for p in parts] for k in range(len(parts[0]))]
            if cols:
                if len(cols) == 3 and any('Team Battle' in c for c in cols[1]):
                    mid = [re.sub(r'<-|->|Team Battle!?', '', c).strip() for c in cols[1]]
                    mid = ' '.join(c for c in mid if c)
                    blocks = ['\n'.join(c for c in cols[0] if c), '\n'.join(c for c in cols[2] if c), '（上面两人一起双打对战）' + mid]
                else:
                    blocks = ['\n'.join(c for c in col if c) for col in cols]
                out.append('\n\n'.join(blocks))
                run = []
                return
        out.extend(x.strip() if re.search(r'\S {3,}\S', x) is None and False else x for x in run)
        run = []
    gap = False
    for l in lines:
        if l.strip():
            run.append(l)
        elif len(run) == 1 and 'Team Battle' in run[0] and not gap:
            gap = True          # blank line between the names row and the data row of a team battle
        else:
            gap = False
            flush(); out.append('')
    flush()
    return out

def prep(faq, work):
    lines = [l.expandtabs(8).replace('\r', '') for l in open(faq, encoding='utf-8', errors='replace').read().split('\n')]
    # find sections
    heads = []
    for i, l in enumerate(lines):
        m = HDR.match(l)
        if not m:
            continue
        prev = lines[i - 1] if i else ''
        if re.fullmatch(r'=+', prev.strip() or 'x') or m.group(3) or re.match(r'^\d+[a-z]\d?\.', l):
            if i < 200 and not re.fullmatch(r'=+', prev.strip() or 'x'):
                continue            # table of contents
            heads.append((i, m.group(1), m.group(2)))
    seen, secs = set(), []
    for k, (i, sid, title) in enumerate(heads):
        if sid in seen:
            sid = '21a' if sid == '20a' else sid + 'x'
        seen.add(sid)
        end = heads[k + 1][0] if k + 1 < len(heads) else len(lines)
        secs.append({'id': sid, 'title': title, 'start': i, 'end': end})
    os.makedirs(os.path.join(work, 'src'), exist_ok=True)
    body, meta = [], []
    for n, s in enumerate(secs):
        if s['id'] in SKIP:
            continue
        raw = lines[s['start'] + 1:s['end']]
        t = '\n'.join(col_pass(box_pass(raw)))
        t = re.sub(r'(?m)^[=\-]{4,}\s*$', '', t)
        t = re.sub(r'\n{3,}', '\n\n', t).strip()
        if len(t) < 20:
            continue
        body.append('@@S%03d@@\n%s' % (len(meta), t))
        meta.append({'n': len(meta), 'id': s['id'], 'title': s['title']})
    json.dump(meta, open(os.path.join(work, 'secs.json'), 'w', encoding='utf-8'), ensure_ascii=False, indent=1)
    # chunking at paragraph boundaries
    paras = re.split(r'\n\s*\n', '\n\n'.join(body))
    chunks, cur = [], ''
    for p in paras:
        if cur and len(cur) + len(p) > CHUNK:
            chunks.append(cur.strip()); cur = ''
        cur += p + '\n\n'
    if cur.strip():
        chunks.append(cur.strip())
    for i, c in enumerate(chunks):
        open(os.path.join(work, 'src', 'c%03d.txt' % i), 'w', encoding='utf-8', newline='\n').write(c + '\n')
    print('%d sections, %d chunks, %d chars' % (len(meta), len(chunks), sum(len(c) for c in chunks)))

# ---------------------------------------------------------------- terms
def find_terms(text, G):
    text = re.sub(r'\((F|M)\)', r' \1', text)
    toks = [(m.group(0), m.start()) for m in re.finditer(r"[A-Za-z][A-Za-z'’.\-]*|&|\d+", text)]
    found, i = {}, 0
    while i < len(toks):
        hit = None
        if toks[i][0][0].isupper():
            for n in (5, 4, 3, 2, 1):
                if i + n > len(toks):
                    continue
                words = [t[0] for t in toks[i:i + n]]
                if n > 1 and (words[-1] == '&' or words[0] == '&'):
                    continue
                k = norm(' '.join(words))
                if k not in G and k.endswith('s') and k[:-1] in G:
                    k = k[:-1]
                if k in G:
                    hit = (n, k, ' '.join(words)); break
        if hit:
            n, k, w = hit
            es = G[k]
            if w not in found:
                found[w] = es
            i += n
        else:
            i += 1
    lines = []
    for w, es in found.items():
        zhs = []
        for zh, cat, en in es:
            if zh not in [z for z, _ in zhs]:
                zhs.append((zh, cat))
        if len(zhs) == 1:
            lines.append('%s=%s' % (w, zhs[0][0]))
        else:
            lines.append('%s=%s' % (w, ' / '.join('%s(%s)' % z for z in zhs[:3])))
    return '\n'.join(lines)

STATIC = (
    "Pokemon=宝可梦；Pokedex=图鉴；National Pokedex=全国图鉴；PokeNav=宝可导航；Trainer=训练家；Gym=道馆；Gym Leader=道馆馆主；Badge=徽章；"
    "Elite Four=四天王；Champion=冠军；Hall of Fame=殿堂；Secret Base=秘密基地；Contest=华丽大赛；PokeBlock=宝可方块；Berry=树果；"
    "Battle Tent=对战帐篷；Battle Frontier=对战开拓区；Battle Tower=对战塔；Battle Pyramid=对战金字塔；Battle Arena=对战竞技场；Battle Factory=对战工厂；"
    "Battle Palace=对战宫殿；Battle Dome=对战巨蛋；Battle Pike=对战管道；Safari Zone=狩猎地带；Game Corner=游戏城；Match Call 保留英文 Match Call；"
    "Double Battle / Team Battle=双打对战；Money=奖金（战胜训练家获得的钱）；Special Condition=异常状态；Day-Care=培育屋；Move Tutor=招式教学员；"
    "Hidden Machine=秘传学习器；Technical Machine=招式学习器；"
    "属性：Normal=一般 Fighting=格斗 Flying=飞行 Poison=毒 Ground=地面 Rock=岩石 Bug=虫 Ghost=幽灵 "
    "Steel=钢 Fire=火 Water=水 Grass=草 Electric=电 Psychic=超能力 Ice=冰 Dragon=龙 Dark=恶；「X-type」译成「X属性」。"
)

SYSTEM = (
    "你是宝可梦游戏攻略的翻译。把用户给的英文攻略（宝可梦 绿宝石）原文完整翻译成通顺自然的简体中文，供掌机离线阅读。\n"
    "规则：\n"
    "1. 必须逐句完整翻译，不得省略、合并、缩写，原文每个细节（位置、道具、训练家、等级、招式、数值）都要保留。不要添加原文没有的内容，不要评论。\n"
    "2. 术语表里有的词必须严格照用，不要在后面括号附英文原文。术语表给出多个译名时，按上下文选对的那个（如训练家职业、招式、特性）。"
    "术语表里没有的人名、地名、训练家名字保留英文原文，不要音译。\n"
    "3. 输出纯文本：不要 Markdown（不要 #、**、表格竖线、项目符号 -），保留段落划分，段落之间空一行。\n"
    "4. 原文是按固定宽度硬换行的纯文本：行尾换行不代表段落结束，请把被拆开的句子合并成通顺的段落；"
    "训练家战斗信息（职业 名字 / 宝可梦名与等级 / 奖金）保持一人一组、每项占一行，职业和名字都按术语表译成中文，格式：\n职业 名字\n宝可梦 Lv.X；宝可梦 Lv.X\n奖金：N\n"
    "宝可梦列表（如「X (Rare)」）译成「X（稀有）」，出现率 Common=常见、Uncommon=少见、Rare=稀有、Always=必定。\n"
    "5. 形如 @@S012@@ 的标记行是章节分隔标记，必须原样单独保留在原来的位置，不要翻译、不要删除、不要改动。\n"
    "6. 游戏对话原文（如 STEVEN: ...）也要翻成中文，说话人名字按术语表。\n"
    "7. 「Lv.」保持不变；数字、等级、金额、步数、方向必须与原文完全一致。\n"
    "8. 招式学习器：「TM39, Rock Tomb」译成「招式学习器39（岩石封锁）」；「HM01 Cut」译成「秘传学习器01（居合斩）」；编号照抄，招式名按术语表。\n"
    "9. 严格忠实原文：不要自己添加原文没有的称呼、修饰或解释，不要把相邻的词合并或张冠李戴（如「his Wingull, Peeko」就是「他的长翅鸥，小皮」）；"
    "原文只写地名简称时（如 Oldale）按术语表对应的完整地名，不要猜成别的城镇。\n"
    "10. 原文里的 * 项目符号改写成「·」，不要输出连续的短横线。\n"
)

def get_key(kl):
    return [l.strip() for l in open(os.path.join(HERE, '..', '..', 'Gemini_API_KEY'), encoding='utf-8').read().splitlines() if l.strip()][kl - 1]

lock = threading.Lock()
def call(key, system, user, tries=6):
    url = 'https://generativelanguage.googleapis.com/v1beta/models/gemini-3.5-flash-lite:generateContent'
    body = {"systemInstruction": {"parts": [{"text": system}]}, "contents": [{"role": "user", "parts": [{"text": user}]}],
            "generationConfig": {"temperature": 0.2, "maxOutputTokens": 32000}}
    data = json.dumps(body).encode('utf-8')
    for i in range(tries):
        req = urllib.request.Request(url, data=data, headers={'Content-Type': 'application/json', 'x-goog-api-key': key})
        try:
            with urllib.request.urlopen(req, timeout=300) as r:
                d = json.load(r)
            c = d['candidates'][0]
            return ''.join(p.get('text', '') for p in c['content']['parts']), c.get('finishReason')
        except urllib.error.HTTPError as e:
            msg = e.read().decode('utf-8', 'replace')[:200]
            if e.code in (429, 500, 503):
                if 'PerDay' in msg or 'per_day' in msg.lower() or 'limit: 500' in msg:
                    print('DAILY QUOTA?', msg, file=sys.stderr, flush=True)
                time.sleep(20 * (i + 1)); continue
            raise SystemExit('HTTP %d %s' % (e.code, msg))
        except Exception as e:
            time.sleep(10)
    raise SystemExit('gave up')

def good(src, out, fin):
    if fin != 'STOP':
        return False
    if re.findall(r'@@S\d+@@', out) != re.findall(r'@@S\d+@@', src):
        return False          # lost, duplicated or invented section markers
    han = len(re.findall(r'[一-鿿]', out)); let = len(re.findall(r'[A-Za-z]', out))
    s_let = len(re.findall(r'[A-Za-z]', src))
    if s_let > 200 and han < 0.25 * (han + let):
        return False
    return len(out) > 0.2 * len(src)

def tr_chunk(key, G, src, depth=0):
    terms = find_terms(src, G)
    system = SYSTEM + "\n通用术语：" + STATIC + ("\n术语表（必须照用）：\n" + terms if terms else '')
    best = None
    for att in range(3):
        out, fin = call(key, system, "请翻译下面的原文：\n\n" + src)
        out = out.replace('\r\n', '\n').strip()
        if good(src, out, fin):
            return out
        best = out
    if depth < 2 and src.count('\n\n') >= 1:
        ps = re.split(r'\n\s*\n', src)
        h = len(ps) // 2 or 1
        a, b = '\n\n'.join(ps[:h]), '\n\n'.join(ps[h:])
        return tr_chunk(key, G, a, depth + 1) + '\n\n' + tr_chunk(key, G, b, depth + 1)
    print('  WARN: accepting imperfect chunk', file=sys.stderr, flush=True)
    return best

def trans(work, gloss, kl=1, nthreads=4):
    G = json.load(open(gloss, encoding='utf-8'))
    key = get_key(kl)
    os.makedirs(os.path.join(work, 'zh'), exist_ok=True)
    todo = [f for f in sorted(os.listdir(os.path.join(work, 'src'))) if not os.path.exists(os.path.join(work, 'zh', f))]
    if os.environ.get('EM_ONLY'):
        todo = [f for f in todo if f in os.environ['EM_ONLY'].split(',')]
    print('%d chunks to do' % len(todo), flush=True)
    def one(f):
        src = open(os.path.join(work, 'src', f), encoding='utf-8').read()
        t0 = time.time()
        out = tr_chunk(key, G, src)
        open(os.path.join(work, 'zh', f), 'w', encoding='utf-8', newline='\n').write(out + '\n')
        with lock:
            print('%s %d->%d chars %.0fs' % (f, len(src), len(out), time.time() - t0), flush=True)
    with ThreadPoolExecutor(nthreads) as ex:
        list(ex.map(one, todo))

def titles(work, gloss, kl=1):
    G = json.load(open(gloss, encoding='utf-8'))
    meta = json.load(open(os.path.join(work, 'secs.json'), encoding='utf-8'))
    src = '\n'.join('%d|%s' % (m['n'], m['title']) for m in meta)
    terms = find_terms(src, G)
    system = ("把下面的宝可梦绿宝石攻略章节标题译成简体中文，一行一个，格式「编号|中文标题」，编号原样保留，不要加其他内容。"
              "术语表里有的词照用，没有的人名地名保留英文。Boss 译成「首领」或「馆主战」按语境。\n通用术语：" + STATIC + "\n术语表：\n" + terms)
    out, fin = call(get_key(kl), system, src)
    res = {}
    for l in out.splitlines():
        m = re.match(r'^\s*(\d+)\s*\|\s*(.+?)\s*$', l)
        if m:
            res[int(m.group(1))] = m.group(2)
    print(len(res), 'of', len(meta), 'titles')
    json.dump(res, open(os.path.join(work, 'titles.json'), 'w', encoding='utf-8'), ensure_ascii=False, indent=1)

def assemble(work, out):
    meta = json.load(open(os.path.join(work, 'secs.json'), encoding='utf-8'))
    tit = {int(k): v for k, v in json.load(open(os.path.join(work, 'titles.json'), encoding='utf-8')).items()}
    parts = [open(os.path.join(work, 'zh', f), encoding='utf-8').read().strip() for f in sorted(os.listdir(os.path.join(work, 'zh')))]
    t = '\n\n'.join(parts)
    def rep(m):
        n = int(m.group(1)); s = meta[n]
        ti = tit.get(n, s['title'])
        ti = re.sub(r'^\s*%s[.、]?\s*' % re.escape(s['id']), '', ti)
        top = re.fullmatch(r'\d+', s['id']) is not None
        return ('\n\n==============================\n第%s章 %s\n==============================\n' % (s['id'], ti)) if top else ('\n\n【%s %s】\n' % (s['id'], ti))
    t = re.sub(r'@@S(\d+)@@', rep, t)
    t = re.sub(r'(?m)^\s*[*•] ', '· ', t)
    t = t.replace('Team Battle', '双打对战')
    t = re.sub(r'[ \t]+\n', '\n', t)
    t = re.sub(r'\n{3,}', '\n\n', t)
    head = ("宝可梦 绿宝石 攻略（流程 + 对战开拓区等）\n"
            "原文：Pokemon Emerald Version FAQ/Walkthrough v0.42 by Matt Johnson (dmon2)，GameFAQs。\n"
            "说明：宝可梦、招式、特性、道具、训练家职业和名字、地名按汉化版游戏中的名称翻译；"
            "原文的特性大全、接触类招式表、属性相克表、华丽大赛连续技表未收录。\n")
    open(out, 'w', encoding='utf-8', newline='\n').write(head + t.strip() + '\n')
    print('wrote', out, len(t))

if __name__ == '__main__':
    a = sys.argv[1:]
    if a[0] == 'prep': prep(a[1], a[2])
    elif a[0] == 'trans': trans(a[1], a[2], int(a[3]) if len(a) > 3 else 1, int(a[4]) if len(a) > 4 else 4)
    elif a[0] == 'titles': titles(a[1], a[2], int(a[3]) if len(a) > 3 else 1)
    elif a[0] == 'assemble': assemble(a[1], a[2])
