// SPDX-FileCopyrightText: 2026 The Pion community <https://pion.ly>
// SPDX-License-Identifier: MIT

package stats

import (
	"testing"
	"time"

	"github.com/pion/interceptor"
	"github.com/pion/logging"
	"github.com/pion/rtp"
)

func benchPacket(withExt bool) *rtp.Packet {
	pkt := &rtp.Packet{Header: rtp.Header{
		Version:        2,
		PayloadType:    111,
		SequenceNumber: 1,
		Timestamp:      12345,
		SSRC:           42,
	}, Payload: make([]byte, 160)}
	if withExt {
		if err := pkt.Header.SetExtension(3, []byte{0x01, 0x02, 0x03}); err != nil {
			panic(err)
		}
	}
	return pkt
}

func BenchmarkIncomingRTPAllocations(b *testing.B) {
	for _, withExt := range []bool{false, true} {
		name := "noext"
		if withExt {
			name = "withext"
		}
		b.Run(name, func(b *testing.B) {
			f, err := NewInterceptor(WithLoggerFactory(logging.NewDefaultLoggerFactory()))
			if err != nil {
				b.Fatal(err)
			}
			i, err := f.NewInterceptor("")
			if err != nil {
				b.Fatal(err)
			}
			b.Cleanup(func() {
				if err := i.Close(); err != nil {
					b.Fatal(err)
				}
			})

			raw, err := benchPacket(withExt).Marshal()
			if err != nil {
				b.Fatal(err)
			}

			reader := i.BindRemoteStream(&interceptor.StreamInfo{SSRC: 42, ClockRate: 48000}, interceptor.RTPReaderFunc(
				func(buf []byte, _ interceptor.Attributes) (int, interceptor.Attributes, error) {
					return copy(buf, raw), nil, nil
				},
			))
			rbuf := make([]byte, len(raw))
			if _, _, err := reader.Read(rbuf, nil); err != nil {
				b.Fatal(err)
			}

			b.ReportAllocs()
			b.ResetTimer()
			for n := 0; n < b.N; n++ {
				if _, _, err := reader.Read(rbuf, nil); err != nil {
					b.Fatal(err)
				}
			}
		})
	}
}

func BenchmarkRecorderQueueIncomingRTP(b *testing.B) {
	for _, withExt := range []bool{false, true} {
		name := "noext"
		if withExt {
			name = "withext"
		}
		b.Run(name, func(b *testing.B) {
			r := newRecorder(42, 48000, logging.NewDefaultLoggerFactory())
			r.Start()
			b.Cleanup(r.Stop)
			raw, err := benchPacket(withExt).Marshal()
			if err != nil {
				b.Fatal(err)
			}
			r.QueueIncomingRTP(time.Now(), raw, nil)
			b.ReportAllocs()
			b.ResetTimer()
			for n := 0; n < b.N; n++ {
				r.QueueIncomingRTP(time.Now(), raw, nil)
			}
		})
	}
}
