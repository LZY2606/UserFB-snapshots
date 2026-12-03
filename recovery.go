package handlers

import (
	"bufio"
	"log"
	"net"
	"net/http"
	"runtime/debug"

	"github.com/felixge/httpsnoop"
)

// RecoveryHandlerLogger is an interface used by the recovering handler to print logs.
type RecoveryHandlerLogger interface {
	Println(...interface{})
}

// RecoveryEvent describes a panic recovered by RecoveryHandler. It is passed
// to the callback registered with RecoveryEventHandler exactly once per
// recovered panic.
type RecoveryEvent struct {
	// Value is the value passed to panic.
	Value interface{}
	// Request is the request that was being served when the panic occurred.
	Request *http.Request
	// Status is the last non-informational (>= 200) HTTP status code written
	// to the response before the panic, or 0 if none had been written yet.
	Status int
	// BytesWritten is the number of body bytes successfully written to the
	// response before the panic.
	BytesWritten int
	// Committed reports whether the response had already been committed when
	// the panic occurred: a non-1xx status was written, body bytes were
	// written, or the response was flushed. Informational (1xx) statuses
	// such as 103 Early Hints do not commit the response.
	Committed bool
	// Hijacked reports whether the connection had been hijacked by the
	// handler (e.g. a WebSocket upgrade) before the panic occurred.
	Hijacked bool
}

type recoveryHandler struct {
	handler      http.Handler
	logger       RecoveryHandlerLogger
	printStack   bool
	errorHandler http.Handler
	eventHandler func(RecoveryEvent)
}

// RecoveryOption provides a functional approach to define
// configuration for a handler; such as setting the logging
// whether or not to print stack traces on panic.
type RecoveryOption func(http.Handler)

func parseRecoveryOptions(h http.Handler, opts ...RecoveryOption) http.Handler {
	for _, option := range opts {
		option(h)
	}

	return h
}

// RecoveryHandler is HTTP middleware that recovers from a panic, logs the
// panic, and—if the response has not been committed yet—writes
// http.StatusInternalServerError (or a custom error page, see
// RecoveryErrorHandler).
//
// If the response was already committed (a non-1xx status was written, body
// bytes were written, or the response was flushed) no error page can be sent
// anymore. In that case RecoveryHandler records a single RecoveryEvent and
// aborts the response by re-panicking with http.ErrAbortHandler, so the
// client never sees a truncated "successful" response with an error page
// appended to it.
//
// If the connection was hijacked by the handler, the connection is the
// handler's responsibility: RecoveryHandler records the RecoveryEvent but
// does not write anything to the http.ResponseWriter.
//
// A panic with http.ErrAbortHandler keeps its original net/http semantics:
// it is re-panicked as-is, without logging and without writing a status.
//
// Example:
//
//	r := mux.NewRouter()
//	r.HandleFunc("/", func(w http.ResponseWriter, r *http.Request) {
//		panic("Unexpected error!")
//	})
//
//	http.ListenAndServe(":1123", handlers.RecoveryHandler()(r))
func RecoveryHandler(opts ...RecoveryOption) func(h http.Handler) http.Handler {
	return func(h http.Handler) http.Handler {
		r := &recoveryHandler{handler: h}
		return parseRecoveryOptions(r, opts...)
	}
}

// RecoveryLogger is a functional option to override
// the default logger.
func RecoveryLogger(logger RecoveryHandlerLogger) RecoveryOption {
	return func(h http.Handler) {
		r := h.(*recoveryHandler) //nolint:errcheck //TODO:
		// @bharat-rajani should return type-assertion error but would break the API?
		r.logger = logger
	}
}

// PrintRecoveryStack is a functional option to enable
// or disable printing stack traces on panic.
func PrintRecoveryStack(shouldPrint bool) RecoveryOption {
	return func(h http.Handler) {
		r := h.(*recoveryHandler) //nolint:errcheck //TODO:
		// @bharat-rajani should return type-assertion error but would break the API?
		r.printStack = shouldPrint
	}
}

// RecoveryErrorHandler is a functional option to set the handler used to
// render an error page when a panic is recovered before the response has
// been committed. The handler is responsible for the full response,
// including the status code. It is never invoked once the response has been
// committed or the connection has been hijacked. If unset, a bare
// http.StatusInternalServerError is written.
func RecoveryErrorHandler(errorHandler http.Handler) RecoveryOption {
	return func(h http.Handler) {
		r := h.(*recoveryHandler) //nolint:errcheck //TODO:
		r.errorHandler = errorHandler
	}
}

// RecoveryEventHandler is a functional option to register a callback that is
// invoked exactly once for every recovered panic, with a RecoveryEvent
// describing the panic value and the state of the response (committed
// status, bytes written) at the time of the panic. It is not invoked for
// panics with http.ErrAbortHandler.
func RecoveryEventHandler(fn func(RecoveryEvent)) RecoveryOption {
	return func(h http.Handler) {
		r := h.(*recoveryHandler) //nolint:errcheck //TODO:
		r.eventHandler = fn
	}
}

// recoveryState tracks how far the response got before a panic. It is
// updated through httpsnoop hooks, so optional ResponseWriter interfaces
// (Flusher, Hijacker, Pusher, io.ReaderFrom) are preserved for the wrapped
// handler.
type recoveryState struct {
	status   int // last non-1xx status written; 0 if none
	size     int // body bytes successfully written
	flushed  bool
	hijacked bool
}

// committed reports whether the response can no longer be replaced by an
// error page. Informational 1xx headers (except 101 Switching Protocols) do
// not commit the response.
func (s *recoveryState) committed() bool {
	return s.status != 0 || s.size > 0 || s.flushed
}

func (s *recoveryState) hooks() httpsnoop.Hooks {
	return httpsnoop.Hooks{
		WriteHeader: func(next httpsnoop.WriteHeaderFunc) httpsnoop.WriteHeaderFunc {
			return func(code int) {
				next(code)
				switch {
				case code >= 100 && code < 200 && code != http.StatusSwitchingProtocols:
					// Informational response (e.g. 103 Early Hints):
					// the final response is still open.
				default:
					s.status = code
				}
			}
		},
		Write: func(next httpsnoop.WriteFunc) httpsnoop.WriteFunc {
			return func(b []byte) (int, error) {
				n, err := next(b)
				s.size += n
				if s.status == 0 {
					// Write implicitly commits the response with a 200 status.
					s.status = http.StatusOK
				}
				return n, err
			}
		},
		Flush: func(next httpsnoop.FlushFunc) httpsnoop.FlushFunc {
			return func() {
				next()
				s.flushed = true
				if s.status == 0 {
					// Flush implicitly commits the response with a 200 status.
					s.status = http.StatusOK
				}
			}
		},
		Hijack: func(next httpsnoop.HijackFunc) httpsnoop.HijackFunc {
			return func() (net.Conn, *bufio.ReadWriter, error) {
				conn, rw, err := next()
				if err == nil {
					s.hijacked = true
				}
				return conn, rw, err
			}
		},
	}
}

func (h recoveryHandler) ServeHTTP(w http.ResponseWriter, req *http.Request) {
	state := &recoveryState{}
	ww := httpsnoop.Wrap(w, state.hooks())

	defer func() {
		if err := recover(); err != nil {
			if err == http.ErrAbortHandler {
				// Preserve the net/http semantics of
				// http.ErrAbortHandler: abort the connection
				// without logging or writing a status.
				panic(err)
			}

			h.record(RecoveryEvent{
				Value:        err,
				Request:      req,
				Status:       state.status,
				BytesWritten: state.size,
				Committed:    state.committed(),
				Hijacked:     state.hijacked,
			})

			switch {
			case state.hijacked:
				// The hijacked connection belongs to the handler;
				// the middleware must not write to the HTTP writer.
			case state.committed():
				// The response is already partially sent: no error
				// page may be appended. Abort the response so the
				// client does not mistake the truncated body for a
				// complete one; http.ErrAbortHandler keeps the
				// server from logging the panic a second time.
				panic(http.ErrAbortHandler)
			default:
				if h.errorHandler != nil {
					h.errorHandler.ServeHTTP(ww, req)
				} else {
					ww.WriteHeader(http.StatusInternalServerError)
				}
			}
		}
	}()

	h.handler.ServeHTTP(ww, req)
}

// record emits the recovery event exactly once: to the registered event
// handler and to the logger. It never prints the request body.
func (h recoveryHandler) record(e RecoveryEvent) {
	if h.eventHandler != nil {
		h.eventHandler(e)
	}
	h.log(e.Value)
}

func (h recoveryHandler) log(v ...interface{}) {
	if h.logger != nil {
		h.logger.Println(v...)
	} else {
		log.Println(v...)
	}

	if h.printStack {
		stack := string(debug.Stack())
		if h.logger != nil {
			h.logger.Println(stack)
		} else {
			log.Println(stack)
		}
	}
}
