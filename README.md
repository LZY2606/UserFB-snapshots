<h1 align="center">
  <br>
  Pion Interceptor
  <br>
</h1>
<h4 align="center">RTP and RTCP processors for building real time communications</h4>
<p align="center">
  <a href="https://pion.ly"><img src="https://img.shields.io/badge/pion-interceptor-gray.svg?longCache=true&colorB=brightgreen" alt="Pion Interceptor"></a>
  <a href="https://discord.gg/PngbdqpFbt"><img src="https://img.shields.io/badge/join-us%20on%20discord-gray.svg?longCache=true&logo=discord&colorB=brightblue" alt="join us on Discord"></a> <a href="https://bsky.app/profile/pion.ly"><img src="https://img.shields.io/badge/follow-us%20on%20bluesky-gray.svg?longCache=true&logo=bluesky&colorB=brightblue" alt="Follow us on Bluesky"></a>
  <br>
  <img alt="GitHub Workflow Status" src="https://img.shields.io/github/actions/workflow/status/pion/interceptor/test.yaml">
  <a href="https://pkg.go.dev/github.com/pion/interceptor"><img src="https://pkg.go.dev/badge/github.com/pion/interceptor.svg" alt="Go Reference"></a>
  <a href="https://codecov.io/gh/pion/interceptor"><img src="https://codecov.io/gh/pion/interceptor/branch/master/graph/badge.svg" alt="Coverage Status"></a>
  <a href="https://goreportcard.com/report/github.com/pion/interceptor"><img src="https://goreportcard.com/badge/github.com/pion/interceptor" alt="Go Report Card"></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/License-MIT-yellow.svg" alt="License: MIT"></a>
</p>
<br>

Interceptor is a framework for building RTP/RTCP communication software. This framework defines
a interface that each interceptor must satisfy. These interceptors are then run sequentially. We
also then provide common interceptors that will be useful for building RTC software.

This package was built for [pion/webrtc](https://github.com/pion/webrtc), but we designed it to be consumable
by anyone. With the following tenets in mind.

* Useful defaults. Each interceptor will be configured to give you a good default experience.
* Unblock unique use cases. New use cases are what is driving WebRTC, we want to empower them.
* Encourage modification. Add your own interceptors without forking. Mixing with the ones we provide.
* Empower learning. This code base should be useful to read and learn even if you aren't using Pion.

### Current Interceptors
* [NACK Generator/Responder](https://github.com/pion/interceptor/tree/master/pkg/nack)
* [Sender and Receiver Reports](https://github.com/pion/interceptor/tree/master/pkg/report)
* [Transport Wide Congestion Control Feedback](https://github.com/pion/interceptor/tree/master/pkg/twcc)
* [RTCP Feedback for Congestion Control](https://github.com/pion/interceptor/tree/master/pkg/rfc8888) as defined by [RFC 8888](https://datatracker.ietf.org/doc/html/rfc8888).
* [JitterBuffer](https://github.com/pion/interceptor/tree/master/pkg/jitterbuffer) Re-order packets and wait for arrival on the remote/inbound RTP path.
* [Packet Dump](https://github.com/pion/interceptor/tree/master/pkg/packetdump)
* [Google Congestion Control](https://github.com/pion/interceptor/tree/master/pkg/gcc)
* [Stats](https://github.com/pion/interceptor/tree/master/pkg/stats) A [webrtc-stats](https://www.w3.org/TR/webrtc-stats/) compliant statistics generation
* [Interval PLI](https://github.com/pion/interceptor/tree/master/pkg/intervalpli) Generate PLI on a interval. Useful when no decoder is available.
* [FlexFec](https://github.com/pion/interceptor/tree/master/pkg/flexfec) – [FlexFEC-03](https://datatracker.ietf.org/doc/html/draft-ietf-payload-flexible-fec-scheme-03) encoder implementation

### Planned Interceptors
* Bandwidth Estimation
  - [NADA](https://tools.ietf.org/html/rfc8698)

### Interceptor Public API
The public interface is defined in [interceptor.go](https://github.com/pion/interceptor/blob/master/interceptor.go).
The methods you need to satisy are broken up into 4 groups.

* `BindRTCPWriter` and `BindRTCPReader` allow you to inspect/modify RTCP traffic.
* `BindLocalStream` and `BindRemoteStream` notify you of a new SSRC stream and allow you to inspect/modify.
* `UnbindLocalStream` and `UnbindRemoteStream` notify you when a SSRC stream has been removed
* `Close` called when the interceptor is closed.

Interceptors also pass Attributes between each other. These are a collection of key/value pairs and are useful for storing metadata
or caching.

[noop.go](https://github.com/pion/interceptor/blob/master/noop.go) is an interceptor that satisfies this interface, but does nothing.
You can embed this interceptor as a starting point so you only need to define exactly what you need.

[chain.go]( https://github.com/pion/interceptor/blob/master/chain.go) is used to combine multiple interceptors into one. They are called
sequentially as the packet moves through them.

### Examples
The [examples](https://github.com/pion/interceptor/blob/master/examples) directory provides some basic examples. If you need more please file an issue!
You should also look in [pion/webrtc](https://github.com/pion/webrtc) for real world examples.

### Padding probe clusters in `pkg/gcc`

`SendSideBWE` can run a one-shot **padding probe cluster** on a reserved,
application-owned RTP stream. When the real audio/video streams are not dense
enough to produce frequent transport-wide feedback, a cluster sends 4–64 small
RTP packets that carry only the TWCC header extension and RTP padding; the
decoded TWCC feedback produces one real transport-bandwidth sample. The probe
result is reported through `GetProbeResult` (and `GetStats()["probe"]`) and is
**not** automatically applied to the GCC target bitrate.

The probe stream is a normal RTP stream and **must be negotiated with the
receiver beforehand** (a dedicated SSRC and payload type in the SDP, with
transport-cc feedback enabled). Use an independent SSRC that never collides
with a media stream. `ProbeStreamConfig.ClockRate` is the RTP timestamp clock
rate in **ticks per second (Hz)** — for example `48000` for an audio clock or
`90000` for video; the probe timestamp is computed from the paired
`StartTime` local time base as
`StartTimestamp + floor((attemptTime-StartTime)*ClockRate/1e9)` and wrapped at
32 bits, without ever rewriting the media timelines. The TWCC extension ID
must be in `1..14`.

Media and probe egress are bound through the **same**
`twcc.HeaderExtensionInterceptor`, so both share one transport sequence
counter. Probe packets go through the configured `Pacer` via the optional
`ProbePacer` capability (the built-in `LeakyBucketPacer` and `NoOpPacer`
implement it); a custom pacer that only implements the original `Pacer`
interface makes `StartProbe` return `gcc.ErrProbePacerUnsupported`.

```go
package main

import (
	"log"
	"time"

	"github.com/pion/interceptor"
	"github.com/pion/interceptor/pkg/gcc"
	"github.com/pion/interceptor/pkg/twcc"
	"github.com/pion/rtcp"
	"github.com/pion/rtp"
)

const transportCCURI = "http://www.ietf.org/id/draft-holmer-rmcat-transport-wide-cc-extensions-01"

// rtpSink marshals RTP headers + payload and hands the wire bytes to the
// transport (a UDP conn, a pion track writer, ...).
type rtpSink struct {
	writeWire func([]byte) (int, error)
}

func (s *rtpSink) Write(h *rtp.Header, payload []byte, _ interceptor.Attributes) (int, error) {
	wire, err := (&rtp.Packet{Header: *h, Payload: payload}).Marshal()
	if err != nil {
		return 0, err
	}
	return s.writeWire(wire)
}

func main() {
	bwe, err := gcc.NewSendSideBWE(gcc.SendSideBWEPacer(gcc.NewLeakyBucketPacer(1_000_000)))
	if err != nil {
		panic(err)
	}
	defer bwe.Close()

	// One shared HeaderExtensionInterceptor for audio, video and probes.
	hei := &twcc.HeaderExtensionInterceptor{}

	// --- Local synthetic audio and video streams ---
	audioSink := &rtpSink{writeWire: func(b []byte) (int, error) { return 0, nil }} // your transport
	videoSink := &rtpSink{writeWire: func(b []byte) (int, error) { return 0, nil }}

	audioInfo := &interceptor.StreamInfo{
		SSRC: 1001, PayloadType: 111, ClockRate: 48000,
		RTPHeaderExtensions: []interceptor.RTPHeaderExtension{{URI: transportCCURI, ID: 1}},
	}
	videoInfo := &interceptor.StreamInfo{
		SSRC: 1002, PayloadType: 96, ClockRate: 90000,
		RTPHeaderExtensions: []interceptor.RTPHeaderExtension{{URI: transportCCURI, ID: 2}},
	}
	audioOut := hei.BindLocalStream(audioInfo, bwe.AddStream(audioInfo, audioSink))
	videoOut := hei.BindLocalStream(videoInfo, bwe.AddStream(videoInfo, videoSink))

	// Synthetic 20 ms audio frames (48 kHz clock -> 960 ticks/frame).
	go func() {
		ticker := time.NewTicker(20 * time.Millisecond)
		defer ticker.Stop()
		var seq uint16
		var ts uint32
		for range ticker.C {
			_, _ = audioOut.Write(&rtp.Header{
				Version: 2, PayloadType: audioInfo.PayloadType, SSRC: audioInfo.SSRC,
				SequenceNumber: seq, Timestamp: ts,
			}, make([]byte, 160), nil)
			seq++
			ts += 960 // ClockRate * frameDuration
		}
	}()

	// Synthetic 30 fps video frames (90 kHz clock -> 3000 ticks/frame).
	go func() {
		ticker := time.NewTicker(33 * time.Millisecond)
		defer ticker.Stop()
		var seq uint16
		var ts uint32
		for range ticker.C {
			_, _ = videoOut.Write(&rtp.Header{
				Version: 2, PayloadType: videoInfo.PayloadType, SSRC: videoInfo.SSRC,
				SequenceNumber: seq, Timestamp: ts,
			}, make([]byte, 1200), nil)
			seq++
			ts += 3000
		}
	}()

	// --- Reserved padding probe stream (negotiated out of band) ---
	probeSink := &rtpSink{writeWire: func(b []byte) (int, error) { return 0, nil }}
	base := time.Now()
	if err := bwe.EnableProbeStream(gcc.ProbeStreamConfig{
		SSRC:            2002, // independent, negotiated SSRC; must not match 1001/1002
		PayloadType:     126,  // reserved payload type negotiated in the SDP
		ClockRate:       48000, // Hz: RTP timestamp ticks per second
		StartSequence:   1000,
		StartTimestamp: 0,
		StartTime:       base,
		TWCCExtensionID: 3, // RFC 8285 one-byte extension ID, valid range 1..14
	}, hei, probeSink); err != nil {
		panic(err)
	}

	// Start one cluster. The first packet is sent immediately; adjacent
	// attempts are spaced by ceil(8*wireLength*1e9/targetBitrate) ns, where
	// wireLength == 20 + PaddingSize (the TWCC extension area is included in
	// the fixed 20 bytes).
	clusterID, err := bwe.StartProbe(gcc.ProbeStartConfig{
		TargetBitrate: 500_000,      // pacing target in bit/s
		PaddingSize:   200,          // RTP padding bytes per packet, 1..255
		PacketCount:   16,           // planned packets, 4..64
		Timeout:       2 * time.Second,
	})
	if err != nil {
		panic(err) // e.g. gcc.ErrProbeClusterActive or gcc.ErrProbePacerUnsupported
	}

	// Feed the actual TransportLayerCC RTCP packets from the receive path.
	// Probe acknowledgments are correlated with the active cluster and never
	// enter the media loss/delay control samples; other feedback is handled
	// as before.
	onRTCP := func(pkts []rtcp.Packet) {
		_ = bwe.WriteRTCP(pkts, nil)
	}
	_ = onRTCP

	// Read the latest finished result (status is success/canceled/timeout).
	go func() {
		ticker := time.NewTicker(100 * time.Millisecond)
		defer ticker.Stop()
		for range ticker.C {
			if res := bwe.GetProbeResult(); res != nil && res.ID == clusterID {
				log.Printf("probe cluster %d: status=%s attempted=%d sent=%d received=%d "+
					"send=%d bps receive=%d bps effective=%d bps",
					res.ID, res.Status, res.Attempted, res.SentPackets, res.ReceivedPackets,
					res.SendBitrate, res.ReceiveBitrate, res.Bitrate)
				return
			}
		}
	}()

	// An early cancel ends the cluster immediately and allows a new one:
	//   res, _ := bwe.CancelProbe()
	// and late reports for the old cluster are never attributed to the new.
}
```

For deterministic tests or clock-driven integrations, construct the estimator
with `gcc.SendSideBWEManualProbe()` (no background probe goroutine) and a
controlled clock via `gcc.SendSideBWEClock(now)`; then call
`bwe.TickProbe(now)` to run the same production scheduling step — the regular
media budget is serviced first, followed by at most one due probe packet.

### Roadmap
The library is used as a part of our WebRTC implementation. Please refer to that [roadmap](https://github.com/pion/webrtc/issues/9) to track our major milestones.

### Community
Pion has an active community on the [Discord](https://discord.gg/PngbdqpFbt).

Follow the [Pion Bluesky](https://bsky.app/profile/pion.ly) or [Pion Twitter](https://twitter.com/_pion) for project updates and important WebRTC news.

We are always looking to support **your projects**. Please reach out if you have something to build!
If you need commercial support or don't want to use public methods you can contact us at [team@pion.ly](mailto:team@pion.ly)

### Contributing
Check out the [contributing wiki](https://github.com/pion/webrtc/wiki/Contributing) to join the group of amazing people making this project possible

### License
MIT License - see [LICENSE](LICENSE) for full text
