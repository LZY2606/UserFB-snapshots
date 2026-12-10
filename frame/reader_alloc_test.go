//go:build !race

package frame

import (
	"bytes"
	"math/rand"
	"runtime"
	"strconv"
	"strings"
	"testing"

	"github.com/stretchr/testify/require"
)

// segFixConsumerStream builds the traffic shape from the production report:
// a majority of consumer MESSAGE frames with seven or eight headers and a
// small content-length body, a minority of browser-style SEND frames without
// content-length carrying a several-kilobyte authorization header, and
// occasional bare-LF heartbeats.
func segFixConsumerStream(frames int) []byte {
	rng := rand.New(rand.NewSource(7))
	var b bytes.Buffer
	count := 0
	for i := 0; count < frames; i++ {
		if i%7 == 6 {
			// Browser client: SEND without content-length, big authorization.
			body := strings.Repeat(string(rune('a'+i%26)), 10+rng.Intn(200))
			b.WriteString("SEND\n" +
				"destination:/queue/orders\n" +
				"authorization:Bearer " + strings.Repeat("x", 1500+rng.Intn(2500)) + "\n" +
				"x-trace:web-" + strconv.Itoa(i) + "\n" +
				"\n" + body)
			b.WriteByte(nullByte)
		} else {
			body := strings.Repeat("p", 20+i%400)
			b.WriteString("MESSAGE\n" +
				"destination:/topic/prices." + strconv.Itoa(i%80) + "\n" +
				"message-id:ID\\cb-" + strconv.Itoa(i) + "\\c1\n" +
				"subscription:sub-" + strconv.Itoa(i%4) + "\n" +
				"ack:client\n" +
				"content-type:application/json\n" +
				"x-trace:trace-" + strconv.Itoa(i) + "\n" +
				"priority:" + strconv.Itoa(i%5) + "\n" +
				"content-length:" + strconv.Itoa(len(body)) + "\n" +
				"\n" + body)
			b.WriteByte(nullByte)
			count++
		}
		if i%5 == 4 {
			b.WriteByte(newline) // heartbeat
		}
	}
	return b.Bytes()
}

// TestReaderAllocationBudget enforces the GC target: with the default buffer
// and the mixed consumer stream, the average number of heap allocations per
// non-nil frame must be at most 8 (the previous implementation was ~44).
func TestSegFixAllocationBudget(t *testing.T) {
	data := segFixConsumerStream(3000)

	var before, after runtime.MemStats
	runtime.GC()
	runtime.ReadMemStats(&before)

	rd := NewReader(bytes.NewReader(data))
	n := 0
	for {
		f, err := rd.Read()
		if err != nil {
			break
		}
		if f != nil {
			n++
		}
	}

	runtime.ReadMemStats(&after)
	perFrame := float64(after.Mallocs-before.Mallocs) / float64(n)
	t.Logf("allocations per frame: %.2f over %d frames (%d mallocs)", perFrame, n, after.Mallocs-before.Mallocs)
	require.LessOrEqual(t, perFrame, 8.0)
}

// BenchmarkReaderConsumer parses the mixed consumer stream and reports
// allocations per full stream parse.
func BenchmarkSegFixConsumer(b *testing.B) {
	data := segFixConsumerStream(2000)
	b.SetBytes(int64(len(data)))
	b.ReportAllocs()
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		rd := NewReader(bytes.NewReader(data))
		for {
			f, err := rd.Read()
			if err != nil {
				break
			}
			_ = f
		}
	}
}
