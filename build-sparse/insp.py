import zlib, struct, sys
d = open(sys.argv[1], "rb").read()
print("outer tag", struct.unpack("<II", d[128:136]))
payload = d[136:]
try:
    out = zlib.decompress(payload)
    print("inflated", len(out), "first words", struct.unpack("<II", out[:8]))
except Exception as e:
    print("decompress fail", e)
