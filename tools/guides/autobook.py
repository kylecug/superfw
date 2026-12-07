#!/usr/bin/env python3
# Runs a queue of StrategyWiki games end to end with one Gemini key: fetch -> translate -> fix English lines -> assemble.
# Usage: autobook.py <queue.txt> <key-line> <outroot>
# queue.txt (UTF-8), one game per line:  slug|StrategyWiki game title|中文标题|说明
# Output: <outroot>/<slug>/book.txt (+ src/zh work files) and <outroot>/log-<key-line>.txt
import os, subprocess, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import swbook

queue, kl, root = sys.argv[1], sys.argv[2], sys.argv[3]
here = os.path.dirname(os.path.abspath(__file__))
log = open(os.path.join(root, 'log-%s.txt' % kl), 'a', encoding='utf-8')

def say(s):
    line = time.strftime('%H:%M:%S ') + s
    print(line, flush=True); log.write(line + '\n'); log.flush()

for ln in open(queue, encoding='utf-8').read().splitlines():
    if not ln.strip() or ln.startswith('#'):
        continue
    slug, game, title, note = [x.strip() for x in ln.split('|', 3)]
    work = os.path.join(root, slug)
    book = os.path.join(work, 'book.txt')
    if os.path.exists(book):
        say('skip %s (done)' % slug); continue
    try:
        say('START %s' % slug)
        if not os.path.exists(os.path.join(work, 'groups.json')):
            swbook.fetch(work, game)
        for attempt in range(4):                       # run.sh skips chapters that already exist, so re-running resumes
            subprocess.run(['bash', os.path.join(work, 'run.sh'), kl], capture_output=True, text=True, encoding='utf-8', errors='replace')
            srcs = sorted(os.listdir(os.path.join(work, 'src')))
            miss = [s for s in srcs if not (os.path.exists(os.path.join(work, 'zh', s)) and os.path.getsize(os.path.join(work, 'zh', s)) > 0)]
            if not miss:
                break
            say('%s: %d chapter(s) missing after attempt %d, retrying' % (slug, len(miss), attempt + 1))
            time.sleep(60)
        if miss:
            say('translate FAILED %s: missing %s' % (slug, miss)); continue
        subprocess.run([sys.executable, '-I', os.path.join(here, 'gemfixlines.py'), os.path.join(work, 'zh'), os.path.join(work, 'g.txt'), '--key-line', kl],
                       capture_output=True, text=True)
        swbook.assemble(work, title, note, book)
        say('DONE %s %d bytes' % (slug, os.path.getsize(book)))
    except Exception as e:
        say('ERROR %s: %r' % (slug, e))
say('QUEUE FINISHED')
