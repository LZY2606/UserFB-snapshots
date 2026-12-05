import sys
T={};cur=None
for line in open(".task-build/huff.txt"):
    p=line.split()
    if p[0]=="T":
        cur=int(p[1]); T[cur]={"ic":int(p[3]),"lb":int(p[5]),"mx":int(p[7]),"cb":{}}
    elif p[0]=="QUADA": cur=None
    elif cur is not None:
        T[cur]["cb"][(int(p[0]),int(p[1]))]=(int(p[2]),int(p[3]))
def build_decode(cb): return {(ln,code):(x,y) for (x,y),(code,ln) in cb.items()}
for t in T: T[t]["dec"]=build_decode(T[t]["cb"])
SLEN={0:(0,0),1:(0,1),2:(0,2),3:(0,3),4:(3,0),5:(1,1),6:(1,2),7:(1,3),8:(2,1),9:(2,2),10:(2,3),11:(3,1),12:(3,2),13:(3,3),14:(4,2),15:(4,3)}
_QA=[(1,1),(2,5),(3,5),(1,7),(4,5),(1,8),(11,7),(3,9),(5,5),(13,7),(15,7),(9,9),(6,7),(11,9),(3,9),(1,10)]
QDEC={}
for i,(c,L) in enumerate(_QA): QDEC[(L,c)]=i
class BR:
    def __init__(s,a,p):s.a=a;s.p=p
    def bit(s):
        b=(s.a[s.p//8]>>(7-s.p%8))&1;s.p+=1;return b
    def n(s,k):
        v=0
        for _ in range(k):v=v*2+s.bit()
        return v
a=open(sys.argv[1],"rb").read()
pos=0;frames=0;errs=[];dec_gran=0
while pos+4<=len(a):
    h=(a[pos]<<24)|(a[pos+1]<<16)|(a[pos+2]<<8)|a[pos+3]
    ln=144000*128//44100+((h>>9)&1);br=BR(a,(pos+4)*8)
    br.n(9);br.n(3);[br.n(4) for _ in range(2)]
    for gr in range(2):
        for ch in range(2):
            plen=br.n(12);bv=br.n(9);gg=br.n(8);scc=br.n(4);sw=br.n(1)
            if sw:
                bt=br.n(2);mb=br.n(1);t0=br.n(5);t1=br.n(5);sg=[br.n(3) for _ in range(3)]
            else:
                t0,t1,t2=br.n(5),br.n(5),br.n(5);r0,r1=br.n(4),br.n(3)
            pre,scs,c1=br.n(1),br.n(1),br.n(1)
            if sw and bt==2 and mb:
                dec_gran+=1
                s1,s2=SLEN[scc]
                # skip scalefactors: 8 long + 3*3 s1-band, then 6*3 s2-band
                br.n(8*s1 + 9*s1 + 18*s2)
                huffstart=br.p; endp=huffstart+plen-(8*s1+9*s1+18*s2)
                nreg=[24,bv-24,0];vals=[];ok=True
                for ri in range(2):
                    info=T[(t0,t1)[ri]];dec=info["dec"];lb=info["lb"]
                    for _ in range(nreg[ri]):
                        code=0;found=None
                        for L in range(1,20):
                            code=(code<<1)|br.bit()
                            if (L,code) in dec:found=dec[(L,code)];break
                        if found is None:ok=False;break
                        x,y=found
                        if lb:
                            if x==15:x+=br.n(lb)
                            if y==15:y+=br.n(lb)
                        if x:br.bit()
                        if y:br.bit()
                        vals+=[x,y]
                    if not ok:break
                nq=0
                while ok and br.p<endp:
                    if c1==1:
                        x=br.n(4)^15
                        for k in range(4):
                            if not(x&(8>>k)):br.bit()
                    else:
                        code=0;found=None
                        for L in range(1,12):
                            code=(code<<1)|br.bit()
                            if (L,code) in QDEC:found=QDEC[(L,code)];break
                        if found is None:ok=False;break
                        for k in range(4):
                            if found&(8>>k):br.bit()
                    nq+=1
                if not ok:errs.append((frames,gr,ch,"hufffail"))
                if br.p!=endp:errs.append((frames,gr,ch,f"end mismatch {br.p-endp} nq={nq}"))
    pos+=ln;frames+=1
print("frames",frames,"mixed granules decoded",dec_gran,"errors",errs[:8],"ntot",len(errs))
