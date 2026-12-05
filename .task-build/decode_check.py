import sys
# load huffman tables
T={};quada={};cur=None
for line in open(".task-build/huff.txt"):
    p=line.split()
    if p[0]=="T":
        cur=(int(p[1]),int(p[3]),int(p[5]),int(p[7])); T[int(p[1])]={"ic":int(p[3]),"lb":int(p[5]),"mx":int(p[7]),"cb":{}}
    elif p[0]=="QUADA": cur="Q"
    elif cur=="Q":
        quada[int(p[0])]=(int(p[1]),)
    else:
        t=cur[0]; T[t]["cb"][(int(p[0]),int(p[1]))]=(int(p[2]),int(p[3]))
# build bit->symbol decoders (canonical, prefix)
def build_decode(cb):
    dec={}
    for (x,y),(code,ln) in cb.items():
        dec[(ln,code)]=(x,y)
    return dec
for t in T: T[t]["dec"]=build_decode(T[t]["cb"])
quada_dec={}
# quada lengths: need code/len; reparse (we only stored len). rebuild from table spec below
# MP3 Huffman table A, ISO 2.4.3.4 (code, length) per symbol
_QA=[(1,1),(2,5),(3,5),(1,7),(4,5),(1,8),(11,7),(3,9),(5,5),(13,7),(15,7),(9,9),(6,7),(11,9),(3,9),(1,10)]
qcodes={i:(c,L) for i,(c,L) in enumerate(_QA)}

a=open(sys.argv[1],"rb").read()
class BR:
    def __init__(s,a,p): s.a=a;s.p=p
    def bit(s):
        b=(s.a[s.p//8]>>(7-s.p%8))&1;s.p+=1;return b
    def n(s,k):
        v=0
        for _ in range(k):v=v*2+s.bit()
        return v
pos=0;frames=0;errs=[]
while pos+4<=len(a):
    h=(a[pos]<<24)|(a[pos+1]<<16)|(a[pos+2]<<8)|a[pos+3]
    ln=144000*128//44100+((h>>9)&1)
    br=BR(a,(pos+4)*8)
    mdb=br.n(9); br.n(3)
    scfsi=[br.n(4) for _ in range(2)]
    for gr in range(2):
        for ch in range(2):
            plen=br.n(12);bv=br.n(9);gg=br.n(8);scc=br.n(4)
            sw=br.n(1);tabs=None
            if sw:
                bt=br.n(2);mb=br.n(1)
                t0=br.n(5);t1=br.n(5)
                sg=[br.n(3) for _ in range(3)]
                tabs=(t0,t1,0)
            else:
                tabs=(br.n(5),br.n(5),br.n(5));r0=br.n(4);r1=br.n(3)
            pre=br.n(1);scs=br.n(1);c1=br.n(1)
            startp=br.p
            if sw and bt==2 and mb:
                # decode big regions: nreg pairs from bv: r0 pairs then r1 pairs
                nreg=[24, bv-24, 0]
                vals=[]
                ok=True
                for ri in range(2):
                    tab=tabs[ri];info=T[tab];dec=info["dec"];mx=info["mx"];lb=info["lb"]
                    for _ in range(nreg[ri]):
                        # read prefix
                        code=0;found=None
                        for L in range(1,20):
                            code=(code<<1)|br.bit()
                            if (L,code) in dec: found=dec[(L,code)];break
                        if found is None: ok=False;break
                        x,y=found
                        if lb:
                            if x==15: x+=br.n(lb)
                            if y==15: y+=br.n(lb)
                        if x: br.bit()
                        if y: br.bit()
                        vals.extend([x,y])
                    if not ok:break
                # count1 quads: nquads not directly in side info; read until part2_3 exhausted
                endp=startp+plen
                while br.p<endp-1 and ok:
                    if c1==1:
                        x=br.n(4);x^=15
                        for k in range(4):
                            if not (x&(8>>k)): br.bit()
                    else:
                        code=0;found=None
                        for L in range(1,12):
                            code=(code<<1)|br.bit()
                            for i,(c,ll) in qcodes.items():
                                if (ll,code)==(L,c):found=i;break
                            if found is not None:break
                        if found is None: ok=False;break
                        for k in range(4):
                            if found&(8>>k): br.bit()
                if not ok: errs.append((frames,gr,ch,"huff decode fail"))
                if br.p>endp: errs.append((frames,gr,ch,f"overrun {br.p-endp}"))
    pos+=ln;frames+=1
print("frames",frames,"errors",errs[:10],"total",len(errs))
