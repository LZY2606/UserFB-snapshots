package melody

import "errors"

var (
	ErrClosed            = errors.New("melody instance is closed")
	ErrSessionClosed     = errors.New("session is closed")
	ErrWriteClosed       = errors.New("tried to write to closed a session")
	ErrMessageBufferFull = errors.New("session message buffer is full")
	// ErrInvalidContext is returned by Shutdown when the passed context is nil.
	ErrInvalidContext = errors.New("melody: Shutdown context must not be nil")
	// ErrShuttingDown is returned by HandleRequest/HandleRequestWithKeys once a
	// graceful Shutdown has started, and by session send methods after the
	// connection's new-send admission has been sealed during draining.
	ErrShuttingDown = errors.New("melody: instance is shutting down")
)
