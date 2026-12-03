rpc2
====

[![GoDoc](https://godoc.org/github.com/cenkalti/rpc2?status.png)](https://godoc.org/github.com/cenkalti/rpc2)

rpc2 is a fork of the standard library's net/rpc package.
With net/rpc, only the client can call the server.
With rpc2, the server can call the client too.
Every handler gets a `*Client` argument to make these calls.

Install
--------

    go get github.com/cenkalti/rpc2

Example
-------

The server calls back into the client to report progress while it handles
the client's request.

```go
package main

import (
	"fmt"
	"log"
	"net"

	"github.com/cenkalti/rpc2"
)

func main() {
	serverConn, clientConn := net.Pipe()

	srv := rpc2.NewServer()
	srv.Handle("process", func(client *rpc2.Client, files []string, reply *int) error {
		for _, f := range files {
			// Call back into the client to report progress.
			if err := client.Call("progress", f, nil); err != nil {
				return err
			}
		}
		*reply = len(files)
		return nil
	})
	go srv.ServeConn(serverConn)

	clt := rpc2.NewClient(clientConn)
	clt.Handle("progress", func(client *rpc2.Client, file string, _ *struct{}) error {
		fmt.Println("processed", file)
		return nil
	})
	go clt.Run()

	var n int
	if err := clt.Call("process", []string{"a.jpg", "b.jpg", "c.jpg"}, &n); err != nil {
		log.Fatal(err)
	}
	fmt.Println("done:", n)
}
```

Output:

    processed a.jpg
    processed b.jpg
    processed c.jpg
    done: 3

Graceful shutdown
-----------------

`Server.Shutdown(ctx)` stops the server in a way that lets in-flight work
finish, without guessing dependencies from goroutine IDs or global flags.

```go
ctx, cancel := context.WithTimeout(context.Background(), 10*time.Second)
defer cancel()
if err := srv.Shutdown(ctx); err != nil {
    // ctx.Err(): drain did not finish in time; everything was forced closed.
}
```

What happens when `Shutdown` starts:

1. No new connections are accepted, and `Accept` returns as it unblocks.
2. No new top-level (peer-initiated) requests are dispatched. A request that
   was already received runs to completion, including writing its reply.
3. Reverse calls (server -> client) are refused **unless** they are
   explicitly associated with an in-flight request. Association is
   opt-in and structural, via the request's context:

```go
srv.HandleContext("process", func(ctx context.Context, c *rpc2.Client, files []string, reply *int) error {
    for _, f := range files {
        // The context passed to CallContext carries the association with
        // this request, so the callback may finish even after Shutdown starts.
        if err := c.CallContext(ctx, "progress", f, nil); err != nil {
            return err
        }
    }
    *reply = files
    return nil
})
```

`Client.CallContext(ctx, ...)` is the only way to make an associated
reverse call; it looks for the request scope carried by the handler
context, so no goroutine identity is involved. `Server.HandleContext`
should be used for any handler that needs to make associated reverse
calls; a plain `Handle` handler receives a `*Client` but no scope, so its
reverse calls are treated as unassociated and refused during draining.

Draining completes when every accepted request has returned and every
associated reverse call has a response (or has been withdrawn). `Shutdown`
then closes the connections and returns `nil`.

If the context expires first, `Shutdown` forces the shutdown: every
connection's codec is closed to unblock reads and writes, pending calls
receive `ErrShutdown` (or the transport error) on their `Done` channel
exactly once, `DisconnectNotify` is closed exactly once, and `Shutdown`
returns `ctx.Err()`. It never waits on a blocked codec read or write.

### Behaviour of the existing APIs after shutdown starts

| API | Behaviour |
| --- | --- |
| `Server.HandleContext` / `Client.HandleContext` | Handlers receive a `context.Context` carrying the request scope. |
| `Client.CallContext(ctx, ...)` | Associated reverse call; allowed to complete during draining while the request is in flight. Stops waiting when `ctx` is done, but the underlying call remains pending so its reply is still consumed. |
| `Client.CallWithContext(ctx, ...)`, `Client.Call(...)` | Unassociated reverse call: allowed before draining, refused with `ErrShutdown` once draining has begun. `ctx` only bounds the caller's wait. |
| `Client.Go(...)` | Unassociated; returns a `Call` whose `Done` strobes once with `ErrShutdown` if refused. |
| `Client.Notify(...)` | Unassociated one-way message; refused with `ErrShutdown` once draining has begun. |
| `Client.NotifyContext(ctx, ...)` | One-way message associated with the request scope; allowed during draining while the request is in flight. |
| Blocking mode (`SetBlocking(true)`) | A top-level request already being handled in blocking mode still completes after draining starts. Because the read loop is occupied, requests that arrive behind it are not read until it returns, then rejected as above. |
| Plain `Client.Close()` | Unchanged: waits for active calls, marks the connection closing, and closes the codec. |

Notifications from a remote peer are handled exactly like top-level
requests: refused after draining starts (their bodies are still consumed so
in-flight reverse responses keep flowing).

The gob and jsonrpc codecs share the same entry points and semantics:
`rpc2.NewGobCodec` / `jsonrpc.NewJSONCodec` with `ServeCodec`, `ServeCodec
WithState`, `ServeConn`, or `NewClientWithCodec` all participate in shutdown
through the same `Server` connection tracking.
