#!/usr/bin/env python3 -I
import sys

class BR:
    def __init__(self, data):
        self.d = data; self.pos = 0
    def u(self, n):
        v = 0
        for _ in range(n):
            byte = self.d[self.pos >> 3] if (self.pos >> 3) < len(self.d) else 0
            bit = (byte >> (7 - (self.pos & 7))) & 1
            v = (v << 1) | bit
            self.pos += 1
        return v
    def flag(self): return self.u(1)

def find_codes(data):
    codes = []
    i = 0; n = len(data)
    while i + 3 < n:
        if data[i] == 0 and data[i+1] == 0 and data[i+2] == 1:
            codes.append((i, data[i+3])); i += 4
        else:
            i += 1
    return codes

def parse_seq_header(payload):
    br = BR(payload)
    w = br.u(12); h = br.u(12)
    ar = br.u(4); fr = br.u(4)
    br.u(18); br.u(1); br.u(10); br.u(1)
    li = br.flag(); mats = []
    if li:
        mats.append(("intra", [br.u(8) for _ in range(64)]))
    ln = br.flag()
    if ln:
        mats.append(("nonintra", [br.u(8) for _ in range(64)]))
    return w, h, ar, fr, li, ln, mats, br.pos

def parse_seq_ext(payload):
    br = BR(payload)
    eid = br.u(4)
    if eid == 1:
        prof = br.u(8); lev = br.u(4)
        progressive = br.u(1)
        chw = br.u(2); chh = br.u(2)
        br.u(12); marker = br.u(1); vbv = br.u(11)
        lowdelay = br.u(1); psf = br.u(1)
        return f"SEQ_EXT id={eid} profile={prof} level={lev} progressive_sequence={progressive} chroma={chw}:{chh} low_delay={lowdelay} progressive_frame_flag={psf}"
    elif eid == 2:
        v = br.u(3)
        if v == 0:
            cd = br.u(8); hsize = br.u(12); vsize = br.u(12)
            return f"SEQ_DISPLAY_EXT id={eid} video_format={v} color_desc={br.flag()} disp={hsize}x{vsize}"
        return f"SEQ_DISPLAY_EXT id={eid} video_format={v}"
    elif eid == 8:
        fcode = [br.u(4) for _ in range(4)]
        pic_structure = br.u(2)
        top_field_first = br.u(1)
        frame_pred_frame_dct = br.u(1)
        concealment_mv = br.u(1)
        q_scale_type = br.u(1)
        intra_vlc_format = br.u(1)
        alternate_scan = br.u(1)
        repeat_first_field = br.u(1)
        chroma_420_type = br.u(1)
        progressive_frame = br.u(1)
        return (f"PIC_EXT id=8 f_codes(hfwd={fcode[0]},vfwd={fcode[1]},hback={fcode[2]},vback={fcode[3]}) "
                f"struct={pic_structure} tff={top_field_first} frame_pred_dct={frame_pred_frame_dct} "
                f"conceal={concealment_mv} qscale_type={q_scale_type} intra_vlc={intra_vlc_format} "
                f"alt_scan={alternate_scan} repeat_first={repeat_first_field} chroma420={chroma_420_type} "
                f"progressive_frame={progressive_frame}")
    elif eid == 3:
        return f"QUANT_MATRIX_EXT id=3"
    elif eid == 7:
        return f"PIC_DISPLAY_EXT id=7"
    else:
        return f"EXT id={eid} len={len(payload)}"

def parse_pic_header(payload):
    br = BR(payload)
    tr = br.u(10); ct = br.u(3); vbv = br.u(16)
    extra = ""
    if ct in (2,3):
        fpf = br.flag(); ff = br.u(3)
        extra += f" fullPelFwd={fpf} fwdFCode3={ff}"
    if ct == 3:
        fpb = br.flag(); bf = br.u(3)
        extra += f" fullPelBack={fpb} backFCode3={bf}"
    return f"PIC_HDR tr={tr} type={ct} vbv={vbv}{extra} rem={len(payload)*8-br.pos}bits"

def main(path):
    data = open(path,'rb').read()
    codes = find_codes(data)
    print(f"=== {path} ({len(data)} bytes, {len(codes)} start codes) ===")
    for idx,(off,t) in enumerate(codes):
        end = codes[idx+1][0] if idx+1 < len(codes) else len(data)
        payload = data[off+4:end]
        if t == 0xB3:
            w,h,ar,fr,li,ln,mats,bp = parse_seq_header(payload)
            print(f"[{idx}] off={off} SEQ_HDR {w}x{h} ar={ar} fr={fr} loadIntra={li} loadNonIntra={ln} bits={bp}/{len(payload)*8}")
            for name,m in mats:
                print(f"    {name} matrix raster: {m}")
        elif t == 0xB5:
            print(f"[{idx}] off={off} EXT {parse_seq_ext(payload)}")
        elif t == 0x00:
            print(f"[{idx}] off={off} {parse_pic_header(payload)}")
        elif 0x01 <= t <= 0xAF:
            print(f"[{idx}] off={off} SLICE mbY={t-1} payload={len(payload)} head={payload[:10].hex()}")
        elif t == 0xB2:
            print(f"[{idx}] off={off} USER_DATA {len(payload)}B: {payload[:24].hex()}")
        elif t == 0xB7:
            print(f"[{idx}] off={off} SEQ_END")
        elif t == 0xB8:
            print(f"[{idx}] off={off} GOP payload={payload[:4].hex()}")
        else:
            print(f"[{idx}] off={off} code=0x{t:02X} payload={len(payload)}")

for p in sys.argv[1:]:
    main(p)
