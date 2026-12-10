# Tempo / beat-tracking validation harness

Standalone, external-library-free checks for the reworked beat tracker in
`src/tempo/beattracking.c`. Everything is synthesized in-process (click
tracks, plain drum loops, drum loops with eighth-note hi-hat subdivisions),
so no audio fixtures or third-party dependencies are needed.

Build and run everything with:

```
make -C validation check
```

## Targets

- `make acceptance` — the acceptance grid driven through the **public**
  `aubio_tempo` API:
  - tempos 70–135 BPM (9 evenly spaced values), 3 signal types;
  - configs 44.1k/512, 44.1k/256, 48k/512, 22.05k/256, 96k/512 (plus the two
    fine-hop configs for accuracy);
  - checks BPM error after 15 s (<= 0.4 %), p5–p95 beat-offset width
    (<= 20 ms), beat count in (15 s, 30 s] (within 2 of the true count), and
    cross-config reading spread (<= 0.4 %).
- `make cpu` — internal aubio CPU time for 44.1k/64 and 48k/128, comparing
  the current implementation against the git-HEAD beattracking built into an
  otherwise identical library. The new internal time must be below 0.4x the
  old one.
- `make edge` — degenerate window sizes, direct `new_aubio_beattracking`
  usage and output-bounds, silence-then-click locking, and zero-state
  getters.
- `make wrongparams` — the public parameter-validation and setter/getter
  contract.

The old baseline is pulled automatically with
`git show HEAD:src/tempo/beattracking.c`; only `beattracking.o` is swapped,
so the CPU comparison isolates the change under test.
