# In-place RTSP transport reconfiguration

This fork adds an opt-in ability for an **already SETUP, already playing (or
paused) track** to renegotiate its transport on the same RTSP control
connection — UDP `client_port` pair ↔ RTP/AVP/TCP `interleaved` channel pair
— without the historical `PAUSE → deleteStream → getStreamParameters`
delete-and-recreate cycle.

The media source, `RTPSink` and `RTCPInstance` (and therefore the SSRC, the
RTP sequence number, the RTP timestamp clock and the RTCP sender statistics)
are kept for the lifetime of the `StreamState`; only the destination wiring
is swapped.

## Enabling it

```cpp
#include "RTSPServer.hh"

RTSPServer* server = RTSPServer::createNew(env, Port(554), authDB, reclamationSeconds);
server->enableTransportReconfiguration(True);   // default is False
```

Call this **before the server starts accepting clients** (immediately after
`createNew` is fine).  The flag is a simple server-wide boolean; when it is
`False` (the default) every repeat `SETUP` follows the original upstream
behavior exactly.

The production implementation lives in:

- `liveMedia/include/TransportReconfiguration.hh`
- `liveMedia/TransportReconfiguration.cpp` — strict transport parsing plus the
  `OnDemandServerMediaSubsession` / `StreamState` destination swap engine
  (added to `liveMedia/Makefile.tail`'s `SESSION_OBJS`).
- `liveMedia/RTSPServer.cpp` / `liveMedia/include/RTSPServer.hh` — the
  `enableTransportReconfiguration(Boolean)` API and the repeat-`SETUP` hook
  (`RTSPServer::RTSPClientSession::handleReconfigurationSETUP`).

## Wire contract for the re-negotiation SETUP

The again-SETUP path accepts exactly two complete, well-formed shapes:

1. **Plain unicast UDP**
   ```
   Transport: RTP/AVP;unicast;client_port=<rtpPort>-<rtcpPort>
   ```
   - both ports are present, nonzero 16-bit integers and different;
   - the response keeps the same `Session:` id and reports the (unchanged)
     server `server_port=...` plus the new `client_port=...`.

2. **Explicit RTP-over-TCP interleaved**
   ```
   Transport: RTP/AVP/TCP;unicast;interleaved=<rtpChannel>-<rtcpChannel>
   ```
   - both channels are present, integers in `0..255` and different;
   - the pair must not collide with channels already used by **other tracks**
     established on the same control connection (the track's own previous
     channels are replaced, so re-SETUP with the identical pair is accepted
     and does not duplicate destinations or RR callbacks);
   - the response carries the new `interleaved=...` pair and the same Session.

Any invalid parameter, incomplete pair, equal/zero ports, equal/out-of-range
channels, channel conflict, unknown transport token (e.g. `RTP/SAVP`,
`RAW/RAW/UDP`, `MP2T/H2221/UDP`) or a `multicast` request is rejected with
**`461 Unsupported Transport`**.  The existing transport, destination and
RR handler keep working untouched after a 461.

On success the new `Transport:` header is written to the response, the
Session id is unchanged, and:

- a **playing** track keeps reading the source and immediately sends RTP/RTCP
  to the new destination; the old Groupsock destination / TCP stream socket
  / specific RTCP RR handler is removed, so the old destination receives no
  further media or periodic RTCP and old RR packets no longer renew the
  session liveness;
- a **paused** track stays silent (the sink is not restarted); the next
  `PLAY` resumes on the new destination.  The re-SETUP itself never implies
  an immediate PLAY;
- the RTCP RR handler is re-registered under the new key (UDP address/port or
  the TCP `(socket, channel)` hack key used by `RTCPInstance`), so arriving
  RR packets drive the original liveness handling;
- the server's `fTCPStreamingDatabase` socket/track registry
  (`noteTCPStreamingOnSocket` / `unnoteTCPStreamingOnSocket`) is updated to
  the new mode, which is what makes control-connection disconnect cleanup
  (`stopTCPStreamingOnSocket`) and final `TEARDOWN` remove the right
  channels/callbacks.

Repeated `UDP → TCP → UDP`, changing TCP channel ids, identical-param
re-SETUP, track `TEARDOWN` and control-connection close are all covered by the
automated suite.

## Scope and limitations

By design the opt-in path is deliberately narrow:

- It extends only the ordinary **plaintext, unicast
  `OnDemandServerMediaSubsession`** (including its subclasses such as the
  test subsession used below).  Other `ServerMediaSubsession` types fall back
  to the legacy path.
- It runs **only on the original RTSP control connection**
  (`fClientOutputSocket == fClientInputSocket`, not TLS).  RTSP-over-HTTP
  tunneling (separate GET/POST sockets), RTSP-over-TLS/HTTPS and SRTP keep
  the original delete-and-recreate behavior.
- It does **not** migrate a session to a different TCP connection
  (cross-connection migration is out of scope); a repeat SETUP whose existing
  TCP destination lives on another socket uses the legacy path.
- Only `RTP/AVP` UDP port pairs and `RTP/AVP/TCP` interleaved pairs are
  negotiated.  Raw UDP, MPEG-2 over UDP, multicast and SRTP/SAVP are not
  part of the swap.
- The server-side RTP/RTCP port pair (the `StreamState` Groupsocks) is not
  renumbered on a UDP↔UDP switch; only the *client* destination ports change.
  TCP always uses the control socket already owned by the RTSP connection.
- `reuseFirstSource=True` is supported: the swap updates only the requesting
  client session's `Destinations` record and wiring; the shared
  `StreamState`, source, sink and RTCP instance and every othersubscriber's
  destination are untouched (the `isolation` test asserts this with two
  concurrent subscribers).
- Authentication is unchanged: the repeat SETUP is processed through the
  normal command path; no new auth bypass is introduced.

## Automated tests

`task_tests/transport_switch.cpp` is registered through
`task_support/check.h`'s `task_cases` and driven by `task_support/driver.c`.
It spins up a real in-process `RTSPServer` on loopback, drives it with raw
RTSP requests and real UDP/TCP packets, and uses a frame-advanceable test
source (one deterministic 20 ms PCMA frame per release) so completion is
signaled by actually receiving packets/responses — no `sleep`-based
synchronization.

Run the whole required gate (rebuilds the production objects, compiles the
suite and the baseline, then executes all cases):

```bash
bash task_support/run.sh target
```

The driver prints one `CASE ... checks=...` line per case, a
`GROUP <migration|isolation|lifecycle> cases=... checks=... COMPLETE` line
for each group and a final `TARGET_COMPLETE cases=...` line; `run.sh` greps
for all three group markers and the target marker and fails otherwise.

The seven cases are:

- `migration/udp_tcp_udp_continuity_and_rr_migration` — four frames per leg,
  SSRC/sequence/timestamp/payload-index continuity across UDP→TCP→UDP,
  same-object sink/RTCP checks, RTCP SR sender packet-count accumulation
  (4 → 8) on the kept RTCPInstance, old-destination silence, and RR-handler
  migration proven through the session liveness token for both the old and
  new keys.
- `isolation/two_tracks_...` — two tracks on one connection with independent
  UDP ports / TCP channels, separate SSRCs, channel-conflict 461 and
  continued service on the established channels.
- `isolation/reuse_first_source_...` — two subscribers sharing one source;
  reconfiguring subscriber A does not rebuild the source/sink and subscriber
  B keeps receiving uninterrupted; tearing B down leaves A alive.
- `lifecycle/pause_switch_repeat_channel_change_teardown` — switch while
  PAUSED stays silent, PLAY resumes on the new transport with continuity,
  identical re-SETUP adds no duplicates, TCP channel change 0-1 → 4-5 moves
  frames to the new channels, TCP→UDP and aggregate TEARDOWN reclaim the
  session.
- `lifecycle/invalid_and_unknown_transport_returns_461_keeps_old` — eleven
  malformed/unknown/conflicting transports all yield 461 and the original UDP
  transport keeps delivering.
- `lifecycle/feature_disabled_keeps_legacy_delete_recreate` — with the flag
  off, a repeat SETUP rebuilds the live source/sink (creation counters grow)
  and a new PLAY is required.
- `lifecycle/control_connection_disconnect_cleans_channels` — after a
  UDP→TCP switch, closing the control connection without TEARDOWN reclaims
  the session and runs the TCP streaming cleanup.

The older `task_support/baseline.cpp` (run by both `run.sh baseline` and
`run.sh target`) still demonstrates the historical behavior: real PCMA
payload over interleaved framing and `source_creations=2` after a
delete-and-recreate repeat SETUP.

> Note on the agent sandbox used while developing this change: that sandbox
> denies `bind()`/`listen()` even on loopback (`EPERM`), so the end-to-end
> binaries cannot execute there (the suite stops at `w.server != NULL`).
> Compilation/linking of the library, the suite and the example all pass, and
> the strict transport parser has a standalone smoke test.  In an environment
> with local loopback binding permitted (or with
> `sandbox.network.allowLocalBinding: true` for the Claude Code sandbox),
> `bash task_support/run.sh target` runs the full assertions.

## Standalone example

`task_tests/transport_reconfiguration_example.cpp` is a small server that
streams synthetic PCMA on `rtsp://127.0.0.1:18554/pcma/track1` with the flag
enabled.  Build and run:

```bash
c++ -std=c++20 -DNO_OPENSSL=1 -I. \
  -IliveMedia/include -Igroupsock/include -IUsageEnvironment/include \
  -IBasicUsageEnvironment/include \
  task_tests/transport_reconfiguration_example.cpp \
  .task-build/liveMedia.a .task-build/groupsock.a \
  .task-build/BasicUsageEnvironment.a .task-build/UsageEnvironment.a \
  -o /tmp/treconfig_example
/tmp/treconfig_example
```

Then point any RTSP client (or craft the re-SETUP shown at the top of this
file) at the URL and exercise the UDP↔TCP re-negotiation.
