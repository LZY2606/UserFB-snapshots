import sys
def scan(path):
    a=open(path,"rb").read()
    def bits(p,n):
        v=0
        for _ in range(n): v=v*2+((a[p//8]>>(7-p%8))&1); p+=1
        return v,p
    pos=0;frames=0;bt2=0;mixed=0
    while pos+4<=len(a):
        h=(a[pos]<<24)|(a[pos+1]<<16)|(a[pos+2]<<8)|a[pos+3]
        ln=144000*128//44100+((h>>9)&1)
        p=(pos+4)*8
        _,p=bits(p,9); _,p=bits(p,3)
        for ch in range(2): _,p=bits(p,4)
        for gr in range(2):
            for ch in range(2):
                for f in (12,9,8,4): _,p=bits(p,f)
                sw,p=bits(p,1)
                if sw:
                    bt,p=bits(p,2); mb,p=bits(p,1)
                    _,p=bits(p,10)
                    for w in range(3): _,p=bits(p,3)
                    if bt==2: bt2+=1; mixed+=mb
                else:
                    for _ in range(3): _,p=bits(p,5)
                    _,p=bits(p,4);_,p=bits(p,3)
                p+=3
        assert p==(pos+36)*8
        frames+=1;pos+=ln
    return frames,bt2,mixed
for f in sys.argv[1:]:
    print(f, scan(f))
