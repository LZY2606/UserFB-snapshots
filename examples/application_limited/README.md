<!-- SPDX-FileCopyrightText: 2026 The Pion community <https://pion.ly> -->
<!-- SPDX-License-Identifier: MIT -->

# Application-limited SendSideBWE example

This example demonstrates the explicit application-limited phase added to
[`pkg/gcc`](../../pkg/gcc/send_side_bwe.go).

When an application lowers the media it hands to the estimator — for example
the encoder reduces its frame rate, lowers resolution, or pauses — the
smaller send rate must **not** be interpreted by GCC as evidence that the
network can carry a higher send target. `SendSideBWE` therefore gains an
explicit phase API:

```go
bwe, _ := gcc.NewSendSideBWE(
    gcc.SendSideBWEPacer(gcc.NewNoOpPacer()),
    gcc.SendSideBWENow(clock.Now), // optional deterministic clock
)

// Default is false (unrestricted phase, epoch 0).
bwe.ApplicationLimited() // false

// Only a real value change establishes a new phase; setting the same value
// again is a no-op. After Close, SetApplicationLimited returns
// gcc.ErrSendSideBWEClosed.
if err := bwe.SetApplicationLimited(true); err != nil {
    // ...
}
bwe.ApplicationLimited() // true
```

## What the example does

`main.go` is self-contained and uses only the vendored dependencies:

1. Creates a `SendSideBWE` with the `NoOpPacer` and a manual clock.
2. Sends synthetic RTP packets (real `rtp.Header` + payload, each carrying a
   TWCC transport sequence extension) through the writer returned by
   `AddStream`; an in-memory writer counts packets and bytes and returns the
   real on-wire length.
3. Builds real TWCC RTCP feedback, round-trips it through
   `rtcp.Packet.Marshal` / `rtcp.Unmarshal`, and feeds it with `WriteRTCP`.
4. Runs an unrestricted batch (the target grows from the 10 kbit/s default to
   10800 bit/s in the deterministic recipe), toggles the limited phase and
   runs a second batch, then closes the estimator and checks the closed-state
   error contract.
5. Runs a second estimator that starts **directly** in the limited phase with
   the same growth recipe and verifies its target stays at/below the initial
   10000 bit/s.

Successful output looks like:

```text
walkthrough phase=unrestricted packets=32 wireBytes=3840 targetBitrate=10800 state=increase
walkthrough phase=application-limited packets=64 wireBytes=7680 targetBitrate=10800
limited-from-start packets=48 wireBytes=5760 targetBitrate=10000 (initial=10000)
APPLICATION_LIMITED_EXAMPLE_OK
```

## Run it

From the repository root (offline, using the vendored dependencies):

```bash
go run -mod=vendor ./examples/application_limited
```

The acceptance harness runs it as part of:

```bash
bash task_support/run.sh target
```

## Semantics implemented by the library

- Packet phase attribution is snapshotted immediately before the wrapped
  underlying writer starts; the send history is committed only after the writer
  returns `nil` and the exact header-plus-payload wire length. Failed or
  short writes never become feedbackable samples. A state switch performed
  from inside a writer callback cannot move the in-flight packet to another
  phase.
- The phase travels with every `cc.Acknowledgment` through both TWCC and
  RFC 8888 feedback mapping (the `internal/cc.FeedbackAdapter` send history),
  arrival groups (phase-homogeneous groups; no cross-phase arrival
  differences), the phase-homogeneous throughput window and every
  `DelayStats`/`LossStats` update. Late, duplicated, overlapping or
  wrap-around feedback is labeled with the phase recorded at send time.
- Each sent packet contributes at most one loss sample (claimed on its first
  feedback observation) and at most one delay sample (once received); a
  packet first reported lost and later recovered enters loss once and delay
  once, never loss again. Claim state is bounded by the existing send-history
  LRU; unsent sequences produce no samples.
- Candidates produced by limited-phase samples may only hold or lower their
  targets; overload- and loss-driven decreases still execute. The existing
  candidate merge (`min(delay, loss)`), pacer and bitrate-callback behavior
  is unchanged. After the limitation is cleared, new-phase normal samples can
  grow again; late old-phase samples keep their original attribution.
- `gcc.SendSideBWENow(func() time.Time) Option` injects the single clock
  source used by send/feedback entry points and the loss and rate
  controllers; passing `nil` returns `gcc.ErrSendSideBWENowNil`.

The deterministic behavioral coverage lives in
[`pkg/gcc/task_application_test.go`](../../pkg/gcc/task_application_test.go)
(`TestApplicationAttribution`, `TestApplicationControl`,
`TestApplicationLifecycle`), including `-race` runs via
`task_support/run.sh target`.
