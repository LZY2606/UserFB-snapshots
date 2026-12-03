package rpc2_test

import (
	"context"
	"net"
	"sync"
	"testing"
	"time"

	"github.com/cenkalti/rpc2"
)

// fakeListener is an in-memory net.Listener. Accept blocks until a connection
// is pushed or Close is called; Close unblocks Accept with net.ErrClosed. It
// lets the shutdown tests exercise Server.Accept without opening a real port.
type fakeListener struct {
	conns  chan net.Conn
	closed chan struct{}
	once   sync.Once
}

func newFakeListener() *fakeListener {
	return &fakeListener{
		conns:  make(chan net.Conn),
		closed: make(chan struct{}),
	}
}

func (l *fakeListener) Accept() (net.Conn, error) {
	select {
	case c := <-l.conns:
		return c, nil
	case <-l.closed:
		return nil, net.ErrClosed
	}
}

func (l *fakeListener) Close() error {
	l.once.Do(func() { close(l.closed) })
	return nil
}

func (l *fakeListener) Addr() net.Addr { return fakeAddr{} }

type fakeAddr struct{}

func (fakeAddr) Network() string { return "fake" }
func (fakeAddr) String() string  { return "fake" }

// TestShutdownClosesListener checks that Shutdown closes the listeners
// registered through Accept, so Accept returns on its own.
func TestShutdownClosesListener(t *testing.T) {
	lis := newFakeListener()
	srv := rpc2.NewServer()

	acceptReturned := make(chan struct{})
	go func() {
		srv.Accept(lis)
		close(acceptReturned)
	}()

	ctx, cancel := context.WithTimeout(context.Background(), time.Second)
	defer cancel()
	done := make(chan error, 1)
	go func() { done <- srv.Shutdown(ctx) }()

	select {
	case <-acceptReturned:
	case <-time.After(2 * time.Second):
		t.Fatal("Accept did not return after Shutdown")
	}
	select {
	case err := <-done:
		if err != nil {
			t.Fatalf("Shutdown: %v", err)
		}
	case <-time.After(2 * time.Second):
		t.Fatal("Shutdown did not finish")
	}
}

// TestServeConnGobEntry covers the ServeConn/NewClient public entry points
// (gob) with a graceful-request drain, as opposed to ServeCodec/...WithCodec.
func TestServeConnGobEntry(t *testing.T) {
	serverConn, clientConn := net.Pipe()
	defer serverConn.Close()
	defer clientConn.Close()

	started := make(chan struct{})
	release := make(chan struct{})

	srv := rpc2.NewServer()
	srv.HandleContext("work", func(ctx context.Context, c *rpc2.Client, _ int, reply *int) error {
		close(started)
		<-release
		var ack int
		if err := c.CallContext(ctx, "confirm", 1, &ack); err != nil {
			return err
		}
		*reply = ack
		return nil
	})
	serverDone := make(chan struct{})
	go func() {
		srv.ServeConn(serverConn)
		close(serverDone)
	}()

	clt := rpc2.NewClient(clientConn)
	clt.Handle("confirm", func(_ *rpc2.Client, _ int, reply *int) error {
		*reply = 42
		return nil
	})
	go clt.Run()
	defer clt.Close()

	type result struct {
		n   int
		err error
	}
	callDone := make(chan result, 1)
	go func() {
		var n int
		callDone <- result{n, clt.Call("work", 1, &n)}
	}()
	select {
	case <-started:
	case <-time.After(2 * time.Second):
		t.Fatal("handler did not start")
	}

	shutdownDone := make(chan error, 1)
	go func() { shutdownDone <- srv.Shutdown(context.Background()) }()
	time.Sleep(50 * time.Millisecond)
	close(release)

	select {
	case r := <-callDone:
		if r.err != nil {
			t.Fatalf("call: %v", r.err)
		}
		if r.n != 42 {
			t.Fatalf("reply: got %d, want 42", r.n)
		}
	case <-time.After(2 * time.Second):
		t.Fatal("call did not complete")
	}
	select {
	case err := <-shutdownDone:
		if err != nil {
			t.Fatalf("Shutdown: %v", err)
		}
	case <-time.After(2 * time.Second):
		t.Fatal("Shutdown did not finish")
	}
	select {
	case <-serverDone:
	case <-time.After(2 * time.Second):
		t.Fatal("ServeConn did not return")
	}
}
