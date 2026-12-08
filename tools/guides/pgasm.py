#!/usr/bin/env python3
# Usage: pgasm.py <workdir> <slug> <中文标题> <out.txt> [章名...]  assemble one chapter per page
import json, os, re, sys
here = os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0, here)
import swbook
D='零一二三四五六七八九'
def cn(i):
    if i<10: return D[i]
    if i<20: return '十'+(D[i-10] if i>10 else '')
    return D[i//10]+'十'+(D[i%10] if i%10 else '')
work, slug, title, out = sys.argv[1:5]
names = json.load(open(os.path.join(work, 'names.json'), encoding='utf8'))
o = [title, '', '来源（个人离线阅读，英文翻译为中文）：', 'https://pixelguides.org/%s/ （英文，Gemini API 翻译）' % slug, '',
     '说明：每个页面的标题用【】括起；人名、地名、道具名、敌人名保留英文原名。', '']
for i, nm in enumerate(names, 1):
    t = swbook.fix(open(os.path.join(work, 'zh', 'c%02d.txt' % i), encoding='utf8').read())
    o += ['第%s章　%s' % (cn(i), nm), '', '本章内容如下。', '', t, '']
s = '\n'.join(o).rstrip() + '\n'
open(out, 'w', encoding='utf8', newline='\n').write(s); print(out, len(s.encode()), 'bytes', len(names), 'chapters')
