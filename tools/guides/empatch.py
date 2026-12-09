#!/usr/bin/env python3
# Post-fixes for the Emerald translation draft (things the model/layout got wrong; names come from the game's own data).
# Usage: empatch.py <in.txt> <gloss.json> <out.txt>
import json, re, sys

src, gloss, out = sys.argv[1:4]
G = json.load(open(gloss, encoding='utf-8'))
t = open(src, encoding='utf-8').read()

def norm(s):
    return re.sub(r'[^a-z0-9]', '', s.lower().replace('&', 'and'))

def zh(en, cat=None):
    for z, c, _ in G[norm(en)]:
        if cat is None or c == cat:
            return z
    raise KeyError(en)

log = []
def sub(old, new, count=0, regex=False):
    global t
    n = len(re.findall(old, t)) if regex else t.count(old)
    if n == 0:
        log.append('NOT FOUND: ' + old[:50]); return
    t = re.sub(old, new, t) if regex else t.replace(old, new)
    log.append('%d x %s' % (n, old[:40]))

# 1. appendix sections that should have been skipped (version history, acknowledgements)
i = t.find('\n\n【31x')
if i > 0:
    t = t[:i].rstrip() + '\n'

# 2. Trick House passwords: the game's own wording
CODES = {'TRICK MASTER is fabulous.': '戏法大王是传说般的人', 'TRICK MASTER is smart.': '戏法大王十分聪颖', 'TRICK MASTER is coveted.': '戏法大王令人仰慕',
         'TRICK MASTER is cool.': '戏法大王真棒', 'TRICK MASTER is a genius.': '戏法大王是天才', 'TRICK MASTER is my life.': '戏法大王是我的生命',
         'TRICK MASTER is huggable.': '我想拥抱戏法大王', 'TRICK MASTER I love.': '我爱戏法大王'}
for k, v in CODES.items():
    sub(k, v)

# 3. rival-team sentences the model skipped
def starter(m):
    st = zh(m.group(1), '宝可梦')
    mons = []
    for p in m.group(2).split(', '):
        mm = re.match(r'(.+?) (Lv\.\d+)$', p)
        mons.append('%s %s' % (zh(mm.group(1), '宝可梦'), mm.group(2)) if mm else p)
    return '如果你的初始宝可梦是%s，对手的阵容是：%s。' % (st, '，'.join(mons))
t = re.sub(r"If your starter is (\w+), the rival's team is: (.*?)\.\n", lambda m: starter(m) + '\n', t)

# 4. Norman's gym diagram
a = t.find('千里的道馆被隔成')
b = t.find('选择你喜欢的任意房间')
if a > 0 < b:
    sw, sl, ag = zh('Swords Dance', '招式'), zh('Slash', '招式'), zh('Agility', '招式')
    t = t[:a] + ('千里的道馆被隔成九个不同的房间。示意图（G 在最上面，E 是入口）：\n\n'
                 '         G\n        / \\\n       S   1\n      / \\ / \\\n     C   D   R\n      \\ / \\ /\n       SP  A\n        \\ /\n         E\n\n'
                 'G = 馆主房间，千里在这里等你。\n'
                 'S = 力量房间。会使用%s。\n'
                 '1 = 一击必杀房间。会使用%s来打出要害。\n'
                 'C = 混乱房间。先让你陷入混乱，然后造成大量伤害，而你还会打到自己。\n'
                 'D = 防御房间。会使用提高防御的招式。\n'
                 'R = 回复房间。会使用回复类招式和道具。\n'
                 'SP = 速度房间。会使用%s。\n'
                 'A = 命中房间。会使用必中招式。\n'
                 'E = 入口\n\n') % (sw, sl, ag) + t[b:]

# 5. Battle Palace nature table: stray row and untranslated cell
sub(r'(?m)^ATK / DEF / SUP ATK ATK SUP DEF.*\n', '', regex=True)
sub(' / No change', ' / 无变化')

# 6. hallucinated line in Route 120 trainers
sub(r'(?m)^飘飘球，译为：.*\n', '', regex=True)

# 7. Steven
sub('老史蒂夫', '老大吾'); sub('史蒂夫', '大吾')

# 8. headings left in English
sub('TRAINER HILL SHOP LIST', '训练家之丘商店列表')

# 8b. English trainer / character names the model left untranslated (names come from the game's trainer data)
names = {}
for k, v in G.items():
    for z, c, en in v:
        if c == '人名' and len(en) >= 4 and re.fullmatch(r"[A-Za-z]+", en):
            names.setdefault(en, z)
cnt = 0
h = t.index('=' * 20)
head, body = t[:h], t[h:]
for en, z in sorted(names.items(), key=lambda x: -len(x[0])):
    body, n = re.subn(r'(?<![A-Za-z])%s(?![A-Za-z])' % re.escape(en), z, body)
    cnt += n
t = head + body
log.append('%d english trainer names replaced' % cnt)

# 8c. hand-rebuilt blocks: shop lists / tables whose side-by-side ASCII layout the pipeline could not untangle
def Z(en):
    try:
        return zh(en)
    except KeyError:
        log.append('NO GLOSSARY: ' + en)
        return en

def rep_region(pattern, new, flags=re.S):
    global t
    m = re.search(pattern, t, flags)
    if not m:
        log.append('REGION NOT FOUND: ' + pattern[:40]); return
    t = t[:m.start()] + new + t[m.end():]

def items(names, price, sep='、', fmt='%s'):
    return sep.join(Z(n) for n in names) + price

RAR = {'C': '常见', 'U': '少见', 'R': '稀有', 'A': '必定'}
def mons(lst):
    return '\n'.join('%s（%s）' % (Z(n), RAR.get(r, r)) for n, r in lst)

# Slateport market
rep_region(r'凯那市市场商店.*?(?=\n\n在凯那市市场的北端)',
    '凯那市市场商店\n\n'
    '最南端的男子（卖玩偶；买了不能再卖回给他，所以买之前想清楚。这些都是秘密基地用的装饰。什么是秘密基地？以后你就会知道。想买就买，或者等有钱了再来）：\n'
    + items(['Azurill Doll', 'Marill Doll', 'Skitty Doll'], '，每个3000元。') + '\n\n'
    '能量大师：\n' + items(['HP Up', 'Protein', 'Iron', 'Carbos', 'Calcium', 'Zinc'], '，每个9800元。') + '\n\n'
    '最北端的男子（要拿到招式学习器43「%s」之后才开始出售；全是秘密基地用的装饰）：\n' % Z('Secret Power')
    + items(['Red Brick', 'Blue Brick', 'Yellow Brick', 'Red Balloon', 'Blue Balloon', 'Yellow Balloon', 'C Low Note Mat', 'D Note Mat', 'E Note Mat',
             'F Note Mat', 'G Note Mat', 'A Note Mat', 'B Note Mat', 'C High Note Mat'], '，每个500元。') + '\n'
    '砖块用来摆放一个小玩偶；气球在你踩上去时会爆开并喷出水，离开基地后会复原。\n\n'
    '最东端的男子（同样要拿到招式学习器43之后才开始出售）：招式学习器10（%s）3000元；招式学习器43（%s）3000元。' % (Z('Hidden Power'), Z('Secret Power')))

# Lilycove department store
sub(r'\| 向尾喵的尾巴\.+\$1000 \|\n', '', regex=True)
t = re.sub(r'(?m)^(二楼左侧女士；[^\n]*)$', lambda m: m.group(1) + '；%s: $1000' % Z('Fluffy Tail'), t, count=1)
sub(r'命中强化\.+\$950\n', '', regex=True)
t = re.sub(r'(?m)^(三楼右侧女士；[^\n]*)$', lambda m: m.group(1) + '；%s: $950' % Z('X Accuracy'), t, count=1)
rep_region(r'向尾喵玩偶 +\$3000 +第五层左下千金小姐[^\n]*\n第五层左上千金小姐\n(?:[^\n]+\n)+?(?=第五层右上千金小姐)',
    '第五层左上千金小姐（玩偶，每个3000元）：' + items(['Pichu Doll', 'Pikachu Doll', 'Marill Doll', 'Jigglypuff Doll', 'Duskull Doll', 'Wynaut Doll', 'Baltoy Doll',
        'Kecleon Doll', 'Azurill Doll', 'Skitty Doll', 'Swablu Doll', 'Gulpin Doll'], '') + '\n'
    '第五层左下千金小姐（海报）：' + items(['Ball Poster', 'Green Poster', 'Red Poster', 'Blue Poster', 'Cute Poster', 'Pika Poster'], '，每个1000元；')
    + items(['Long Poster', 'Sea Poster', 'Sky Poster'], '，每个1500元。') + '\n')

# Battle Point exchange service corner
rep_region(r'小锯鳄玩偶\.+80 \|.*?(?=\n哦耶，这些东西太棒了)',
    '最左边的女士：' + '；'.join('%s %d' % (Z(n), p) for n, p in [('Kiss Poster', 16), ('Kiss Cushion', 32), ('Smoochum Doll', 32), ('Togepi Doll', 48), ('Meowth Doll', 48),
        ('Clefairy Doll', 48), ('Ditto Doll', 48), ('Cyndaquil Doll', 80), ('Chikorita Doll', 80), ('Totodile Doll', 80)]) + '\n'
    '中间偏左的女士：' + '；'.join('%s %d' % (Z(n), p) for n, p in [('Lapras Doll', 128), ('Snorlax Doll', 128), ('Venusaur Doll', 256), ('Charizard Doll', 256), ('Blastoise Doll', 256)]) + '\n'
    '最右边的女士：' + '；'.join('%s %d' % (Z(n), p) for n, p in [('Leftovers', 48), ('White Herb', 48), ('Quick Claw', 48), ('Mental Herb', 48), ('Brightpowder', 64),
        ('Choice Band', 64), ('King\'s Rock', 64), ('Focus Band', 64), ('Scope Lens', 64)]) + '\n')
rep_region(r'中右\n(?:[^\n]+\n)+?(?=\n)',
    '中间偏右的女士（每个只要 1 BP）：' + items(['Protein', 'Calcium', 'Iron', 'Zinc', 'Carbos', 'HP Up'], '。') + '\n')

# Mauville Game Corner TM list
rep_region(r'(?:招式学习器24……4,000 \| [^\n]*\n)?左侧女士；招式学习器32[^\n]*\n右侧女士；[^\n]*\n[^\n]*\n',
    '左边的女士（TM）：招式学习器32（%s）1,500；招式学习器29（%s）3,500；招式学习器35（%s）4,000；招式学习器24（%s）4,000；招式学习器13（%s）4,000\n'
    '右边的女士（玩偶，每个1,000币）：%s、%s、%s\n这些玩偶是用于秘密基地的装饰。\n' % (Z('Double Team'), Z('Psychic'), Z('Flamethrower'), Z('Thunderbolt'), Z('Ice Beam'),
        Z('Treecko Doll'), Z('Torchic Doll'), Z('Mudkip Doll')))

# Safari Zone
rep_region(r'它，一个活力块。 \|.*?(?=\n\n皮卡丘有5%)',
    '+：使用碎岩　*：使用破旧钓竿/好钓竿\n\n'
    '第一区域\n' + mons([('Oddish', 'C'), ('Rhyhorn', 'C'), ('Doduo', 'U'), ('Dodrio', 'U'), ('Gloom', 'U'), ('Pinsir', 'R')]) + '\n\n'
    '第二区域\n' + mons([('Geodude', '必定，+'), ('Oddish', 'C'), ('Natu', 'C'), ('Phanpy', 'C'), ('Xatu', 'U'), ('Gloom', 'U'), ('Heracross', 'R')]) + '\n\n'
    '第三区域\n' + mons([('Natu', 'C'), ('Oddish', 'C'), ('Wobbuffet', 'U'), ('Girafarig', 'U'), ('Gloom', 'U'), ('Doduo', 'R'), ('Pikachu', 'R')]) + '\n\n'
    '第四区域\n' + mons([('Oddish', 'C'), ('Girafarig', 'C'), ('Wobbuffet', 'U'), ('Natu', 'U'), ('Doduo', 'U'), ('Gloom', 'U'), ('Pikachu', 'R')]) + '\n\n'
    '钓鱼\n' + mons([('Goldeen', '第1、2区域，常见'), ('Goldeen', '第3区域，必定'), ('Magikarp', '必定，*'), ('Seaking', 'R')]) + '\n\n'
    '冲浪\n' + mons([('Psyduck', '第1、2区域，常见'), ('Psyduck', '第3区域，必定'), ('Golduck', '第1区域，稀有')]) + '\n\n'
    '这里有三个道具可以拿。第一个在第三区域：在水面上冲浪就能看到它，是一个%s。'
    '第二个在第二区域：左上角碎岩岩石旁边有一个%s。'
    '第三个在第一区域：右上角有一片水面，冲浪过去就能看到，拿起来可以得到招式学习器22（%s）。' % (Z('Max Revive'), Z('Calcium'), Z('Solar Beam')))
m = re.search(r'两个中的上面一个 \|.*?跳过台阶获取一个金珠。', t, re.S)
if m:
    t = t[:m.start()] + ('+：使用碎岩　*：使用破旧钓竿/好钓竿　@：使用厉害钓竿\n\n'
        '第五区域\n' + mons([('Sunkern', 'C'), ('Mareep', 'C'), ('Spinarak', 'U'), ('Hoothoot', 'U'), ('Snubbull', 'U'), ('Aipom', 'U'), ('Gligar', 'R'), ('Stantler', 'R')]) + '\n\n'
        '第六区域\n' + mons([('Shuckle', '必定，+'), ('Aipom', 'C'), ('Teddiursa', 'C'), ('Pineco', 'U'), ('Ledyba', 'U'), ('Hoothoot', 'U'), ('Sunkern', 'U'), ('Houndour', 'R'), ('Miltank', 'R')]) + '\n\n'
        '钓鱼（第五区域）\n' + mons([('Goldeen', 'C'), ('Magikarp', '常见，*'), ('Remoraid', 'C'), ('Octillery', '稀有，@')]) + '\n\n'
        '冲浪（第五区域）\n' + mons([('Marill', 'C'), ('Wooper', 'C'), ('Quagsire', 'R')]) + '\n\n'
        '进入第五区域后继续向右走，下楼梯。检查%s下方的空格子，可以找到一个%s；向右走，检查两个空格子中靠上的那个，可以找到一个%s。'
        '上楼梯后冲浪越过水面，可以找到一个%s。\n\n'
        '再往北走就是第六区域。看到那片2x3的浅色草地了吗？检查右下角那一格，可以免费得到一个%s。接着向北走，爬上三段楼梯。'
        '到了岩石高台上，检查那个凹进去的格子，可以得到一个%s。砸碎岩石不一定会遇到宝可梦，但如果遇到，一定是%s。跳下台阶可以得到一个%s。'
        % (Z('Pokeblock Feeder') if 'pokeblockfeeder' in G else '宝可方块投喂器', Z('PP Up'), Z('Full Restore'), Z('Big Pearl'), Z('Rare Candy'), Z('Zinc'), Z('Shuckle'), Z('Nugget'))) + t[m.end():]
else:
    log.append('REGION NOT FOUND: safari 21a')

# Berry Crush is called 树果粉碎 in the game; contest flavour line
for bad in ('压榨树果', '打树果'):
    sub(bad, '树果粉碎')
t = re.sub(r'(?m)^(美丽/[^\n]*?) \| ', lambda m: m.group(0).replace(' | ', '　'), t)
t = re.sub(r'(?m)^(美丽/[^\n]*)$', lambda m: m.group(1).replace(' | ', '　'), t)

# Regi puzzle: braille alphabet table and the six stone inscriptions (two-column layout in the source)
rep_region(r'ABC\nGHI\nMNO\nTUV\n\nDEF\s+\.\nJKL\s+,\nPQRS\nWXYZ\n\n<- 句号\n<- 逗号\n',
           'ABC   DEF   .  ← 句号\nGHI   JKL   ,  ← 逗号\nMNO   PQRS\nTUV   WXYZ\n')
rep_region(r'在这洞穴中我们生活着。[^\n]*\n\n[^\n]*把宝可梦封印了[^\n]*\n\n[^\n]*有勇气的人[^\n]*\n',
           '在这洞穴中我们生活着。\n我们的一切都归功于宝可梦。\n但是，我们把宝可梦封印了。\n我们畏惧它。\n那些有勇气的人，那些有希望的人。\n打开门。永恒的宝可梦在等待。\n')

t = re.sub(r'\*{3,}\s*', '', t)

# small wording fixes
sub('（此后称为“金币”）', '（此后简称“钱”）')
sub('金币', '钱')
sub('跟你的了一半钱', '跟你的一半钱')
t = re.sub(r'(?<=[。！？…”）])\s*/\s+', '\n', t)

# 9. titles
sub('第29章 打树果', '第29章 树果粉碎')

open(out, 'w', encoding='utf-8', newline='\n').write(t)
print('\n'.join(log))
