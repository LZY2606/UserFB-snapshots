# spectralcheck — independent spectral-report verifier

`main.go` is the small standalone program used to cross-check the
`mp3.NewSpectralReader` spectral reports against an independent index/energy
implementation. It imports only the Go standard library plus this module's
own `mp3` and `internal/frame` packages; it does **not** call the
implementation's band-energy function — the MPEG-1 Layer-3 44.1 kHz
scalefactor tables and the post-reorder index mapping
(`coeff[3*(line+j)+window]` for short windows, `coeff[start+j]` for long
bands) are written separately in this file.

Run from the repository root:

```sh
# Joint-stereo + mixed-block vector (default paths):
go run ./task_support/spectralcheck

# Mixed-block three-window vector with its reference PCM:
go run ./task_support/spectralcheck \
  -mp3 testdata/spectral_mixed_windows.mp3 \
  -ref testdata/spectral_mixed_windows.reference.pcm

# Inspect every band of one frame, or scan for window/L-R variation:
go run ./task_support/spectralcheck -dump 21 -mp3 testdata/spectral_mixed_windows.mp3
go run ./task_support/spectralcheck -scan-mixed -mp3 testdata/spectral_joint_mixed.mp3
```

What it checks (all must pass; it exits non-zero otherwise):

1. The public `SpectralReader`, driven with 7-byte reads, delivers PCM that
   is byte-for-byte identical to `mp3.NewDecoder`'s output.
2. The low-level `frame.Read` + `Frame.DecodeSpectral` path is decoded a
   second time; every reported band energy equals the independent sum of
   `x*x` over exactly the coefficients of that band/window.
3. The reported bands partition all 576 observation-point coefficients
   exactly once per granule/channel — in particular a mixed block's low
   long bands (`long sfb 0..7`, coefficients `0..35`) and its high short
   bands (`short sfb 3..12`, post-reorder indices `3*(shortIdx[s]+j)+w`)
   are disjoint, so no frequency point is counted twice.
4. Public reports project the frame bands with correct tuple values and
   absolute `SampleStart`/`ByteStart` positions; mono sources are mirrored
   to output channel 1.
5. The decoded PCM is compared against the CC0 minimp3/ISO reference PCM
   shipped under `../../testdata` (native-channel interleaving):
   `spectral_joint_mixed` max abs diff 28 LSB over 262656 samples;
   `spectral_mixed_windows` max abs diff 1 LSB over 72576 samples.

Recorded results in this environment (Go 1.26, darwin/arm64):

- `spectral_joint_mixed.mp3`: `SPECTRALCHECK OK (39630 assertions)`,
  256 reports / 128 frames, 19 stereo mixed-block frames.
- `spectral_mixed_windows.mp3`: `SPECTRALCHECK OK (13372 assertions)`,
  128 reports / 64 frames, 8 mixed-block frames (mono).

The strongest known-value tuples embedded as constants in
`../../spectral_report_test.go` are:

- `spectral_joint_mixed.mp3` frame 91 granule 0, mixed long sfb 0:
  ch0 energy `0.00127403127463`, ch1 energy `0.00720700919823`
  (joint-stereo intensity restoration gives clearly different L/R).
- `spectral_mixed_windows.mp3` frame 21 granule 0, mixed short sfb 3,
  windows 0/1/2: `4.32281680904e-07`, `2.70176050565e-08`,
  `1.68860031603e-09` (three real, separated short windows).
