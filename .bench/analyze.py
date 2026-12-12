#!/usr/bin/env python3
import sys, math

def parse_last_zone(path):
    with open(path) as f:
        lines = f.read().splitlines()
    zidx = [i for i,l in enumerate(lines) if l.startswith('Zone')]
    z = zidx[-1]
    ihdr = z + 1
    while not lines[ihdr].startswith('I='):
        ihdr += 1
    hdr = lines[ihdr]
    I = int(hdr.split('I=')[1].split(',')[0])
    J = int(hdr.split('J=')[1].split(',')[0])
    data_start = ihdr + 1
    rows = []
    for l in lines[data_start:]:
        if not l.strip(): continue
        p = l.split()
        if len(p) < 6: break
        rows.append([float(x) for x in p[:6]])
    assert len(rows) == I*J, (len(rows), I*J)
    # file order: j outer (y), i inner (x); columns X,Y,U,V,Vel,T
    T = [[0.0]*I for _ in range(J)]
    U = [[0.0]*I for _ in range(J)]
    for idx, r in enumerate(rows):
        j = idx // I; i = idx % I
        T[j][i] = r[5]; U[j][i] = r[2]
    return I, J, T, U

def trapezoid_wall_nu(T, I, J, order=3):
    N = I-1; m = J-1
    nh=nc=0.0
    for j in range(J):
        wt = 0.5 if (j==0 or j==m) else 1.0
        if order==3:
            qh = (3*T[j][0] - 4*T[j][1] + T[j][2])/2
            qc = (-3*T[j][N] + 4*T[j][N-1] - T[j][N-2])/2
        elif order==2:
            qh = T[j][0]-T[j][1]      # = -dT/dx at 0 (forward)
            qc = T[j][N-1]-T[j][N]    # -dT/dx at N
        elif order==4:
            # 4th-order one-sided derivative at boundary: dT/dx|0 = (-25T0+48T1-36T2+16T3-3T4)/12
            dh = (-25*T[j][0]+48*T[j][1]-36*T[j][2]+16*T[j][3]-3*T[j][4])/12
            dc = (25*T[j][N]-48*T[j][N-1]+36*T[j][N-2]-16*T[j][N-3]+3*T[j][N-4])/12
            qh = -dh; qc = dc
        nh += wt*qh; nc += wt*qc
    return nh, nc  # already Nu because wall height == width == N (dx=dy=1)

def main():
    path = sys.argv[1]
    I,J,T,U = parse_last_zone(path)
    print(f"grid I={I} J={J}")
    for o in (2,3,4):
        nh,nc = trapezoid_wall_nu(T,I,J,o)
        print(f"stencil order={o}: Nu_hot={nh:.5f} Nu_cold={nc:.5f} relDiff={abs(nh-nc)/((nh+nc)/2):.2e}")
    # mid-plane integrated flux with central gradient
    N=I-1; ic=N//2; alpha=0.02/0.71
    num=0
    for j in range(J):
        wt = 0.5 if (j==0 or j==N) else 1.0
        qm = U[j][ic]*T[j][ic]/alpha - (T[j][ic+1]-T[j][ic-1])/2
        num += wt*qm
    print(f"Nu_mid(i={ic})={num:.5f}")
    # wall profiles at mid height and near corners
    for j in [0,1,N//4,N//2,3*N//4,N-1,N]:
        print(f"j={j:3d} T0={T[j][0]:.6f} T1={T[j][1]:.6f} T2={T[j][2]:.6f} T3={T[j][3]:.6f} | "
              f"Tn-3={T[j][N-3]:.6f} Tn-2={T[j][N-2]:.6f} Tn-1={T[j][N-1]:.6f} Tn={T[j][N]:.6f}")
    # check mirror symmetry
    mt = max(abs(T[j][i]-(1-T[N-j][N-i])) for j in range(J) for i in range(I))
    mu = max(abs(U[j][i]+U[N-j][N-i]) for j in range(J) for i in range(I))
    print(f"mirror max dT={mt:.2e} du={mu:.2e}")

if __name__=='__main__':
    main()
