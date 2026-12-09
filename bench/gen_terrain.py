import math, random, sys
# Synthetic open-world terrain tile: rolling hills, optional box pillars,
# triangles written in shuffled order (as exported from the level editor).
# usage: gen_terrain.py out.obj N size amp seed [pillars]
out, N, size, amp, seed = sys.argv[1], int(sys.argv[2]), float(sys.argv[3]), float(sys.argv[4]), int(sys.argv[5])
pillars = int(sys.argv[6]) if len(sys.argv) > 6 else 0
rnd = random.Random(seed)
ph = [rnd.uniform(0, 6.28) for _ in range(8)]
def H(x, z):
    return amp * (0.5*math.sin(x*0.05+ph[0])*math.cos(z*0.043+ph[1]) + 0.25*math.sin(x*0.13+ph[2]+z*0.07) + 0.12*math.cos(z*0.21+ph[3]-x*0.11)) + rnd.uniform(-0.05, 0.05)*amp*0.1
V=[]; F=[]
step = size / N
for i in range(N+1):
    for j in range(N+1):
        x, z = i*step, j*step
        V.append((x, H(x, z), z))
for i in range(N):
    for j in range(N):
        a = i*(N+1)+j; b = a+1; c = a+N+1; d = c+1
        F.append((a, b, c)); F.append((b, d, c))
for _ in range(pillars):
    cx, cz = rnd.uniform(5, size-5), rnd.uniform(5, size-5); r = rnd.uniform(0.6, 2.0); y0 = -amp-2; y1 = amp+6
    base = len(V)
    for (dx, dz) in ((-r,-r),(r,-r),(r,r),(-r,r)):
        V.append((cx+dx, y0, cz+dz)); V.append((cx+dx, y1, cz+dz))
    for k in range(4):
        a, b = base+2*k, base+2*((k+1)%4)
        F.append((a, b, a+1)); F.append((b, b+1, a+1))
    F.append((base+1, base+7, base+5)); F.append((base+1, base+5, base+3))
rnd.shuffle(F)
with open(out, 'w') as f:
    for v in V: f.write('v %.4f %.4f %.4f\n' % v)
    for t in F: f.write('f %d %d %d\n' % (t[0]+1, t[1]+1, t[2]+1))
