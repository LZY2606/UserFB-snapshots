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
    codes = []; i = 0; n = len(data)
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
    if li: mats.append(("intra", [br.u(8) for _ in range(64)]))
    ln = br.flag()
    if ln: mats.append(("nonintra", [br.u(8) for _ in range(64)]))
    return w, h, ar, fr, li, ln, mats

def parse_seq_ext(payload):
    br = BR(payload)
    eid = br.u(4)
    profile = br.u(4); level = br.u(4)
    progressive_sequence = br.u(1)
    chroma = br.u(2)
    bitrate_ext = br.u(12); marker = br.u(1); vbv_ext = br.u(11)
    low_delay = br.u(1); fr_n = br.u(2); fr_d = br.u(5)
    return (f"SEQ_EXT eid={eid} profile={profile} level={level} progressive_sequence={progressive_sequence} "
            f"chroma_format={chroma} low_delay={low_delay} fr_ext={fr_n}/{fr_d} bits_used={br.pos}/{len(payload)*8}")

def parse_pic_ext(payload):
    br = BR(payload)
    eid = br.u(4)
    fc = [br.u(4) for _ in range(4)]  # f_code[0][0],[0][1],[1][0],[1][1]
    dc_prec = br.u(2)
    struct = br.u(2)
    tff = br.u(1); fpf_dct = br.u(1); conceal = br.u(1)
    qscale = br.u(1); intra_vlc = br.u(1); alt_scan = br.u(1)
    repeat = br.u(1); chroma420 = br.u(1); prog_frame = br.u(1)
    return (f"PIC_EXT eid={eid} fcode(hf={fc[0]},vf={fc[1]},hb={fc[2]},vb={fc[3]}) dc_precision={dc_prec} "
            f"struct={struct} tff={tff} frame_pred_dct={fpf_dct} conceal={conceal} qscale_type={qscale} "
            f"intra_vlc_format={intra_vlc} alt_scan={alt_scan} repeat_first={repeat} chroma420={chroma420} "
            f"progressive_frame={prog_frame} bits_used={br.pos}/{len(payload)*8}")

def parse_pic_header(payload):
    br = BR(payload)
    tr = br.u(10); ct = br.u(3); vbv = br.u(16)
    extra = ""
    if ct in (2,3):
        fpf = br.flag(); ff = br.u(3)
        extra += f" fullPelFwd={fpf} hdrFwdFCode={ff}"
    if ct == 3:
        fpb = br.flag(); bf = br.u(3)
        extra += f" fullPelBack={fpb} hdrBackFCode={bf}"
    return f"PIC_HDR tr={tr} type={ct} vbv={vbv}{extra} rem_bits={len(payload)*8-br.pos}"

def main(path):
    data = open(path,'rb').read()
    codes = find_codes(data)
    print(f"=== {path.split('/')[-1]} ({len(data)}B, {len(codes)} codes) ===")
    for idx,(off,t) in enumerate(codes):
        end = codes[idx+1][0] if idx+1 < len(codes) else len(data)
        payload = data[off+4:end]
        if t == 0xB3:
            w,h,ar,fr,li,ln,mats = parse_seq_header(payload)
            print(f"[{idx}] off={off} SEQ_HDR {w}x{h} ar={ar} fr={fr} loadI={li} loadN={ln}")
            for name,m in mats: print(f"    {name}: {m}")
        elif t == 0xB5:
            eid = (payload[0] >> 4) if payload else -1
            if eid == 1: print(f"[{idx}] off={off} {parse_seq_ext(payload)}")
            elif eid == 8: print(f"[{idx}] off={off} {parse_pic_ext(payload)}")
            elif eid == 2: print(f"[{idx}] off={off} SEQ_DISPLAY_EXT payload={payload.hex()}")
            elif eid == 3: print(f"[{idx}] off={off} QUANT_MATRIX_EXT payload={payload.hex()}")
            else: print(f"[{idx}] off={off} EXT eid={eid} payload={payload.hex()}")
        elif t == 0x00:
            print(f"[{idx}] off={off} {parse_pic_header(payload)}")
        elif 0x01 <= t <= 0xAF:
            print(f"[{idx}] off={off} SLICE mbY={t-1} len={len(payload)} head={payload[:12].hex()}")
        elif t == 0xB2: print(f"[{idx}] off={off} USER_DATA {len(payload)}B {payload[:20].hex()}")
        elif t == 0xB7: print(f"[{idx}] off={off} SEQ_END")
        elif t == 0xB8: print(f"[{idx}] off={off} GOP {payload.hex()}")
        else: print(f"[{idx}] off={off} code=0x{t:02X} len={len(payload)}")

for p in sys.argv[1:]: main(p)
