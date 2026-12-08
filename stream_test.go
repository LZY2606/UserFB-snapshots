package dns

import (
	"encoding/binary"
	"fmt"
	"strings"
	"testing"
)

// transferStream returns a DNS over TCP stream with msgs zone transfer style
// messages of about size octets each, packed with name compression.
func transferStream(tb testing.TB, msgs, size int) []byte {
	var stream []byte
	n := 0
	for i := 0; i < msgs; i++ {
		m := new(Msg)
		m.SetQuestion("example.org.", TypeAXFR)
		m.Response, m.Authoritative = true, true
		m.Compress = true
		for m.Len() < size {
			host := fmt.Sprintf("host%d.dept%d.example.org.", n, n%17)
			for _, s := range []string{
				host + " 3600 IN A 192.0.2." + fmt.Sprint(n%250+1),
				host + " 3600 IN AAAA 2001:db8::" + fmt.Sprintf("%x", n+1),
				host + " 3600 IN MX 10 mail" + fmt.Sprint(n%5) + ".example.org.",
				fmt.Sprintf("_sip._tcp.%s 3600 IN SRV 0 5 5060 %s", host, host),
				host + ` 3600 IN TXT "v=spf1 include:example.org ~all" "owner ` + fmt.Sprint(n) + `"`,
			} {
				rr, err := NewRR(s)
				if err != nil {
					tb.Fatal(err)
				}
				m.Answer = append(m.Answer, rr)
			}
			n++
		}
		buf, err := m.Pack()
		if err != nil {
			tb.Fatal(err)
		}
		stream = binary.BigEndian.AppendUint16(stream, uint16(len(buf)))
		stream = append(stream, buf...)
	}
	return stream
}

func decodeInChunks(stream []byte, chunk int) []string {
	d := NewStreamDecoder()
	var out []string
	for len(stream) > 0 {
		k := min(chunk, len(stream))
		d.Write(stream[:k])
		stream = stream[k:]
		for {
			ev, ok := d.Next()
			if !ok {
				break
			}
			switch ev.Kind {
			case StreamHeader:
				out = append(out, ev.Hdr.String())
			case StreamQuestion:
				out = append(out, ev.Question.String())
			case StreamRR:
				out = append(out, fmt.Sprint(ev.Section, " ", ev.RR))
			case StreamEnd:
				out = append(out, fmt.Sprint("end ", ev.Err != nil))
			}
		}
	}
	return out
}

func TestStreamDecoderChunking(t *testing.T) {
	stream := transferStream(t, 3, 2000)
	want := decodeInChunks(stream, len(stream))
	if got := strings.Count(strings.Join(want, "\n"), "end false"); got != 3 {
		t.Fatalf("expected 3 messages, got %d", got)
	}
	for _, chunk := range []int{1, 2, 3, 7, 64, 511} {
		got := decodeInChunks(stream, chunk)
		if strings.Join(got, "\n") != strings.Join(want, "\n") {
			t.Fatalf("chunk %d: events differ from a single write", chunk)
		}
	}
}

func BenchmarkStreamDecoder(b *testing.B) {
	stream := transferStream(b, 6, 30000)
	for _, chunk := range []int{len(stream), 4096, 512, 64} {
		name := fmt.Sprintf("chunk=%d", chunk)
		if chunk == len(stream) {
			name = "chunk=all"
		}
		b.Run(name, func(b *testing.B) {
			b.SetBytes(int64(len(stream)))
			for b.Loop() {
				decodeInChunks(stream, chunk)
			}
		})
	}
}
