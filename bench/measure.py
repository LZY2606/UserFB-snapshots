#!/usr/bin/env python3
"""Run `query -v sentence` once and report CPU time and peak RSS of the child."""
import os, subprocess, sys

def main():
    if len(sys.argv) != 4:
        sys.exit('usage: measure.py <query binary> <model> <nbest file>')
    query, model, nbest = sys.argv[1:]
    with open(nbest, 'rb') as fin, open(os.devnull, 'wb') as fout:
        p = subprocess.Popen([query, '-v', 'sentence', model], stdin=fin, stdout=fout,
                             stderr=subprocess.DEVNULL)
        _, status, ru = os.wait4(p.pid, 0)
    if status != 0:
        sys.exit('query exited with status %d' % status)
    tokens = 0
    lines = 0
    with open(nbest, 'rb') as f:
        for line in f:
            lines += 1
            tokens += len(line.split())
    cpu = ru.ru_utime + ru.ru_stime
    rss = ru.ru_maxrss if sys.platform == 'darwin' else ru.ru_maxrss * 1024
    print('hypotheses      %d' % lines)
    print('words           %d' % tokens)
    print('cpu seconds     %.3f' % cpu)
    print('words / cpu s   %.0f' % (tokens / cpu if cpu else 0))
    print('peak RSS MiB    %.1f' % (rss / 1048576.0))

if __name__ == '__main__':
    main()
