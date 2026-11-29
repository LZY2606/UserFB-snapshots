p="src/mp4track.cpp"
s=open(p).read()
start=s.index("bool MP4Track::RescaleTimeScale")
end=s.index("void MP4Track::WriteChunkBuffer()")
body=s[start:end]
body=body.replace("return false;", '{ log.errorf("RESCALE_FAIL %d", __LINE__); return false; }')
s=s[:start]+body+s[end:]
open(p,"w").write(s)
print("ok")
