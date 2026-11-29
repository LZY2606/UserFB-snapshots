import re
p="src/mp4track.cpp"
s=open(p).read()
# Only instrument inside RescaleTimeScale body lines 577..830 roughly
start=s.index("bool MP4Track::RescaleTimeScale")
end=s.index("void MP4Track::WriteChunkBuffer()")
body=s[start:end]
lines=body.split("\n")
out=[]
for i,l in enumerate(lines):
    out.append(l)
    if l.strip().startswith("return false;"):
        out.append('        { log.errorf("RESCALE_FAIL line %d", %d); }' % (600+i, 600+i))
newbody="\n".join(out)
s2=s[:start]+newbody+s[end:]
open(p,"w").write(s2)
print("instrumented")
