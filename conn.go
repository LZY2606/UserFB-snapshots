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

// recvBufPool reuses large receive buffers across queries. A buffer checked
// out from the pool is returned to it when the connection closes, which
// happens after QueryWithOptions has finished building the Response. Any
// response data retained by a Response (for example the reference ID filter
// bytes) is copied before the buffer is released.
var recvBufPool = sync.Pool{
	New: func() any {
		return make([]byte, msgBufSize)
	},
}

// getRecvBuf returns a receive buffer from the pool.
func getRecvBuf() []byte {
	return recvBufPool.Get().([]byte)
}

// putRecvBuf returns a receive buffer to the pool.
func putRecvBuf(b []byte) {
	if cap(b) >= msgBufSize {
		recvBufPool.Put(b)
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
		msgBuf:        getRecvBuf(),
		getSystemTime: opt.GetSystemTime,
	}
	return conn, nil
}

func (c *connFallback) Close() error {
	putRecvBuf(c.msgBuf)
	return c.base.Close()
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
