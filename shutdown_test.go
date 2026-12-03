package rpc2_test

import (
	"context"
	"fmt"
	"io"
	"net"
	"testing"
	"time"

	"github.com/cenkalti/rpc2"
	"github.com/cenkalti/rpc2/jsonrpc"
)

// pipeCodecs builds one codec on each end of a net.Pipe.
type pipeCodecs struct {
	name      string
	newServer func(net.Conn) rpc2.Codec
	newClient func(net.Conn) rpc2.Codec
}

func codecCases() []pipeCodecs {
	gob := func(c net.Conn) rpc2.Codec { return rpc2.NewGobCodec(c) }
	json := func(c net.Conn) rpc2.Codec { return jsonrpc.NewJSONCodec(c) }
	return []pipeCodecs{
		{"gob", gob, gob},
		{"jsonrpc", json, json},
	}
}

// TestShutdownNaturalDrain checks that a request already being handled
// completes after Shutdown starts, along with its explicitly associated
// reverse callback, while a new top-level call started after shutdown is
// refused. Drain ends naturally without hitting the deadline.
func TestShutdownNaturalDrain(t *testing.T) {
	for _, p := range codecCases() {
		t.Run(p.name, func(t *testing.T) {
			serverConn, clientConn := net.Pipe()
			defer serverConn.Close()
			defer clientConn.Close()

			handlerStarted := make(chan struct{})
			letHandlerFinish := make(chan struct{})
			reverseDone := make(chan struct{})

			srv := rpc2.NewServer()
			srv.HandleContext("work", func(ctx context.Context, c *rpc2.Client, _ int, reply *int) error {
				close(handlerStarted)
				<-letHandlerFinish
				// Explicitly associated reverse call: must be allowed to
				// complete after draining has started.
				var ack int
				if err := c.CallContext(ctx, "confirm", 7, &ack); err != nil {
					return fmt.Errorf("reverse call failed: %w", err)
				}
				close(reverseDone)
				*reply = ack
				return nil
			})

			serverDone := make(chan struct{})
			go func() {
				srv.ServeCodec(p.newServer(serverConn))
				close(serverDone)
			}()

			clt := rpc2.NewClientWithCodec(p.newClient(clientConn))
			started := make(chan struct{})
			clt.Handle("confirm", func(_ *rpc2.Client, args int, reply *int) error {
				close(started)
				*reply = args + 1
				return nil
			})
			go clt.Run()
			defer clt.Close()

			type result struct {
				n   int
				err error
			}
			workDone := make(chan result, 1)
			go func() {
				var n int
				err := clt.Call("work", 1, &n)
				workDone <- result{n, err}
			}()

			select {
			case <-handlerStarted:
			case <-time.After(2 * time.Second):
				t.Fatal("handler did not start")
			}

			shutdownDone := make(chan error, 1)
			go func() { shutdownDone <- srv.Shutdown(context.Background()) }()

			// Give Shutdown a moment to flip the server into draining, then
			// fire a brand-new top-level call. It must be rejected.
			time.Sleep(50 * time.Millisecond)
			var ignored int
			err := clt.Call("work", 2, &ignored)
			// The server rejects the new call with ErrShutdown. Depending on
			// timing the client may instead observe the connection close
			// before it sees that response; both are valid refusals.
			if err != rpc2.ErrShutdown && err != rpc2.ServerError(rpc2.ErrShutdown.Error()) {
				t.Fatalf("new top-level call during shutdown: got %v, want ErrShutdown", err)
			}

			// The in-flight handler now resumes and makes its reverse call.
			close(letHandlerFinish)
			select {
			case <-reverseDone:
			case <-time.After(2 * time.Second):
				t.Fatal("associated reverse call did not complete")
			}
			select {
			case <-started:
			default:
				t.Fatal("reverse handler never ran")
			}

			select {
			case r := <-workDone:
				if r.err != nil {
					t.Fatalf("in-flight call: %v", r.err)
				}
				if r.n != 8 {
					t.Fatalf("in-flight reply: got %d, want 8", r.n)
				}
			case <-time.After(2 * time.Second):
				t.Fatal("in-flight call did not complete")
			}

			select {
			case err := <-shutdownDone:
				if err != nil {
					t.Fatalf("Shutdown returned %v, want nil", err)
				}
			case <-time.After(2 * time.Second):
				t.Fatal("Shutdown did not finish after drain")
			}
			select {
			case <-serverDone:
			case <-time.After(2 * time.Second):
				t.Fatal("ServeCodec did not return")
			}
			select {
			case <-clt.DisconnectNotify():
			case <-time.After(2 * time.Second):
				t.Fatal("DisconnectNotify not closed")
			}
		})
	}
}

// TestShutdownDeadlineForces checks that a deadline expires while a handler is
// still stuck and that the forced shutdown completes the pending call and the
// disconnect notification exactly once, even though the handler keeps
// running.
func TestShutdownDeadlineForces(t *testing.T) {
	for _, p := range codecCases() {
		t.Run(p.name, func(t *testing.T) {
			serverConn, clientConn := net.Pipe()
			defer serverConn.Close()
			defer clientConn.Close()

			handlerStarted := make(chan struct{})
			releaseHandler := make(chan struct{})
			defer close(releaseHandler)

			srv := rpc2.NewServer()
			srv.Handle("stuck", func(_ *rpc2.Client, _ int, _ *int) error {
				close(handlerStarted)
				<-releaseHandler
				return nil
			})

			serverDone := make(chan struct{})
			go func() {
				srv.ServeCodec(p.newServer(serverConn))
				close(serverDone)
			}()

			clt := rpc2.NewClientWithCodec(p.newClient(clientConn))
			go clt.Run()
			defer clt.Close()

			done := make(chan *rpc2.Call, 1)
			call := clt.Go("stuck", 1, nil, done)
			select {
			case <-handlerStarted:
			case <-time.After(2 * time.Second):
				t.Fatal("handler did not start")
			}

			ctx, cancel := context.WithTimeout(context.Background(), 100*time.Millisecond)
			defer cancel()
			if err := srv.Shutdown(ctx); err != context.DeadlineExceeded {
				t.Fatalf("Shutdown: got %v, want DeadlineExceeded", err)
			}

			// The forced shutdown must have completed the pending call exactly
			// once. This call belongs to the client, so the error it observes
			// comes from the closed transport (EOF variants) or from the
			// shutdown marker; either is a legitimate single completion.
			select {
			case got := <-done:
				if got != call {
					t.Fatalf("Done produced a different Call: %p != %p", got, call)
				}
				if got.Error == nil || got.Error == context.DeadlineExceeded {
					t.Fatalf("pending call error: got %v, want a transport/shutdown error", got.Error)
				}
			case <-time.After(2 * time.Second):
				t.Fatal("pending call Done not signalled")
			}
			// No second completion for the same call.
			select {
			case got := <-done:
				t.Fatalf("pending call completed twice: %v", got)
			case <-time.After(50 * time.Millisecond):
			}

			select {
			case <-clt.DisconnectNotify():
			case <-time.After(2 * time.Second):
				t.Fatal("DisconnectNotify not closed")
			}

			// Drain must not hang on the still-running handler.
			select {
			case <-serverDone:
			case <-time.After(2 * time.Second):
				t.Fatal("ServeCodec did not return after forced shutdown")
			}
		})
	}
}

// TestShutdownBlockingMode verifies the blocking-mode compatibility rule: a
// request already in the read loop when draining starts still completes while
// a request issued afterwards is refused. A blocking handler cannot await a
// reverse response (the read loop is busy running it), so this test only
// checks that the in-flight request keeps its reply path. OnConnect switches
// the server connection to blocking mode before any request is sent.
func TestShutdownBlockingMode(t *testing.T) {
	for _, p := range codecCases() {
		t.Run(p.name, func(t *testing.T) {
			serverConn, clientConn := net.Pipe()
			defer serverConn.Close()
			defer clientConn.Close()

			handlerStarted := make(chan struct{})
			letHandlerFinish := make(chan struct{})

			srv := rpc2.NewServer()
			srv.OnConnect(func(c *rpc2.Client) { c.SetBlocking(true) })
			srv.Handle("work", func(_ *rpc2.Client, args int, reply *int) error {
				close(handlerStarted)
				<-letHandlerFinish
				*reply = args * 10
				return nil
			})
			serverDone := make(chan struct{})
			go func() {
				srv.ServeCodec(p.newServer(serverConn))
				close(serverDone)
			}()

			clt := rpc2.NewClientWithCodec(p.newClient(clientConn))
			go clt.Run()
			defer clt.Close()

			type result struct {
				n   int
				err error
			}
			firstDone := make(chan result, 1)
			go func() {
				var n int
				firstDone <- result{n, clt.Call("work", 2, &n)}
			}()
			select {
			case <-handlerStarted:
			case <-time.After(2 * time.Second):
				t.Fatal("handler did not start")
			}

			// Shutdown starts while the first handler is still blocked, so it
			// is in the "already accepted" set.
			shutdownDone := make(chan error, 1)
			go func() { shutdownDone <- srv.Shutdown(context.Background()) }()
			time.Sleep(50 * time.Millisecond)

			// Now release the first handler; it makes its associated reverse
			// call, which must be allowed.
			close(letHandlerFinish)
			select {
			case r := <-firstDone:
				if r.err != nil {
					t.Fatalf("first call: %v", r.err)
				}
				if r.n != 20 {
					t.Fatalf("first reply: got %d, want 20", r.n)
				}
			case <-time.After(2 * time.Second):
				t.Fatal("first call did not complete")
			}

			// A second top-level call issued now is refused. While draining it
			// is rejected with ErrShutdown; if drain finished first the
			// connection is already closed and the client sees EOF. Both are
			// legitimate refusals; the point is that it never runs.
			var ignored int
			err := clt.Call("work", 3, &ignored)
			if err != rpc2.ErrShutdown && err != rpc2.ServerError(rpc2.ErrShutdown.Error()) && err != io.ErrUnexpectedEOF && err != io.EOF {
				t.Fatalf("second top-level call: got %v, want a shutdown refusal", err)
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
				t.Fatal("ServeCodec did not return")
			}
		})
	}
}

// reverse call made without the request's context scope is refused, while
// notifications behave the same way.
func TestShutdownRejectsUnassociatedReverse(t *testing.T) {
	for _, p := range codecCases() {
		t.Run(p.name, func(t *testing.T) {
			serverConn, clientConn := net.Pipe()
			defer serverConn.Close()
			defer clientConn.Close()

			handlerStarted := make(chan struct{})
			releaseHandler := make(chan struct{})
			reverseResult := make(chan error, 2)

			srv := rpc2.NewServer()
			srv.Handle("work", func(c *rpc2.Client, _ int, _ *int) error {
				close(handlerStarted)
				<-releaseHandler
				// No request context: this call has no explicit association
				// with the in-flight request, so draining must refuse it.
				reverseResult <- c.Call("confirm", 1, nil)
				reverseResult <- c.Notify("event", 1)
				return nil
			})
			serverDone := make(chan struct{})
			go func() {
				srv.ServeCodec(p.newServer(serverConn))
				close(serverDone)
			}()

			clt := rpc2.NewClientWithCodec(p.newClient(clientConn))
			clt.Handle("confirm", func(_ *rpc2.Client, _ int, _ *int) error { return nil })
			clt.Handle("event", func(_ *rpc2.Client, _ int, _ *struct{}) error { return nil })
			go clt.Run()
			defer clt.Close()

			workDone := make(chan error, 1)
			go func() {
				var n int
				workDone <- clt.Call("work", 1, &n)
			}()
			select {
			case <-handlerStarted:
			case <-time.After(2 * time.Second):
				t.Fatal("handler did not start")
			}

			shutdownDone := make(chan error, 1)
			go func() { shutdownDone <- srv.Shutdown(context.Background()) }()
			time.Sleep(50 * time.Millisecond)
			close(releaseHandler)

			for i := 0; i < 2; i++ {
				select {
				case err := <-reverseResult:
					if err != rpc2.ErrShutdown {
						t.Fatalf("unassociated reverse #%d: got %v, want ErrShutdown", i, err)
					}
				case <-time.After(2 * time.Second):
					t.Fatal("handler did not report reverse result")
				}
			}
			select {
			case err := <-workDone:
				if err != nil {
					t.Fatalf("in-flight call: %v", err)
				}
			case <-time.After(2 * time.Second):
				t.Fatal("in-flight call did not complete")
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
				t.Fatal("ServeCodec did not return")
			}
		})
	}
}
