# cfi-probe

Driver used by the symbolication workers to check `.eh_frame` / `.debug_frame`
(and optionally `.eh_frame_hdr`) data pulled out of uploaded binaries before
it is used for unwinding.  It walks every CIE/FDE, evaluates each FDE's unwind
table, then resolves a list of addresses.  Output is one record per line on
stdout; the number of CIE fetches made through the callback goes to stderr.

    ./run-samples.sh                     # build and run everything in samples/
    target/release/cfi-probe some.cfiq   # run one bundle

## `.cfiq` bundle layout (all header integers little-endian)

| field | size |
|---|---|
| magic `CFIQ` | 4 |
| kind: 0 = `.debug_frame`, 1 = `.eh_frame`, 2 = `.eh_frame` + `.eh_frame_hdr` | 1 |
| address size (4 or 8) | 1 |
| section endianness: 0 little, 1 big | 1 |
| flags: bit 0 = skip the walk, only resolve addresses | 1 |
| base address of `.eh_frame`, `.eh_frame_hdr`, `.text`, `.got` | 4 × 8 |
| CIE offset for which the fetch callback reports failure (`u64::MAX` = none) | 8 |
| number of addresses `n` | 4 |
| addresses | n × 8 |
| frame section length + bytes | 4 + len |
| `.eh_frame_hdr` length + bytes (empty unless kind 2) | 4 + len |
