package httprate

import (
	"math"
	"net/http"
	"strconv"
	"sync"
	"time"
)

type LimitCounter interface {
	Config(requestLimit int, windowLength time.Duration)
	Increment(key string, currentWindow time.Time) error
	IncrementBy(key string, currentWindow time.Time, amount int) error
	Get(key string, currentWindow, previousWindow time.Time) (int, int, error)
}

// keyLockShards stripes the per-key decision lock used with custom
// LimitCounter backends. A fixed array means no map, no growth and no
// allocation; different keys hash onto different shards so one slow backend
// call cannot serialize unrelated tenants.
const keyLockShards = 64

func NewRateLimiter(requestLimit int, windowLength time.Duration, options ...Option) *RateLimiter {
	rl := &RateLimiter{
		requestLimit: requestLimit,
		windowLength: windowLength,
		headers: ResponseHeaders{
			Limit:      "X-RateLimit-Limit",
			Remaining:  "X-RateLimit-Remaining",
			Increment:  "X-RateLimit-Increment",
			Reset:      "X-RateLimit-Reset",
			RetryAfter: "Retry-After",
		},
	}

	for _, opt := range options {
		opt(rl)
	}

	if rl.keyFn == nil {
		rl.keyFn = Key("*")
	}

	if rl.limitCounter == nil {
		// Align windows to this limiter's start instant, not the wall clock, so resets
		// spread out instead of all snapping to the same instant (e.g. the exact second).
		// Safe only in-process; custom counters (e.g. Redis) stay wall-clock-aligned.
		start := time.Now().UTC()
		rl.windowOffset = start.Sub(start.Truncate(windowLength))
		rl.limitCounter = NewLocalLimitCounter(windowLength)
	} else {
		rl.limitCounter.Config(requestLimit, windowLength)
	}

	if rl.onRateLimited == nil {
		rl.onRateLimited = onRateLimited
	}

	if rl.onError == nil {
		rl.onError = onError
	}

	return rl
}

type RateLimiter struct {
	requestLimit  int
	windowLength  time.Duration
	windowOffset  time.Duration
	keyFn         KeyFunc
	limitCounter  LimitCounter
	onRateLimited http.HandlerFunc
	onError       func(http.ResponseWriter, *http.Request, error)
	headers       ResponseHeaders
	// keyLocks serializes check-then-increment only for custom backends, and
	// only between keys landing on the same shard. The in-memory backend has
	// its own internal atomic decide-and-count path and does not use these.
	keyLocks [keyLockShards]sync.Mutex
}

// OnLimit checks the rate limit for the given key and updates the response headers accordingly.
// If the limit is reached, it returns true, indicating that the request should be halted. Otherwise,
// it increments the request count and returns false. This method does not send an HTTP response,
// so the caller must handle the response themselves or use the RespondOnLimit() method instead.
//
// No response-header write and no user code runs while a counter lock is held,
// so a request whose ResponseWriter is slow (e.g. a stalled client connection)
// never delays another request's rate-limit decision.
func (l *RateLimiter) OnLimit(w http.ResponseWriter, r *http.Request, key string) bool {
	currentWindow := l.currentWindow(time.Now().UTC())
	ctx := r.Context()

	limit := l.requestLimit
	if val := getRequestLimit(ctx); val > 0 {
		limit = val
	}
	increment := getIncrement(r.Context())

	// Header writes may block on a slow client; do them before taking any lock.
	setHeader(w, l.headers.Limit, strconv.Itoa(limit))
	setHeader(w, l.headers.Reset, strconv.FormatInt(currentWindow.Add(l.windowLength).Unix(), 10))
	if increment > 1 {
		setHeader(w, l.headers.Increment, strconv.Itoa(increment))
	}

	rate, allowed, err := l.check(key, currentWindow, limit, increment)
	if err != nil {
		l.onError(w, r, err)
		return true
	}

	if !allowed {
		remaining := limit - rate
		if remaining < 0 {
			remaining = 0
		}
		setHeader(w, l.headers.Remaining, strconv.Itoa(remaining))
		setHeader(w, l.headers.RetryAfter, strconv.Itoa(int(l.windowLength.Seconds()))) // RFC 6585
		return true
	}

	setHeader(w, l.headers.Remaining, strconv.Itoa(limit-rate-increment))
	return false
}

// check decides and books one request against key. For the in-memory backend
// the decision and the increment are one atomic counter operation, so the
// per-window count can never overshoot under concurrency. Custom backends get
// the same check-then-increment serialization, scoped to one key shard.
func (l *RateLimiter) check(key string, currentWindow time.Time, limit, increment int) (rate int, allowed bool, err error) {
	if local, ok := l.limitCounter.(*localCounter); ok {
		rate, allowed = local.checkAndIncrement(key, currentWindow, limit, increment)
		return rate, allowed, nil
	}

	shard := limitCounterKey(key) % keyLockShards
	l.keyLocks[shard].Lock()
	defer l.keyLocks[shard].Unlock()

	_, rateFloat, err := l.calculateRate(key, limit)
	if err != nil {
		return 0, false, err
	}
	rate = int(math.Round(rateFloat))
	if rate+increment > limit {
		return rate, false, nil
	}
	if err := l.limitCounter.IncrementBy(key, currentWindow, increment); err != nil {
		return rate, false, err
	}
	return rate, true, nil
}

// RespondOnLimit checks the rate limit for the given key and updates the response headers accordingly.
// If the limit is reached, it automatically sends an HTTP response and returns true, signaling the
// caller to halt further request processing. If the limit is not reached, it increments the request
// count and returns false, allowing the request to proceed.
func (l *RateLimiter) RespondOnLimit(w http.ResponseWriter, r *http.Request, key string) bool {
	onLimit := l.OnLimit(w, r, key)
	if onLimit {
		l.onRateLimited(w, r)
	}
	return onLimit
}

func (l *RateLimiter) Counter() LimitCounter {
	return l.limitCounter
}

// Status reports whether the key is currently within the configured limit and
// the weighted sliding-window rate (see calculateRate for the weighting).
func (l *RateLimiter) Status(key string) (bool, float64, error) {
	// Fast path for the in-memory backend: one lock acquisition, no shard
	// mutex, and the exact same weighted formula as calculateRate.
	if local, ok := l.limitCounter.(*localCounter); ok {
		now := time.Now().UTC()
		currentWindow := l.currentWindow(now)
		previousWindow := currentWindow.Add(-l.windowLength)

		currCount, prevCount, err := local.Get(key, currentWindow, previousWindow)
		if err != nil {
			return false, 0, err
		}

		rate := l.weightedRate(prevCount, currCount, now, currentWindow)
		return rate <= float64(l.requestLimit), rate, nil
	}

	return l.calculateRate(key, l.requestLimit)
}

func (l *RateLimiter) Handler(next http.Handler) http.Handler {
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		key, err := l.keyFn(r)
		if err != nil {
			l.onError(w, r, err)
			return
		}

		if l.RespondOnLimit(w, r, key) {
			return
		}

		next.ServeHTTP(w, r)
	})
}

// currentWindow returns the start of the rate-limit window containing t, aligned
// to windowOffset rather than the wall clock. When windowOffset is zero this is a
// plain truncation. The result is always in (t-windowLength, t].
func (l *RateLimiter) currentWindow(t time.Time) time.Time {
	return t.Add(-l.windowOffset).Truncate(l.windowLength).Add(l.windowOffset)
}

func (l *RateLimiter) calculateRate(key string, requestLimit int) (bool, float64, error) {
	now := time.Now().UTC()
	currentWindow := l.currentWindow(now)
	previousWindow := currentWindow.Add(-l.windowLength)

	currCount, prevCount, err := l.limitCounter.Get(key, currentWindow, previousWindow)
	if err != nil {
		return false, 0, err
	}

	rate := l.weightedRate(prevCount, currCount, now, currentWindow)
	if rate > float64(requestLimit) {
		return false, rate, nil
	}

	return true, rate, nil
}

// weightedRate is the sliding-window counter estimate: the previous window's
// count weighted by the fraction of it still overlapping now, plus the full
// current-window count. Kept in one place so the Status fast path and the
// custom-backend path can never drift apart.
func (l *RateLimiter) weightedRate(prevCount, currCount int, now, currentWindow time.Time) float64 {
	diff := now.Sub(currentWindow)
	return float64(prevCount)*(float64(l.windowLength)-float64(diff))/float64(l.windowLength) + float64(currCount)
}

func setHeader(w http.ResponseWriter, key string, value string) {
	if key != "" {
		w.Header().Set(key, value)
	}
}

func onRateLimited(w http.ResponseWriter, r *http.Request) {
	http.Error(w, http.StatusText(http.StatusTooManyRequests), http.StatusTooManyRequests)
}

func onError(w http.ResponseWriter, r *http.Request, err error) {
	http.Error(w, err.Error(), http.StatusPreconditionRequired)
}
