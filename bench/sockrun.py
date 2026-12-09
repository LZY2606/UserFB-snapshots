#!/usr/bin/env python3
"""Run a command with stdout connected to a UNIX socket (like the forwarder does),
drain it, and print /usr/bin/time -l counters plus the sha256 of the output."""
import hashlib, socket, subprocess, sys, threading

a, b = socket.socketpair()
p = subprocess.Popen(['/usr/bin/time', '-l'] + sys.argv[1:], stdout=b.fileno(), stderr=subprocess.PIPE)
b.close()
h, n = hashlib.sha256(), [0]


def drain():
    while True:
        d = a.recv(1 << 20)
        if not d:
            break
        h.update(d)
        n[0] += len(d)


t = threading.Thread(target=drain)
t.start()
_, err = p.communicate()
t.join()
keep = ('real', 'maximum resident set size', 'messages sent', 'voluntary context switches',
        'involuntary context switches', 'instructions retired')
for line in err.decode('utf-8', 'replace').splitlines():
    if any(k in line for k in keep) and 'peak' not in line:
        print('   ', line.strip())
print('    exit %d, %d bytes, sha256 %s' % (p.returncode, n[0], h.hexdigest()[:16]))
