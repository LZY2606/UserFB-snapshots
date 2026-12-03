package httpsnoop

import (
	"bufio"
	"context"
	"errors"
	"io"
	"net"
	"net/http"
	"sync"
	"time"
)

// ErrBudgetClosed is returned by budgeted writes that were waiting for quota
// after the shared Budget was closed with Budget.Close.
var ErrBudgetClosed = errors.New("httpsnoop: bandwidth budget closed")

// ErrSessionDetached is returned by budgeted writes that were waiting for
// quota after their response writer was Hijacked.
var ErrSessionDetached = errors.New("httpsnoop: response session detached after Hijack")

// Clock is the time source used by a Budget for byte refill and wait timers.
// The default implementation uses time.Now and time.After. Tests can supply a
// deterministic clock (for example one that only advances when the test drives
// it) to verify rate and fairness without real waiting.
type Clock interface {
	// Now returns the current time.
	Now() time.Time
	// After returns a channel that receives the current time after d has
	// elapsed on the clock.
	After(d time.Duration) <-chan time.Time
}

// SystemClock is the production Clock backed by the standard library clock.
type SystemClock struct{}

// Now implements Clock.
func (SystemClock) Now() time.Time { return time.Now() }

// After implements Clock.
func (SystemClock) After(d time.Duration) <-chan time.Time { return time.After(d) }

// BudgetOption configures a Budget.
type BudgetOption func(*budgetOptions)

type budgetOptions struct {
	clock Clock
	chunk int64
}

// WithClock injects the Clock used by a Budget. This is primarily useful for
// deterministic tests that advance time manually; production code can rely on
// the default SystemClock.
func WithClock(clock Clock) BudgetOption {
	return func(o *budgetOptions) {
		if clock != nil {
			o.clock = clock
		}
	}
}

// WithChunkBytes caps the number of bytes covered by a single quota grant (and
// hence a single underlying write chunk). Every response re-enters the fair
// queue after each chunk, so smaller chunks give concurrent responses finer
// interleaving and prevent a large download from monopolizing the budget.
// When unset (or larger than burstBytes), the chunk size equals burstBytes.
func WithChunkBytes(chunkBytes int64) BudgetOption {
	return func(o *budgetOptions) {
		if chunkBytes > 0 {
			o.chunk = chunkBytes
		}
	}
}

// BudgetStats is a point-in-time snapshot of a Budget's accounting.
type BudgetStats struct {
	// Tokens is the number of bytes currently available in the bucket.
	Tokens float64
	// Waiting is the number of response chunks currently queued for quota.
	Waiting int
	// GrantedBytes is the cumulative number of bytes reserved by grants.
	GrantedBytes int64
	// ConsumedBytes is the cumulative number of bytes actually sent to the
	// underlying response writer.
	ConsumedBytes int64
	// RefundedBytes is the cumulative number of reserved bytes returned to
	// the budget because of short writes, errors, canceled waits, or Hijack
	// cleanup.
	RefundedBytes int64
	// OutstandingBytes is the number of granted bytes not yet settled by a
	// completed underlying write. It returns to zero once all writes settle
	// and all canceled waits have been refunded.
	OutstandingBytes int64
}

// Budget is a shared, byte-refilling bandwidth budget (a token bucket) that
// paces any number of concurrent HTTP responses.
//
// A Budget is safe for concurrent use and is intended to be shared across all
// large downloads in an application. It enforces:
//
//   - a sustained aggregate rate of rateBytesPerSecond bytes per second across
//     every response using the budget;
//   - a burst capacity of burstBytes, i.e. the largest amount a single chunk
//     may draw at once and the maximum credit the bucket can accumulate;
//   - chunked, FIFO-fair grants: each Write/WriteString/ReadFrom is split into
//     chunks of at most the configured chunk size and each chunk applies for
//     quota independently, so a long-lived large response cannot starve small
//     concurrent responses;
//   - exact accounting: a reservation is only consumed for bytes the underlying
//     writer actually sent; unused reservation is refunded on short writes,
//     errors, cancellation, and Hijack detachment.
//
// The budget is applied through httpsnoop Hooks, so all body entry points are
// covered — Write, io.WriteString (which may use WriteString), and io.Copy
// (which may use ReaderFrom) — and the wrapper preserves the exact optional
// interface set of the wrapped writer. It composes with CaptureMetrics and
// user-provided Hooks by wrapping the budgeted writer again.
type Budget struct {
	rate  float64 // bytes per second
	burst int64   // maximum bucket credit / maximum single grant
	chunk int64   // maximum bytes per grant
	clock Clock

	mu          sync.Mutex
	tokens      float64
	last        time.Time
	closed      bool
	queue       []*quotaWaiter
	granted     int64
	consumed    int64
	refunded    int64
	outstanding int64
}

// NewBudget creates a shared budget that refills at rateBytesPerSecond bytes
// per second and holds at most burstBytes bytes of burst credit. Both values
// must be positive; non-positive values are normalized to 1.
func NewBudget(rateBytesPerSecond, burstBytes int64, opts ...BudgetOption) *Budget {
	o := budgetOptions{clock: SystemClock{}}
	for _, opt := range opts {
		opt(&o)
	}
	if rateBytesPerSecond < 1 {
		rateBytesPerSecond = 1
	}
	if burstBytes < 1 {
		burstBytes = 1
	}
	chunk := o.chunk
	if chunk <= 0 || chunk > burstBytes {
		chunk = burstBytes
	}
	now := o.clock.Now()
	return &Budget{
		rate:   float64(rateBytesPerSecond),
		burst:  burstBytes,
		chunk:  chunk,
		clock:  o.clock,
		tokens: float64(burstBytes), // a fresh bucket starts full
		last:   now,
	}
}

// RateLimiter is an alias for Budget, the shared byte-refilling bandwidth
// budget. It is provided for callers that prefer the "rate limiter" name.
type RateLimiter = Budget

// NewRateLimiter is an alias for NewBudget.
func NewRateLimiter(rateBytesPerSecond, burstBytes int64, opts ...BudgetOption) *Budget {
	return NewBudget(rateBytesPerSecond, burstBytes, opts...)
}

// BandwidthBudget is an alias for Budget.
type BandwidthBudget = Budget

// NewBandwidthBudget is an alias for NewBudget.
func NewBandwidthBudget(rateBytesPerSecond, burstBytes int64, opts ...BudgetOption) *Budget {
	return NewBudget(rateBytesPerSecond, burstBytes, opts...)
}

// Rate returns the configured aggregate refill rate in bytes per second.
func (b *Budget) Rate() int64 { return int64(b.rate) }

// Burst returns the configured burst capacity in bytes.
func (b *Budget) Burst() int64 { return b.burst }

// Chunk returns the maximum number of bytes granted per chunk.
func (b *Budget) Chunk() int64 { return b.chunk }

// Stats returns a consistent snapshot of the budget's token level, queue
// length, and byte accounting.
func (b *Budget) Stats() BudgetStats {
	b.mu.Lock()
	defer b.mu.Unlock()
	return BudgetStats{
		Tokens:           b.tokens,
		Waiting:          len(b.queue),
		GrantedBytes:     b.granted,
		ConsumedBytes:    b.consumed,
		RefundedBytes:    b.refunded,
		OutstandingBytes: b.outstanding,
	}
}

// Close marks the budget closed and unblocks every chunk currently waiting for
// quota with ErrBudgetClosed. Already granted reservations are settled normally
// by their writes. Close is idempotent.
func (b *Budget) Close() error {
	b.mu.Lock()
	defer b.mu.Unlock()
	if b.closed {
		return nil
	}
	b.closed = true
	for _, w := range b.queue {
		w.fail(ErrBudgetClosed)
	}
	b.queue = nil
	return nil
}

// Wrap returns an http.ResponseWriter wrapped with httpsnoop Hooks that draw
// body quota from b for the lifetime of r. The returned value implements the
// exact same optional interfaces (http.Flusher, http.Hijacker, io.ReaderFrom,
// io.StringWriter, ...) as w, plus Unwrap. Request cancellation unblocks
// chunks waiting for quota because the request context is used.
//
// Typical usage:
//
//	budget := httpsnoop.NewBudget(1<<20, 64<<10)
//	w = budget.Wrap(w, r)
//	metrics := httpsnoop.CaptureMetrics(handler, w, r)
func (b *Budget) Wrap(w http.ResponseWriter, r *http.Request) http.ResponseWriter {
	if r == nil {
		return b.WrapContext(w, context.Background())
	}
	return b.WrapContext(w, r.Context())
}

// WrapContext is like Wrap but uses ctx as the cancellation source for quota
// waits instead of a request context.
func (b *Budget) WrapContext(w http.ResponseWriter, ctx context.Context) http.ResponseWriter {
	return Wrap(w, b.RateLimitedHooks(ctx))
}

// Handler wraps next so that every request's ResponseWriter draws from the
// shared budget b. This is a convenience middleware for applications that
// prefer to install the budget at the HTTP handler boundary.
func (b *Budget) Handler(next http.Handler) http.Handler {
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		next.ServeHTTP(b.Wrap(w, r), r)
	})
}

// RateLimitedHooks returns the httpsnoop Hooks that enforce b for one response
// session bound to ctx. Most callers should use Wrap/WrapContext; this is
// exposed for applications that want to install the budget hooks alongside
// their own Hooks via httpsnoop.Wrap. Each call creates an independent session
// whose Hijack cleanup is tied to the returned hooks.
func (b *Budget) RateLimitedHooks(ctx context.Context) Hooks {
	if ctx == nil {
		ctx = context.Background()
	}
	s := &budgetSession{b: b}
	s.ctx, s.cancel = context.WithCancel(ctx)
	return b.hooks(s)
}

// budgetSession is the per-response state shared by the budget hooks.
type budgetSession struct {
	b      *Budget
	ctx    context.Context
	cancel context.CancelFunc
}

// detach is invoked after a successful Hijack: the response has left HTTP
// scheduling, so any chunk still waiting for quota is removed and unblocked
// and the session context is canceled.
func (s *budgetSession) detach() {
	s.b.detachSession(s)
	s.cancel()
}

// hooks builds the interceptor set. All body-carrying entry points are routed
// through chunked quota acquisition; Flush is preserved without touching the
// byte budget (it carries no body bytes), and Hijack triggers cleanup.
func (b *Budget) hooks(s *budgetSession) Hooks {
	return Hooks{
		Write: func(next WriteFunc) WriteFunc {
			return func(p []byte) (int, error) {
				return s.writeChunks(p, func(chunk []byte) (int, error) {
					return next(chunk)
				})
			}
		},
		WriteString: func(next WriteStringFunc) WriteStringFunc {
			return func(str string) (int, error) {
				return s.writeChunks([]byte(str), func(chunk []byte) (int, error) {
					return next(string(chunk))
				})
			}
		},
		ReadFrom: func(next ReadFromFunc) ReadFromFunc {
			return func(src io.Reader) (int64, error) {
				return s.readFrom(src, next)
			}
		},
		Flush: func(next FlushFunc) FlushFunc {
			// Flush only pushes already-written bytes toward the connection;
			// every body byte was already accounted by Write/WriteString/
			// ReadFrom, so Flush cannot bypass the budget. Preserve the call.
			return func() { next() }
		},
		Hijack: func(next HijackFunc) HijackFunc {
			return func() (net.Conn, *bufio.ReadWriter, error) {
				conn, brw, err := next()
				if err == nil && conn != nil {
					s.detach()
				}
				return conn, brw, err
			}
		},
	}
}

// writeChunks writes p through writeOne in budget-sized chunks. Each chunk
// acquires a reservation before the underlying write and is settled with the
// exact number of bytes the underlying writer accepted.
func (s *budgetSession) writeChunks(p []byte, writeOne func([]byte) (int, error)) (int, error) {
	var written int
	for len(p) > 0 {
		chunkLen := int64(len(p))
		if chunkLen > s.b.chunk {
			chunkLen = s.b.chunk
		}

		res, err := s.b.acquire(s.ctx, s, chunkLen)
		if err != nil {
			return written, err
		}

		n, werr := writeOne(p[:chunkLen])
		res.settle(int64(n))
		written += n

		if werr != nil {
			return written, werr
		}
		// Honor the io.Writer contract: a nil error with a short write is
		// reported as io.ErrShortWrite. The unused reservation was already
		// refunded by settle.
		if n < int(chunkLen) {
			return written, io.ErrShortWrite
		}
		p = p[chunkLen:]
	}
	return written, nil
}

// readFrom delegates to the underlying ReaderFrom (preserving any efficient
// copy/sendfile behavior the controlled or real writer provides), but wraps
// the source reader so that bytes are pulled in budget-sized chunks and each
// pull waits for quota. After the delegated copy returns, the aggregate
// reservation is settled against the number of bytes the underlying
// ReadFrom actually reported sending.
func (s *budgetSession) readFrom(src io.Reader, next ReadFromFunc) (int64, error) {
	if src == nil {
		return next(nil)
	}
	br := &budgetReader{src: src, s: s}
	n, err := next(br)
	br.settle(n)
	return n, err
}

// budgetReader is the quota-gated reader handed to the underlying ReadFrom.
type budgetReader struct {
	src io.Reader
	s   *budgetSession

	mu           sync.Mutex
	reservations []*reservation
}

func (r *budgetReader) Read(p []byte) (int, error) {
	if len(p) == 0 {
		return 0, nil
	}
	chunkLen := int64(len(p))
	if chunkLen > r.s.b.chunk {
		chunkLen = r.s.b.chunk
	}

	res, err := r.s.b.acquire(r.s.ctx, r.s, chunkLen)
	if err != nil {
		return 0, err
	}

	n, rerr := r.src.Read(p[:chunkLen])

	r.mu.Lock()
	r.reservations = append(r.reservations, res)
	r.mu.Unlock()

	return n, rerr
}

// settle closes out every chunk reservation from the ReadFrom copy using the
// total number of bytes ReadFrom reported as written.
func (r *budgetReader) settle(sent int64) {
	r.mu.Lock()
	rs := r.reservations
	r.reservations = nil
	r.mu.Unlock()

	var reserved int64
	for _, res := range rs {
		res.markSettled()
		reserved += res.n
	}
	r.s.b.settleBatch(reserved, sent)
}

// quotaWaiter is one queued chunk acquisition.
type quotaWaiter struct {
	session *budgetSession
	need    int64

	// ch receives exactly one grant when the scheduler admits the waiter.
	// It is buffered so the under-lock send in pumpLocked never blocks.
	ch chan quotaGrant

	// abort is closed (with abortErr) when the waiter is removed by Hijack
	// cleanup or Budget.Close before it is granted.
	abort     chan struct{}
	abortErr  error
	abortOnce sync.Once

	// guarded by Budget.mu
	granted bool
}

func (w *quotaWaiter) fail(err error) {
	w.abortOnce.Do(func() {
		w.abortErr = err
		close(w.abort)
	})
}

type quotaGrant struct {
	n int64
}

// reservation represents quota deducted from the bucket for one chunk.
type reservation struct {
	b       *Budget
	n       int64
	settled bool
}

func (r *reservation) markSettled() {
	r.settled = true
}

// settle records the number of bytes actually sent and returns the unused
// portion of the reservation to the bucket. It is safe to call once.
func (r *reservation) settle(sent int64) {
	if r == nil || r.n <= 0 || r.settled {
		return
	}
	r.settled = true
	if sent < 0 {
		sent = 0
	}
	if sent > r.n {
		sent = r.n
	}
	unused := r.n - sent

	r.b.mu.Lock()
	r.b.consumed += sent
	r.b.outstanding -= r.n
	if unused > 0 {
		r.b.tokens += float64(unused)
		r.b.refunded += unused
	}
	r.b.pumpLocked()
	r.b.mu.Unlock()
}

// settleBatch settles a group of reservations (the ReadFrom reader path) at
// once, charging exactly sent bytes and refunding reserved-sent.
func (b *Budget) settleBatch(reserved, sent int64) {
	if reserved <= 0 {
		return
	}
	if sent < 0 {
		sent = 0
	}
	if sent > reserved {
		sent = reserved
	}
	unused := reserved - sent

	b.mu.Lock()
	b.consumed += sent
	b.outstanding -= reserved
	b.refunded += unused
	b.tokens += float64(unused)
	b.pumpLocked()
	b.mu.Unlock()
}

// acquire reserves n bytes for s, blocking until the fair scheduler grants the
// chunk, ctx is canceled, or the session/budget is aborted. A granted
// reservation must be settled exactly once by the caller.
func (b *Budget) acquire(ctx context.Context, s *budgetSession, n int64) (*reservation, error) {
	if n <= 0 {
		return &reservation{b: b}, nil
	}
	if ctx == nil {
		ctx = context.Background()
	}

	w := &quotaWaiter{
		session: s,
		need:    n,
		ch:      make(chan quotaGrant, 1),
		abort:   make(chan struct{}),
	}

	b.mu.Lock()
	if b.closed {
		b.mu.Unlock()
		return nil, ErrBudgetClosed
	}
	b.refillLocked(b.clock.Now())
	b.queue = append(b.queue, w)
	b.pumpLocked()
	delay := b.delayForLocked(w)
	b.mu.Unlock()

	var timerC <-chan time.Time
	if delay > 0 {
		timerC = b.clock.After(delay)
	}

	for {
		select {
		case g := <-w.ch:
			res := &reservation{b: b, n: g.n}
			if ctx.Err() != nil {
				// Cancellation raced with the grant: return the whole
				// reservation instead of consuming quota.
				res.settle(0)
				return nil, ctx.Err()
			}
			return res, nil

		case <-ctx.Done():
			b.cancelWaiter(w)
			return nil, ctx.Err()

		case <-w.abort:
			return nil, w.abortErr

		case <-timerC:
			b.mu.Lock()
			b.refillLocked(b.clock.Now())
			b.pumpLocked()
			delay = b.delayForLocked(w)
			b.mu.Unlock()
			if delay > 0 {
				timerC = b.clock.After(delay)
			} else {
				// Either the waiter was granted (its grant is sitting in w.ch)
				// or it is queued behind a head waiter whose own timer will
				// drive the next pump.
				timerC = nil
			}
		}
	}
}

// cancelWaiter handles a context cancellation. All scheduler state transitions
// happen under b.mu, so a cancellation cannot race a grant into a double
// refund or a lost reservation: if the waiter was already granted, the
// deducted quota is returned; otherwise it is removed from the queue without
// ever having consumed tokens.
func (b *Budget) cancelWaiter(w *quotaWaiter) {
	b.mu.Lock()
	defer b.mu.Unlock()

	if w.granted {
		b.tokens += float64(w.need)
		b.outstanding -= w.need
		b.refunded += w.need
		b.pumpLocked()
		return
	}

	for i, q := range b.queue {
		if q == w {
			b.queue = append(b.queue[:i], b.queue[i+1:]...)
			break
		}
	}
	b.pumpLocked()
}

// detachSession removes and aborts all queued waiters belonging to s. Granted
// waiters are not in the queue and are settled by their own write loops.
func (b *Budget) detachSession(s *budgetSession) {
	b.mu.Lock()
	kept := b.queue[:0]
	for _, w := range b.queue {
		if w.session == s {
			w.fail(ErrSessionDetached)
		} else {
			kept = append(kept, w)
		}
	}
	b.queue = kept
	b.pumpLocked()
	b.mu.Unlock()
}

// refillLocked adds bytes accumulated since the last refill, capped at burst.
// Caller must hold b.mu.
func (b *Budget) refillLocked(now time.Time) {
	elapsed := now.Sub(b.last)
	if elapsed <= 0 {
		return
	}
	b.last = now
	if b.rate <= 0 {
		return
	}
	b.tokens += elapsed.Seconds() * b.rate
	if b.tokens > float64(b.burst) {
		b.tokens = float64(b.burst)
	}
}

// pumpLocked grants as many head-of-queue waiters as the current token level
// allows, in FIFO order. A waiter that cannot be fully granted blocks the
// queue (head-of-line), which keeps scheduling deterministic and fair.
// Caller must hold b.mu.
func (b *Budget) pumpLocked() {
	for len(b.queue) > 0 {
		w := b.queue[0]
		if w.abortErr != nil {
			// An aborted waiter is removed by its caller (Close or
			// detachSession), but never leave one at the head regardless.
			b.queue = b.queue[1:]
			continue
		}
		if b.tokens < float64(w.need) {
			return
		}

		b.tokens -= float64(w.need)
		b.granted += w.need
		b.outstanding += w.need
		w.granted = true
		b.queue = b.queue[1:]

		select {
		case w.ch <- quotaGrant{n: w.need}:
		default:
			// w.ch has capacity 1 and each waiter is granted at most once,
			// so the send always has room.
		}
	}
}

// delayForLocked estimates how long until the bucket could cover w.need at
// the configured rate. It is used to arm a wake-up timer; waking early is
// harmless because every wake re-runs refill and pump. Caller must hold b.mu.
func (b *Budget) delayForLocked(w *quotaWaiter) time.Duration {
	if w.granted {
		return 0
	}
	deficit := float64(w.need) - b.tokens
	if deficit <= 0 || b.rate <= 0 {
		return 0
	}
	d := time.Duration(deficit / b.rate * float64(time.Second))
	if d < 0 {
		return 0
	}
	return d
}
