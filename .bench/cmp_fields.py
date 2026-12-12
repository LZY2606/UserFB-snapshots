#!/usr/bin/env python3
import sys

def parse_zone(path):
    lines = open(path).read().splitlines()
    z = max(i for i,l in enumerate(lines) if l.startswith('Zone'))
    ih = z+1
    while not lines[ih].startswith('I='): ih += 1
    h = lines[ih]
    I = int(h.split('I=')[1].split(',')[0]); J = int(h.split('J=')[1].split(',')[0])
    rows = []
    for l in lines[ih+1:]:
        p = l.split()
        if len(p) < 6: break
        rows.append([float(x) for x in p[:6]])
    T=[[0.0]*I for _ in range(J)]; U=[[0.0]*I for _ in range(J)]; V=[[0.0]*I for _ in range(J)]
    for idx,r in enumerate(rows):
        j=idx//I; i=idx%I
        U[j][i]=r[2]; V[j][i]=r[3]; T[j][i]=r[5]
    return I,J,U,V,T

tb = parse_zone(sys.argv[1])
hy = parse_zone(sys.argv[2])
I,J,Ut,Vt,Tt = tb
_,_,Uh,Vh,Th = hy
N=I-1; ic=N//2
print("j : u_tb(mid)  u_hy(mid)  v_tb(ic?)  Ttb@0,1,2      Thy@0,1,2")
for j in range(0,J,4):
    print(f"{j:3d} {Ut[j][ic]:+.5f}  {Uh[j][ic]:+.5f}   "
          f"Tt=({Tt[j][0]:.4f},{Tt[j][1]:.4f},{Tt[j][2]:.4f}) "
          f"Th=({Th[j][0]:.4f},{Th[j][1]:.4f},{Th[j][2]:.4f})")
# wall tangential velocity artifacts: v at i=0 and u at j=0
print("\nwall tangential velocity magnitudes:")
print(" max |v| at i=0  tb=%.3e hy=%.3e" % (max(abs(Vt[j][0]) for j in range(J)), max(abs(Vh[j][0]) for j in range(J))))
print(" max |u| at j=0  tb=%.3e hy=%.3e" % (max(abs(Ut[0][i]) for i in range(I)), max(abs(Uh[0][i]) for i in range(I))))
print(" max |u| at j=N  tb=%.3e hy=%.3e" % (max(abs(Ut[N][i]) for i in range(I)), max(abs(Uh[N][i]) for i in range(I))))
print(" max |v| at i=N  tb=%.3e hy=%.3e" % (max(abs(Vt[j][N]) for j in range(J)), max(abs(Vh[j][N]) for j in range(J))))
# centerline u extrema location
def umaxprof(U):
    return max((abs(U[j][ic]), j, U[j][ic]) for j in range(J))
print("mid-plane max|u| tb:", umaxprof(Ut), " hy:", umaxprof(Uh))
# overall max speed
print("overall max|U| tb=%.5f hy=%.5f" % (max(abs(Ut[j][i]) for j in range(J) for i in range(I)),
                                          max(abs(Uh[j][i]) for j in range(J) for i in range(I))))
