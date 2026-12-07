#!/usr/bin/env python3
# Cuts a GameFAQs-style plain text FAQ into chapter files by line ranges and strips ASCII-art noise.
# Usage: ggprep.py <faq.txt> <outdir> name:start-end [name:start-end ...]   (1-based, inclusive)
import os, re, sys, textwrap

def clean(lines):
    out = []
    for l in lines:
        l = l.rstrip()
        if re.fullmatch(r'\s*[=+*\-_~#]{4,}\s*', l) or re.fullmatch(r'\s*\+[-+=]+\+?\s*', l):
            out.append('')
            continue
        l = re.sub(r'^\s*\|\s?', '', l)
        l = re.sub(r'\s*\|\s*$', '', l)
        l = re.sub(r'\s*\\s*$', '', l)
        l = re.sub(r'\s{2,}MME\d+[A-Z]?\s*$', '', l)
        l = re.sub(r'\s*\|\s*', '；', l)
        out.append(l)
    t = textwrap.dedent('\n'.join(out))
    t = re.sub(r'(?m)^ +', lambda m: '', t) if False else t
    t = re.sub(r'\n{3,}', '\n\n', t)
    t = re.sub(r'(?m)^\s*\+\+[^\n]*\*\*[A-Za-z]+\d+\*\*[^\n]*$', '', t)      # "++ Section I - ... **TAG** ++" banner lines
    t = re.sub(r'\A\s*\d+[A-Z]?\. [^\n]*\n', '', t)     # chapter title line: the caller writes its own titles
    return t.strip() + '\n'

src = open(sys.argv[1], encoding='utf-8', errors='replace').read().split('\n')
os.makedirs(sys.argv[2], exist_ok=True)
for spec in sys.argv[3:]:
    name, rng = spec.split(':')
    a, b = [int(x) for x in rng.split('-')]
    t = clean(src[a - 1:b])
    open(os.path.join(sys.argv[2], name + '.txt'), 'w', encoding='utf-8', newline='\n').write(t)
    print(name, len(t))
