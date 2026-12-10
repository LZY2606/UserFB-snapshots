#!/usr/bin/env bash
# Locate the SG negative-sampling inner loops in disassembly using sample offsets.
set -euo pipefail
cd "$(dirname "$0")/../.."
F=bench/work/dis_new.txt
# _TrainModelThread base address
base=$(grep '<_TrainModelThread>:' "$F" | cut -d' ' -f1 | tr -d ':')
echo "base=$base"
# sample reported hot offsets (decimal): 708->3524(0xdc4) 712->3904(0xf40) 713->4332(0x10ec) 716->4532(0x11b4)
python3 - "$base" "$F" <<'PY'
import sys
base=int(sys.argv[1],16); F=sys.argv[2]
lines=open(F).read().splitlines()
def show(off_dec,tag,span=140):
    target=base+off_dec
    print(f"\n===== {tag} near +{off_dec} (0x{off_dec:x}) addr 0x{target:x} =====")
    # find nearest line at or before target
    idx=0
    for i,l in enumerate(lines):
        if l.startswith('10') and ':' in l[:12]:
            try: a=int(l.split(':')[0].strip(),16)
            except: continue
            if a<=target: idx=i
            if a>target+span: break
    for l in lines[max(0,idx-2):idx+22]:
        print(l)
show(3524,"line708 dot")
show(3904,"line712 neu1e axpy")
show(4332,"line713 syn1neg axpy")
PY
