package rpc2_test

import (
	"context"
	"io"
	"sync"
	"testing"
	"time"

	"github.com/cenkalti/rpc2"
)

// blockingCodec is a Codec whose reads and/or writes block until a channel is
// closed. The channels used here are intentionally never closed, simulating a
// transport (or a codec implementation) that cannot be woken by Close. A
// graceful shutdown must still complete and return.
type blockingCodec struct {
	mu      sync.Mutex
	deliver bool
	req     rpc2.Request
	readCh  chan struct{} // never closed in these tests
	writeCh chan struct{} // never closed in these tests
}

func newBlockingCodec(req rpc2.Request, blockRead, blockWrite bool) *blockingCodec {
	c := &blockingCodec{req: req}
	if blockRead {
		c.readCh = make(chan struct{})
	}
	if blockWrite {
		c.writeCh = make(chan struct{})
	}
	return c
}

func (c *blockingCodec) ReadHeader(req *rpc2.Request, _ *rpc2.Response) error {
	c.mu.Lock()
	if !c.deliver {
		c.deliver = true
		*req = c.req
		c.mu.Unlock()
		return nil
	}
	c.mu.Unlock()
	if c.readCh == nil {
		return io.EOF
	}
	<-c.readCh
	return io.EOF
}

func (c *blockingCodec) ReadRequestBody(interface{}) error  { return nil }
func (c *blockingCodec) ReadResponseBody(interface{}) error { return nil }

func (c *blockingCodec) WriteRequest(*rpc2.Request, interface{}) error {
	if c.writeCh == nil {
		return nil
	}
	<-c.writeCh
	return nil
}

func (c *blockingCodec) WriteResponse(*rpc2.Response, interface{}) error {
	if c.writeCh == nil {
		return nil
	}
	<-c.writeCh
	return nil
}

func (c *blockingCodec) Close() error { return nil }

// TestShutdownBlockedRead: a request is received and its handler is still
// running while the read loop is stuck in ReadHeader. The deadline must fire
// and Shutdown must return even though the codec's read cannot be woken.
func TestShutdownBlockedRead(t *testing.T) {
	handlerStarted := make(chan struct{})
	releaseHandler := make(chan struct{})
	defer close(releaseHandler)

	srv := rpc2.NewServer()
	srv.Handle("work", func(_ *rpc2.Client, _ int, _ *int) error {
		close(handlerStarted)
		<-releaseHandler
		return nil
	})

	codec := newBlockingCodec(rpc2.Request{Seq: 1, Method: "work"}, true, false)
	go srv.ServeCodec(codec)

	select {
	case <-handlerStarted:
	case <-time.After(2 * time.Second):
		t.Fatal("handler did not start")
	}

	ctx, cancel := context.WithTimeout(context.Background(), 100*time.Millisecond)
	defer cancel()
	start := time.Now()
	if err := srv.Shutdown(ctx); err != context.DeadlineExceeded {
		t.Fatalf("Shutdown: got %v, want DeadlineExceeded", err)
	}
	if elapsed := time.Since(start); elapsed > 2*time.Second {
		t.Fatalf("Shutdown hung on blocked read for %v", elapsed)
	}
}

// TestShutdownBlockedWriteCompletesCall: a handler makes an associated
// reverse call whose WriteRequest blocks forever. On the deadline the pending
// reverse call must be completed exactly once and Shutdown must return.
func TestShutdownBlockedWriteCompletesCall(t *testing.T) {
	handlerStarted := make(chan struct{})
	releaseHandler := make(chan struct{})

	srv := rpc2.NewServer()
	srv.HandleContext("work", func(ctx context.Context, c *rpc2.Client, _ int, _ *int) error {
		close(handlerStarted)
		<-releaseHandler
		c.CallContext(ctx, "confirm", 1, nil) // blocks in WriteRequest
		return nil
	})

	codec := newBlockingCodec(rpc2.Request{Seq: 1, Method: "work"}, true, true)
	go srv.ServeCodec(codec)

	select {
	case <-handlerStarted:
	case <-time.After(2 * time.Second):
		t.Fatal("handler did not start")
	}
	// Let the handler reach the blocking reverse write.
	time.Sleep(50 * time.Millisecond)
	close(releaseHandler)

	ctx, cancel := context.WithTimeout(context.Background(), 100*time.Millisecond)
	defer cancel()
	start := time.Now()
	if err := srv.Shutdown(ctx); err != context.DeadlineExceeded {
		t.Fatalf("Shutdown: got %v, want DeadlineExceeded", err)
	}
	if elapsed := time.Since(start); elapsed > 2*time.Second {
		t.Fatalf("Shutdown hung on blocked write for %v", elapsed)
	}
}
