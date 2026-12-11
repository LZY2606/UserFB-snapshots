// Copyright © Brett Vickers.
// Use of this source code is governed by a BSD-style
// license that can be found in the LICENSE file.

package ntp

import (
	"net"
	"sync"
	"time"

	"golang.org/x/net/ipv4"
)

const (
	msgBufSize = 8192
	oobBufSize = 128
)

// Connection read buffers are pooled because a high-frequency gateway polls
// the NTP server repeatedly and each query creates a connection. The buffers
// are returned to the pool when the connection closes; callers that retain
// slices into a read buffer must copy the data first (the Response does so
// for the reference-ID filter values).
var (
	msgBufPool = sync.Pool{
		New: func() any { return make([]byte, msgBufSize) },
	}
	oobBufPool = sync.Pool{
		New: func() any { return make([]byte, oobBufSize) },
	}
)

func acquireMsgBuf() []byte {
	return msgBufPool.Get().([]byte)
}

func releaseMsgBuf(b []byte) {
	if b != nil && cap(b) == msgBufSize {
		msgBufPool.Put(b[:msgBufSize])
	}
}

func acquireOobBuf() []byte {
	return oobBufPool.Get().([]byte)
}

func releaseOobBuf(b []byte) {
	if b != nil && cap(b) == oobBufSize {
		oobBufPool.Put(b[:oobBufSize])
	}
}

// conn is a wrapper for an underlying net.Conn type. It provides
// platform-specific support for reading kernel timestamps when available.
type conn interface {
	// Close the connection.
	Close() error

	// Read a message from the connection. It returns the received message,
	// the kernel receive timestamp (if available), and any error encountered.
	// If kernel timestamps are unavailable, it returns the less precise
	// software-based system timestamp instead. The returned slice aliases a
	// buffer owned by the connection and remains valid only until the next
	// call to Read.
	Read() (b []byte, recvTime time.Time, err error)

	// Write a message to the connection.
	Write(b []byte) (n int, err error)
}

func applyOptions(c net.Conn, opt *QueryOptions) error {
	if opt.TTL != 0 {
		ipconn := ipv4.NewConn(c)
		if err := ipconn.SetTTL(opt.TTL); err != nil {
			return err
		}
	}

	err := c.SetDeadline(time.Now().Add(opt.Timeout))
	return err
}

// connFallback is a fallback implementation of the conn interface, used
// when only software-based timestamps are available.
type connFallback struct {
	base          net.Conn
	msgBuf        []byte
	getSystemTime func() time.Time
}

func newConnFallback(base net.Conn, opt *QueryOptions) (conn, error) {
	if err := applyOptions(base, opt); err != nil {
		return nil, err
	}

	conn := &connFallback{
		base:          base,
		msgBuf:        acquireMsgBuf(),
		getSystemTime: opt.GetSystemTime,
	}
	return conn, nil
}

func (c *connFallback) Close() error {
	err := c.base.Close()
	releaseMsgBuf(c.msgBuf)
	c.msgBuf = nil
	return err
}

func (c *connFallback) Read() (b []byte, recvTime time.Time, err error) {
	n, err := c.base.Read(c.msgBuf)
	if err != nil {
		return nil, time.Time{}, err
	}
	return c.msgBuf[:n], c.getSystemTime(), nil
}

func (c *connFallback) Write(b []byte) (n int, err error) {
	return c.base.Write(b)
}
