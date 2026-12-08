package sftp

import (
	"bytes"
	"context"
	"crypto/sha256"
	"encoding/binary"
	"errors"
	"fmt"
	"io"
	"math/rand"
	"os"
	"path/filepath"
	"sync"
	"testing"
	"time"
)

// ---------------------------------------------------------------------------
// Boundary-fragmenting readers/writers used by the chunking regression tests.
// ---------------------------------------------------------------------------

type fragMode int

const (
	fragNone fragMode = iota
	fragByte
	fragFixed
	fragRandom
	fragChunky
)

// cutSize returns how many bytes of b the next transport Write/Read should
// hand over, applying the requested fragmentation strategy.
func cutSize(have int, mode fragMode, fixed int, rng *rand.Rand) int {
	k := have
	switch mode {
	case fragByte:
		k = 1
	case fragFixed:
		if fixed > 0 && k > fixed {
			k = fixed
		}
	case fragRandom:
		max := fixed
		if max < 2 {
			max = 64
		}
		k = 1 + rng.Intn(max)
	case fragChunky:
		k = 1 + rng.Intn(4096)
	}
	if k > have {
		k = have
	}
	return k
}

// fragmentReader wraps an io.Reader and doles out its bytes at arbitrary
// boundaries, buffering whatever an underlying read returned so that cuts
// are independent of how the source segments its output.
type fragmentReader struct {
	src   io.Reader
	rng   *rand.Rand
	mode  fragMode
	fixed int

	buf []byte
	eof bool
}

func (f *fragmentReader) Read(p []byte) (int, error) {
	if len(p) == 0 {
		return 0, nil
	}
	for len(f.buf) == 0 && !f.eof {
		tmp := make([]byte, 64<<10)
		n, err := f.src.Read(tmp)
		if n > 0 {
			f.buf = append(f.buf, tmp[:n]...)
		}
		if err != nil {
			if errors.Is(err, io.EOF) {
				f.eof = true
			} else {
				return 0, err
			}
		}
		if n == 0 && f.eof {
			return 0, io.EOF
		}
	}
	if len(f.buf) == 0 {
		return 0, io.EOF
	}

	k := cutSize(len(f.buf), f.mode, f.fixed, f.rng)
	if k > len(p) {
		k = len(p)
	}
	n := copy(p, f.buf[:k])
	f.buf = f.buf[n:]
	return n, nil
}

// chunkWriteCloser fragments every Write into small pieces, stressing the
// framing reader on the receiving end.
type chunkWriteCloser struct {
	w     io.WriteCloser
	rng   *rand.Rand
	mode  fragMode
	fixed int
}

func (c *chunkWriteCloser) Write(p []byte) (int, error) {
	total := 0
	for len(p) > 0 {
		k := cutSize(len(p), c.mode, c.fixed, c.rng)
		n, err := c.w.Write(p[:k])
		total += n
		if err != nil {
			return total, err
		}
		if n < k {
			p = p[n:]
		} else {
			p = p[k:]
		}
	}
	return total, nil
}

func (c *chunkWriteCloser) Close() error { return c.w.Close() }

// chunkRelayMode copies src to dst in arbitrarily sized writes, like the
// relay in examples/pipe-download.
func chunkRelayMode(dst io.WriteCloser, src io.Reader, mode fragMode, fixed int, seed int64) {
	defer dst.Close()
	rng := rand.New(rand.NewSource(seed))
	buf := make([]byte, 64<<10)
	for {
		n, err := src.Read(buf)
		b := buf[:n]
		for len(b) > 0 {
			var k int
			if mode == fragRandom && fixed == 0 {
				// Faithful copy of the example relay's chunk distribution.
				k = 1 + rng.Intn(9000)
				if rng.Intn(8) == 0 {
					k = 1 + rng.Intn(6)
				}
			} else {
				k = cutSize(len(b), mode, fixed, rng)
			}
			if k > len(b) {
				k = len(b)
			}
			if _, werr := dst.Write(b[:k]); werr != nil {
				return
			}
			b = b[k:]
		}
		if err != nil {
			return
		}
	}
}

// boundaryReader replays an in-memory byte stream through cutSize boundaries.
type boundaryReader struct {
	data  []byte
	pos   int
	rng   *rand.Rand
	mode  fragMode
	fixed int
}

func (r *boundaryReader) Read(p []byte) (int, error) {
	if r.pos >= len(r.data) {
		return 0, io.EOF
	}
	k := cutSize(len(r.data)-r.pos, r.mode, r.fixed, r.rng)
	if k > len(p) {
		k = len(p)
	}
	n := copy(p, r.data[r.pos:r.pos+k])
	r.pos += n
	return n, nil
}

func frameBytes(typ fxp, body []byte) []byte {
	b := make([]byte, 4+1+len(body))
	binary.BigEndian.PutUint32(b[:4], uint32(1+len(body)))
	b[4] = byte(typ)
	copy(b[5:], body)
	return b
}

// ---------------------------------------------------------------------------
// Direct framer tests.
// ---------------------------------------------------------------------------

func TestRxPagePoolReuse(t *testing.T) {
	p := newRxPagePool(4096)
	a := p.get(100)
	if len(a) != 4096 || cap(a) != 4096 {
		t.Fatalf("get: len=%d cap=%d, want 4096", len(a), cap(a))
	}
	a[0] = 0xAB
	p.put(a)

	b := p.get(100)
	if &b[0] != &a[0] {
		t.Fatal("pool did not reuse the returned page")
	}
	if b[0] != 0xAB {
		t.Fatal("reused page contents were not preserved")
	}
	p.put(b)

	// An oversized frame gets a one-off buffer that put does not pool.
	big := p.get(10000)
	if cap(big) != 10000 {
		t.Fatalf("oversized get cap=%d, want 10000", cap(big))
	}
	p.put(big)
	if len(p.pages) != 1 {
		t.Fatalf("oversized page must not enter the pool, pages=%d", len(p.pages))
	}
}

// TestRecvPacketPooledChunkBoundaries frames a stream of several packets
// (including a >pageSize data packet and coalesced back-to-back frames)
// through every kind of read boundary and checks every packet.
func TestRecvPacketPooledChunkBoundaries(t *testing.T) {
	extBody := marshalUint32(nil, sftpProtocolVersion)
	extBody = marshalString(extBody, "posix-rename@openssh.com")
	extBody = marshalString(extBody, "1")

	attrsBody := marshalUint32(nil, 515)
	attrsBody = marshalUint32(attrsBody, sshFileXferAttrSize|sshFileXferAttrExtended)
	attrsBody = marshalUint64(attrsBody, 12345)
	attrsBody = marshalUint32(attrsBody, 2)
	attrsBody = marshalString(attrsBody, "user.test")
	attrsBody = marshalString(attrsBody, "hv")
	attrsBody = marshalString(attrsBody, "x")
	attrsBody = marshalString(attrsBody, "yv")

	bigData := bytes.Repeat([]byte("ABCDEFGH"), 5000) // 40000 bytes
	dataBody := marshalUint32(nil, 516)
	dataBody = marshalUint32(dataBody, uint32(len(bigData)))
	dataBody = append(dataBody, bigData...)

	statusBody := statusBody(marshalUint32(nil, 517), sshFxNoSuchFile)

	type expected struct {
		typ  fxp
		body []byte
	}
	want := []expected{
		{sshFxpVersion, extBody},
		{sshFxpAttrs, attrsBody},
		{sshFxpData, dataBody},
		{sshFxpStatus, statusBody},
	}

	var stream bytes.Buffer
	for _, w := range want {
		stream.Write(frameBytes(w.typ, w.body))
	}
	raw := stream.Bytes()

	cutCases := []struct {
		name  string
		mode  fragMode
		fixed int
		seed  int64
	}{
		{"byte", fragByte, 0, 1},
		{"fixed1", fragFixed, 1, 1},
		{"fixed3", fragFixed, 3, 1},
		{"fixed7", fragFixed, 7, 1},
		{"fixed64", fragFixed, 64, 1},
		{"fixed4096", fragFixed, 4096, 1},
		{"random", fragRandom, 17, 11},
		{"random-small", fragRandom, 3, 22},
		{"chunky", fragChunky, 0, 33},
	}

	for _, pc := range []int{32784, maxMsgLength} {
		for _, cc := range cutCases {
			t.Run(fmt.Sprintf("page%d/%s", pc, cc.name), func(t *testing.T) {
				pool := newRxPagePool(pc)
				r := &boundaryReader{data: raw, rng: rand.New(rand.NewSource(cc.seed)), mode: cc.mode, fixed: cc.fixed}

				for i, w := range want {
					typ, payload, lease, err := recvPacketPooled(r, pool)
					if err != nil {
						t.Fatalf("packet %d: recv error: %v", i, err)
					}
					defer pool.put(lease)
					if typ != w.typ {
						t.Fatalf("packet %d: type=%d want %d", i, typ, w.typ)
					}
					if !bytes.Equal(payload, w.body) {
						t.Fatalf("packet %d (%s): payload mismatch: got %d bytes want %d", i, fxp(w.typ), len(payload), len(w.body))
					}
				}

				// The stream is fully consumed; the next read must be clean EOF.
				if _, _, _, err := recvPacketPooled(r, pool); !errors.Is(err, io.EOF) {
					t.Fatalf("trailing read err=%v, want io.EOF", err)
				}
			})
		}
	}
}

// ---------------------------------------------------------------------------
// Scripted interactive server with a fragmenting client reader: verifies
// attributes (including extended pairs), content and error propagation
// under every boundary strategy and packet-size option.
// ---------------------------------------------------------------------------

type scriptedChunkServer struct {
	data   []byte
	mu     sync.Mutex
	reads  int
	closes int
}

func newScriptedChunkServer(data []byte) *scriptedChunkServer {
	return &scriptedChunkServer{data: data}
}

// handle answers one parsed request body (the bytes after the type byte).
func (s *scriptedChunkServer) handle(typ fxp, body []byte) (fxp, []byte, bool) {
	switch typ {
	case sshFxpInit:
		return sshFxpVersion, marshalUint32(nil, sftpProtocolVersion), true

	case sshFxpOpen:
		id, b, err := unmarshalUint32Safe(body)
		if err != nil {
			return 0, nil, false
		}
		path, _, err := unmarshalStringSafe(b)
		if err != nil {
			return 0, nil, false
		}
		if path == "/missing" {
			return sshFxpStatus, statusBody(marshalUint32(nil, id), sshFxNoSuchFile), true
		}
		return sshFxpHandle, marshalString(marshalUint32(nil, id), "h1"), true

	case sshFxpClose:
		s.mu.Lock()
		s.closes++
		s.mu.Unlock()
		id, _, err := unmarshalUint32Safe(body)
		if err != nil {
			return 0, nil, false
		}
		return sshFxpStatus, statusBody(marshalUint32(nil, id), sshFxOk), true

	case sshFxpStat, sshFxpLstat, sshFxpFstat:
		id, _, err := unmarshalUint32Safe(body)
		if err != nil {
			return 0, nil, false
		}
		attrs := marshalUint32(nil, sshFileXferAttrSize|sshFileXferAttrUIDGID|
			sshFileXferAttrPermissions|sshFileXferAttrACmodTime|sshFileXferAttrExtended)
		attrs = marshalUint64(attrs, uint64(len(s.data)))
		attrs = marshalUint32(attrs, 1000) // uid
		attrs = marshalUint32(attrs, 1000) // gid
		attrs = marshalUint32(attrs, 0o100644)
		attrs = marshalUint32(attrs, 1700000000) // atime
		attrs = marshalUint32(attrs, 1700000001) // mtime
		attrs = marshalUint32(attrs, 2)          // extended count
		attrs = marshalString(attrs, "user.test")
		attrs = marshalString(attrs, "hello-xattr")
		attrs = marshalString(attrs, "security.selinux")
		attrs = marshalString(attrs, "u:object_r:user_home_t:s0")
		return sshFxpAttrs, append(marshalUint32(nil, id), attrs...), true

	case sshFxpRead:
		id, b, err := unmarshalUint32Safe(body)
		if err != nil {
			return 0, nil, false
		}
		if _, b, err = unmarshalStringSafe(b); err != nil { // handle
			return 0, nil, false
		}
		off, b, err := unmarshalUint64Safe(b)
		if err != nil {
			return 0, nil, false
		}
		rlen, _, err := unmarshalUint32Safe(b)
		if err != nil {
			return 0, nil, false
		}
		s.mu.Lock()
		s.reads++
		s.mu.Unlock()

		if off >= uint64(len(s.data)) {
			return sshFxpStatus, statusBody(marshalUint32(nil, id), sshFxEOF), true
		}
		end := off + uint64(rlen)
		if end > uint64(len(s.data)) || end < off {
			end = uint64(len(s.data))
		}
		chunk := s.data[off:end]
		out := marshalUint32(nil, id)
		out = marshalUint32(out, uint32(len(chunk)))
		out = append(out, chunk...)
		return sshFxpData, out, true

	default:
		// The matrix only exercises the requests above.
		return 0, nil, false
	}
}

// run serves the scripted protocol over the two pipes until the request
// stream ends or the handler stops it.
func (s *scriptedChunkServer) run(t testing.TB, sr io.Reader, sw io.Writer) {
	t.Helper()
	hdr := make([]byte, 4)
	for {
		if _, err := io.ReadFull(sr, hdr); err != nil {
			return
		}
		n := binary.BigEndian.Uint32(hdr)
		if n > maxMsgLength {
			return
		}
		pkt := make([]byte, n)
		if _, err := io.ReadFull(sr, pkt); err != nil {
			return
		}
		typ := fxp(pkt[0])
		rtyp, body, ok := s.handle(typ, pkt[1:])
		if !ok {
			return
		}
		frame := frameBytes(rtyp, body)
		if _, err := sw.Write(frame[:4]); err != nil {
			return
		}
		if _, err := sw.Write(frame[4:]); err != nil {
			return
		}
	}
}

func newScriptedChunkClient(t *testing.T, srv *scriptedChunkServer, mode fragMode, fixed int, seed int64, opts ...ClientOption) (*Client, func()) {
	t.Helper()
	cr, sw := io.Pipe() // server writes, fragmented client reads
	sr, cw := io.Pipe() // client writes, server reads

	go srv.run(t, sr, sw)

	frag := &fragmentReader{
		src:   cr,
		rng:   rand.New(rand.NewSource(seed)),
		mode:  mode,
		fixed: fixed,
	}
	c, err := NewClientPipe(frag, cw, opts...)
	if err != nil {
		t.Fatalf("NewClientPipe: %v", err)
	}
	cleanup := func() {
		sw.Close()
		c.Close()
	}
	return c, cleanup
}

func TestChunkedScriptedMatrix(t *testing.T) {
	fileData := bytes.Repeat([]byte("0123456789ABCDEF"), 256) // 4096 bytes
	wantSum := sha256.Sum256(fileData)

	type optCase struct {
		name string
		opts []ClientOption
	}
	optCases := []optCase{
		{"default", nil},
		{"packet1", []ClientOption{MaxPacket(1)}},
		{"packet1024", []ClientOption{MaxPacket(1024)}},
		{"unchecked64k", []ClientOption{MaxPacketUnchecked(65536)}},
	}
	cutCases := []struct {
		name  string
		mode  fragMode
		fixed int
		seed  int64
	}{
		{"byte", fragByte, 0, 1},
		{"fixed7", fragFixed, 7, 2},
		{"random", fragRandom, 96, 3},
		{"chunky", fragChunky, 0, 4},
	}

	for _, cc := range cutCases {
		for _, oc := range optCases {
			name := cc.name + "/" + oc.name
			t.Run(name, func(t *testing.T) {
				srv := newScriptedChunkServer(fileData)
				c, cleanup := newScriptedChunkClient(t, srv, cc.mode, cc.fixed, cc.seed, oc.opts...)
				defer cleanup()

				// Attributes, including extended pairs, must survive any cut.
				fi, err := c.Stat("/big")
				if err != nil {
					t.Fatalf("Stat: %v", err)
				}
				if fi.Size() != int64(len(fileData)) {
					t.Fatalf("size=%d want %d", fi.Size(), len(fileData))
				}
				if fi.Mode().Perm() != 0o644 {
					t.Fatalf("perm=%o want 0644", fi.Mode().Perm())
				}
				fs, ok := fi.Sys().(*FileStat)
				if !ok {
					t.Fatalf("Sys()=%T want *FileStat", fi.Sys())
				}
				if len(fs.Extended) != 2 || fs.Extended[0].ExtType != "user.test" ||
					fs.Extended[0].ExtData != "hello-xattr" ||
					fs.Extended[1].ExtType != "security.selinux" ||
					fs.Extended[1].ExtData != "u:object_r:user_home_t:s0" {
					t.Fatalf("extended attrs mismatch: %+v", fs.Extended)
				}

				f, err := c.Open("/big")
				if err != nil {
					t.Fatalf("Open: %v", err)
				}
				defer f.Close()

				// Whole-file streaming download through WriteTo. With
				// MaxPacket(1) the file would need 4096 round trips, so for
				// that option exercise a small ranged ReadAt instead.
				if oc.name != "packet1" {
					var buf bytes.Buffer
					n, err := f.WriteTo(&buf)
					if err != nil {
						t.Fatalf("WriteTo: %v", err)
					}
					if n != int64(len(fileData)) || !bytes.Equal(buf.Bytes(), fileData) {
						sum := sha256.Sum256(buf.Bytes())
						t.Fatalf("WriteTo content mismatch: n=%d len=%d sum=%x want %x", n, buf.Len(), sum, wantSum)
					}
				}

				// Ranged ReadAt at an odd offset/length crossing chunk edges.
				off, length := 13, 1237
				got := make([]byte, length)
				n, err := f.ReadAt(got, int64(off))
				if err != nil && !errors.Is(err, io.EOF) {
					t.Fatalf("ReadAt: %v", err)
				}
				if n != length || !bytes.Equal(got[:n], fileData[off:off+length]) {
					t.Fatalf("ReadAt range mismatch n=%d", n)
				}

				// A tiny Read (io.Reader path) from the start of the file;
				// WriteTo/ReadAt may have moved the sequential offset.
				if _, err := f.Seek(0, io.SeekStart); err != nil {
					t.Fatalf("Seek: %v", err)
				}
				small := make([]byte, 37)
				n, err = f.Read(small)
				if err != nil && !errors.Is(err, io.EOF) {
					t.Fatalf("Read: %v", err)
				}
				if n != len(small) || !bytes.Equal(small, fileData[0:37]) {
					t.Fatalf("Read mismatch n=%d", n)
				}

				if err := f.Close(); err != nil {
					t.Fatalf("Close: %v", err)
				}

				// Error replies propagate as os.ErrNotExist after the
				// library's existing error normalization.
				_, err = c.Open("/missing")
				if !errors.Is(err, os.ErrNotExist) {
					t.Fatalf("Open /missing err=%v, want os.ErrNotExist", err)
				}

				// The chunked STATUS frame itself must decode to the exact
				// SFTP status code before normalization.
				id := c.nextID()
				typ, data, err := c.sendPacket(context.Background(), nil, &sshFxpOpenPacket{
					ID:     id,
					Path:   "/missing",
					Pflags: toPflags(os.O_RDONLY),
				})
				if err != nil {
					t.Fatalf("raw Open /missing: %v", err)
				}
				if typ != sshFxpStatus {
					t.Fatalf("raw Open /missing type=%d want %d", typ, sshFxpStatus)
				}
				statusErr := unmarshalStatus(id, data)
				var se *StatusError
				if !errors.As(statusErr, &se) || se.Code != sshFxNoSuchFile {
					t.Fatalf("chunked status decoded as %v, want StatusError code %d", statusErr, sshFxNoSuchFile)
				}
			})
		}
	}
}

// ---------------------------------------------------------------------------
// End-to-end workload against the in-process real server with the same
// random-chunk relay as examples/pipe-download, plus byte/fixed boundary
// strategies and a fragmented request path in one variant.
// ---------------------------------------------------------------------------

type chunkSmallFile struct {
	name string
	data []byte
}

func startChunkedRealServer(t testing.TB, dir string, seed int64, outMode fragMode, outFixed int, inMode fragMode, inFixed int, opts ...ClientOption) (*Client, func()) {
	t.Helper()

	reqR, reqW := io.Pipe()   // client -> server
	respR, respW := io.Pipe() // server -> relay

	srv, err := NewServer(struct {
		io.Reader
		io.WriteCloser
	}{Reader: reqR, WriteCloser: respW})
	if err != nil {
		t.Fatalf("NewServer: %v", err)
	}
	go func() { _ = srv.Serve() }()

	pr, pw := io.Pipe()
	go chunkRelayMode(pw, respR, outMode, outFixed, seed)

	var clientWr io.WriteCloser = reqW
	if inMode != fragNone {
		clientWr = &chunkWriteCloser{
			w:     reqW,
			rng:   rand.New(rand.NewSource(seed + 200)),
			mode:  inMode,
			fixed: inFixed,
		}
	}

	c, err := NewClientPipe(pr, clientWr, opts...)
	if err != nil {
		t.Fatalf("NewClientPipe: %v", err)
	}
	cleanup := func() {
		respW.Close()
		c.Close()
	}
	return c, cleanup
}

func TestChunkedRealServerWorkload(t *testing.T) {
	cases := []struct {
		name     string
		seed     int64
		bigKiB   int
		nSmall   int
		outMode  fragMode
		outFixed int
		inMode   fragMode
		inFixed  int
		opts     []ClientOption
	}{
		{"random-default", 1, 512, 16, fragRandom, 0, fragNone, 0, nil},
		{"byte-both-packet1024", 2, 16, 6, fragByte, 0, fragByte, 0, []ClientOption{MaxPacket(1024)}},
		{"fixed7-out-fixed13-in-unchecked64k", 3, 64, 8, fragFixed, 7, fragFixed, 13, []ClientOption{MaxPacketUnchecked(65536)}},
		{"chunky-seed7", 7, 256, 12, fragChunky, 4096, fragNone, 0, nil},
	}

	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			dir := t.TempDir()
			rng := rand.New(rand.NewSource(tc.seed))

			smalls := make([]chunkSmallFile, 0, tc.nSmall)
			for i := 0; i < tc.nSmall; i++ {
				d := make([]byte, rng.Intn(20000))
				rng.Read(d)
				name := fmt.Sprintf("s%03d", i)
				if err := os.WriteFile(filepath.Join(dir, name), d, 0o644); err != nil {
					t.Fatal(err)
				}
				smalls = append(smalls, chunkSmallFile{name: name, data: d})
			}

			big := make([]byte, tc.bigKiB<<10)
			rng.Read(big)
			bigPath := filepath.Join(dir, "big")
			if err := os.WriteFile(bigPath, big, 0o644); err != nil {
				t.Fatal(err)
			}
			bigSum := sha256.Sum256(big)

			c, cleanup := startChunkedRealServer(t, dir, tc.seed, tc.outMode, tc.outFixed, tc.inMode, tc.inFixed, tc.opts...)
			defer cleanup()

			// Large file: full streaming download plus a ranged read.
			f, err := c.Open(bigPath)
			if err != nil {
				t.Fatalf("open big: %v", err)
			}
			h := sha256.New()
			n, err := f.WriteTo(h)
			if err != nil {
				t.Fatalf("big WriteTo: %v", err)
			}
			if n != int64(len(big)) || !bytes.Equal(h.Sum(nil), bigSum[:]) {
				t.Fatalf("big content mismatch n=%d", n)
			}
			off := int64(tc.seed%int64(len(big)-1024+1)) % int64(len(big)-1024+1)
			rbuf := make([]byte, 1024)
			if rn, err := f.ReadAt(rbuf, off); err != nil && !errors.Is(err, io.EOF) {
				t.Fatalf("big ReadAt: %v", err)
			} else if rn != 1024 || !bytes.Equal(rbuf, big[off:off+1024]) {
				t.Fatalf("big ReadAt range mismatch rn=%d off=%d", rn, off)
			}
			if err := f.Close(); err != nil {
				t.Fatalf("big close: %v", err)
			}

			// Small files: whole downloads, ranged reads and stats, all at once.
			var wg sync.WaitGroup
			for _, s := range smalls {
				wg.Add(1)
				go func(s chunkSmallFile) {
					defer wg.Done()
					path := filepath.Join(dir, s.name)

					fi, err := c.Stat(path)
					if err != nil {
						t.Errorf("stat %s: %v", s.name, err)
						return
					}
					if fi.Size() != int64(len(s.data)) {
						t.Errorf("stat %s size=%d want %d", s.name, fi.Size(), len(s.data))
					}

					sf, err := c.Open(path)
					if err != nil {
						t.Errorf("open %s: %v", s.name, err)
						return
					}
					defer sf.Close()

					var buf bytes.Buffer
					if _, err := sf.WriteTo(&buf); err != nil {
						t.Errorf("download %s: %v", s.name, err)
						return
					}
					if !bytes.Equal(buf.Bytes(), s.data) {
						t.Errorf("download %s content differs: got %d bytes want %d", s.name, buf.Len(), len(s.data))
						return
					}

					if len(s.data) > 0 {
						off := int(rand.New(rand.NewSource(tc.seed + int64(len(s.name)))).Intn(len(s.data)))
						rb := make([]byte, len(s.data)-off)
						rn, err := sf.ReadAt(rb, int64(off))
						if err != nil && !errors.Is(err, io.EOF) {
							t.Errorf("readat %s@%d: %v", s.name, off, err)
							return
						}
						if rn != len(s.data)-off || !bytes.Equal(rb[:rn], s.data[off:]) {
							t.Errorf("readat %s@%d mismatch rn=%d", s.name, off, rn)
						}
					}
				}(s)
			}

			done := make(chan struct{})
			go func() { wg.Wait(); close(done) }()
			select {
			case <-done:
			case <-time.After(45 * time.Second):
				t.Fatalf("concurrent small-file workload did not finish within 45s")
			}
		})
	}
}
