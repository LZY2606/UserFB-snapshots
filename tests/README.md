# Nuked OPN2 timer / CSM micro-cycle regression

Independent timing regression for the YM3438/YM2612 timers and CSM auto key-on.
The shipped library (`ym3438.c`, `ym3438.h`) is not modified and gains no new
callback or layout-visible behaviour; everything here lives under `tests/`.

## Run

```
make            # full gate: timing suite + original baseline + fault injection
make check      # normal timing suite only (must pass)
make baseline   # the pre-existing task_support/baseline.c smoke test
make mutation   # three injected faults, each must fail on a named assertion
make clean
```

## Files

- `opn2_refmodel.h` — independent datasheet-style event ledger. It re-derives the
  write-bus commit delay, Timer A 10-bit / Timer B 8-bit counters and 16-way
  divider, load-edge latch, overflow strobe, flag clear, IRQ combination and
  CSM gating from scratch. It includes only standard headers and never calls a
  production function; expected event times come from here, not from
  `ym3438.c`.
- `opn2_probe.h` — read-only observation hooks over public `ym3438_t` fields
  and the real entry points. No field is ever written through a hook.
- `test_opn2_timing.c` — drives the chip only through `OPN2_Reset`,
  `OPN2_Write`, `OPN2_Clock`, `OPN2_Read` and `OPN2_ReadIRQPin`. Ten scenarios
  couple the real chip to the ledger and compare every internal cycle.
- `mutate.c` — generates single-fault source copies of `ym3438.c` in the
  throwaway `build/` tree; each pattern must match exactly once or it aborts.

## Coverage

- Timer A shortest and near-longest 10-bit periods; first-change times of the
  counter, load latch, reload, overflow strobe, latched flag and IRQ pin, each
  correlated to the write or overflow that causes it.
- Period rewritten before any reload; high/low byte (`0x24`/`0x25`) updates;
  load/enable toggled around overflow; flag clear immediately adjacent to a
  fresh overflow (one clear, one re-set — nothing lost or doubled).
- Timer B 8-bit period and free-running 16-way sub-divider, including the
  phase-1 wrap/carry cycle.
- Status reads have no side effect: a per-clock read run is identical in
  counters, flags and audio to a run that never reads.
- The same register stream replayed in host batches of 1, 2, 3, 5 and 13
  writes is cycle-identical; a dropped overflow or doubled attack changes a
  counted strobe/gate.
- CSM: ledger-predicted per-operator gate micro-cycles are checked against the
  real pipeline's gate, phase-reset strobe and envelope attack state, plus
  AC-coupled physical L/R output. Manual key-on and CSM-off are boundaries; a
  channel-3 special-frequency + mode-switch run goes through the real pipeline.

A failure prints the first event deviation (tag, absolute internal cycle,
expected vs observed) and a replayable `W(port, value)` register sequence.

## Fault injection

Each variant must exit non-zero **and** print a `FAIL` line naming the violated
assertion — a timeout, crash or marker alone is rejected:

- `load_early` — Timer A load lock moved one cycle early → caught at `TA_EDGE_TIME`.
- `timerb_drop_carry` — one 16-way divider carry dropped → caught at `TB_SUBCARRY`.
- `csm_pulse_long` — `mode_kon_csm` held one extra cycle → caught at the
  per-cycle CSM coupling check.
