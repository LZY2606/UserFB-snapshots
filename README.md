# melody

![Build Status](https://github.com/olahol/melody/actions/workflows/test.yml/badge.svg)
[![Codecov](https://img.shields.io/codecov/c/github/olahol/melody)](https://app.codecov.io/github/olahol/melody)
[![Go Report Card](https://goreportcard.com/badge/github.com/olahol/melody)](https://goreportcard.com/report/github.com/olahol/melody)
[![GoDoc](https://godoc.org/github.com/olahol/melody?status.svg)](https://godoc.org/github.com/olahol/melody)

> :notes: Minimalist websocket framework for Go.

Melody is websocket framework based on [github.com/gorilla/websocket](https://github.com/gorilla/websocket)
that abstracts away the tedious parts of handling websockets. It gets out of
your way so you can write real-time apps. Features include:

* [x] Clear and easy interface similar to `net/http` or Gin.
* [x] A simple way to broadcast to all or selected connected sessions.
* [x] Message buffers making concurrent writing safe.
* [x] Automatic handling of sending ping/pong heartbeats that timeout broken sessions.
* [x] Store data on sessions.

## Install

```bash
go get github.com/olahol/melody
```

## [Example: chat](https://github.com/olahol/melody/tree/master/examples/chat)

[![Chat](https://cdn.rawgit.com/olahol/melody/master/examples/chat/demo.gif "Demo")](https://github.com/olahol/melody/tree/master/examples/chat)

```go
package main

import (
	"net/http"

	"github.com/olahol/melody"
)

func main() {
	m := melody.New()

	http.HandleFunc("/", func(w http.ResponseWriter, r *http.Request) {
		http.ServeFile(w, r, "index.html")
	})

	http.HandleFunc("/ws", func(w http.ResponseWriter, r *http.Request) {
		m.HandleRequest(w, r)
	})

	m.HandleMessage(func(s *melody.Session, msg []byte) {
		m.Broadcast(msg)
	})

	http.ListenAndServe(":5000", nil)
}
```

## [Example: gophers](https://github.com/olahol/melody/tree/master/examples/gophers)

[![Gophers](https://cdn.rawgit.com/olahol/melody/master/examples/gophers/demo.gif "Demo")](https://github.com/olahol/melody/tree/master/examples/gophers)

```go
package main

import (
	"fmt"
	"net/http"
	"sync/atomic"

	"github.com/olahol/melody"
)

var idCounter atomic.Int64

func main() {
	m := melody.New()

	http.HandleFunc("/", func(w http.ResponseWriter, r *http.Request) {
		http.ServeFile(w, r, "index.html")
	})

	http.HandleFunc("/ws", func(w http.ResponseWriter, r *http.Request) {
		m.HandleRequest(w, r)
	})

	m.HandleConnect(func(s *melody.Session) {
		id := idCounter.Add(1)

		s.Set("id", id)

		s.Write([]byte(fmt.Sprintf("iam %d", id)))
	})

	m.HandleDisconnect(func(s *melody.Session) {
		if id, ok := s.Get("id"); ok {
			m.BroadcastOthers([]byte(fmt.Sprintf("dis %d", id)), s)
		}
	})

	m.HandleMessage(func(s *melody.Session, msg []byte) {
		if id, ok := s.Get("id"); ok {
			m.BroadcastOthers([]byte(fmt.Sprintf("set %d %s", id, msg)), s)
		}
	})

	http.ListenAndServe(":5000", nil)
}
```

### [More examples](https://github.com/olahol/melody/tree/master/examples)

## Graceful Shutdown and the calc-server example

`Melody.Shutdown(ctx context.Context) error` stops the instance before it
stops serving: the admission switch is ordered against upgrades and message
processing, so every message already admitted runs its callback exactly once
(in both `Config.ConcurrentMessageHandling` modes; the default mode still
handles each connection sequentially). Accepted callbacks may keep replying
through `Session.Write`, `Session.WriteBinary` and the deadline variants;
after all callbacks of a connection return, its send admission is sealed
(later sends return `ErrShuttingDown`), queued and in-flight reply frames are
written and their sent callbacks run, then a `1001 Going Away` close frame is
sent and the transport is closed. `HandleDisconnect` fires exactly once and
only after that connection's accepted callbacks have returned. `Shutdown`
returns nil only after upgrade work, callbacks, pending writes and disconnect
notifications have all finished.

Requests entering `HandleRequest`/`HandleRequestWithKeys` after the switch
get an HTTP `503` before the `101` and the method returns `ErrShuttingDown`;
ordinary routes sharing the HTTP mux (for example `/health`) keep working. A
nil context returns `ErrInvalidContext`; an already canceled context returns
its error, and neither changes the instance. The first effective call's
context decides the forced teardown deadline: when it expires, transports are
closed and that context's error is returned while running callbacks are left
to finish and still produce one disconnect notification. Later `Shutdown`
calls join the same result; their contexts only bound their own wait. The
original `Close`/`CloseWithMsg` remain the immediate close entry points.

[`cmd/calc-server`](cmd/calc-server/main.go) is a small standard-library
integer square calculation service (no chat system): text frame `"7"` is
answered with `"49"`, a one-byte binary frame `9` is answered with the
two-byte big-endian value `0x00 0x51` (81). It wires the `/ws` upgrade
entry, both calculation callbacks, a `/health` route and shutdown triggers
(SIGINT/SIGTERM and `POST /shutdown`) through `Shutdown`.

```bash
go run ./cmd/calc-server -addr :8080
# connect a WebSocket client to ws://127.0.0.1:8080/ws and send "7" -> "49"
# stop with Ctrl-C / SIGTERM, or: curl -X POST http://127.0.0.1:8080/shutdown

go run ./cmd/calc-server -selftest
# really starts the service, sends text+binary requests and triggers
# Shutdown; prints CALC_SHUTDOWN_OK on success
```

The shutdown interleavings (admission races, 503 gate, blocked upgrade,
queued/stuck writes, deadline force teardown and shared routes) are replayed
with real `httptest` servers and Gorilla clients in `shutdown_test.go`, grouped
as `TestShutdownAdmission`, `TestShutdownHandlers`, `TestShutdownReplies` and
`TestShutdownDeadline`.

## [Documentation](https://godoc.org/github.com/olahol/melody)

## Contributors

<a href="https://github.com/olahol/melody/graphs/contributors">
	<img src="https://contrib.rocks/image?repo=olahol/melody" />
</a>

## FAQ

If you are getting a `403` when trying  to connect to your websocket you can [change allow all origin hosts](http://godoc.org/github.com/gorilla/websocket#hdr-Origin_Considerations):

```go
m := melody.New()
m.Upgrader.CheckOrigin = func(r *http.Request) bool { return true }
```
