import re, sys

ok = open('test/media/seek.webm.ok').read().splitlines()
ex = open('.task-build/ex2.txt').read().splitlines()

# Legacy packet records: lines with >=5 whitespace fields whose first field is 0 or 1
# and which are not the track metadata lines (metadata for 1 track: line2 '0 0 0 0',
# line3 video params starting '0 320 ...', line4 codec hash).
leg = []
for ln in ok[4:]:
    parts = ln.split()
    if len(parts) >= 5 and parts[0] in ('0', '1'):
        # packet record: track keyframe tstamp cnt enc ...
        leg.append((int(parts[0]), int(parts[2])))

ch = []
for ln in ex:
    m = re.match(r'track=(\d+) pts=(\d+) ns chunks=(\d+)', ln)
    if m:
        ch.append((int(m.group(1)), int(m.group(2))))

print('legacy packets:', len(leg))
print('chained packets:', len(ch))
for i in range(max(len(leg), len(ch))):
    a = leg[i] if i < len(leg) else None
    b = ch[i] if i < len(ch) else None
    if a != b:
        print('first mismatch at index', i, 'legacy=', a, 'chained=', b)
        print('legacy around:', leg[max(0,i-2):i+3])
        print('chained around:', ch[max(0,i-2):i+3])
        break
else:
    print('sequences identical up to min length')
print('last 5 legacy:', leg[-5:])
print('last 5 chained:', ch[-5:])
