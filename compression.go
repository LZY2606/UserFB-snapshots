// Copyright 2017 The Gorilla WebSocket Authors. All rights reserved.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

package websocket

import (
	"compress/flate"
	"errors"
	"io"
	"strings"
	"sync"
)

const (
	minCompressionLevel     = -2 // flate.HuffmanOnly not defined in Go < 1.6
	maxCompressionLevel     = flate.BestCompression
	defaultCompressionLevel = 1
)

var (
	flateWriterPools [maxCompressionLevel - minCompressionLevel + 1]sync.Pool
	flateReaderPool  = sync.Pool{New: func() interface{} {
		return flate.NewReader(nil)
	}}
)

func decompressNoContextTakeover(r io.Reader) io.ReadCloser {
	const tail =
	// Add four bytes as specified in RFC
	"\x00\x00\xff\xff" +
		// Add final block to squelch unexpected EOF error from flate reader.
		"\x01\x00\x00\xff\xff"

	fr, _ := flateReaderPool.Get().(io.ReadCloser)
	mr := io.MultiReader(r, strings.NewReader(tail))
	if err := fr.(flate.Resetter).Reset(mr, nil); err != nil {
		// Reset never fails, but handle error in case that changes.
		fr = flate.NewReader(mr)
	}
	return &flateReadWrapper{fr}
}

func isValidCompressionLevel(level int) bool {
	return minCompressionLevel <= level && level <= maxCompressionLevel
}

func compressNoContextTakeover(w io.WriteCloser, level int) io.WriteCloser {
	p := &flateWriterPools[level-minCompressionLevel]
	tw := &truncWriter{w: w}
	fw, _ := p.Get().(*flate.Writer)
	if fw == nil {
		fw, _ = flate.NewWriter(tw, level)
	} else {
		fw.Reset(tw)
	}
	return &flateWriteWrapper{fw: fw, tw: tw, p: p}
}

// truncWriter is an io.Writer that writes all but the last four bytes of the
// stream to another io.Writer.
type truncWriter struct {
	w io.WriteCloser
	n int
	p [4]byte
}

func (w *truncWriter) Write(p []byte) (int, error) {
	n := 0

	// fill buffer first for simplicity.
	if w.n < len(w.p) {
		n = copy(w.p[w.n:], p)
		p = p[n:]
		w.n += n
		if len(p) == 0 {
			return n, nil
		}
	}

	m := len(p)
	if m > len(w.p) {
		m = len(w.p)
	}

	if nn, err := w.w.Write(w.p[:m]); err != nil {
		return n + nn, err
	}

	copy(w.p[:], w.p[m:])
	copy(w.p[len(w.p)-m:], p[len(p)-m:])
	nn, err := w.w.Write(p[:len(p)-m])
	return n + nn, err
}

type flateWriteWrapper struct {
	fw *flate.Writer
	tw *truncWriter
	p  *sync.Pool
}

func (w *flateWriteWrapper) Write(p []byte) (int, error) {
	if w.fw == nil {
		return 0, errWriteClosed
	}
	return w.fw.Write(p)
}

func (w *flateWriteWrapper) Close() error {
	if w.fw == nil {
		return errWriteClosed
	}
	err1 := w.fw.Flush()
	w.p.Put(w.fw)
	w.fw = nil
	if w.tw.p != [4]byte{0, 0, 0xff, 0xff} {
		return errors.New("websocket: internal error, unexpected bytes at end of flate stream")
	}
	err2 := w.tw.w.Close()
	if err1 != nil {
		return err1
	}
	return err2
}

type flateReadWrapper struct {
	fr io.ReadCloser
}

func (r *flateReadWrapper) Read(p []byte) (int, error) {
	if r.fr == nil {
		return 0, io.ErrClosedPipe
	}
	n, err := r.fr.Read(p)
	if err == io.EOF {
		// Preemptively place the reader back in the pool. This helps with
		// scenarios where the application does not call NextReader() soon after
		// this final read.
		r.Close()
	}
	return n, err
}

func (r *flateReadWrapper) Close() error {
	if r.fr == nil {
		return io.ErrClosedPipe
	}
	err := r.fr.Close()
	flateReaderPool.Put(r.fr)
	r.fr = nil
	return err
}

// deflateTail is the byte sequence appended to a compressed message payload
// when decompressing with no context takeover. The first four bytes restore
// the sync marker stripped by truncWriter on the write side; the remaining
// bytes add a final empty stored block so that the flate reader reaches EOF
// instead of reporting an unexpected end of stream.
var deflateTail = []byte{
	0x00, 0x00, 0xff, 0xff, // sync marker
	0x01, 0x00, 0x00, 0xff, 0xff, // final empty stored block
}

// deflateSource is the io.Reader fed to the flate decompressor by the
// allocation-free ReadMessage path. It concatenates the frame payloads
// returned by a messageReader with the fixed deflateTail. A single instance
// is reused across messages and reset with reset.
type deflateSource struct {
	r       *messageReader
	tailPos int
	inTail  bool
}

func (s *deflateSource) reset(r *messageReader) {
	s.r = r
	s.tailPos = 0
	s.inTail = false
}

func (s *deflateSource) Read(p []byte) (int, error) {
	if !s.inTail {
		n, err := s.r.Read(p)
		if err != io.EOF {
			return n, err
		}
		// The message frames are exhausted. Move on to the fixed tail. A
		// reader may return data together with io.EOF; hand that data to the
		// caller first and serve the tail on the next call.
		s.inTail = true
		if n > 0 {
			return n, nil
		}
	}
	if s.tailPos >= len(deflateTail) {
		return 0, io.EOF
	}
	n := copy(p, deflateTail[s.tailPos:])
	s.tailPos += n
	return n, nil
}

// messageDecompReader is a reusable decompressing reader for the ReadMessage
// fast path. It borrows the pooled flate reader just like
// decompressNoContextTakeover, but keeps the MultiReader, tail reader and
// wrapper objects alive on the Conn so that reading a small message does not
// allocate a fresh reader chain.
type messageDecompReader struct {
	fr     io.ReadCloser
	source deflateSource
}

func (d *messageDecompReader) reset(r *messageReader) {
	d.source.reset(r)
	fr, _ := flateReaderPool.Get().(io.ReadCloser)
	if fr == nil {
		fr = flate.NewReader(&d.source)
	} else if rr, ok := fr.(flate.Resetter); ok {
		if err := rr.Reset(&d.source, nil); err != nil {
			// Reset never fails for a valid source, but fall back to a fresh
			// reader if it ever does.
			fr = flate.NewReader(&d.source)
		}
	} else {
		fr = flate.NewReader(&d.source)
	}
	d.fr = fr
}

func (d *messageDecompReader) Read(p []byte) (int, error) {
	if d.fr == nil {
		return 0, io.ErrClosedPipe
	}
	n, err := d.fr.Read(p)
	if err == io.EOF {
		d.close()
	}
	return n, err
}

func (d *messageDecompReader) Close() error {
	d.close()
	return nil
}

func (d *messageDecompReader) close() {
	if d.fr != nil {
		_ = d.fr.Close()
		flateReaderPool.Put(d.fr)
		d.fr = nil
	}
}
