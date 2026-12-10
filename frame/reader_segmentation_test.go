package frame

import (
	"bytes"
	"io"
	"math/rand"
	"runtime"
	"strconv"
	"strings"
	"testing"
	"testing/iotest"

	"github.com/stretchr/testify/require"
)

// segFixChunker delivers data in pseudo-random small segments. It never
// returns an error until the bytes are exhausted.
type segFixChunker struct {
	data []byte
	rng  *rand.Rand
	max  int
}

func (c *segFixChunker) Read(p []byte) (int, error) {
	if len(c.data) == 0 {
		return 0, io.EOF
	}
	n := 1
	if c.max > 1 {
		n = 1 + c.rng.Intn(c.max)
	}
	if n > len(p) {
		n = len(p)
	}
	if n > len(c.data) {
		n = len(c.data)
	}
	copy(p, c.data[:n])
	c.data = c.data[n:]
	return n, nil
}

// segFixWire builds a deterministic conversation that exercises every
// framing edge the reader must handle: CONNECT/CONNECTED without header
// unescaping (including unknown escapes and raw colons), escaped headers on
// other commands, repeated keys in order, a several-kilobyte authorization
// header, LF and CRLF line endings, bare-LF and CRLF heartbeats,
// content-length bodies containing NUL bytes, and content-length-less bodies.
func segFixWire() []byte {
	var b bytes.Buffer

	// Frame 1: CONNECT (LF). CONNECT headers must not be unescaped.
	b.WriteString(`CONNECT
accept-version:1.2,1.1
login:scott
passcode:tiger
host:stompserver
raw-key\c\n\r\\\q:raw-value:with:colons\q

`)
	b.WriteByte(nullByte)
	b.WriteString("\n") // LF heartbeat

	// Frame 2: CONNECTED (CRLF). Again no unescaping.
	b.WriteString(strings.ReplaceAll(`CONNECTED
version:1.2
server:go-stomp
note\q:keep\c\n

`, "\n", "\r\n"))
	b.WriteByte(nullByte)
	b.WriteString("\r\n") // CRLF heartbeat

	// Frame 3: SEND without content-length (LF), duplicate keys, all escape
	// sequences plus an unknown escape, and a 6 KiB authorization header.
	b.WriteString("SEND\n" +
		"destination:/queue/orders\n" +
		"authorization:Bearer " + strings.Repeat("A", 6000) + "\n" +
		"x-trace:first\n" +
		"x-trace:second\n" +
		`esc-key\c\n\r\\\q:esc-val\c\n\r\\` + "\n" +
		"\n" +
		"payload-body-without-nul")
	b.WriteByte(nullByte)
	b.WriteString("\r\n") // CRLF heartbeat

	// Frame 4: MESSAGE with content-length (CRLF) and a binary body that
	// contains NUL bytes, including a trailing NUL.
	body := make([]byte, 257)
	for i := range body {
		body[i] = byte(i % 256)
	}
	b.WriteString(strings.ReplaceAll(
		"MESSAGE\n"+
			"destination:/topic/t.0\n"+
			"message-id:ID\\c42\\c1\n"+
			"subscription:0\n"+
			"ack:client\n"+
			"content-type:application/octet-stream\n"+
			"content-length:"+strconv.Itoa(len(body))+"\n"+
			"\n", "\n", "\r\n"))
	b.Write(body)
	b.WriteByte(nullByte)
	b.WriteString("\n") // LF heartbeat

	// Frame 5: SEND with content-length and nine headers (LF).
	small := []byte("hello-queue")
	b.WriteString("SEND\n" +
		"destination:/queue/small\n" +
		"id:msg-1\n" +
		"subscription:sub-9\n" +
		"ack:auto\n" +
		"content-type:text/plain\n" +
		"x-priority:3\n" +
		"x-trace:abc\n" +
		"receipt:r-1\n" +
		"content-length:" + strconv.Itoa(len(small)) + "\n" +
		"\n")
	b.Write(small)
	b.WriteByte(nullByte)

	return b.Bytes()
}

// segFixParseAll reads every frame from r with the given buffer size and
// returns the non-nil frames and the terminal error.
func segFixParseAll(t *testing.T, r io.Reader, size int) ([]*Frame, error) {
	t.Helper()
	rd := NewReaderSize(r, size)
	var frames []*Frame
	for {
		f, err := rd.Read()
		if err != nil {
			return frames, err
		}
		if f != nil {
			frames = append(frames, f)
		}
	}
}

func segFixRequireFrame(t *testing.T, want, got *Frame, where string) {
	t.Helper()
	require.NotNil(t, got, where+": nil frame")
	require.Equal(t, want.Command, got.Command, where+": command")
	require.Equal(t, want.Header.Len(), got.Header.Len(), where+": header count")
	for i := 0; i < want.Header.Len(); i++ {
		wk, wv := want.Header.GetAt(i)
		gk, gv := got.Header.GetAt(i)
		require.Equal(t, wk, gk, where+": header key at "+strconv.Itoa(i))
		require.Equal(t, wv, gv, where+": header value at "+strconv.Itoa(i))
	}
	require.Equal(t, want.Body, got.Body, where+": body")
}

// TestReaderSegmentationMatrix is the core acceptance check: for every
// transport segmentation and every read-buffer size from 16 up to the
// default, the parsed sequence must equal a whole-block reference parse.
func TestSegFixReaderSegmentationMatrix(t *testing.T) {
	wire := segFixWire()

	// Reference: one reader with a buffer larger than the whole conversation,
	// i.e. a single-block parse.
	refFrames, refErr := segFixParseAll(t, bytes.NewReader(wire), len(wire)+1024)
	require.ErrorIs(t, refErr, io.EOF)
	require.Len(t, refFrames, 5)

	// Hard anchors on the reference parse, independent of the matrix below.
	connect := refFrames[0]
	require.Equal(t, CONNECT, connect.Command)
	require.Equal(t, 5, connect.Header.Len())
	k, v := connect.Header.GetAt(4)
	require.Equal(t, `raw-key\c\n\r\\\q`, k)
	require.Equal(t, `raw-value:with:colons\q`, v)
	require.Equal(t, "1.2,1.1", connect.Header.Get("accept-version"))

	connected := refFrames[1]
	require.Equal(t, CONNECTED, connected.Command)
	k, v = connected.Header.GetAt(2)
	require.Equal(t, `note\q`, k)
	require.Equal(t, `keep\c\n`, v)

	sendNoCL := refFrames[2]
	require.Equal(t, SEND, sendNoCL.Command)
	require.Equal(t, 5, sendNoCL.Header.Len())
	require.Equal(t, []string{"first", "second"}, sendNoCL.Header.GetAll("x-trace"))
	require.Equal(t, "Bearer "+strings.Repeat("A", 6000), sendNoCL.Header.Get("authorization"))
	k, v = sendNoCL.Header.GetAt(4)
	require.Equal(t, "esc-key:\n\r\\\\q", k)
	require.Equal(t, "esc-val:\n\r\\", v)
	require.Equal(t, []byte("payload-body-without-nul"), sendNoCL.Body)

	message := refFrames[3]
	require.Equal(t, MESSAGE, message.Command)
	require.Equal(t, "ID:42:1", message.Header.Get("message-id"))
	wantBody := make([]byte, 257)
	for i := range wantBody {
		wantBody[i] = byte(i % 256)
	}
	require.Equal(t, wantBody, message.Body)
	require.Contains(t, message.Body, byte(0))

	sendCL := refFrames[4]
	require.Equal(t, SEND, sendCL.Command)
	require.Equal(t, 9, sendCL.Header.Len())
	require.Equal(t, []byte("hello-queue"), sendCL.Body)

	bufferSizes := []int{16, 17, 31, 32, 33, 64, 65, 128, 256, 512, 1024, 2048, bufferSize}

	type chunkStrategy struct {
		name string
		make func() io.Reader
	}
	strategies := []chunkStrategy{
		{"whole", func() io.Reader { return bytes.NewReader(wire) }},
		{"one-byte", func() io.Reader { return iotest.OneByteReader(bytes.NewReader(wire)) }},
		{"half", func() io.Reader { return iotest.HalfReader(bytes.NewReader(wire)) }},
		{"data-err", func() io.Reader { return iotest.DataErrReader(bytes.NewReader(wire)) }},
		{"rand-2", func() io.Reader {
			return &segFixChunker{data: wire, rng: rand.New(rand.NewSource(1)), max: 2}
		}},
		{"rand-7", func() io.Reader {
			return &segFixChunker{data: wire, rng: rand.New(rand.NewSource(2)), max: 7}
		}},
		{"rand-16", func() io.Reader {
			return &segFixChunker{data: wire, rng: rand.New(rand.NewSource(3)), max: 16}
		}},
		{"rand-1448", func() io.Reader {
			return &segFixChunker{data: wire, rng: rand.New(rand.NewSource(4)), max: 1448}
		}},
	}

	for _, size := range bufferSizes {
		for _, strat := range strategies {
			name := "size=" + strconv.Itoa(size) + "/" + strat.name
			t.Run(name, func(t *testing.T) {
				frames, err := segFixParseAll(t, strat.make(), size)
				require.ErrorIs(t, err, io.EOF, name+": terminal error")
				require.Len(t, frames, len(refFrames), name+": frame count")
				for i := range refFrames {
					segFixRequireFrame(t, refFrames[i], frames[i], name+" frame "+strconv.Itoa(i))
				}
			})
		}
	}
}

// TestReaderFramesStayStableAfterFurtherReads verifies that a frame already
// returned to the caller is not modified by subsequent reads, even with
// one-byte delivery and the smallest buffer.
func TestSegFixFramesStableAfterReads(t *testing.T) {
	wire := segFixWire()
	rd := NewReaderSize(iotest.OneByteReader(bytes.NewReader(wire)), minReadBufferSize)

	var kept []*Frame
	var snapshots []*Frame
	for {
		f, err := rd.Read()
		if err != nil {
			require.ErrorIs(t, err, io.EOF)
			break
		}
		if f != nil {
			kept = append(kept, f)
			snapshots = append(snapshots, f.Clone())
		}
	}
	require.Len(t, kept, 5)

	// Force GC and more allocations; the zero-copy header strings alias the
	// per-frame blocks and must remain intact.
	runtime.GC()
	for i, f := range kept {
		segFixRequireFrame(t, snapshots[i], f, "kept frame "+strconv.Itoa(i))
	}
}

// TestReaderEveryPrefixEndsWithEOF checks that hanging up at any byte of a
// well-formed conversation always surfaces io.EOF (never ErrInvalidCommand
// or a format error) and never panics.
func TestSegFixEveryPrefixEndsWithEOF(t *testing.T) {
	sample := []byte("SEND\r\ndestination:/q\r\nx-trace:a\r\nx-trace:b\r\n\r\n" +
		"abc\x00\r\n" +
		"MESSAGE\ndestination:/t\nmessage-id:ID\\c1\ncontent-length:4\n\n\x00\x01\x02\x03\x00")

	for cut := 0; cut <= len(sample); cut++ {
		prefix := sample[:cut]
		for _, size := range []int{minReadBufferSize, bufferSize} {
			frames, err := segFixParseAll(t, bytes.NewReader(prefix), size)
			require.ErrorIs(t, err, io.EOF, "cut="+strconv.Itoa(cut)+" size="+strconv.Itoa(size)+
				" err="+segFixErrString(err)+" frames="+strconv.Itoa(len(frames)))
		}
		// One-byte delivery at the smallest buffer for a representative set
		// of cuts keeps the test fast while covering the worst segmentation.
		if cut%7 == 0 || cut == len(sample) {
			_, err := segFixParseAll(t, iotest.OneByteReader(bytes.NewReader(prefix)), minReadBufferSize)
			require.ErrorIs(t, err, io.EOF, "one-byte cut="+strconv.Itoa(cut))
		}
	}
}

// TestSegFixZeroHeaderFrame covers a valid frame with no header entries
// (command line followed directly by the blank line and NUL).
func TestSegFixZeroHeaderFrame(t *testing.T) {
	wire := "DISCONNECT\n\n\x00"
	for _, size := range []int{minReadBufferSize, 17, bufferSize} {
		for _, src := range []io.Reader{
			bytes.NewReader([]byte(wire)),
			iotest.OneByteReader(strings.NewReader(wire)),
		} {
			frames, err := segFixParseAll(t, src, size)
			require.ErrorIs(t, err, io.EOF)
			require.Len(t, frames, 1)
			require.Equal(t, DISCONNECT, frames[0].Command)
			require.Equal(t, 0, frames[0].Header.Len())
			require.Empty(t, frames[0].Body)
		}
	}
}

// TestSegFixErrorTaxonomy pins the externally visible error behavior.
func TestSegFixErrorTaxonomy(t *testing.T) {
	numErrText := "SEND\ncontent-length:abc\n\n"
	bigRange := "SEND\ncontent-length:99999999999999999999\n\n"

	tests := []struct {
		name         string
		wire         string
		wantSentinel error
		wantNumErr   bool
		wantEOF      bool
	}{
		{name: "empty stream", wire: "", wantEOF: true},
		{name: "unknown command complete", wire: "sEND\ndestination:x\n\n\x00", wantSentinel: ErrInvalidCommand},
		{name: "unknown command truncated", wire: "sEN", wantEOF: true},
		{name: "missing colon", wire: "SEND\nbadheader\n\n\x00", wantSentinel: ErrInvalidFrameFormat},
		{name: "empty header name", wire: "SEND\n:value\n\n\x00", wantSentinel: ErrInvalidFrameFormat},
		{name: "wrong body terminator", wire: "SEND\ncontent-length:5\n\n\x00\x01\x02\x03\x04\n", wantSentinel: ErrInvalidFrameFormat},
		{name: "content-length parse error", wire: numErrText, wantNumErr: true},
		{name: "content-length out of range", wire: bigRange, wantNumErr: true},
		{name: "truncated command", wire: "SEND", wantEOF: true},
		{name: "command line only", wire: "SEND\n", wantEOF: true},
		{name: "truncated header line", wire: "SEND\ndestination:/q\r", wantEOF: true},
		{name: "headers without blank line", wire: "SEND\ndestination:/q\n", wantEOF: true},
		{name: "no-cl body missing null", wire: "SEND\ndestination:/q\n\nabc", wantEOF: true},
		{name: "cl body truncated", wire: "SEND\ncontent-length:5\n\nabc", wantEOF: true},
		{name: "cl body complete no terminator", wire: "SEND\ncontent-length:5\n\nabcde", wantEOF: true},
		{name: "cl declared huge no data", wire: "SEND\ncontent-length:2147483647\n\nx", wantEOF: true},
	}

	for _, tc := range tests {
		t.Run(tc.name, func(t *testing.T) {
			for _, size := range []int{minReadBufferSize, bufferSize} {
				rd := NewReaderSize(strings.NewReader(tc.wire), size)
				f, err := rd.Read()
				require.Nil(t, f)
				require.Error(t, err)
				if tc.wantSentinel != nil {
					require.ErrorIs(t, err, tc.wantSentinel, "size=%d", size)
				}
				if tc.wantNumErr {
					var ne *strconv.NumError
					require.ErrorAs(t, err, &ne, "size=%d", size)
				}
				if tc.wantEOF {
					require.ErrorIs(t, err, io.EOF, "size=%d err=%v", size, err)
				}
			}
			// Also under one-byte delivery with the smallest buffer.
			rd := NewReaderSize(iotest.OneByteReader(strings.NewReader(tc.wire)), minReadBufferSize)
			f, err := rd.Read()
			require.Nil(t, f)
			require.Error(t, err)
			if tc.wantSentinel != nil {
				require.ErrorIs(t, err, tc.wantSentinel)
			}
			if tc.wantNumErr {
				var ne *strconv.NumError
				require.ErrorAs(t, err, &ne)
			}
			if tc.wantEOF {
				require.ErrorIs(t, err, io.EOF)
			}
		})
	}
}

// TestReaderUnescapeInPlaceMatchesReplacer checks the compacting decoder has
// exactly the same semantics as the established Replacer-based decoder,
// including unknown escapes being preserved.
func TestSegFixUnescapeMatchesReplacer(t *testing.T) {
	cases := []string{
		``,
		`plain header value`,
		`Contains\r\nNewLine and \c colon and \\ backslash`,
		`\q`,
		`\`,
		`\\`,
		`\\\q`,
		`a\rb\nc\rd\re`,
		`\c\n\r\\\q tail`,
	}
	rng := rand.New(rand.NewSource(1234))
	alphabet := []byte("abc\\rnc:q \t")
	for i := 0; i < 200; i++ {
		n := rng.Intn(40)
		b := make([]byte, n)
		for j := range b {
			b[j] = alphabet[rng.Intn(len(alphabet))]
		}
		cases = append(cases, string(b))
	}

	for _, in := range cases {
		want, err := unencodeValue([]byte(in))
		require.NoError(t, err)
		got := string(unescapeInPlace(append([]byte(nil), in...)))
		require.Equal(t, want, got, "input=%q", in)
	}
}

// TestReaderRandomInputNeverPanics feeds deterministic garbage through the
// reader under several buffer/segmentation settings.
func TestSegFixRandomInputNoPanic(t *testing.T) {
	alphabet := []byte("SENDMESSAGEACKCONNECTCONNECTED\n\r: \x00\\c0123456789,-")
	for seed := int64(0); seed < 120; seed++ {
		r := rand.New(rand.NewSource(seed + 1))
		data := make([]byte, r.Intn(400)+1)
		for i := range data {
			data[i] = alphabet[r.Intn(len(alphabet))]
		}
		size := []int{16, 17, 64, 256, 4096}[r.Intn(5)]
		var src io.Reader = bytes.NewReader(data)
		if r.Intn(2) == 0 {
			src = iotest.OneByteReader(bytes.NewReader(data))
		}
		rd := NewReaderSize(src, size)
		for calls := 0; calls < 100000; calls++ {
			f, err := rd.Read()
			if err != nil {
				break
			}
			_ = f
		}
	}
}

// FuzzSegFixReaderNoPanic is the seed corpus for
// `go test -fuzz=FuzzSegFixReaderNoPanic`; during a normal test run it
// executes the seed inputs.
func FuzzSegFixReaderNoPanic(f *testing.F) {
	f.Add([]byte("SEND\ndestination:/q\n\nabc\x00"))
	f.Add([]byte("CONNECT\nlogin:a\npasscode:b\n\n\x00\n"))
	f.Add([]byte("MESSAGE\ncontent-length:3\n\n\x00\x01\x02\x00"))
	f.Add([]byte{0xff, 0x00, 'S', 'E', 'N', 'D', '\n'})
	f.Fuzz(func(t *testing.T, data []byte) {
		rd := NewReaderSize(bytes.NewReader(data), 16)
		for calls := 0; calls < 100000; calls++ {
			_, err := rd.Read()
			if err != nil {
				return
			}
		}
	})
}

func segFixErrString(err error) string {
	if err == nil {
		return "<nil>"
	}
	return err.Error()
}
