#!/usr/bin/env python3
# Builds an English->Chinese name glossary for a Pokemon Emerald walkthrough translation from a (Chinese-translated)
# pokeemerald / pokeemerald-expansion source tree, so the guide uses exactly the names shown in the game.
# English names are derived from the C constants (SPECIES_TREECKO -> Treecko), matched with norm().
# Usage: emglossary.py <pokeemerald-dir> <out.json>
import json, os, re, sys

def norm(s):
    s = s.replace('♀', 'f').replace('♂', 'm').replace('&', 'and')
    return re.sub(r'[^a-z0-9]', '', s.lower())

root = sys.argv[1]
G = {}   # norm -> list of [zh, category, english]

def add(cat, const, zh, prefix=''):
    en = const[len(prefix):] if prefix and const.startswith(prefix) else const
    en = ' '.join(w.capitalize() for w in en.split('_'))
    k = norm(en)
    G.setdefault(k, [])
    if not any(x[0] == zh and x[1] == cat for x in G[k]):
        G[k].append([zh, cat, en])

def blocks(path, keyre, namere, cat, prefix, limit=None):
    t = open(os.path.join(root, path), encoding='utf-8').read()
    ms = list(re.finditer(keyre, t))
    for i, m in enumerate(ms):
        end = ms[i + 1].start() if i + 1 < len(ms) else len(t)
        n = re.search(namere, t[m.end():end])
        if n and n.group(1) not in ('-', '?', '??????', '-------'):
            add(cat, m.group(1), n.group(1), prefix)

for g in ('gen_1', 'gen_2', 'gen_3'):
    blocks('src/data/pokemon/species_info/%s_families.h' % g, r'\[SPECIES_([A-Z0-9_]+)\]\s*=', r'\.speciesName\s*=\s*_\("([^"]+)"\)', '宝可梦', 'SPECIES_')
blocks('src/data/moves_info.h', r'\[MOVE_([A-Z0-9_]+)\]\s*=', r'\.name\s*=\s*COMPOUND_STRING\("([^"]+)"\)', '招式', 'MOVE_')
blocks('src/data/items.h', r'\[ITEM_([A-Z0-9_]+)\]\s*=', r'\.name\s*=\s*ITEM_NAME\("([^"]+)"\)', '道具', 'ITEM_')
blocks('src/data/abilities.h', r'\[ABILITY_([A-Z0-9_]+)\]\s*=', r'\.name\s*=\s*_\("([^"]+)"\)', '特性', 'ABILITY_')
blocks('src/data/decoration/header.h', r'\[DECOR_([A-Z0-9_]+)\]\s*=', r'\.name\s*=\s*_\("([^"]+)"\)', '装饰', 'DECOR_')
blocks('src/pokemon.c', r'\[NATURE_([A-Z0-9_]+)\]\s*=', r'\.name\s*=\s*COMPOUND_STRING\("([^"]+)"\)', '性格', 'NATURE_')

# trainer classes (battle_main.c)
t = open(os.path.join(root, 'src/battle_main.c'), encoding='utf-8').read()
for m in re.finditer(r'\[TRAINER_CLASS_([A-Z0-9_]+)\]\s*=\s*\{\s*_\("([^"]+)"\)', t):
    add('训练家职业', m.group(1), m.group(2))

# trainer names (trainers.party): === TRAINER_X_1 === / Name: zh
t = open(os.path.join(root, 'src/data/trainers.party'), encoding='utf-8').read()
for m in re.finditer(r'=== TRAINER_([A-Z0-9_]+) ===\s*\nName: ([^\n]+)', t):
    c, zh = m.group(1), m.group(2).strip()
    c = re.sub(r'_\d+$', '', c)
    c = re.sub(r'^(MAXIE|TABITHA|SHELLY|WALLY|COURTNEY)_.*$', r'\1', c)
    if zh and c not in ('NONE',) and not re.search(r'ROUTE|_GRUNT|^GRUNT|PYRAMID|TOWER|TREECKO|TORCHIC|MUDKIP|^(MAY|BRENDAN)_', c):
        add('人名', c, zh)
for a, c in (('Brendan', 'TRAINER_BRENDAN_ROUTE_103_TREECKO'), ('May', 'TRAINER_MAY_ROUTE_103_TREECKO')):
    m = re.search(r'=== %s ===\s*\nName: ([^\n]+)' % c, t)
    if m:
        add('人名', a.upper(), m.group(1).strip())

# places (region map sections)
rm = json.load(open(os.path.join(root, 'src/data/region_map/region_map_sections.json'), encoding='utf-8'))
for s in rm['map_sections']:
    i = s['id'][len('MAPSEC_'):]
    if s.get('name'):
        add('地名', i.replace('ROUTE_', 'ROUTE_'), s['name'])

# short forms: "Oldale" for "Oldale Town"
for k, v in list(G.items()):
    for zh, cat, en in v:
        if cat == '地名' and re.search(r' (Town|City)$', en):
            short = norm(re.sub(r' (Town|City)$', '', en))
            G.setdefault(short, [])
            if not any(x[0] == zh for x in G[short]):
                G[short].append([zh, cat, re.sub(r' (Town|City)$', '', en)])

# hand additions: things that live in script text rather than tables (verified in data/maps scripts)
MANUAL = [
    ('人名', 'Birch', '小田卷博士'), ('人名', 'Professor Birch', '小田卷博士'), ('人名', 'Mr. Briney', '哈奇'), ('人名', 'Briney', '哈奇'),
    ('人名', 'Peeko', '小皮'), ('人名', 'Captain Stern', '楠木馆长'), ('人名', 'Capt. Stern', '楠木馆长'), ('人名', 'Stern', '楠木'),
    ('人名', 'Scott', '亚希达'), ('人名', 'Lanette', '真由美'), ('人名', 'Liza & Tate', '小南&小枫'), ('人名', 'Tate & Liza', '小枫&小南'),
    ('组织', 'Team Aqua', '海洋队'), ('组织', 'Team Magma', '熔岩队'), ('地名', 'Devon Corporation', '得文公司'), ('地名', 'Hoenn', '丰缘'),
    ('地名', 'Poke Mart', '友好商店'), ('地名', 'Pokemon Center', '宝可梦中心'),
    ('徽章', 'Stone Badge', '岩石徽章'), ('徽章', 'Knuckle Badge', '拳击徽章'), ('徽章', 'Dynamo Badge', '电力徽章'), ('徽章', 'Heat Badge', '烈焰徽章'),
    ('徽章', 'Balance Badge', '天秤徽章'), ('徽章', 'Feather Badge', '白羽徽章'), ('徽章', 'Mind Badge', '心灵徽章'), ('徽章', 'Rain Badge', '雨滴徽章'),
    ('术语', 'Trick Master', '戏法大王'), ('术语', 'Trick House', '戏法屋'), ('术语', 'Trick', '戏法'), ('术语', 'Tricks', '戏法'),
    ('术语', 'Frontier Pass', '开拓通行证'), ('术语', 'Guts Symbol', '毅力象征'), ('术语', 'Knowledge Symbol', '知识象征'), ('术语', 'Tactics Symbol', '战术象征'),
    ('训练家职业', 'Team Aqua Grunt', '海洋队队员'), ('训练家职业', 'Team Magma Grunt', '熔岩队队员'), ('术语', 'Wireless Adapter', '无线适配器'),
    ('术语', 'Battle Points', '对战点数'), ('术语', 'BP', '对战点数(BP)'),
]
for cat, en, zh in MANUAL:
    k = norm(en)
    G.setdefault(k, [])
    G[k].insert(0, [zh, cat, en])
# spelling variants used in the walkthrough
ALIAS = {'xdefend': 'xdefense', 'xspecial': 'xspatk', 'guardspecial': 'guardspec', 'experienceshare': 'expshare', 'vicegrip': 'visegrip', 'faintattack': 'feintattack', 'smellingsalt': 'smellingsalts', 'hijumpkick': 'highjumpkick',
         'parlyzheal': 'paralyzeheal', 'rm1key': 'room1key', 'rm2key': 'room2key', 'rm4key': 'room4key', 'rm6key': 'room6key',
         'pokeball': 'pokeball', 'lightningrod': 'lightningrod'}
for a, b in ALIAS.items():
    if b in G and a not in G:
        G[a] = G[b]
json.dump(G, open(sys.argv[2], 'w', encoding='utf-8'), ensure_ascii=False)
cnt = {}
for v in G.values():
    for x in v:
        cnt[x[1]] = cnt.get(x[1], 0) + 1
print(len(G), 'keys', cnt)
