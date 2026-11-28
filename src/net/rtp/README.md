# GoRTP

GoRTP is an RTP/RTCP (RFC 3550) implementation in Go. In addition to the normal
socket-based transports it supports a manually advanced, in-memory media send
queue ("pacing"): media packets are replayed through any `TransportWrite`,
including a plain in-memory transport, without opening a socket and without
starting a timer or a background goroutine.

## In-memory paced sending

Configure an output stream for pacing, enqueue media packets with
`QueuePaced`, and drive the media clock yourself with `PumpPaced`. Each call to
`PumpPaced` sends every queued packet whose deadline is not later than the `now`
you pass in, so a late pump simply catches up in one go. The queue keeps
independent copies of the packets, so the caller may reuse or free them
immediately.

The example below uses only the standard library plus the in-memory transport
defined in the same file.

```go
package main

import (
	"fmt"
	"net"
	"time"

	rtp "github.com/wernerd/GoRTP/src/net/rtp/v2"
)

// memoryTransport is a TransportWrite/TransportRecv that records RTP bytes in
// memory. It never opens a socket and never starts a goroutine.
type memoryTransport struct {
	wire map[int][][]byte // data port -> raw RTP packets
}

func newMemoryTransport() *memoryTransport {
	return &memoryTransport{wire: make(map[int][][]byte)}
}

func (m *memoryTransport) WriteDataTo(rp *rtp.DataPacket, addr *rtp.Address) (int, error) {
	m.wire[addr.DataPort] = append(m.wire[addr.DataPort],
		append([]byte(nil), rp.Buffer()[:rp.InUse()]...))
	return rp.InUse(), nil
}
func (m *memoryTransport) WriteCtrlTo(*rtp.CtrlPacket, *rtp.Address) (int, error) { return 0, nil }
func (m *memoryTransport) SetToLower(rtp.TransportWrite)                          {}
func (m *memoryTransport) CloseWrite()                                             {}
func (m *memoryTransport) ListenOnTransports() error                               { return nil }
func (m *memoryTransport) OnRecvData(*rtp.DataPacket) bool                         { return true }
func (m *memoryTransport) OnRecvCtrl(*rtp.CtrlPacket) bool                         { return true }
func (m *memoryTransport) SetCallUpper(rtp.TransportRecv)                          {}
func (m *memoryTransport) CloseRecv()                                              {}
func (m *memoryTransport) SetEndChannel(rtp.TransportEnd)                          {}

func main() {
	tp := newMemoryTransport()
	session := rtp.NewSession(tp, tp)

	own := &rtp.Address{IPAddr: net.IPv4(127, 0, 0, 1), DataPort: 9000, CtrlPort: 9001}
	streamIndex, streamErr := session.NewSsrcStreamOut(own, 0x01020304, 1000)
	if streamErr != "" {
		panic(streamErr)
	}
	session.SsrcStreamOutForIndex(streamIndex).SetPayloadType(0) // PCMU, 8000 Hz

	if _, err := session.AddRemote(&rtp.Address{
		IPAddr:   net.IPv4(127, 0, 0, 1),
		DataPort: 8000,
		CtrlPort: 8001,
	}); err != nil {
		panic(err)
	}

	const clockRate = 8000
	baseTime := time.Unix(1_000_000, 0)
	const baseTimestamp uint32 = 16000

	// Up to 32 queued packets; reconfiguration is only allowed once the queue
	// is empty again.
	if err := session.ConfigurePacing(streamIndex, clockRate, baseTimestamp, baseTime, 32); err != nil {
		panic(err)
	}

	// Enqueue four 20 ms audio frames (160 samples each at 8000 Hz). The queue
	// stores its own copies, so reusing rp is safe.
	for frame := 0; frame < 4; frame++ {
		rp := session.NewDataPacketForStream(streamIndex, 0)
		// Set the absolute RTP timestamp: NewDataPacketForStream adds the
		// stream's random initial stamp, and pacing maps the absolute value.
		rp.SetTimestamp(baseTimestamp + uint32(frame*160))
		rp.SetPayload([]byte{byte(frame), byte(frame + 1), byte(frame + 2)})
		if err := session.QueuePaced(streamIndex, rp); err != nil {
			panic(err)
		}
		rp.FreePacket()
	}

	// A pump at baseTime sends only the first frame; the rest are still future.
	retired, err := session.PumpPaced(baseTime)
	if err != nil {
		panic(err)
	}
	fmt.Println("retired at baseTime:", retired) // 1

	// A late pump catches up the remaining three frames in deadline order,
	// without sleeping and without moving the configured anchors.
	retired, err = session.PumpPaced(baseTime.Add(time.Second))
	if err != nil {
		panic(err)
	}
	fmt.Println("retired after the late pump:", retired) // 3
	fmt.Println("packets on the wire:", len(tp.wire[8000]))

	// Tear down the pacing configuration; send statistics are left intact.
	session.CancelPaced(streamIndex)
}
```

### Pacing API

- `ConfigurePacing(streamIndex, clockRate, baseTimestamp, baseTime, capacity)`
  enables the queue for an existing, active output stream. `clockRate` must be
  positive and `capacity` between 1 and 256. Reconfiguration is rejected while
  packets are queued, and a failed configuration has no side effects.
- `QueuePaced(streamIndex, packet)` enqueues an independent copy. The packet
  deadline is `baseTime + int32(timestamp-baseTimestamp) * second / clockRate`.
  Negative media offsets, backwards timestamps, non-advancing 16-bit sequence
  numbers, SSRC mismatches, freed or wrong-version packets and a full queue are
  rejected without advancing the accepted anchors.
- `PumpPaced(now)` sends all due packets, arbitrating streams by head deadline
  (ties to the lower stream index) and preserving enqueue order within a stream.
  Destinations are frozen per packet when it starts, failures and short writes
  are retried on later pumps, and removed remotes count as canceled. It returns
  the number of logical packets retired and the first error encountered.
- `CancelPaced(streamIndex)` drops the queued copies and removes the
  configuration without changing already recorded send statistics. Closing a
  stream or the whole session releases queued copies as well.
