package httpsnoop

import (
	"bufio"
	"context"
	"errors"
	"io"
	"net"
	"net/http"
	"net/http/httptest"
	"runtime"
	"strings"
	"sync"
	"testing"
	"time"
)

// ---------------------------------------------------------------------------
// Deterministic clock
// ---------------------------------------------------------------------------

type budgetManualClock struct {
	mu     sync.Mutex
	now    time.Time
	timers []*budgetManualTimer
}

type budgetManualTimer struct {
	at    time.Time
	ch    chan time.Time
	fired bool
}

func newBudgetManualClock() *budgetManualClock {
	return &budgetManualClock{now: time.Date(2026, 1, 1, 0, 0, 0, 0, time.UTC)}
}

func (c *budgetManualClock) Now() time.Time {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.now
}

func (c *budgetManualClock) After(d time.Duration) <-chan time.Time {
	c.mu.Lock()
	defer c.mu.Unlock()
	t := &budgetManualTimer{at: c.now.Add(d), ch: make(chan time.Time, 1)}
	c.timers = append(c.timers, t)
	return t.ch
}

// Advance moves virtual time forward and fires every timer due at or before
// the new instant. It returns the number of timers fired.
func (c *budgetManualClock) Advance(d time.Duration) int {
	c.mu.Lock()
	c.now = c.now.Add(d)
	now := c.now
	var due []*budgetManualTimer
	kept := c.timers[:0]
	for _, t := range c.timers {
		if !t.fired && !t.at.After(now) {
			t.fired = true
			due = append(due, t)
		} else {
			kept = append(kept, t)
		}
	}
	c.timers = kept
	c.mu.Unlock()

	for _, t := range due {
		select {
		case t.ch <- now:
		default:
		}
	}
	return len(due)
}

// ---------------------------------------------------------------------------
// Controlled ResponseWriter
// ---------------------------------------------------------------------------

type budgetOrderLog struct {
	mu      sync.Mutex
	entries []string
}

func (l *budgetOrderLog) add(s string) {
	l.mu.Lock()
	l.entries = append(l.entries, s)
	l.mu.Unlock()
}

func (l *budgetOrderLog) snapshot() []string {
	l.mu.Lock()
	defer l.mu.Unlock()
	return append([]string(nil), l.entries...)
}

type budgetControlledWrite struct {
	seq  int
	data []byte
}

// budgetControlledWriter is a scriptable http.ResponseWriter that optionally also
// implements io.StringWriter, http.Flusher (+FlushError), io.ReaderFrom and
// http.Hijacker. Every body delivery is recorded so tests can assert order,
// delegation and short-write behavior without real sockets or timing.
type budgetControlledWriter struct {
	mu sync.Mutex

	header http.Header

	writes       []budgetControlledWrite
	writeStrings []string
	rfBody       []byte
	flushes      int
	flushErrors  int
	rfCalls      int
	hijackCalls  int

	// label/order, when set, record every Write chunk into the shared log.
	label string
	order *budgetOrderLog

	// Scriptable behavior hooks. nil means the default successful behavior.
	writeHook       func(p []byte) (int, error)
	writeStringHook func(s string) (int, error)
	readFromHook    func(src io.Reader) (int64, error)
	flushErr        error
	hijackHook      func() (net.Conn, *bufio.ReadWriter, error)
}

func (w *budgetControlledWriter) Header() http.Header {
	w.mu.Lock()
	defer w.mu.Unlock()
	if w.header == nil {
		w.header = http.Header{}
	}
	return w.header
}

func (w *budgetControlledWriter) WriteHeader(int) {}

func (w *budgetControlledWriter) Write(p []byte) (int, error) {
	w.mu.Lock()
	rec := budgetControlledWrite{seq: len(w.writes) + 1, data: append([]byte(nil), p...)}
	w.writes = append(w.writes, rec)
	hook := w.writeHook
	label, order := w.label, w.order
	w.mu.Unlock()

	if order != nil {
		order.add(label + ":" + string(p))
	}
	if hook != nil {
		return hook(p)
	}
	return len(p), nil
}

func (w *budgetControlledWriter) WriteString(s string) (int, error) {
	w.mu.Lock()
	w.writeStrings = append(w.writeStrings, s)
	hook := w.writeStringHook
	w.mu.Unlock()
	if hook != nil {
		return hook(s)
	}
	return len(s), nil
}

func (w *budgetControlledWriter) Flush() {
	w.mu.Lock()
	w.flushes++
	w.mu.Unlock()
}

func (w *budgetControlledWriter) FlushError() error {
	w.mu.Lock()
	w.flushErrors++
	err := w.flushErr
	w.mu.Unlock()
	return err
}

func (w *budgetControlledWriter) ReadFrom(src io.Reader) (int64, error) {
	w.mu.Lock()
	w.rfCalls++
	hook := w.readFromHook
	w.mu.Unlock()
	if hook != nil {
		return hook(src)
	}
	var buf strings.Builder
	n, err := io.Copy(&buf, src)
	w.mu.Lock()
	w.rfBody = append(w.rfBody, buf.String()...)
	w.mu.Unlock()
	return n, err
}

func (w *budgetControlledWriter) Hijack() (net.Conn, *bufio.ReadWriter, error) {
	w.mu.Lock()
	w.hijackCalls++
	hook := w.hijackHook
	w.mu.Unlock()
	if hook != nil {
		return hook()
	}
	return nil, nil, errors.New("budgetControlledWriter: hijack not configured")
}

func (w *budgetControlledWriter) recordedWrites() [][]byte {
	w.mu.Lock()
	defer w.mu.Unlock()
	out := make([][]byte, len(w.writes))
	for i, rec := range w.writes {
		out[i] = append([]byte(nil), rec.data...)
	}
	return out
}

func (w *budgetControlledWriter) recordedWriteStrings() []string {
	w.mu.Lock()
	defer w.mu.Unlock()
	return append([]string(nil), w.writeStrings...)
}

func (w *budgetControlledWriter) readFromBody() string {
	w.mu.Lock()
	defer w.mu.Unlock()
	return string(w.rfBody)
}

func (w *budgetControlledWriter) writeCount() int {
	w.mu.Lock()
	defer w.mu.Unlock()
	return len(w.writes)
}

// ---------------------------------------------------------------------------
// Test helpers
// ---------------------------------------------------------------------------

func budgetWaitForQueue(t *testing.T, b *Budget, want int) {
	t.Helper()
	deadline := time.Now().Add(5 * time.Second)
	for time.Now().Before(deadline) {
		if b.Stats().Waiting == want {
			return
		}
		runtime.Gosched()
		time.Sleep(time.Millisecond)
	}
	t.Fatalf("budget queue length never reached %d (last=%d)", want, b.Stats().Waiting)
}

func budgetWaitForOrderLen(t *testing.T, log *budgetOrderLog, want int) []string {
	t.Helper()
	deadline := time.Now().Add(5 * time.Second)
	for time.Now().Before(deadline) {
		got := log.snapshot()
		if len(got) >= want {
			return got
		}
		runtime.Gosched()
		time.Sleep(time.Millisecond)
	}
	t.Fatalf("order log never reached %d entries (last=%v)", want, log.snapshot())
	return nil
}

func budgetWaitChannel[T any](t *testing.T, ch <-chan T, what string) T {
	t.Helper()
	select {
	case v := <-ch:
		return v
	case <-time.After(5 * time.Second):
		t.Fatalf("timed out waiting for %s", what)
		return *new(T)
	}
}

func budgetChannelClosed(ch <-chan struct{}) bool {
	select {
	case <-ch:
		return true
	default:
		return false
	}
}

func budgetAssertBalanced(t *testing.T, b *Budget) {
	t.Helper()
	st := b.Stats()
	if st.OutstandingBytes != 0 {
		t.Errorf("outstanding bytes = %d, want 0 (reservations leaked)", st.OutstandingBytes)
	}
	if st.Waiting != 0 {
		t.Errorf("queue length = %d, want 0 (waiters leaked)", st.Waiting)
	}
	if st.GrantedBytes != st.ConsumedBytes+st.RefundedBytes {
		t.Errorf("accounting unbalanced: granted=%d consumed=%d refunded=%d",
			st.GrantedBytes, st.ConsumedBytes, st.RefundedBytes)
	}
}

// ---------------------------------------------------------------------------
// Fair ordering across two concurrent responses, driven by a manual clock.
//
// Budget: rate=2 B/s (virtual), burst=2, chunk=2. The initial bucket credit
// funds exactly one chunk of response A; after that every 2-byte grant requires
// one virtual second of refill. A second response is parked in the FIFO queue
// behind A's next chunk, so advancing the clock one second at a time yields the
// strict interleaving A1, A2, B1, A3, B2, A4, B3, B4.
// ---------------------------------------------------------------------------

func TestBudget_FairChunkOrderTwoResponses(t *testing.T) {
	clk := newBudgetManualClock()
	b := NewBudget(2, 2, WithClock(clk), WithChunkBytes(2))

	order := &budgetOrderLog{}
	cwA := &budgetControlledWriter{label: "A", order: order}
	cwB := &budgetControlledWriter{label: "B", order: order}

	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	rwA := b.WrapContext(cwA, ctx)
	rwB := b.WrapContext(cwB, ctx)

	payloadA := []byte("A1A2A3A4")
	payloadB := []byte("B1B2B3B4")

	type writeResult struct {
		n   int
		err error
	}
	doneA := make(chan writeResult, 1)
	doneB := make(chan writeResult, 1)

	go func() {
		n, err := rwA.Write(payloadA)
		doneA <- writeResult{n, err}
	}()

	// Wait for A's first chunk (spent the initial burst) and A's second chunk
	// to be parked in the fair queue.
	budgetWaitForOrderLen(t, order, 1)
	budgetWaitForQueue(t, b, 1)

	go func() {
		n, err := rwB.Write(payloadB)
		doneB <- writeResult{n, err}
	}()
	budgetWaitForQueue(t, b, 2)

	wantOrder := []string{
		"A:A1", "A:A2", "B:B1", "A:A3",
		"B:B2", "A:A4", "B:B3", "B:B4",
	}

	// The first entry is already recorded; each virtual-second advance admits
	// exactly the head waiter, which is the next expected chunk.
	for i := 1; i < len(wantOrder); i++ {
		clk.Advance(time.Second)
		got := budgetWaitForOrderLen(t, order, i+1)
		if got[i] != wantOrder[i] {
			t.Fatalf("fair order at step %d:\n got=%v\nwant=%v", i, got, wantOrder)
		}
	}

	resA := budgetWaitChannel(t, doneA, "response A write")
	resB := budgetWaitChannel(t, doneB, "response B write")
	if resA.err != nil || resA.n != len(payloadA) {
		t.Fatalf("A result n=%d err=%v", resA.n, resA.err)
	}
	if resB.err != nil || resB.n != len(payloadB) {
		t.Fatalf("B result n=%d err=%v", resB.n, resB.err)
	}

	gotOrder := order.snapshot()
	if strings.Join(gotOrder, ",") != strings.Join(wantOrder, ",") {
		t.Fatalf("full order = %v, want %v", gotOrder, wantOrder)
	}

	// Each controlled writer received its own chunks in order.
	var gotA, gotB strings.Builder
	for _, p := range cwA.recordedWrites() {
		gotA.Write(p)
	}
	for _, p := range cwB.recordedWrites() {
		gotB.Write(p)
	}
	if gotA.String() != string(payloadA) {
		t.Errorf("writer A body = %q, want %q", gotA.String(), payloadA)
	}
	if gotB.String() != string(payloadB) {
		t.Errorf("writer B body = %q, want %q", gotB.String(), payloadB)
	}

	st := b.Stats()
	if st.ConsumedBytes != 16 || st.GrantedBytes != 16 || st.RefundedBytes != 0 {
		t.Errorf("unexpected accounting: %+v", st)
	}
	budgetAssertBalanced(t, b)
}

// ---------------------------------------------------------------------------
// ReaderFrom delegation
// ---------------------------------------------------------------------------

func TestBudget_ReadFromDelegation(t *testing.T) {
	t.Run("delegates to underlying ReaderFrom and accounts bytes", func(t *testing.T) {
		clk := newBudgetManualClock()
		b := NewBudget(1000, 64, WithClock(clk), WithChunkBytes(8))
		cw := &budgetControlledWriter{}
		rw := b.WrapContext(cw, context.Background())

		rf, ok := rw.(io.ReaderFrom)
		if !ok {
			t.Fatal("budget-wrapped writer must preserve io.ReaderFrom")
		}

		payload := "hello-readfrom!" // 15 bytes
		n, err := rf.ReadFrom(strings.NewReader(payload))
		if err != nil {
			t.Fatal(err)
		}
		if n != int64(len(payload)) {
			t.Fatalf("ReadFrom n=%d, want %d", n, len(payload))
		}
		if cw.rfCalls != 1 {
			t.Fatalf("underlying ReadFrom calls = %d, want 1 (must delegate)", cw.rfCalls)
		}
		if got := cw.readFromBody(); got != payload {
			t.Fatalf("underlying ReaderFrom received %q, want %q", got, payload)
		}
		st := b.Stats()
		if st.ConsumedBytes != int64(len(payload)) {
			t.Errorf("ConsumedBytes=%d want %d", st.ConsumedBytes, len(payload))
		}
		budgetAssertBalanced(t, b)
	})

	t.Run("ReadFrom chunks wait on the shared clock", func(t *testing.T) {
		clk := newBudgetManualClock()
		b := NewBudget(2, 4, WithClock(clk), WithChunkBytes(4))
		cw := &budgetControlledWriter{}
		rw := b.WrapContext(cw, context.Background())
		rf := rw.(io.ReaderFrom)

		payload := strings.Repeat("R", 12)
		done := make(chan struct{})
		var n int64
		var err error
		go func() {
			n, err = rf.ReadFrom(strings.NewReader(payload))
			close(done)
		}()

		// First 4-byte chunk uses the initial burst; the second chunk queues.
		budgetWaitForQueue(t, b, 1)
		budgetDriveClock(t, clk, 2*time.Second, done)

		select {
		case <-done:
		case <-time.After(time.Second):
			t.Fatal("ReadFrom did not finish")
		}
		if err != nil || n != int64(len(payload)) {
			t.Fatalf("ReadFrom n=%d err=%v", n, err)
		}
		if got := cw.readFromBody(); got != payload {
			t.Fatalf("ReadFrom body = %q, want %q", got, payload)
		}
		budgetAssertBalanced(t, b)
	})
}

func budgetDriveClock(t *testing.T, clk *budgetManualClock, step time.Duration, done <-chan struct{}) {
	t.Helper()
	deadline := time.Now().Add(5 * time.Second)
	for time.Now().Before(deadline) {
		if budgetChannelClosed(done) {
			return
		}
		clk.Advance(step)
		runtime.Gosched()
		time.Sleep(time.Millisecond)
	}
	t.Fatal("manual clock driver timed out before operation completed")
}

// ---------------------------------------------------------------------------
// WriteString path must not bypass the budget
// ---------------------------------------------------------------------------

func TestBudget_WriteStringIsBudgeted(t *testing.T) {
	clk := newBudgetManualClock()
	b := NewBudget(2, 2, WithClock(clk), WithChunkBytes(2))
	cw := &budgetControlledWriter{} // implements io.StringWriter
	rw := b.WrapContext(cw, context.Background())

	done := make(chan struct{})
	var err error
	go func() {
		_, err = io.WriteString(rw, "WXYZ") // two 2-byte chunks
		close(done)
	}()
	budgetWaitForQueue(t, b, 1) // second chunk parked after initial burst spent
	clk.Advance(time.Second)
	budgetWaitChannel(t, done, "WriteString")
	if err != nil {
		t.Fatal(err)
	}
	// Our WriteString hook chunked the string and called the underlying
	// WriteString once per chunk.
	got := strings.Join(cw.recordedWriteStrings(), "")
	if got != "WXYZ" {
		t.Fatalf("underlying WriteString saw %q, want WXYZ", got)
	}
	if len(cw.recordedWrites()) != 0 {
		t.Fatalf("WriteString must route through the StringWriter path, got %d Write calls", cw.writeCount())
	}
	budgetAssertBalanced(t, b)
}

// ---------------------------------------------------------------------------
// Short writes and errors: only actual bytes are consumed; rest refunded
// ---------------------------------------------------------------------------

func TestBudget_ShortWriteRefund(t *testing.T) {
	t.Run("short write with nil error refunds and synthesizes ErrShortWrite", func(t *testing.T) {
		clk := newBudgetManualClock() // frozen clock: no refill
		b := NewBudget(1, 8, WithClock(clk), WithChunkBytes(8))
		cw := &budgetControlledWriter{writeHook: func(p []byte) (int, error) {
			return 3, nil // accepts only 3 of the reserved 8
		}}
		rw := b.WrapContext(cw, context.Background())

		n, err := rw.Write(make([]byte, 8))
		if n != 3 {
			t.Fatalf("Write n=%d, want 3", n)
		}
		if !errors.Is(err, io.ErrShortWrite) {
			t.Fatalf("err=%v, want io.ErrShortWrite", err)
		}
		st := b.Stats()
		if st.GrantedBytes != 8 || st.ConsumedBytes != 3 || st.RefundedBytes != 5 {
			t.Fatalf("accounting after short write: %+v", st)
		}
		if st.OutstandingBytes != 0 {
			t.Fatalf("outstanding=%d, want 0", st.OutstandingBytes)
		}
		if budgetMathAbs(st.Tokens-5) > 1e-9 {
			t.Fatalf("tokens=%v, want 5 (8 reserved - 3 consumed)", st.Tokens)
		}

		// The refunded 5 bytes are reusable by a subsequent successful write.
		cw2 := &budgetControlledWriter{}
		rw2 := b.WrapContext(cw2, context.Background())
		n2, err := rw2.Write([]byte("12345"))
		if err != nil || n2 != 5 {
			t.Fatalf("refunded quota reuse: n=%d err=%v", n2, err)
		}
		if string(cw2.recordedWrites()[0]) != "12345" {
			t.Fatalf("reused write body mismatch: %q", cw2.recordedWrites()[0])
		}
		budgetAssertBalanced(t, b)
	})

	t.Run("partial write with error consumes only accepted bytes", func(t *testing.T) {
		clk := newBudgetManualClock()
		b := NewBudget(1, 8, WithClock(clk), WithChunkBytes(8))
		boom := errors.New("connection reset")
		cw := &budgetControlledWriter{writeHook: func(p []byte) (int, error) {
			return 2, boom
		}}
		rw := b.WrapContext(cw, context.Background())

		n, err := rw.Write(make([]byte, 8))
		if n != 2 || !errors.Is(err, boom) {
			t.Fatalf("Write n=%d err=%v, want n=2 err=%v", n, err, boom)
		}
		st := b.Stats()
		if st.ConsumedBytes != 2 || st.RefundedBytes != 6 || st.GrantedBytes != 8 {
			t.Fatalf("accounting: %+v", st)
		}
		budgetAssertBalanced(t, b)
	})

	t.Run("zero bytes written refunds whole reservation", func(t *testing.T) {
		clk := newBudgetManualClock()
		b := NewBudget(1, 8, WithClock(clk), WithChunkBytes(8))
		boom := errors.New("broken pipe")
		cw := &budgetControlledWriter{writeHook: func(p []byte) (int, error) {
			return 0, boom
		}}
		rw := b.WrapContext(cw, context.Background())

		n, err := rw.Write([]byte("abcdefgh"))
		if n != 0 || !errors.Is(err, boom) {
			t.Fatalf("Write n=%d err=%v", n, err)
		}
		st := b.Stats()
		if st.ConsumedBytes != 0 || st.RefundedBytes != 8 || st.Tokens != 8 {
			t.Fatalf("accounting: %+v tokens=%v", st, st.Tokens)
		}
		// Full bucket again: an 8-byte write succeeds immediately.
		cw2 := &budgetControlledWriter{}
		rw2 := b.WrapContext(cw2, context.Background())
		if n, err := rw2.Write([]byte("abcdefgh")); err != nil || n != 8 {
			t.Fatalf("post-refund write failed: n=%d err=%v", n, err)
		}
		budgetAssertBalanced(t, b)
	})

	t.Run("short write on later chunk returns cumulative count", func(t *testing.T) {
		clk := newBudgetManualClock()
		b := NewBudget(100, 8, WithClock(clk), WithChunkBytes(4))
		var calls int
		cw := &budgetControlledWriter{writeHook: func(p []byte) (int, error) {
			calls++
			if calls == 2 {
				return 1, io.ErrUnexpectedEOF
			}
			return len(p), nil
		}}
		rw := b.WrapContext(cw, context.Background())

		n, err := rw.Write([]byte("AABBCCDD")) // two chunks of 4
		if n != 5 {                            // 4 from chunk 1 + 1 from chunk 2
			t.Fatalf("cumulative n=%d, want 5", n)
		}
		if !errors.Is(err, io.ErrUnexpectedEOF) {
			t.Fatalf("err=%v, want ErrUnexpectedEOF", err)
		}
		chunks := cw.recordedWrites()
		if len(chunks) != 2 || len(chunks[0]) != 4 || len(chunks[1]) != 4 {
			t.Fatalf("underlying chunks = %v, want two 4-byte chunks", budgetChunkLens(chunks))
		}
		st := b.Stats()
		// Grants: 4 + 4 = 8; consumed: 4 + 1 = 5; refunded: 0 + 3 = 3.
		if st.GrantedBytes != 8 || st.ConsumedBytes != 5 || st.RefundedBytes != 3 {
			t.Fatalf("accounting: %+v", st)
		}
		budgetAssertBalanced(t, b)
	})
}

func budgetChunkLens(chunks [][]byte) []int {
	out := make([]int, len(chunks))
	for i, c := range chunks {
		out[i] = len(c)
	}
	return out
}

func budgetMathAbs(x float64) float64 {
	if x < 0 {
		return -x
	}
	return x
}

// ---------------------------------------------------------------------------
// Cancellation
// ---------------------------------------------------------------------------

func TestBudget_CancellationUnblocksWait(t *testing.T) {
	clk := newBudgetManualClock()
	b := NewBudget(1, 2, WithClock(clk), WithChunkBytes(2))
	cw := &budgetControlledWriter{}

	ctx, cancel := context.WithCancel(context.Background())
	rw := b.WrapContext(cw, ctx)

	// Drain the initial 2-byte burst.
	if n, err := rw.Write([]byte("ab")); err != nil || n != 2 {
		t.Fatalf("drain write: n=%d err=%v", n, err)
	}
	if st := b.Stats(); st.Tokens != 0 {
		t.Fatalf("tokens after drain = %v, want 0", st.Tokens)
	}

	type writeResult struct {
		n   int
		err error
	}
	done := make(chan writeResult, 1)
	go func() {
		n, err := rw.Write([]byte("cd"))
		done <- writeResult{n, err}
	}()
	budgetWaitForQueue(t, b, 1)

	cancel()
	res := budgetWaitChannel(t, done, "canceled write")
	if !errors.Is(res.err, context.Canceled) {
		t.Fatalf("canceled write err=%v, want context.Canceled", res.err)
	}
	if res.n != 0 {
		t.Fatalf("canceled write n=%d, want 0", res.n)
	}
	budgetAssertBalanced(t, b)
	if st := b.Stats(); st.Tokens != 0 {
		t.Fatalf("tokens after canceled queued wait = %v, want 0 (no grant happened)", st.Tokens)
	}

	// A new session with a live context can progress after refill.
	ctx2, cancel2 := context.WithCancel(context.Background())
	defer cancel2()
	rw2 := b.WrapContext(cw, ctx2)
	done2 := make(chan writeResult, 1)
	go func() {
		n, err := rw2.Write([]byte("ef"))
		done2 <- writeResult{n, err}
	}()
	budgetWaitForQueue(t, b, 1)
	clk.Advance(2 * time.Second) // rate 1 B/s -> 2 tokens
	res2 := budgetWaitChannel(t, done2, "post-cancel write")
	if res2.err != nil || res2.n != 2 {
		t.Fatalf("post-cancel write n=%d err=%v", res2.n, res2.err)
	}
	if got := string(cw.recordedWrites()[1]); got != "ef" {
		t.Fatalf("post-cancel body = %q, want ef", got)
	}
	budgetAssertBalanced(t, b)
}

// TestBudget_CancelRefillRaceNoLeak hammers the cancel-vs-refill/grant race
// across many iterations and checks the exact grant == consumed + refunded
// invariant plus zero outstanding/queue at quiescence.
func TestBudget_CancelRefillRaceNoLeak(t *testing.T) {
	for iter := 0; iter < 100; iter++ {
		clk := newBudgetManualClock()
		b := NewBudget(1000, 8, WithClock(clk), WithChunkBytes(2))
		cw := &budgetControlledWriter{}

		const n = 12
		cancels := make([]context.CancelFunc, n)
		errs := make([]error, n)
		var wg sync.WaitGroup
		for j := 0; j < n; j++ {
			ctx, cancel := context.WithCancel(context.Background())
			cancels[j] = cancel
			rw := b.WrapContext(cw, ctx)
			wg.Add(1)
			go func(j int, rw http.ResponseWriter) {
				defer wg.Done()
				_, errs[j] = rw.Write([]byte("abcd")) // two 2-byte chunks
			}(j, rw)
		}

		// Race virtual refill against cancellations.
		for k := 0; k < 30; k++ {
			clk.Advance(time.Millisecond)
			runtime.Gosched()
			if k%3 == 0 {
				cancels[(k/3)%n]()
			}
		}
		for j := 0; j < n; j++ {
			cancels[j]()
		}
		for k := 0; k < 200; k++ {
			clk.Advance(time.Millisecond)
			runtime.Gosched()
		}

		allDone := make(chan struct{})
		go func() { wg.Wait(); close(allDone) }()
		select {
		case <-allDone:
		case <-time.After(10 * time.Second):
			t.Fatalf("iter %d: writers hung (queue=%d)", iter, b.Stats().Waiting)
		}

		st := b.Stats()
		if st.OutstandingBytes != 0 || st.Waiting != 0 {
			t.Fatalf("iter %d: leaked state: %+v", iter, st)
		}
		if st.GrantedBytes != st.ConsumedBytes+st.RefundedBytes {
			t.Fatalf("iter %d: accounting broken: %+v", iter, st)
		}
		_ = b.Close()
	}
}

// ---------------------------------------------------------------------------
// Hijack cleanup
// ---------------------------------------------------------------------------

func TestBudget_HijackDetachesAndCleansWaiters(t *testing.T) {
	clk := newBudgetManualClock()
	b := NewBudget(1, 2, WithClock(clk), WithChunkBytes(2))

	serverConn, clientConn := net.Pipe()
	defer clientConn.Close()

	cw := &budgetControlledWriter{
		hijackHook: func() (net.Conn, *bufio.ReadWriter, error) {
			brw := bufio.NewReadWriter(bufio.NewReader(serverConn), bufio.NewWriter(serverConn))
			return serverConn, brw, nil
		},
	}
	rw := b.WrapContext(cw, context.Background())

	// Drain the initial burst so the next write must queue.
	if _, err := rw.Write([]byte("ab")); err != nil {
		t.Fatal(err)
	}

	writeErr := make(chan error, 1)
	go func() {
		_, err := rw.Write([]byte("cd"))
		writeErr <- err
	}()
	budgetWaitForQueue(t, b, 1)

	hj, ok := rw.(http.Hijacker)
	if !ok {
		t.Fatal("budget wrapper must preserve http.Hijacker")
	}
	conn, _, err := hj.Hijack()
	if err != nil {
		t.Fatalf("Hijack: %v", err)
	}
	if conn == nil {
		t.Fatal("Hijack returned nil conn")
	}
	if cw.hijackCalls != 1 {
		t.Fatalf("underlying Hijack calls = %d, want 1", cw.hijackCalls)
	}

	err = budgetWaitChannel(t, writeErr, "write after hijack")
	if err == nil {
		t.Fatal("waiting write must be unblocked with an error after Hijack")
	}
	if st := b.Stats(); st.Waiting != 0 || st.OutstandingBytes != 0 {
		t.Fatalf("session state not cleaned after Hijack: %+v", st)
	}
	budgetAssertBalanced(t, b)

	// The hijacked connection is usable directly, outside HTTP scheduling.
	// net.Pipe is synchronous, so read on the server end concurrently with
	// the client write.
	connRead := make(chan string, 1)
	go func() {
		buf := make([]byte, 16)
		_ = serverConn.SetReadDeadline(time.Now().Add(2 * time.Second))
		n, err := serverConn.Read(buf)
		if err != nil {
			connRead <- "ERR:" + err.Error()
			return
		}
		connRead <- string(buf[:n])
	}()
	if _, err := clientConn.Write([]byte("hijacked")); err != nil {
		t.Fatal(err)
	}
	select {
	case got := <-connRead:
		if got != "hijacked" {
			t.Fatalf("hijacked conn read %q, want hijacked", got)
		}
	case <-time.After(3 * time.Second):
		t.Fatal("hijacked connection read timed out")
	}
}

// ---------------------------------------------------------------------------
// Flush preservation and interface parity
// ---------------------------------------------------------------------------

func TestBudget_FlushAndFlushErrorPreserved(t *testing.T) {
	wantFlushErr := errors.New("flush broken")
	cw := &budgetControlledWriter{flushErr: wantFlushErr}
	b := NewBudget(1<<20, 1<<20)
	rw := b.WrapContext(cw, context.Background())

	fl, ok := rw.(http.Flusher)
	if !ok {
		t.Fatal("wrapper must preserve http.Flusher")
	}
	fl.Flush()
	if cw.flushes != 1 {
		t.Fatalf("Flush calls = %d, want 1", cw.flushes)
	}
	if st := b.Stats(); st.GrantedBytes != 0 || st.ConsumedBytes != 0 {
		t.Fatalf("Flush must not touch the byte budget: %+v", st)
	}

	// ResponseController prefers FlushError; the generated fallback routes it
	// through the Flush hook while preserving the underlying error.
	if err := http.NewResponseController(rw).Flush(); !errors.Is(err, wantFlushErr) {
		t.Fatalf("ResponseController.Flush err = %v, want %v", err, wantFlushErr)
	}
	if cw.flushErrors != 1 {
		t.Fatalf("FlushError calls = %d, want 1", cw.flushErrors)
	}
}

func TestBudget_PreservesInterfaceSet(t *testing.T) {
	cw := &budgetControlledWriter{} // implements every optional interface we know
	b := NewBudget(1<<20, 1<<20)
	rw := b.WrapContext(cw, context.Background())

	if _, ok := rw.(http.Flusher); !ok {
		t.Error("missing http.Flusher")
	}
	if _, ok := rw.(http.Hijacker); !ok {
		t.Error("missing http.Hijacker")
	}
	if _, ok := rw.(io.ReaderFrom); !ok {
		t.Error("missing io.ReaderFrom")
	}
	if _, ok := rw.(io.StringWriter); !ok {
		t.Error("missing io.StringWriter")
	}
	if u, ok := rw.(Unwrapper); !ok || u.Unwrap() != http.ResponseWriter(cw) {
		t.Error("Unwrap must return the underlying controlled writer")
	}

	// A minimal writer exposes none of the optional interfaces.
	minimal := &budgetMinimalWriter{}
	rwMin := b.WrapContext(minimal, context.Background())
	if _, ok := rwMin.(http.Flusher); ok {
		t.Error("minimal writer should not gain http.Flusher")
	}
	if _, ok := rwMin.(io.ReaderFrom); ok {
		t.Error("minimal writer should not gain io.ReaderFrom")
	}
	if _, ok := rwMin.(io.StringWriter); ok {
		t.Error("minimal writer should not gain io.StringWriter")
	}
	if _, ok := rwMin.(http.Hijacker); ok {
		t.Error("minimal writer should not gain http.Hijacker")
	}
	if u, ok := rwMin.(Unwrapper); !ok || u.Unwrap() != http.ResponseWriter(minimal) {
		t.Error("Unwrap must return the minimal writer")
	}
}

type budgetMinimalWriter struct {
	header http.Header
}

func (w *budgetMinimalWriter) Header() http.Header {
	if w.header == nil {
		w.header = http.Header{}
	}
	return w.header
}
func (w *budgetMinimalWriter) Write(p []byte) (int, error) { return len(p), nil }
func (w *budgetMinimalWriter) WriteHeader(int)             {}

// budgetPlainReader is an io.Reader that deliberately does not implement
// io.WriterTo, so io.Copy selects the destination's ReaderFrom method instead
// of the source's WriterTo fast path.
type budgetPlainReader struct{ r io.Reader }

func (r budgetPlainReader) Read(p []byte) (int, error) { return r.r.Read(p) }

// ---------------------------------------------------------------------------
// Compatibility with CaptureMetrics and the ordinary Hooks API
// ---------------------------------------------------------------------------

func TestBudget_ComposesWithCaptureMetrics(t *testing.T) {
	b := NewBudget(1<<20, 1<<20)
	cw := &budgetControlledWriter{}
	req := httptest.NewRequest(http.MethodGet, "/download", nil)

	// Budget layer is inner; CaptureMetrics wraps the budgeted writer exactly
	// like an application that first wraps w with the budget and then calls
	// CaptureMetrics.
	rw := b.Wrap(cw, req)
	m := CaptureMetricsFn(rw, func(ww http.ResponseWriter) {
		if _, err := ww.Write([]byte("abc")); err != nil {
			t.Errorf("Write: %v", err)
		}
		if _, err := io.WriteString(ww, "def"); err != nil {
			t.Errorf("WriteString: %v", err)
		}
		if _, err := io.Copy(ww, budgetPlainReader{r: strings.NewReader("ghi")}); err != nil {
			t.Errorf("ReadFrom copy: %v", err)
		}
		// A WriterTo source (strings.Reader) takes the source WriteTo path,
		// which ends in io.WriteString and must still be budgeted.
		if _, err := io.Copy(ww, strings.NewReader("jkl")); err != nil {
			t.Errorf("WriterTo copy: %v", err)
		}
	})

	// abc=3 (Write), def=3 (WriteString), ghi=3 (ReadFrom), jkl=3
	// (WriterTo -> WriteString).
	if m.Written != 12 {
		t.Errorf("CaptureMetrics Written = %d, want 12", m.Written)
	}
	if cw.writeCount() != 1 {
		t.Errorf("underlying Write calls = %d, want 1 (abc)", cw.writeCount())
	}
	if got := strings.Join(cw.recordedWriteStrings(), "|"); got != "def|jkl" {
		t.Errorf("underlying WriteString calls = %q, want def|jkl", got)
	}
	if cw.rfCalls != 1 || cw.readFromBody() != "ghi" {
		t.Errorf("ReadFrom delegation: calls=%d body=%q", cw.rfCalls, cw.readFromBody())
	}
	if st := b.Stats(); st.ConsumedBytes != 12 {
		t.Errorf("budget ConsumedBytes = %d, want 12", st.ConsumedBytes)
	}
	budgetAssertBalanced(t, b)
}

// ---------------------------------------------------------------------------
// Two concurrent httptest.ResponseRecorder responses sharing one budget with
// a manual clock. This is the socket-free httptest equivalent of the
// two-response example; ordering determinism is covered by
// TestBudget_FairChunkOrderTwoResponses with the controlled writer.
// ---------------------------------------------------------------------------

func TestBudget_TwoConcurrentHttptestRecorders(t *testing.T) {
	clk := newBudgetManualClock()
	b := NewBudget(1000, 8, WithClock(clk), WithChunkBytes(4))

	runResponse := func(body string) (*httptest.ResponseRecorder, <-chan struct{}) {
		rec := httptest.NewRecorder()
		req := httptest.NewRequest(http.MethodGet, "/download", nil)
		rw := b.Wrap(rec, req)
		done := make(chan struct{})
		go func() {
			defer close(done)
			h := http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
				for i := 0; i < len(body); i += 4 {
					chunk := body[i:budgetMinInt(i+4, len(body))]
					switch (i / 4) % 3 {
					case 0:
						_, _ = w.Write([]byte(chunk))
					case 1:
						_, _ = io.WriteString(w, chunk)
					default:
						// strings.Reader is a WriterTo, so io.Copy takes the
						// source WriteTo path which ends in io.WriteString and
						// is therefore enforced by the budget's WriteString hook.
						_, _ = io.Copy(w, strings.NewReader(chunk))
					}
					if i == 8 {
						_ = http.NewResponseController(w).Flush()
					}
				}
			})
			h.ServeHTTP(rw, req)
		}()
		return rec, done
	}

	bodyA := strings.Repeat("a", 40)
	bodyB := strings.Repeat("b", 40)
	recA, doneA := runResponse(bodyA)
	recB, doneB := runResponse(bodyB)

	deadline := time.Now().Add(15 * time.Second)
	for time.Now().Before(deadline) {
		if budgetChannelClosed(doneA) && budgetChannelClosed(doneB) {
			break
		}
		clk.Advance(2 * time.Millisecond)
		runtime.Gosched()
		time.Sleep(2 * time.Millisecond)
	}
	budgetWaitChannel(t, doneA, "recorder response A")
	budgetWaitChannel(t, doneB, "recorder response B")

	if recA.Body.String() != bodyA {
		t.Errorf("recorder A body len=%d, want %d", recA.Body.Len(), len(bodyA))
	}
	if recB.Body.String() != bodyB {
		t.Errorf("recorder B body len=%d, want %d", recB.Body.Len(), len(bodyB))
	}
	if !recA.Flushed || !recB.Flushed {
		t.Errorf("expected Flush to reach both recorders: A=%v B=%v", recA.Flushed, recB.Flushed)
	}
	st := b.Stats()
	if st.ConsumedBytes != 80 {
		t.Errorf("ConsumedBytes=%d, want 80", st.ConsumedBytes)
	}
	budgetAssertBalanced(t, b)
}

func budgetMinInt(a, b int) int {
	if a < b {
		return a
	}
	return b
}

// TestBudget_TwoConcurrentHTTPServerResponses exercises the real httptest
// server + client path with a generous budget (no real rate waiting). It skips
// itself when the sandbox/environment forbids loopback binding.
func TestBudget_TwoConcurrentHTTPServerResponses(t *testing.T) {
	defer func() {
		if r := recover(); r != nil {
			t.Skipf("httptest server listener unavailable in this environment: %v", r)
		}
	}()

	b := NewBudget(10<<20, 1<<20)
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		rw := b.Wrap(w, r)
		body := strings.Repeat("z", 1<<16)
		if _, err := io.Copy(rw, strings.NewReader(body)); err != nil {
			t.Errorf("handler copy: %v", err)
		}
	}))
	defer srv.Close()

	const n = 2
	var wg sync.WaitGroup
	errs := make([]error, n)
	bodies := make([][]byte, n)
	for i := 0; i < n; i++ {
		wg.Add(1)
		go func(i int) {
			defer wg.Done()
			res, err := http.Get(srv.URL)
			if err != nil {
				errs[i] = err
				return
			}
			defer res.Body.Close()
			bodies[i], errs[i] = io.ReadAll(res.Body)
		}(i)
	}
	wg.Wait()

	for i := 0; i < n; i++ {
		if errs[i] != nil {
			t.Fatalf("HTTP response %d: %v", i, errs[i])
		}
		if len(bodies[i]) != 1<<16 {
			t.Fatalf("HTTP response %d body len=%d, want %d", i, len(bodies[i]), 1<<16)
		}
	}
	budgetAssertBalanced(t, b)
}

// ---------------------------------------------------------------------------
// Budget.Close unblocks queued waiters
// ---------------------------------------------------------------------------

func TestBudget_CloseUnblocksWaiters(t *testing.T) {
	clk := newBudgetManualClock()
	b := NewBudget(1, 2, WithClock(clk), WithChunkBytes(2))
	cw := &budgetControlledWriter{}
	rw := b.WrapContext(cw, context.Background())

	if _, err := rw.Write([]byte("ab")); err != nil { // drain burst
		t.Fatal(err)
	}
	done := make(chan error, 1)
	go func() {
		_, err := rw.Write([]byte("cd"))
		done <- err
	}()
	budgetWaitForQueue(t, b, 1)

	if err := b.Close(); err != nil {
		t.Fatal(err)
	}
	err := budgetWaitChannel(t, done, "write after Close")
	if !errors.Is(err, ErrBudgetClosed) {
		t.Fatalf("err=%v, want ErrBudgetClosed", err)
	}
	// New acquisitions are rejected.
	if _, err := rw.Write([]byte("ef")); !errors.Is(err, ErrBudgetClosed) {
		t.Fatalf("write after Close err=%v, want ErrBudgetClosed", err)
	}
}
