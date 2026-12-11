// SPDX-License-Identifier: MIT
// SPDX-FileCopyrightText: 2023 mochi-mqtt, mochi-co
// SPDX-FileContributor: mochi-co

// streamsplit records a short MQTT v5 client session and decodes it with
// packets.StreamDecoder, once as a single piece and again cut into pieces of
// various sizes, the way reads from a socket arrive. It reports whether every
// way of cutting the stream gives the same packets, and how many bytes the
// decoder allocated per byte of input.
package main

import (
	"bytes"
	"fmt"
	"log"
	"math/rand"
	"reflect"
	"runtime"

	"github.com/mochi-mqtt/server/v2/packets"
)

func session() []byte {
	var buf bytes.Buffer
	add := func(pk packets.Packet, enc func(*packets.Packet, *bytes.Buffer) error) {
		pk.ProtocolVersion = 5
		if err := enc(&pk, &buf); err != nil {
			log.Fatal(err)
		}
	}

	add(packets.Packet{
		FixedHeader: packets.FixedHeader{Type: packets.Connect},
		Connect: packets.ConnectParams{
			ProtocolName:     []byte("MQTT"),
			Clean:            true,
			Keepalive:        30,
			ClientIdentifier: "streamsplit",
		},
		Properties: packets.Properties{SessionExpiryInterval: 120, SessionExpiryIntervalFlag: true},
	}, (*packets.Packet).ConnectEncode)

	add(packets.Packet{
		FixedHeader: packets.FixedHeader{Type: packets.Subscribe, Qos: 1},
		PacketID:    1,
		Filters:     packets.Subscriptions{{Filter: "cmd/+/set", Qos: 1}, {Filter: "cfg/#"}},
	}, (*packets.Packet).SubscribeEncode)

	r := rand.New(rand.NewSource(1))
	for i, size := range []int{12, 0, 300, 16400, 90000, 40, 200000, 7, 70000, 1200} {
		payload := make([]byte, size)
		r.Read(payload)
		qos := byte(i % 2)
		pk := packets.Packet{
			FixedHeader: packets.FixedHeader{Type: packets.Publish, Qos: qos},
			TopicName:   fmt.Sprintf("site/%d/telemetry", i),
			Payload:     payload,
			Properties:  packets.Properties{ContentType: "application/octet-stream", User: []packets.UserProperty{{Key: "seq", Val: fmt.Sprint(i)}}},
		}
		if qos > 0 {
			pk.PacketID = uint16(10 + i)
		}
		add(pk, (*packets.Packet).PublishEncode)
		add(packets.Packet{FixedHeader: packets.FixedHeader{Type: packets.Pingreq}}, (*packets.Packet).PingreqEncode)
	}

	return buf.Bytes()
}

// decode feeds stream to a new decoder in pieces whose sizes come from next.
func decode(stream []byte, next func() int) ([]packets.Packet, error) {
	d := new(packets.StreamDecoder)
	scratch := make([]byte, len(stream))
	var out []packets.Packet
	for off := 0; off < len(stream); {
		n := min(next(), len(stream)-off)
		chunk := scratch[:n]
		copy(chunk, stream[off:])
		pks, err := d.Feed(chunk)
		out = append(out, pks...)
		if err != nil {
			return out, fmt.Errorf("after %d bytes: %w", off+n, err)
		}
		off += n
	}
	return out, nil
}

func main() {
	stream := session()
	fmt.Printf("session: %d bytes\n", len(stream))

	whole, err := decode(stream, func() int { return len(stream) })
	fmt.Printf("%-12s %3d packets  err=%v\n", "whole", len(whole), err)

	modes := []struct {
		name string
		next func() int
	}{
		{"1 byte", func() int { return 1 }},
		{"3 bytes", func() int { return 3 }},
		{"1460 bytes", func() int { return 1460 }},
	}
	for s := int64(1); s <= 4; s++ {
		r := rand.New(rand.NewSource(s))
		modes = append(modes, struct {
			name string
			next func() int
		}{fmt.Sprintf("random #%d", s), func() int { return 1 + r.Intn(16) }})
	}

	for _, m := range modes {
		runtime.GC()
		var a, b runtime.MemStats
		runtime.ReadMemStats(&a)
		got, err := decode(stream, m.next)
		runtime.ReadMemStats(&b)

		same := len(got) == len(whole)
		first := -1
		for i := 0; i < len(got) && i < len(whole); i++ {
			if !reflect.DeepEqual(got[i], whole[i]) {
				same, first = false, i
				break
			}
		}
		alloc := float64(b.TotalAlloc-a.TotalAlloc-uint64(len(stream))) / float64(len(stream))
		fmt.Printf("%-12s %3d packets  same-as-whole=%-5v first-diff=%-3d alloc=%.2f B/B  err=%v\n",
			m.name, len(got), same, first, alloc, err)
	}
}
