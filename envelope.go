package melody

import "time"

type envelope struct {
	t         int
	msg       []byte
	filter    filterFunc
	writeWait time.Duration // Optional per-message deadline (0 = use Config.WriteWait)
	// barrier marks an internal drain barrier. writePump closes ack after every
	// envelope queued before the barrier has been written (and their sent
	// callbacks have run).
	barrier bool
	// ack is optionally closed by writePump once the envelope has been fully
	// processed. Used by drain control envelopes.
	ack chan struct{}
}
