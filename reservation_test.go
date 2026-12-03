package httprate_test

import (
	"context"
	"errors"
	"net/http"
	"net/http/httptest"
	"sync"
	"testing"
	"time"

	"github.com/go-chi/httprate"
)

// fakeClock is a replaceable time source for deterministic window tests.
type fakeClock struct {
	mu  sync.Mutex
	now time.Time
}

func newFakeClock() *fakeClock {
	return &fakeClock{now: time.Unix(1_700_000_000, 0).UTC()}
}

func (c *fakeClock) Now() time.Time {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.now
}

func (c *fakeClock) Advance(d time.Duration) {
	c.mu.Lock()
	c.now = c.now.Add(d)
	c.mu.Unlock()
}

// testKey is the real bucket key: WithKeyFuncs routes through JoinKeys, which
// joins component keys with ":" separators (a trailing one for a single fn).
const testKey = "k:"

// newReservationLimiter builds a limiter on an explicit local counter (which
// keeps wall-clock-aligned, zero-offset windows) driven by the fake clock. All
// requests share the rate-limit key testKey.
func newReservationLimiter(t *testing.T, limit int, window time.Duration, clock *fakeClock, estimator httprate.CostEstimator, opts ...httprate.Option) (*httprate.RateLimiter, httprate.LimitCounter) {
	t.Helper()
	counter := httprate.NewLocalLimitCounter(window)
	all := []httprate.Option{
		httprate.WithLimitCounter(counter),
		httprate.WithClock(clock.Now),
		httprate.WithCostEstimator(estimator),
		httprate.WithKeyFuncs(httprate.Key("k")),
	}
	all = append(all, opts...)
	return httprate.NewRateLimiter(limit, window, all...), counter
}

func bucket(t *testing.T, c httprate.LimitCounter, key string, clock *fakeClock, window time.Duration) int {
	t.Helper()
	w := clock.Now().Truncate(window)
	curr, _, err := c.Get(key, w, w.Add(-window))
	if err != nil {
		t.Fatalf("Get: %v", err)
	}
	return curr
}

// TestReservationMiddlewareSettle covers the happy path: an estimate is
// reserved on entry and replaced by the actual cost when the handler settles.
func TestReservationMiddlewareSettle(t *testing.T) {
	const (
		window   = time.Minute
		limit    = 10
		estimate = 4
	)
	clock := newFakeClock()
	var settledCost int
	rl, counter := newReservationLimiter(t, limit, window, clock, func(r *http.Request) int { return estimate })

	router := rl.ReservationHandler(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		rsv := httprate.ReservationFromContext(r.Context())
		if rsv == nil {
			t.Error("no reservation in context")
			return
		}
		if rsv.Estimate() != estimate {
			t.Errorf("estimate = %d, want %d", rsv.Estimate(), estimate)
		}
		status, err := rsv.Settle(1) // actual work was cheaper
		if err != nil || status != httprate.StatusSettled {
			t.Errorf("Settle = %v, %v", status, err)
		}
		settledCost = 1
		w.WriteHeader(http.StatusOK)
	}))

	rec := httptest.NewRecorder()
	router.ServeHTTP(rec, httptest.NewRequest(http.MethodGet, "/", nil))
	if rec.Code != http.StatusOK {
		t.Fatalf("status = %d, want 200", rec.Code)
	}
	if settledCost != 1 {
		t.Fatalf("handler did not run settlement")
	}
	if got := rec.Header().Get("X-RateLimit-Increment"); got != "4" {
		t.Errorf("Increment header = %q, want 4", got)
	}
	if got := rec.Header().Get("X-RateLimit-Remaining"); got != "6" {
		t.Errorf("Remaining header = %q, want 6", got)
	}
	if got := bucket(t, counter, testKey, clock, window); got != 1 {
		t.Fatalf("bucket = %d, want 1 (estimate 4 refunded to actual 1)", got)
	}

	// A bigger actual cost forms additional occupancy in the same window.
	rec = httptest.NewRecorder()
	router.ServeHTTP(rec, httptest.NewRequest(http.MethodGet, "/", nil))
	// Second request: handler above always settles 1, so reserve 4 then settle
	// 1 again -> bucket 2.
	if rec.Code != http.StatusOK {
		t.Fatalf("second status = %d, want 200", rec.Code)
	}
	if got := bucket(t, counter, testKey, clock, window); got != 2 {
		t.Fatalf("bucket = %d, want 2", got)
	}
}

// TestReservationAdmissionCountsEstimates ensures in-flight reservations count
// toward later admission, and that overrun never retroactively fails an
// already-accepted request.
func TestReservationAdmissionCountsEstimates(t *testing.T) {
	const window = time.Minute
	clock := newFakeClock()
	// Each request estimates 4, limit 10: two fit, the third is refused.
	rl, counter := newReservationLimiter(t, 10, window, clock, func(r *http.Request) int { return 4 })

	release := make(chan struct{})
	reservations := make(chan httprate.Reservation, 2)
	router := rl.ReservationHandler(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		reservations <- httprate.ReservationFromContext(r.Context())
		<-release // hold the reservation open across the other requests
		w.WriteHeader(http.StatusOK)
	}))

	done := make(chan struct{})
	go func() {
		rec := httptest.NewRecorder()
		router.ServeHTTP(rec, httptest.NewRequest(http.MethodGet, "/", nil))
		if rec.Code != http.StatusOK {
			t.Errorf("first request = %d, want 200", rec.Code)
		}
		close(done)
	}()

	// Wait until the first request is holding its reservation of 4.
	openRsv := <-reservations
	if openRsv == nil {
		t.Fatal("first request never reserved")
	}
	if got := bucket(t, counter, testKey, clock, window); got != 4 {
		t.Fatalf("in-flight bucket = %d, want 4", got)
	}

	// Second request: 4 + 4 <= 10, admitted and held as well (then settled).
	secondDone := make(chan int, 1)
	go func() {
		rec := httptest.NewRecorder()
		router.ServeHTTP(rec, httptest.NewRequest(http.MethodGet, "/", nil))
		secondDone <- rec.Code
	}()
	deadline := time.Now().Add(2 * time.Second)
	for bucket(t, counter, testKey, clock, window) != 8 && time.Now().Before(deadline) {
		time.Sleep(time.Millisecond)
	}
	if got := bucket(t, counter, testKey, clock, window); got != 8 {
		t.Fatalf("two in-flight reservations bucket = %d, want 8", got)
	}
	secondRsv := <-reservations
	if secondRsv == nil {
		t.Fatal("second request never reserved")
	}

	// Third request: 8 + 4 > 10 -> 429, nothing reserved.
	rec := httptest.NewRecorder()
	router.ServeHTTP(rec, httptest.NewRequest(http.MethodGet, "/", nil))
	if rec.Code != http.StatusTooManyRequests {
		t.Fatalf("third request = %d, want 429", rec.Code)
	}
	if rec.Header().Get("Retry-After") != "60" {
		t.Errorf("Retry-After = %q, want 60", rec.Header().Get("Retry-After"))
	}
	if got := bucket(t, counter, testKey, clock, window); got != 8 {
		t.Fatalf("refused request changed bucket = %d, want 8", got)
	}

	// The first request overruns badly: actual cost 9 instead of 4, pushing
	// occupancy to 13, past the limit. It still settles successfully — past
	// admission is not reversed.
	if status, err := openRsv.Settle(9); err != nil || status != httprate.StatusSettled {
		t.Fatalf("overrun settle = %v, %v", status, err)
	}
	close(release)
	<-done
	if got := <-secondDone; got != http.StatusOK {
		t.Fatalf("second request = %d, want 200", got)
	}
	if got := bucket(t, counter, testKey, clock, window); got != 13 {
		t.Fatalf("bucket after overrun = %d, want 13 (9 + 4)", got)
	}
}

// TestReservationDuplicateSettlement verifies the one-shot handle: the first
// Settle wins and later calls report a clear status without changing buckets.
func TestReservationDuplicateSettlement(t *testing.T) {
	const window = time.Minute
	clock := newFakeClock()
	rl, counter := newReservationLimiter(t, 10, window, clock, func(r *http.Request) int { return 3 })

	router := rl.ReservationHandler(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		rsv := httprate.ReservationFromContext(r.Context())
		if _, err := rsv.Settle(2); err != nil {
			t.Errorf("first Settle: %v", err)
		}
		status, err := rsv.Settle(8)
		if !errors.Is(err, httprate.ErrReservationAlreadySettled) || status != httprate.StatusSettled {
			t.Errorf("second Settle = %v, %v, want StatusSettled + ErrReservationAlreadySettled", status, err)
		}
		w.WriteHeader(http.StatusOK)
	}))

	rec := httptest.NewRecorder()
	router.ServeHTTP(rec, httptest.NewRequest(http.MethodGet, "/", nil))
	if rec.Code != http.StatusOK {
		t.Fatalf("status = %d", rec.Code)
	}
	if got := bucket(t, counter, testKey, clock, window); got != 2 {
		t.Fatalf("bucket = %d, want 2 (duplicate settle ignored)", got)
	}
}

// TestReservationAutoCloseAtEstimate verifies a handler that forgets to settle
// is closed at its estimate rather than refunded.
func TestReservationAutoCloseAtEstimate(t *testing.T) {
	const window = time.Minute
	clock := newFakeClock()
	rl, counter := newReservationLimiter(t, 10, window, clock, func(r *http.Request) int { return 3 })

	router := rl.ReservationHandler(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if httprate.ReservationFromContext(r.Context()) == nil {
			t.Error("reservation missing")
		}
		// Deliberately never settle.
	}))

	rec := httptest.NewRecorder()
	router.ServeHTTP(rec, httptest.NewRequest(http.MethodGet, "/", nil))
	if rec.Code != http.StatusOK {
		t.Fatalf("status = %d", rec.Code)
	}
	if got := bucket(t, counter, testKey, clock, window); got != 3 {
		t.Fatalf("bucket = %d, want 3 (estimate retained)", got)
	}
}

// TestReservationCrossWindowSettlement drives a request across a window
// boundary and proves the late settlement belongs to the original window.
func TestReservationCrossWindowSettlement(t *testing.T) {
	const window = time.Minute
	clock := newFakeClock()
	rl, counter := newReservationLimiter(t, 10, window, clock, func(r *http.Request) int { return 8 })

	reservations := make(chan httprate.Reservation, 1)
	release := make(chan struct{})
	router := rl.ReservationHandler(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		// Only hand the handle to the test when it is waiting; later requests
		// that share this handler must not block on a full channel.
		select {
		case reservations <- httprate.ReservationFromContext(r.Context()):
		default:
		}
		<-release // request stays in flight across the window boundary
		w.WriteHeader(http.StatusOK)
	}))

	serveDone := make(chan struct{})
	go func() {
		rec := httptest.NewRecorder()
		router.ServeHTTP(rec, httptest.NewRequest(http.MethodGet, "/", nil))
		if rec.Code != http.StatusOK {
			t.Errorf("status = %d, want 200", rec.Code)
		}
		close(serveDone)
	}()

	rsv := <-reservations
	w0 := clock.Now().Truncate(window)
	if curr, _, _ := counter.Get(testKey, w0, w0.Add(-window)); curr != 8 {
		t.Fatalf("w0 bucket = %d, want 8", curr)
	}

	// One boundary later: settle cheaply while the request is still in flight.
	// The previous window's bucket moves 8 -> 1; the new window is never touched.
	clock.Advance(window)
	if status, err := rsv.Settle(1); err != nil || status != httprate.StatusSettled {
		t.Fatalf("late settle = %v, %v", status, err)
	}
	w1 := clock.Now().Truncate(window)
	if curr, prev, _ := counter.Get(testKey, w1, w0); curr != 0 || prev != 1 {
		t.Fatalf("after late settle: curr = %d (want 0), prev = %d (want 1)", curr, prev)
	}
	// Duplicate settlement still resolves while the previous window is retained.
	if _, err := rsv.Settle(1); !errors.Is(err, httprate.ErrReservationAlreadySettled) {
		t.Fatalf("duplicate late settle err = %v", err)
	}

	close(release)
	<-serveDone
	// Middleware must not double-close an already settled reservation.
	if curr, prev, _ := counter.Get(testKey, w1, w0); curr != 0 || prev != 1 {
		t.Fatalf("after handler return: curr = %d, prev = %d, want 0, 1", curr, prev)
	}

	// A brand-new request in the current window gets the whole quota: the old
	// reservation never charged it.
	rec := httptest.NewRecorder()
	router.ServeHTTP(rec, httptest.NewRequest(http.MethodGet, "/", nil))
	if rec.Code != http.StatusOK {
		t.Fatalf("new-window request = %d, want 200", rec.Code)
	}

	// After two more boundaries the original entry has aged out of the counter
	// (verified directly against the counter in the internal cross-window test).
	// The request's handle is one-shot and caches its own terminal state, so a
	// repeated call reports that outcome rather than the counter's later view.
	clock.Advance(2 * window)
	rec = httptest.NewRecorder()
	router.ServeHTTP(rec, httptest.NewRequest(http.MethodGet, "/", nil))
	if rec.Code != http.StatusOK {
		t.Fatalf("eviction-driving request = %d, want 200", rec.Code)
	}
	status, err := rsv.Settle(0)
	if !errors.Is(err, httprate.ErrReservationAlreadySettled) || status != httprate.StatusSettled {
		t.Fatalf("repeated handle settle = %v, %v, want cached StatusSettled + ErrReservationAlreadySettled", status, err)
	}
}

// TestReservationHandlerPanic verifies a panicking handler is settled at its
// estimate (no refund) and the panic still propagates through the middleware.
func TestReservationHandlerPanic(t *testing.T) {
	const window = time.Minute
	clock := newFakeClock()
	rl, counter := newReservationLimiter(t, 10, window, clock, func(r *http.Request) int { return 5 })

	router := rl.ReservationHandler(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		panic("boom")
	}))

	func() {
		defer func() {
			if v := recover(); v != "boom" {
				t.Fatalf("recovered %v, want boom", v)
			}
		}()
		router.ServeHTTP(httptest.NewRecorder(), httptest.NewRequest(http.MethodGet, "/", nil))
	}()

	if got := bucket(t, counter, testKey, clock, window); got != 5 {
		t.Fatalf("bucket after panic = %d, want 5 (estimate retained)", got)
	}
}

// TestReservationClientCancelChargesEstimate is the default disconnect policy:
// a dropped connection must not refund the estimate. When the handler returns
// without settling, the middleware cancels (estimate retained) and any later
// settlement attempt is refused with an explicit status.
func TestReservationClientCancelChargesEstimate(t *testing.T) {
	const window = time.Minute
	clock := newFakeClock()
	rl, counter := newReservationLimiter(t, 10, window, clock, func(r *http.Request) int { return 6 })

	entered := make(chan struct{})
	var rsv httprate.Reservation
	router := rl.ReservationHandler(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		rsv = httprate.ReservationFromContext(r.Context())
		close(entered)
		<-r.Context().Done() // client went away; return without settling
	}))

	ctx, cancel := context.WithCancel(context.Background())
	serveDone := make(chan struct{})
	go func() {
		router.ServeHTTP(httptest.NewRecorder(), httptest.NewRequest(http.MethodGet, "/", nil).WithContext(ctx))
		close(serveDone)
	}()

	<-entered
	if got := bucket(t, counter, testKey, clock, window); got != 6 {
		t.Fatalf("in-flight bucket = %d, want 6", got)
	}
	cancel()
	<-serveDone

	// No full refund: the estimate stays charged to the window.
	if got := bucket(t, counter, testKey, clock, window); got != 6 {
		t.Fatalf("bucket after disconnect = %d, want 6 (estimate kept, no bypass)", got)
	}
	// A settlement attempted after the middleware cancelled is refused.
	status, err := rsv.Settle(2)
	if !errors.Is(err, httprate.ErrReservationCancelled) || status != httprate.StatusCancelled {
		t.Fatalf("settle after cancel = %v, %v, want StatusCancelled + ErrReservationCancelled", status, err)
	}
	if got := bucket(t, counter, testKey, clock, window); got != 6 {
		t.Fatalf("bucket changed by post-cancel settle = %d, want 6", got)
	}
}

// TestReservationExplicitSettleAfterDisconnect shows that when the handler does
// settle after the client went away, its explicit actual cost is honored: the
// middleware's cancel policy only applies to reservations left open.
func TestReservationExplicitSettleAfterDisconnect(t *testing.T) {
	const window = time.Minute
	clock := newFakeClock()
	rl, counter := newReservationLimiter(t, 10, window, clock, func(r *http.Request) int { return 6 })

	router := rl.ReservationHandler(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		rsv := httprate.ReservationFromContext(r.Context())
		<-r.Context().Done()
		if status, err := rsv.Settle(2); err != nil || status != httprate.StatusSettled {
			t.Errorf("explicit settle after disconnect = %v, %v", status, err)
		}
	}))

	ctx, cancel := context.WithCancel(context.Background())
	serveDone := make(chan struct{})
	go func() {
		router.ServeHTTP(httptest.NewRecorder(), httptest.NewRequest(http.MethodGet, "/", nil).WithContext(ctx))
		close(serveDone)
	}()
	cancel()
	<-serveDone

	if got := bucket(t, counter, testKey, clock, window); got != 2 {
		t.Fatalf("bucket = %d, want 2 (explicit actual cost honored)", got)
	}
}

// TestReservationClientCancelChargesActual covers the opt-in policy: on
// disconnect the reported progress is settled, and without any report the
// estimate is charged as the safe fallback.
func TestReservationClientCancelChargesActual(t *testing.T) {
	const window = time.Minute
	clock := newFakeClock()

	t.Run("settles reported cost", func(t *testing.T) {
		rl, counter := newReservationLimiter(t, 10, window, clock,
			func(r *http.Request) int { return 6 },
			httprate.WithCancelSettlement(httprate.CancelChargesActual))

		entered := make(chan struct{})
		router := rl.ReservationHandler(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			rsv := httprate.ReservationFromContext(r.Context())
			rsv.ReportCost(2)
			close(entered)
			<-r.Context().Done()
		}))

		ctx, cancel := context.WithCancel(context.Background())
		serveDone := make(chan struct{})
		go func() {
			router.ServeHTTP(httptest.NewRecorder(), httptest.NewRequest(http.MethodGet, "/", nil).WithContext(ctx))
			close(serveDone)
		}()
		<-entered
		cancel()
		<-serveDone

		if got := bucket(t, counter, testKey, clock, window); got != 2 {
			t.Fatalf("bucket after disconnect = %d, want 2 (reported actual)", got)
		}
	})

	t.Run("falls back to estimate without report", func(t *testing.T) {
		rl, counter := newReservationLimiter(t, 10, window, clock,
			func(r *http.Request) int { return 6 },
			httprate.WithCancelSettlement(httprate.CancelChargesActual))

		entered := make(chan struct{})
		router := rl.ReservationHandler(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
			close(entered)
			<-r.Context().Done() // never calls ReportCost
		}))

		ctx, cancel := context.WithCancel(context.Background())
		serveDone := make(chan struct{})
		go func() {
			router.ServeHTTP(httptest.NewRecorder(), httptest.NewRequest(http.MethodGet, "/", nil).WithContext(ctx))
			close(serveDone)
		}()
		<-entered
		cancel()
		<-serveDone

		if got := bucket(t, counter, testKey, clock, window); got != 6 {
			t.Fatalf("bucket after disconnect = %d, want 6 (estimate fallback)", got)
		}
	})
}

// unsupportedCounter is an external LimitCounter that deliberately does not
// implement the reservation protocol, standing in for a backend (e.g. a Redis
// client) that has not opted in.
type unsupportedCounter struct {
	buckets map[string]int
	mu      sync.Mutex
}

func (c *unsupportedCounter) Config(int, time.Duration)         {}
func (c *unsupportedCounter) Increment(string, time.Time) error { return nil }
func (c *unsupportedCounter) IncrementBy(string, time.Time, int) error {
	return nil
}
func (c *unsupportedCounter) Get(string, time.Time, time.Time) (int, int, error) {
	return 0, 0, nil
}

// TestReservationUnsupportedCounter verifies a counter must declare support
// explicitly: otherwise requests fail through the error handler with a clear
// error instead of silently degrading.
func TestReservationUnsupportedCounter(t *testing.T) {
	clock := newFakeClock()
	var gotErr error
	rl := httprate.NewRateLimiter(10, time.Minute,
		httprate.WithLimitCounter(&unsupportedCounter{buckets: map[string]int{}}),
		httprate.WithClock(clock.Now),
		httprate.WithCostEstimator(func(r *http.Request) int { return 1 }),
		httprate.WithErrorHandler(func(w http.ResponseWriter, r *http.Request, err error) {
			gotErr = err
			http.Error(w, err.Error(), http.StatusInternalServerError)
		}),
	)
	if rl.SupportsReservations() {
		t.Fatal("SupportsReservations = true, want false")
	}

	rec := httptest.NewRecorder()
	rl.ReservationHandler(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		t.Fatal("handler must not run without reservation support")
	})).ServeHTTP(rec, httptest.NewRequest(http.MethodGet, "/", nil))

	if !errors.Is(gotErr, httprate.ErrReservationsUnsupported) {
		t.Fatalf("err = %v, want ErrReservationsUnsupported", gotErr)
	}
	if rec.Code != http.StatusInternalServerError {
		t.Fatalf("status = %d, want 500", rec.Code)
	}
}

// TestReservationMissingEstimator verifies ReservationHandler without an
// estimator reports an explicit configuration error.
func TestReservationMissingEstimator(t *testing.T) {
	clock := newFakeClock()
	counter := httprate.NewLocalLimitCounter(time.Minute)
	var gotErr error
	rl := httprate.NewRateLimiter(10, time.Minute,
		httprate.WithLimitCounter(counter),
		httprate.WithClock(clock.Now),
		httprate.WithErrorHandler(func(w http.ResponseWriter, r *http.Request, err error) {
			gotErr = err
			w.WriteHeader(http.StatusPreconditionRequired)
		}),
	)
	rec := httptest.NewRecorder()
	rl.ReservationHandler(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		t.Fatal("handler must not run without an estimator")
	})).ServeHTTP(rec, httptest.NewRequest(http.MethodGet, "/", nil))
	if !errors.Is(gotErr, httprate.ErrReservationsUnsupported) {
		t.Fatalf("err = %v, want ErrReservationsUnsupported", gotErr)
	}
}

// TestReservationConcurrentBarrier hammers the full middleware behind a single
// start gate. Every admitted request settles at cost 1, so the final bucket
// must equal the number of admitted requests with no lost updates.
func TestReservationConcurrentBarrier(t *testing.T) {
	const (
		window     = time.Minute
		limit      = 40
		goroutines = 80
	)
	clock := newFakeClock()
	rl, counter := newReservationLimiter(t, limit, window, clock, func(r *http.Request) int { return 1 })

	router := rl.ReservationHandler(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if err := r.Context().Err(); err != nil {
			t.Errorf("context canceled: %v", err)
		}
		if _, err := httprate.ReservationFromContext(r.Context()).Settle(1); err != nil {
			t.Errorf("Settle: %v", err)
		}
		w.WriteHeader(http.StatusOK)
	}))

	start := make(chan struct{})
	var wg sync.WaitGroup
	var okCount, limitedCount int64
	var countsMu sync.Mutex
	wg.Add(goroutines)
	for i := 0; i < goroutines; i++ {
		go func() {
			defer wg.Done()
			<-start
			rec := httptest.NewRecorder()
			router.ServeHTTP(rec, httptest.NewRequest(http.MethodGet, "/", nil))
			countsMu.Lock()
			switch rec.Code {
			case http.StatusOK:
				okCount++
			case http.StatusTooManyRequests:
				limitedCount++
			default:
				t.Errorf("unexpected status %d", rec.Code)
			}
			countsMu.Unlock()
		}()
	}
	close(start)
	wg.Wait()

	if okCount != limit || limitedCount != goroutines-limit {
		t.Fatalf("admitted = %d (want %d), limited = %d (want %d)", okCount, limit, limitedCount, goroutines-limit)
	}
	if got := bucket(t, counter, testKey, clock, window); got != limit {
		t.Fatalf("bucket = %d, want %d", got, limit)
	}
}

// TestLimitByCostConstructor exercises the convenience constructor end to end:
// admission counts estimates, settlement lowers occupancy, and repeated
// requests eventually exhaust the window.
func TestLimitByCostConstructor(t *testing.T) {
	clock := newFakeClock()
	counter := httprate.NewLocalLimitCounter(time.Minute)
	mw := httprate.LimitByCost(5, time.Minute,
		httprate.Key("*"),
		func(r *http.Request) int { return 2 },
		httprate.WithLimitCounter(counter),
		httprate.WithClock(clock.Now),
	)
	router := mw(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		// Actual cost 1 against an estimate of 2.
		if _, err := httprate.ReservationFromContext(r.Context()).Settle(1); err != nil {
			t.Errorf("Settle: %v", err)
		}
	}))

	var admitted, limited int
	for i := 0; i < 10; i++ {
		rec := httptest.NewRecorder()
		router.ServeHTTP(rec, httptest.NewRequest(http.MethodGet, "/", nil))
		switch rec.Code {
		case http.StatusOK:
			admitted++
		case http.StatusTooManyRequests:
			limited++
		default:
			t.Fatalf("request %d: unexpected status %d", i, rec.Code)
		}
	}
	if admitted != 4 || limited != 6 {
		t.Fatalf("admitted = %d (want 4: estimates 2+2+2+2 <= 5 only while settled bucket stays low; fifth does not fit), limited = %d (want 6)", admitted, limited)
	}
}
