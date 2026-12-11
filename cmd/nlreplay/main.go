// Command nlreplay replays captured netlink traffic through this package's
// decoders and prints every attribute it finds, descending into nested
// attributes. It is used to check captures taken from production hosts.
//
// Each capture file holds the raw bytes of one or more received datagrams:
// netlink messages back to back, each padded to NLMSG_ALIGNTO as the kernel
// delivers them.
//
// Usage:
//
//	nlreplay [-q] [-timeout 5s] [capture ...]
//
// With no arguments the captures under cmd/nlreplay/testdata are replayed.
package main

import (
	"encoding/binary"
	"errors"
	"flag"
	"fmt"
	"hash/crc32"
	"os"
	"path/filepath"
	"runtime"
	"sort"
	"strings"
	"time"

	"github.com/mdlayher/netlink"
	"github.com/mdlayher/netlink/nltest"
)

func main() {
	quiet := flag.Bool("q", false, "only print the per-capture summary")
	timeout := flag.Duration("timeout", 5*time.Second, "give up on a capture after this long")
	flag.Parse()

	files := flag.Args()
	if len(files) == 0 {
		files, _ = filepath.Glob(filepath.Join("cmd", "nlreplay", "testdata", "*.bin"))
		sort.Strings(files)
	}
	if len(files) == 0 {
		fmt.Fprintln(os.Stderr, "nlreplay: no capture files")
		os.Exit(2)
	}

	for _, f := range files {
		b, err := os.ReadFile(f)
		if err != nil {
			fmt.Fprintf(os.Stderr, "nlreplay: %v\n", err)
			os.Exit(2)
		}

		done := make(chan report, 1)
		go func() { done <- replay(b) }()

		select {
		case r := <-done:
			if !*quiet {
				for _, l := range r.lines {
					fmt.Printf("  %s\n", l)
				}
			}
			fmt.Printf("%-28s msgs=%-5d attrs=%-6d errors=%-3d allocs/msg=%-7.1f %s\n",
				filepath.Base(f), r.msgs, r.attrs, r.errs, r.allocsPerMsg, r.status)
		case <-time.After(*timeout):
			fmt.Printf("%-28s TIMEOUT: still decoding after %v\n", filepath.Base(f), *timeout)
		}
	}
	os.Exit(0)
}

type report struct {
	lines        []string
	msgs, attrs  int
	errs         int
	allocsPerMsg float64
	status       string
}

func replay(b []byte) (r report) {
	defer func() {
		if v := recover(); v != nil {
			r.status = fmt.Sprintf("PANIC: %v", v)
		}
	}()

	msgs, err := split(b)
	r.msgs = len(msgs)
	r.status = "ok"
	if err != nil {
		r.status = "capture: " + err.Error()
	}

	// First pass: decode only, to see what the decoders themselves cost.
	var ms0, ms1 runtime.MemStats
	runtime.GC()
	runtime.ReadMemStats(&ms0)
	var sink uint32
	for _, m := range msgs {
		sink += decodeQuiet(m)
	}
	runtime.ReadMemStats(&ms1)
	if len(msgs) > 0 {
		r.allocsPerMsg = float64(ms1.Mallocs-ms0.Mallocs) / float64(len(msgs))
	}
	_ = sink

	// Second pass: print everything.
	for i, m := range msgs {
		lines, n, err := describe(m)
		r.attrs += n
		r.lines = append(r.lines, fmt.Sprintf("msg %d type=%d flags=%#x len=%d", i, m.Header.Type, uint16(m.Header.Flags), m.Header.Length))
		for _, l := range lines {
			r.lines = append(r.lines, "  "+l)
		}
		if err != nil {
			r.errs++
			r.lines = append(r.lines, "  error: "+err.Error())
		}
	}
	return r
}

// split cuts a capture into messages the same way a received datagram is cut.
func split(b []byte) ([]netlink.Message, error) {
	var msgs []netlink.Message
	for len(b) >= 16 {
		l := int(binary.NativeEndian.Uint32(b))
		al := (l + 3) &^ 3
		if l < 16 || al > len(b) {
			return msgs, fmt.Errorf("bad message length %d with %d bytes left", l, len(b))
		}
		var m netlink.Message
		if err := m.UnmarshalBinary(b[:al]); err != nil {
			return msgs, err
		}
		// Keep each message's payload independent of the capture buffer.
		d := make([]byte, len(m.Data))
		copy(d, m.Data)
		m.Data = d
		msgs = append(msgs, m)
		b = b[al:]
	}
	return msgs, nil
}

// familyHeaderLen returns the size of the fixed family header that precedes
// the attributes of a message.
func familyHeaderLen(t netlink.HeaderType) int {
	switch {
	case t >= 16 && t <= 19: // RTM_*LINK: struct ifinfomsg
		return 16
	case t >= 20 && t <= 23: // RTM_*ADDR: struct ifaddrmsg
		return 8
	case t >= 24 && t <= 27: // RTM_*ROUTE: struct rtmsg
		return 12
	default: // generic netlink: struct genlmsghdr
		return 4
	}
}

func isControl(m netlink.Message) bool {
	return m.Header.Type == netlink.Error || (m.Header.Type == netlink.Done && m.Header.Flags&netlink.Multi != 0)
}

func attrs(m netlink.Message) []byte {
	h := familyHeaderLen(m.Header.Type)
	if len(m.Data) < h {
		return nil
	}
	return m.Data[h:]
}

// decodeQuiet walks a message the way a consumer does, without printing.
func decodeQuiet(m netlink.Message) uint32 {
	if isControl(m) {
		return 0
	}
	ad, err := netlink.NewAttributeDecoder(attrs(m))
	if err != nil {
		return 0
	}
	var sum uint32
	walkQuiet(ad, &sum)
	return sum
}

func walkQuiet(ad *netlink.AttributeDecoder, sum *uint32) {
	for ad.Next() {
		*sum += uint32(ad.Type())
		if ad.TypeFlags()&netlink.Nested != 0 {
			ad.Nested(func(nad *netlink.AttributeDecoder) error {
				walkQuiet(nad, sum)
				return nil
			})
			continue
		}
		ad.Do(func(b []byte) error {
			*sum = crc32.Update(*sum, crc32.IEEETable, b)
			return nil
		})
	}
}

func describe(m netlink.Message) ([]string, int, error) {
	if isControl(m) {
		return describeControl(m)
	}
	ad, err := netlink.NewAttributeDecoder(attrs(m))
	if err != nil {
		return nil, 0, err
	}
	var lines []string
	n := walk(ad, 0, &lines)
	return lines, n, ad.Err()
}

func walk(ad *netlink.AttributeDecoder, depth int, lines *[]string) int {
	n := 0
	ind := strings.Repeat("  ", depth)
	for ad.Next() {
		n++
		t, fl := ad.Type(), ad.TypeFlags()
		if fl&netlink.Nested != 0 {
			*lines = append(*lines, fmt.Sprintf("%snest type=%d", ind, t))
			ad.Nested(func(nad *netlink.AttributeDecoder) error {
				n += walk(nad, depth+1, lines)
				return nil
			})
			continue
		}
		ad.Do(func(b []byte) error {
			*lines = append(*lines, fmt.Sprintf("%sattr type=%d flags=%#x len=%d crc=%08x", ind, t, fl, len(b), crc32.ChecksumIEEE(b)))
			return nil
		})
	}
	return n
}

// describeControl hands an error/done message to a netlink.Conn so that the
// extended acknowledgement is decoded exactly as a live connection would.
func describeControl(m netlink.Message) ([]string, int, error) {
	c := nltest.Dial(func(_ []netlink.Message) ([]netlink.Message, error) {
		return []netlink.Message{m}, nil
	})
	defer c.Close()

	_, err := c.Receive()
	var oe *netlink.OpError
	if !errors.As(err, &oe) {
		return []string{fmt.Sprintf("ack ok (%v)", err)}, 0, nil
	}
	return []string{fmt.Sprintf("ack seq=%d msg=%q offset=%d", oe.Sequence, oe.Message, oe.Offset)}, 0, nil
}
