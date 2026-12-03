# SSE - Server Sent Events Client/Server Library for Go

## Synopsis

SSE is a client/server implementation for Server Sent Events for Golang.

## Build status

* Master: [![CircleCI  Master](https://circleci.com/gh/r3labs/sse.svg?style=svg)](https://circleci.com/gh/r3labs/sse)

## Quick start

To install:
```
go get github.com/r3labs/sse/v2
```

To Test:

```sh
$ make deps
$ make test
```

#### Example Server

There are two parts of the server. It is comprised of the message scheduler and a http handler function.
The messaging system is started when running:

```go
func main() {
	server := sse.New()
}
```

To add a stream to this handler:

```go
func main() {
	server := sse.New()
	server.CreateStream("messages")
}
```

This creates a new stream inside of the scheduler. Seeing as there are no consumers, publishing a message to this channel will do nothing.
Clients can connect to this stream once the http handler is started by specifying _stream_ as a url parameter, like so:

```
http://server/events?stream=messages
```


In order to start the http server:

```go
func main() {
	server := sse.New()

	// Create a new Mux and set the handler
	mux := http.NewServeMux()
	mux.HandleFunc("/events", server.ServeHTTP)

	http.ListenAndServe(":8080", mux)
}
```

To publish messages to a stream:

```go
func main() {
	server := sse.New()

	// Publish a payload to the stream
	server.Publish("messages", &sse.Event{
		Data: []byte("ping"),
	})
}
```

Please note there must be a stream with the name you specify and there must be subscribers to that stream

A way to detect disconnected clients:

```go
func main() {
	server := sse.New()

	mux := http.NewServeMux()
	mux.HandleFunc("/events", func(w http.ResponseWriter, r *http.Request) {
		go func() {
			// Received Browser Disconnection
			<-r.Context().Done()
			println("The client is disconnected here")
			return
		}()

		server.ServeHTTP(w, r)
	})

	http.ListenAndServe(":8080", mux)
}
```

#### Example Client

The client exposes a way to connect to an SSE server. The client can also handle multiple events under the same url.

To create a new client:

```go
func main() {
	client := sse.NewClient("http://server/events")
}
```

To subscribe to an event stream, please use the Subscribe function. This accepts the name of the stream and a handler function:

```go
func main() {
	client := sse.NewClient("http://server/events")

	client.Subscribe("messages", func(msg *sse.Event) {
		// Got some data!
		fmt.Println(msg.Data)
	})
}
```

Please note that this function will block the current thread. You can run this function in a go routine.

If you wish to have events sent to a channel, you can use SubscribeChan:

```go
func main() {
	events := make(chan *sse.Event)

	client := sse.NewClient("http://server/events")
	client.SubscribeChan("messages", events)
}
```

#### HTTP client parameters

To add additional parameters to the http client, such as disabling ssl verification for self signed certs, you can override the http client or update its options:

```go
func main() {
	client := sse.NewClient("http://server/events")
	client.Connection.Transport =  &http.Transport{
		TLSClientConfig: &tls.Config{InsecureSkipVerify: true},
	}
}
```

#### URL query parameters

To set custom query parameters on the client or disable the stream parameter altogether:

```go
func main() {
	client := sse.NewClient("http://server/events?search=example")

	client.SubscribeRaw(func(msg *sse.Event) {
		// Got some data!
		fmt.Println(msg.Data)
	})
}
```

#### Multi-stream subscriptions (one connection, several streams)

A single SSE connection can subscribe to multiple streams at once, which is
useful when a page watches several workspaces and browser per-host connection
limits matter. The original `?stream=name` URL and the `Subscribe` /
`SubscribeChan` client APIs are unchanged.

Mount the dedicated multi-stream handler (or just use the regular
`ServeHTTP` handler — it detects the multi protocol):

```go
mux := http.NewServeMux()
mux.HandleFunc("/events", server.ServeHTTP)
mux.HandleFunc("/events/multi", server.ServeMultiHTTP)
```

Request several streams with repeated `stream` parameters (or a
comma-separated `streams` parameter), and pass each stream's existing
history position as an explicit JSON `cursors` object — stream IDs and event
IDs are never concatenated into one ID:

```
GET /events/multi?stream=workspace-a&stream=workspace-b&cursors=%7B%22workspace-a%22%3A%2212%22%7D
```

Every data frame on a multi connection carries two separate, explicit
fields: the source stream (`stream: workspace-a`) and that stream's original
event ID (`id: 12`). Each stream keeps its own order and its own bounded
pending queue; a round-robin fair scheduler services the queues so a
high-traffic stream cannot starve the others. Replay and live events enter
the same per-stream queue and traverse the same scheduler.

The Go client exposes a multi-stream callback and a `Cursor`:

```go
client := sse.NewClient("http://server/events/multi")

cursor := sse.NewCursor() // updated automatically with each stream's last ID
// Optionally seed positions for the initial replay:
cursor.Set("workspace-a", "12")

err := client.SubscribeMulti([]string{"workspace-a", "workspace-b"}, cursor, func(ev *sse.MultiEvent) {
    if ev.Control != nil {
        // Stream lifecycle/policy notification, e.g. a stream was detached
        // because its per-stream pending limit was exceeded, or removed.
        fmt.Printf("control for %s: %s (%s)\n", ev.Control.Stream, ev.Control.Type, ev.Control.Reason)
        return
    }
    // ev.Stream is the explicit source stream; ev.Event.ID is the original
    // stream-local event ID.
    fmt.Printf("[%s] id=%s data=%s\n", ev.Stream, ev.Event.ID, ev.Event.Data)
})
```

`SubscribeMultiWithContext` accepts a context; cancelling it closes the
connection and releases every per-stream subscription.

Per-stream backpressure and isolation are explicit:

* `Server.MultiPendingSize` (default `sse.DefaultMultiPendingSize`) bounds the
  pending events of each individual stream within one multi connection. When a
  stream's queue is full, that one stream's subscription is detached and the
  connection receives an `event: sse-stream-control` frame with
  `{"type":"stream-dropped","stream":"...","reason":"pending-limit-exceeded",...}`;
  all other streams keep flowing.
* `server.RemoveStream("name")` terminates only that stream's subscription on
  every multi connection, delivering a `stream-removed` control event; the
  HTTP connection and the other streams continue.
* No additional event storage is introduced; replay reuses the per-stream
  in-memory `EventLog`.

## Contributing

Please read through our
[contributing guidelines](CONTRIBUTING.md).
Included are directions for opening issues, coding standards, and notes on
development.

Moreover, if your pull request contains patches or features, you must include
relevant unit tests.

## Versioning

For transparency into our release cycle and in striving to maintain backward
compatibility, this project is maintained under [the Semantic Versioning guidelines](http://semver.org/).

## Copyright and License

Code and documentation copyright since 2015 r3labs.io authors.

Code released under
[the Mozilla Public License Version 2.0](LICENSE).
