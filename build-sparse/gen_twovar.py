import struct, sys, os
# Build an uncompressed v5 file with TWO numeric variables; the second read
# must not be rejected because the first variable's data still sits ahead of it
# (BytesRemaining counts whole-file remainder, which always covers the current
# element's declared size in a valid file).
def tag(t, n):
    return struct.pack("<II", t, n)
def hdr():
    text = b"MATLAB 5.0 MAT-file, platform"
    return text + b" " * (116 - len(text)) + b"\x00" * 8 + struct.pack("<H", 0x0100) + b"IM"
def numeric_var(name, vals):
    body = b""
    body += tag(6, 8) + struct.pack("<II", 6, 0)          # array flags, class double
    dims = struct.pack("<ii", len(vals), 1)
    body += tag(5, 8) + dims
    nb = name.encode()
    body += tag(1, len(nb)) + nb + b"\x00" * ((8 - len(nb) % 8) % 8)
    payload = b"".join(struct.pack("<d", v) for v in vals)
    body += tag(9, len(payload)) + payload
    if len(payload) % 8:
        body += b"\x00" * (8 - len(payload) % 8)
    return tag(14, len(body)) + body
out = hdr()
out += numeric_var("a", [float(i) for i in range(1000)])
out += numeric_var("b", [float(i) for i in range(500)])
open(sys.argv[1], "wb").write(out)
print("wrote", len(out))
