package httprate

import (
	"context"
	"errors"
	"math"
	"net/http"
	"strconv"
	"sync"
	"sync/atomic"
	"time"
)

// ReservationStatus is the terminal state of a cost reservation, returned by
// one-shot settlement and cancellation calls.
type ReservationStatus int

const (
	// StatusOpen means the reservation is still awaiting settlement.
	StatusOpen ReservationStatus = iota
	// StatusSettled means the reservation was closed with an actual cost.
	StatusSettled
	// StatusCancelled means the reservation was cancelled; the estimate stays
	// charged to the original window rather than being refunded.
	StatusCancelled
	// StatusUnknown means no reservation with the given ID is known to the
	// counter (never created, or its window has already been evicted).
	StatusUnknown
)

// String returns a human-readable reservation status.
func (s ReservationStatus) String() string {
	switch s {
	case StatusOpen:
		return "open"
	case StatusSettled:
		return "settled"
	case StatusCancelled:
		return "cancelled"
	default:
		return "unknown"
	}
}

// Sentinel errors returned by the reservation protocol. Use errors.Is to match
// them; the accompanying ReservationStatus carries the terminal state.
var (
	// ErrReservationNotFound is returned when settling or cancelling an ID the
	// counter does not know (never reserved, or already evicted with its window).
	ErrReservationNotFound = errors.New("httprate: reservation not found")
	// ErrReservationAlreadySettled is returned on every Settle after the first.
	// A reservation is a one-shot handle: the first Settle wins, later calls
	// change nothing and report StatusSettled.
	ErrReservationAlreadySettled = errors.New("httprate: reservation already settled")
	// ErrReservationCancelled is returned when settling a reservation that was
	// cancelled first (e.g. the client disconnected and the limiter closed it).
	ErrReservationCancelled = errors.New("httprate: reservation cancelled")
	// ErrReservationsUnsupported is returned when the configured LimitCounter
	// does not implement the reservation protocol. A counter must declare
	// support explicitly via SupportsReservations.
	ErrReservationsUnsupported = errors.New("httprate: limit counter does not support cost reservations")
	// ErrInvalidCost is returned when a cost is negative. Costs are
	// non-negative bucket units.
	ErrInvalidCost = errors.New("httprate: cost must be non-negative")
)

// ReservationCounter is the optional cost-reservation protocol a LimitCounter
// can implement on top of the fixed-deduction interface. A backend that does
// not implement it keeps working with the classic API, and reservation
// middlewares refuse to run rather than silently degrading.
//
// Semantics implementers must honor:
//
//   - Reserve charges estimatedCost into currentWindow up front, so the
//     reservation counts toward admission of later requests in that window.
//   - Settle is one-shot: it replaces the estimate with actualCost in the
//     window the reservation was created in — never in the window active at
//     settlement time. A smaller actual cost refunds the difference; a larger
//     one adds the overrun. Already-admitted requests are never retroactively
//     failed. Settling an unknown, already-settled, or cancelled reservation
//     returns a distinct error and changes nothing.
//   - Cancel closes the reservation without refunding: the estimate remains
//     charged to the original window.
type ReservationCounter interface {
	LimitCounter

	// SupportsReservations declares whether the backend implements this
	// protocol. External (e.g. Redis) counters must opt in explicitly.
	SupportsReservations() bool

	// Reserve reserves estimatedCost units in currentWindow for key and returns
	// an opaque reservation ID. The estimate is counted immediately.
	Reserve(key string, currentWindow time.Time, estimatedCost int) (reservationID string, err error)

	// Settle closes reservationID once, charging actualCost to the window the
	// reservation was created in. It returns the reservation's terminal status
	// and a non-nil error if the handle was unknown, already settled, or
	// cancelled.
	Settle(reservationID string, actualCost int) (ReservationStatus, error)

	// Cancel closes reservationID without refunding its estimate.
	Cancel(reservationID string) (ReservationStatus, error)
}

// Reservation is the per-request handle handed to the handler through the
// request context (see ReservationFromContext). The handler calls Settle once
// when the actual work is known; the middleware closes any forgotten handle.
type Reservation interface {
	// ID is the opaque reservation ID assigned by the counter.
	ID() string
	// Estimate is the cost reserved before the handler ran.
	Estimate() int
	// Settle submits the actual cost once. On the first call it settles against
	// the counter; further calls return the recorded terminal status alongside
	// ErrReservationAlreadySettled (or ErrReservationCancelled if it was
	// cancelled first).
	Settle(actualCost int) (ReservationStatus, error)
	// ReportCost records the work completed so far. It is only consulted when
	// the client disconnects under CancelChargesActual; it never settles by
	// itself.
	ReportCost(cost int)
}

// CostEstimator returns the estimated cost of a request before its handler
// runs. The estimate is reserved up front and reconciled by Settle when the
// real work is known. It must return a non-negative value.
type CostEstimator func(r *http.Request) int

// SettlementMode controls what happens to a reservation when the client goes
// away before the handler settles.
type SettlementMode int

const (
	// CancelChargesEstimate closes a disconnected request at the full estimate.
	// This is the default: a dropped connection must not buy a free refund and
	// become a way around the limit.
	CancelChargesEstimate SettlementMode = iota
	// CancelChargesActual closes a disconnected request at the cost last
	// reported through Reservation.ReportCost. If the handler never reported
	// progress, the full estimate is charged as a safe fallback.
	CancelChargesActual
)

// WithCostEstimator installs a CostEstimator, enabling the reservation
// middleware (ReservationHandler / LimitByCost). The classic fixed-deduction
// middleware ignores it.
func WithCostEstimator(estimator CostEstimator) Option {
	return func(rl *RateLimiter) {
		rl.estimator = estimator
	}
}

// WithCancelSettlement selects how reservations are closed when the client
// disconnects before settlement. Defaults to CancelChargesEstimate.
func WithCancelSettlement(mode SettlementMode) Option {
	return func(rl *RateLimiter) {
		rl.cancelMode = mode
	}
}

// WithClock overrides the limiter's time source, so window boundaries can be
// driven deterministically in tests. Production code leaves it unset.
func WithClock(now func() time.Time) Option {
	return func(rl *RateLimiter) {
		rl.nowFn = now
	}
}

// LimitByCost is the reservation-based entry point: each request reserves the
// cost estimated by estimator before its handler runs, and the handler settles
// the actual cost once via ReservationFromContext. The fixed-deduction
// LimitBy/Limit middlewares are unaffected.
//
// The configured counter must implement ReservationCounter (the local in-memory
// counter does); otherwise requests fail through the error handler.
func LimitByCost(requestLimit int, windowLength time.Duration, keyFn KeyFunc, estimator CostEstimator, options ...Option) func(next http.Handler) http.Handler {
	opts := make([]Option, 0, len(options)+2)
	opts = append(opts, WithKeyFuncs(keyFn), WithCostEstimator(estimator))
	opts = append(opts, options...)
	return NewRateLimiter(requestLimit, windowLength, opts...).ReservationHandler
}

// SupportsReservations reports whether the configured counter implements the
// reservation protocol. External counters opt in via
// ReservationCounter.SupportsReservations.
func (l *RateLimiter) SupportsReservations() bool {
	rc, ok := l.limitCounter.(ReservationCounter)
	return ok && rc.SupportsReservations()
}

// ReservationHandler is the cost-reservation middleware. On admission it
// reserves the estimated cost, puts a one-shot Reservation in the request
// context, and runs the handler. The handler settles the actual cost via
// ReservationFromContext(r.Context()).Settle(actual).
//
// Safety net: a reservation the handler never settles is closed at its
// estimate when the handler returns; a panicking handler is likewise settled
// at its estimate before the panic propagates; a client disconnect follows the
// configured SettlementMode (default: keep the full estimate).
func (l *RateLimiter) ReservationHandler(next http.Handler) http.Handler {
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		key, err := l.keyFn(r)
		if err != nil {
			l.onError(w, r, err)
			return
		}

		if l.estimator == nil {
			l.onError(w, r, ErrReservationsUnsupported)
			return
		}
		estimate := l.estimator(r)
		if estimate < 0 {
			l.onError(w, r, ErrInvalidCost)
			return
		}

		rc, ok := l.limitCounter.(ReservationCounter)
		if !ok || !rc.SupportsReservations() {
			l.onError(w, r, ErrReservationsUnsupported)
			return
		}

		handle, halted := l.reserve(w, r, key, estimate, rc)
		if halted {
			return
		}

		r = r.WithContext(context.WithValue(r.Context(), reservationKey, handle))

		// A panicking handler never reports real work: settle at the full
		// estimate instead of handing out a refund, then re-raise so the
		// standard net/http panic recovery still applies.
		defer func() {
			if v := recover(); v != nil {
				if !handle.isDone() {
					_, _ = handle.Settle(handle.Estimate())
				}
				panic(v)
			}
		}()

		next.ServeHTTP(w, r)

		if handle.isDone() {
			return
		}

		// The handler never settled. If the client went away mid-request, follow
		// the configured cancel policy (default: keep the full estimate so a
		// dropped connection cannot buy a refund). Otherwise close out at the
		// estimate; any settlement attempted later fails explicitly against the
		// closed handle.
		if r.Context().Err() != nil && l.cancelMode == CancelChargesActual {
			cost := handle.Estimate()
			if reported := handle.reportedCost(); reported > 0 {
				cost = reported
			}
			_, _ = handle.Settle(cost)
			return
		}

		if r.Context().Err() != nil {
			_, _ = handle.cancel()
			return
		}

		_, _ = handle.Settle(handle.Estimate())
	})
}

// reserve performs the admission check and, when admitted, creates the
// reservation. It mirrors OnLimit's header behavior but charges through the
// reservation protocol, and writes the rate-limit/error response itself. It
// reports halted=true when the request must not proceed.
func (l *RateLimiter) reserve(w http.ResponseWriter, r *http.Request, key string, estimate int, rc ReservationCounter) (*reservationHandle, bool) {
	now := l.now()
	currentWindow := l.currentWindow(now)

	limit := l.requestLimit
	if val := getRequestLimit(r.Context()); val > 0 {
		limit = val
	}
	setHeader(w, l.headers.Limit, strconv.Itoa(limit))
	setHeader(w, l.headers.Reset, strconv.FormatInt(currentWindow.Add(l.windowLength).Unix(), 10))
	if estimate > 1 {
		setHeader(w, l.headers.Increment, strconv.Itoa(estimate))
	}

	l.mu.Lock()
	_, rateFloat, err := l.calculateRateAt(key, limit, now)
	if err != nil {
		l.mu.Unlock()
		l.onError(w, r, err)
		return nil, true
	}
	rate := int(math.Round(rateFloat))

	if rate+estimate > limit {
		setHeader(w, l.headers.Remaining, strconv.Itoa(limit-rate))
		l.mu.Unlock()
		setHeader(w, l.headers.RetryAfter, strconv.Itoa(int(l.windowLength.Seconds()))) // RFC 6585
		l.onRateLimited(w, r)
		return nil, true
	}

	id, err := rc.Reserve(key, currentWindow, estimate)
	if err != nil {
		l.mu.Unlock()
		l.onError(w, r, err)
		return nil, true
	}
	l.mu.Unlock()

	setHeader(w, l.headers.Remaining, strconv.Itoa(limit-rate-estimate))
	return &reservationHandle{counter: rc, id: id, estimate: estimate}, false
}

// reservationHandle is the request-scoped Reservation implementation. All
// transitions go through its mutex so concurrent Settle/ReportCost calls from
// the handler are safe and exactly one settlement reaches the counter.
type reservationHandle struct {
	counter   ReservationCounter
	id        string
	estimate  int
	mu        sync.Mutex
	done      bool
	status    ReservationStatus
	settleErr error
	lastCost  int
}

func (h *reservationHandle) ID() string        { return h.id }
func (h *reservationHandle) Estimate() int     { return h.estimate }
func (h *reservationHandle) isDone() bool      { h.mu.Lock(); defer h.mu.Unlock(); return h.done }
func (h *reservationHandle) reportedCost() int { h.mu.Lock(); defer h.mu.Unlock(); return h.lastCost }

func (h *reservationHandle) ReportCost(cost int) {
	h.mu.Lock()
	h.lastCost = cost
	h.mu.Unlock()
}

func (h *reservationHandle) Settle(actualCost int) (ReservationStatus, error) {
	h.mu.Lock()
	defer h.mu.Unlock()

	if h.done {
		return h.status, h.closedError()
	}
	h.done = true
	h.status, h.settleErr = h.counter.Settle(h.id, actualCost)
	return h.status, h.settleErr
}

func (h *reservationHandle) cancel() (ReservationStatus, error) {
	h.mu.Lock()
	defer h.mu.Unlock()

	if h.done {
		return h.status, h.closedError()
	}
	h.done = true
	h.status, h.settleErr = h.counter.Cancel(h.id)
	return h.status, h.settleErr
}

// closedError maps the recorded terminal state to the error a repeated
// settlement attempt must surface.
func (h *reservationHandle) closedError() error {
	switch h.status {
	case StatusCancelled:
		return ErrReservationCancelled
	case StatusUnknown:
		return ErrReservationNotFound
	default:
		return ErrReservationAlreadySettled
	}
}

// reservationSeq makes reservation IDs unique within the process; the clock
// component keeps them readable and scopes collisions across restarts.
var reservationSeq atomic.Uint64

func newReservationID() string {
	return "r-" + strconv.FormatInt(time.Now().UnixNano(), 36) + "-" + strconv.FormatUint(reservationSeq.Add(1), 36)
}
