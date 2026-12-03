package cron

import (
	"context"
	"errors"
	"reflect"
	"strings"
	"sync"
	"sync/atomic"
	"testing"
	"time"
)

// mfWaitRun waits for a Run to complete and returns its final error.
func mfWaitRun(t *testing.T, r *Run, timeout time.Duration) error {
	t.Helper()
	if r == nil {
		t.Fatal("nil Run handle")
	}
	select {
	case <-r.Done():
		return r.Err()
	case <-time.After(timeout):
		t.Fatalf("run %p did not complete within %v (err=%v)", r, timeout, r.Err())
		return nil
	}
}

// mfAssertRunOpen fails if the run completes within the short grace window.
func mfAssertRunOpen(t *testing.T, r *Run, what string) {
	t.Helper()
	select {
	case <-r.Done():
		t.Fatalf("%s: run completed early with error %v", what, r.Err())
	case <-time.After(80 * time.Millisecond):
	}
}

// mfBarrierJob counts invocations and blocks every invocation until release is
// closed. The first invocation closes started exactly once.
type mfBarrierJob struct {
	calls   int64
	started chan struct{}
	once    sync.Once
	release chan struct{}
}

func newMFBarrierJob() *mfBarrierJob {
	return &mfBarrierJob{
		started: make(chan struct{}),
		release: make(chan struct{}),
	}
}

func (j *mfBarrierJob) Run() {
	atomic.AddInt64(&j.calls, 1)
	j.once.Do(func() { close(j.started) })
	<-j.release
}

func (j *mfBarrierJob) Calls() int64 { return atomic.LoadInt64(&j.calls) }

// A plain legacy Job implementation (Run() with no error return).
type mfLegacyTriggerJob struct {
	ran int32
}

func (j *mfLegacyTriggerJob) Run() { atomic.StoreInt32(&j.ran, 1) }

func TestMFTriggerRunsRegisteredJobAndReturnsHandle(t *testing.T) {
	c := New(WithLogger(DiscardLogger), WithChain())
	c.Start()
	defer c.Stop()

	ran := make(chan struct{}, 1)
	id, err := c.AddFunc("@every 1h", func() { ran <- struct{}{} })
	if err != nil {
		t.Fatalf("AddFunc: %v", err)
	}

	h, err := c.Trigger(id)
	if err != nil {
		t.Fatalf("Trigger: %v", err)
	}
	if h == nil {
		t.Fatal("Trigger returned nil handle")
	}

	select {
	case <-ran:
	case <-time.After(2 * time.Second):
		t.Fatal("triggered job did not run")
	}
	if err := mfWaitRun(t, h, 2*time.Second); err != nil {
		t.Fatalf("handle reported error: %v", err)
	}
}

// Old-style Job values keep working with the new trigger API.
func TestMFTriggerLegacyJob(t *testing.T) {
	c := New(WithLogger(DiscardLogger))
	c.Start()
	defer c.Stop()

	job := &mfLegacyTriggerJob{}
	id := c.Schedule(Every(time.Hour), job)

	h, err := c.Trigger(id)
	if err != nil {
		t.Fatalf("Trigger: %v", err)
	}
	if err := mfWaitRun(t, h, 2*time.Second); err != nil {
		t.Fatalf("handle error: %v", err)
	}
	if atomic.LoadInt32(&job.ran) != 1 {
		t.Error("legacy Job.Run was not invoked")
	}
}

func TestMFTriggerAdmissionErrors(t *testing.T) {
	// Scheduler never started.
	stopped := New(WithLogger(DiscardLogger))
	id, err := stopped.AddFunc("@every 1h", func() {})
	if err != nil {
		t.Fatal(err)
	}
	if _, err := stopped.Trigger(id); !errors.Is(err, ErrNotRunning) {
		t.Errorf("Trigger before Start: want ErrNotRunning, got %v", err)
	}
	if _, err := stopped.TriggerAt(id, time.Now()); !errors.Is(err, ErrNotRunning) {
		t.Errorf("TriggerAt before Start: want ErrNotRunning, got %v", err)
	}

	// Unknown ID while running.
	running := New(WithLogger(DiscardLogger))
	running.Start()
	defer running.Stop()
	if _, err := running.Trigger(EntryID(99999)); !errors.Is(err, ErrEntryNotFound) {
		t.Errorf("Trigger unknown: want ErrEntryNotFound, got %v", err)
	}
	if _, err := running.TriggerAt(EntryID(99999), time.Now()); !errors.Is(err, ErrEntryNotFound) {
		t.Errorf("TriggerAt unknown: want ErrEntryNotFound, got %v", err)
	}
}

// Jobs that optionally return an error surface it on the shared handle.
func TestMFTriggerErrorJobReturnsFinalError(t *testing.T) {
	want := errors.New("database unavailable")
	c := New(WithLogger(DiscardLogger))
	c.Start()
	defer c.Stop()

	id, err := c.AddFuncWithError("@every 1h", func() error { return want })
	if err != nil {
		t.Fatalf("AddFuncWithError: %v", err)
	}

	h, err := c.Trigger(id)
	if err != nil {
		t.Fatalf("Trigger: %v", err)
	}
	got := mfWaitRun(t, h, 2*time.Second)
	if !errors.Is(got, want) {
		t.Fatalf("handle error = %v, want %v", got, want)
	}
}

// Error returns still cross stateful, non-recovering wrappers (the skip
// wrapper releases its token while unwinding).
func TestMFTriggerErrorJobThroughSkipWrapper(t *testing.T) {
	want := errors.New("boom under skip")
	c := New(
		WithLogger(DiscardLogger),
		WithChain(SkipIfStillRunning(DiscardLogger)),
	)
	c.Start()
	defer c.Stop()

	id := c.ScheduleWithError(Every(time.Hour), FuncJobWithError(func() error { return want }))
	h, err := c.Trigger(id)
	if err != nil {
		t.Fatalf("Trigger: %v", err)
	}
	if got := mfWaitRun(t, h, 2*time.Second); !errors.Is(got, want) {
		t.Fatalf("handle error = %v, want %v", got, want)
	}
}

// Manual triggers pass through the configured Chain in wrapper order.
func TestMFTriggerGoesThroughConfiguredChain(t *testing.T) {
	var mu sync.Mutex
	var order []int
	record := func(v int) JobWrapper {
		return func(j Job) Job {
			return FuncJob(func() {
				mu.Lock()
				order = append(order, v)
				mu.Unlock()
				j.Run()
			})
		}
	}
	c := New(WithLogger(DiscardLogger), WithChain(record(1), record(2)))
	id := c.Schedule(Every(time.Hour), FuncJob(func() {
		mu.Lock()
		order = append(order, 3)
		mu.Unlock()
	}))
	c.Start()
	defer c.Stop()

	h, err := c.Trigger(id)
	if err != nil {
		t.Fatalf("Trigger: %v", err)
	}
	if err := mfWaitRun(t, h, 2*time.Second); err != nil {
		t.Fatalf("handle error: %v", err)
	}
	mu.Lock()
	got := append([]int(nil), order...)
	mu.Unlock()
	if !reflect.DeepEqual(got, []int{1, 2, 3}) {
		t.Fatalf("chain order = %v, want [1 2 3]", got)
	}
}

// The #551 scenario: a manual trigger while a previous invocation is still
// running must be skipped by SkipIfStillRunning, exactly like a scheduled one.
func TestMFTriggerRespectsSkipIfStillRunning(t *testing.T) {
	job := newMFBarrierJob()
	c := New(
		WithLogger(DiscardLogger),
		WithChain(SkipIfStillRunning(DiscardLogger)),
	)
	id := c.Schedule(Every(time.Hour), job)
	c.Start()
	defer c.Stop()

	h1, err := c.Trigger(id)
	if err != nil {
		t.Fatalf("first Trigger: %v", err)
	}
	select {
	case <-job.started:
	case <-time.After(2 * time.Second):
		t.Fatal("first triggered job did not start")
	}

	// Second manual trigger while the first is blocked: the wrapper skips it.
	h2, err := c.Trigger(id)
	if err != nil {
		t.Fatalf("second Trigger: %v", err)
	}
	if err := mfWaitRun(t, h2, time.Second); err != nil {
		t.Fatalf("skipped trigger handle error: %v", err)
	}
	time.Sleep(50 * time.Millisecond) // let the skip path settle
	if n := job.Calls(); n != 1 {
		t.Fatalf("calls while first running = %d, want 1 (second manual run must be skipped)", n)
	}

	// Release the first run; the token is returned even though the job blocks.
	close(job.release)
	if err := mfWaitRun(t, h1, 2*time.Second); err != nil {
		t.Fatalf("first handle error: %v", err)
	}
	if n := job.Calls(); n != 1 {
		t.Fatalf("calls after first completes = %d, want 1", n)
	}

	// A later manual trigger runs again now that the slot is free.
	h3, err := c.Trigger(id)
	if err != nil {
		t.Fatalf("third Trigger: %v", err)
	}
	if err := mfWaitRun(t, h3, 2*time.Second); err != nil {
		t.Fatalf("third handle error: %v", err)
	}
	if n := job.Calls(); n != 2 {
		t.Fatalf("calls after free slot = %d, want 2", n)
	}
}

// A panic in a manually triggered job is contained by the configured Recover
// wrapper and logged; the handle completes and the process survives.
func TestMFTriggerPanicWrappedByRecover(t *testing.T) {
	var buf syncWriter
	c := New(
		WithLogger(DiscardLogger),
		WithChain(Recover(newBufLogger(&buf))),
	)
	id := c.Schedule(Every(time.Hour), FuncJob(func() { panic("trigger YOLO") }))
	c.Start()
	defer c.Stop()

	h, err := c.Trigger(id)
	if err != nil {
		t.Fatalf("Trigger: %v", err)
	}
	if err := mfWaitRun(t, h, 2*time.Second); err != nil {
		t.Fatalf("Recover should contain the panic, handle got: %v", err)
	}
	if !strings.Contains(buf.String(), "trigger YOLO") {
		t.Fatalf("expected Recover to log the panic, buffer = %q", buf.String())
	}
}

// Without a Recover wrapper the Cron run boundary captures the panic and
// delivers it to the handle instead of crashing the process.
func TestMFTriggerPanicCapturedAsRunError(t *testing.T) {
	c := New(WithLogger(DiscardLogger))
	id := c.Schedule(Every(time.Hour), FuncJob(func() { panic("bare trigger YOLO") }))
	c.Start()
	defer c.Stop()

	h, err := c.Trigger(id)
	if err != nil {
		t.Fatalf("Trigger: %v", err)
	}
	got := mfWaitRun(t, h, 2*time.Second)
	if got == nil || !strings.Contains(got.Error(), "bare trigger YOLO") {
		t.Fatalf("want panic error containing message, got %v", got)
	}
}

// Concurrent requests merged onto one explicit scheduled identity all receive
// the same handle and result, and only one execution happens.
func TestMFTriggerAtConcurrentCoalesce(t *testing.T) {
	job := newMFBarrierJob()
	c := New(WithLogger(DiscardLogger), WithChain())
	id := c.Schedule(Every(time.Hour), job)
	c.Start()
	defer c.Stop()

	key := time.Date(2026, 6, 1, 12, 0, 0, 0, time.UTC)
	const n = 16
	handles := make([]*Run, n)
	var wg sync.WaitGroup
	for i := 0; i < n; i++ {
		wg.Add(1)
		go func(i int) {
			defer wg.Done()
			h, err := c.TriggerAt(id, key)
			if err != nil {
				t.Errorf("TriggerAt %d: %v", i, err)
				return
			}
			handles[i] = h
		}(i)
	}
	wg.Wait()

	h0 := handles[0]
	if h0 == nil {
		t.Fatal("no handles returned")
	}
	for i, h := range handles {
		if h != h0 {
			t.Fatalf("request %d got a different Run handle: %p vs %p", i, h, h0)
		}
	}

	select {
	case <-job.started:
	case <-time.After(2 * time.Second):
		t.Fatal("coalesced run did not start")
	}
	if got := job.Calls(); got != 1 {
		t.Fatalf("calls = %d, want exactly 1 shared execution", got)
	}

	close(job.release)
	for i, h := range handles {
		if err := mfWaitRun(t, h, 2*time.Second); err != nil {
			t.Fatalf("handle %d result: %v", i, err)
		}
	}
	if got := job.Calls(); got != 1 {
		t.Fatalf("calls after completion = %d, want 1", got)
	}
}

// The scheduled tick at Entry.Next and manual TriggerAt requests bound to
// that same moment compete for one stable identity: whichever is processed
// first owns the single execution; the other joins it.
func TestMFTriggerAtMergesWithScheduledTick(t *testing.T) {
	job := newMFBarrierJob()
	c := New(WithLogger(DiscardLogger), WithChain())
	id := c.Schedule(Every(time.Second), job)
	c.Start()
	defer c.Stop()

	next := c.Entry(id).Next
	if next.IsZero() {
		t.Fatal("entry Next is zero after Start")
	}

	h1, err := c.TriggerAt(id, next)
	if err != nil {
		t.Fatalf("TriggerAt #1: %v", err)
	}
	h2, err := c.TriggerAt(id, next)
	if err != nil {
		t.Fatalf("TriggerAt #2: %v", err)
	}
	if h1 != h2 {
		t.Fatal("two merge requests for the same moment returned different handles")
	}

	select {
	case <-job.started:
	case <-time.After(2 * time.Second):
		t.Fatal("merged run did not start")
	}
	if got := job.Calls(); got != 1 {
		t.Fatalf("calls right after start = %d, want 1", got)
	}

	// Wait out the planned tick moment. The tick must resolve the same
	// identity and join the blocked run rather than launch a second job.
	if d := time.Until(next) + 500*time.Millisecond; d > 0 {
		time.Sleep(d)
	}
	if got := job.Calls(); got != 1 {
		t.Fatalf("calls after scheduled tick = %d, want 1 (tick must merge)", got)
	}

	// A request arriving after the tick still joins the active shared run.
	h3, err := c.TriggerAt(id, next)
	if err != nil {
		t.Fatalf("late TriggerAt: %v", err)
	}
	if h3 != h1 {
		t.Fatal("late merge request did not join the same Run")
	}

	close(job.release)
	for _, h := range []*Run{h1, h2, h3} {
		if err := mfWaitRun(t, h, 2*time.Second); err != nil {
			t.Fatalf("merged handle error: %v", err)
		}
	}
	if got := job.Calls(); got != 1 {
		t.Fatalf("final calls = %d, want exactly 1", got)
	}
}

// When the scheduled tick wins the race and starts the run first, a later
// TriggerAt bound to the same planned moment joins the tick's execution.
func TestMFTriggerAtJoinsTickStartedRun(t *testing.T) {
	job := newMFBarrierJob()
	c := New(WithLogger(DiscardLogger), WithChain())
	id := c.Schedule(Every(time.Second), job)
	c.Start()
	defer c.Stop()

	// Wait for the first scheduled firing to start the blocked job.
	select {
	case <-job.started:
	case <-time.After(2 * time.Second):
		t.Fatal("scheduled tick did not start the job")
	}

	// Prev records the planned moment of the firing that just started.
	planned := c.Entry(id).Prev
	if planned.IsZero() {
		t.Fatal("entry Prev is zero after tick")
	}

	h, err := c.TriggerAt(id, planned)
	if err != nil {
		t.Fatalf("TriggerAt: %v", err)
	}
	mfAssertRunOpen(t, h, "merged handle")
	if got := job.Calls(); got != 1 {
		t.Fatalf("calls = %d, want 1 (trigger joined the tick run)", got)
	}

	close(job.release)
	if err := mfWaitRun(t, h, 2*time.Second); err != nil {
		t.Fatalf("merged handle error: %v", err)
	}
	if got := job.Calls(); got != 1 {
		t.Fatalf("calls after release = %d, want 1", got)
	}
}

// Canceling a Wait context only abandons that waiter; the shared execution
// and other handles keep their result.
func TestMFWaitCancellationDoesNotCancelSharedRun(t *testing.T) {
	job := newMFBarrierJob()
	c := New(WithLogger(DiscardLogger), WithChain())
	id := c.Schedule(Every(time.Hour), job)
	c.Start()
	defer c.Stop()

	key := time.Date(2026, 7, 1, 9, 0, 0, 0, time.UTC)
	h1, err := c.TriggerAt(id, key)
	if err != nil {
		t.Fatal(err)
	}
	h2, err := c.TriggerAt(id, key)
	if err != nil {
		t.Fatal(err)
	}
	if h1 != h2 {
		t.Fatal("expected shared handle")
	}

	select {
	case <-job.started:
	case <-time.After(2 * time.Second):
		t.Fatal("run did not start")
	}

	ctx, cancel := context.WithCancel(context.Background())
	cancel()
	if err := h1.Wait(ctx); !errors.Is(err, context.Canceled) {
		t.Fatalf("canceled Wait = %v, want context.Canceled", err)
	}
	select {
	case <-h1.Done():
		t.Fatal("canceling a waiter completed the shared run")
	default:
	}

	close(job.release)
	if err := h2.Wait(context.Background()); err != nil {
		t.Fatalf("other waiter got error: %v", err)
	}
	if err := h1.Wait(context.Background()); err != nil {
		t.Fatalf("abandoned waiter re-wait got error: %v", err)
	}
	if got := job.Calls(); got != 1 {
		t.Fatalf("calls = %d, want 1", got)
	}
}

// Remove removes the entry but lets an already-started run finish.
func TestMFRemoveAllowsStartedRunToComplete(t *testing.T) {
	job := newMFBarrierJob()
	c := New(WithLogger(DiscardLogger))
	id := c.Schedule(Every(time.Hour), job)
	c.Start()
	defer c.Stop()

	h, err := c.Trigger(id)
	if err != nil {
		t.Fatal(err)
	}
	select {
	case <-job.started:
	case <-time.After(2 * time.Second):
		t.Fatal("run did not start")
	}

	c.Remove(id)
	if e := c.Entry(id); e.Valid() {
		t.Fatal("entry still present after Remove")
	}
	mfAssertRunOpen(t, h, "started run after Remove")

	close(job.release)
	if err := mfWaitRun(t, h, 2*time.Second); err != nil {
		t.Fatalf("started run did not complete after Remove: %v", err)
	}
	if got := job.Calls(); got != 1 {
		t.Fatalf("calls = %d, want 1", got)
	}
}

// The registry rejection rule: pending runs are rejected with ErrRunRemoved;
// started runs are not touched.
func TestMFRunRegistryRejectsOnlyPendingRuns(t *testing.T) {
	reg := newRunRegistry()
	id := EntryID(42)

	pendingKey := runKey{entry: id, at: time.Now()}
	pending := reg.acquire(pendingKey)

	startedKey := runKey{entry: id, at: time.Now().Add(time.Second)}
	started := reg.acquire(startedKey)
	atomic.StoreInt32(&started.state, runStarted) // emulate a launched run

	reg.rejectEntry(id, ErrRunRemoved)

	if err := mfWaitRun(t, pending, time.Second); !errors.Is(err, ErrRunRemoved) {
		t.Fatalf("pending run error = %v, want ErrRunRemoved", err)
	}
	if _, ok := reg.runs[pendingKey]; ok {
		t.Error("rejected pending run was not removed from registry")
	}
	select {
	case <-started.Done():
		t.Fatal("started run must not be rejected by Remove")
	default:
	}
	if _, ok := reg.runs[startedKey]; !ok {
		t.Error("started run must remain in registry until it completes")
	}

	// Runs of other entries are unaffected.
	other := reg.acquire(runKey{entry: id + 1, at: time.Now()})
	reg.rejectEntry(id, ErrRunRemoved)
	select {
	case <-other.Done():
		t.Fatal("run of a different entry was rejected")
	default:
	}
}

// Stop's returned context stays open while an admitted manual run is blocked
// and completes only after that run finishes.
func TestMFStopContextWaitsForAdmittedManualRun(t *testing.T) {
	job := newMFBarrierJob()
	c := New(WithLogger(DiscardLogger))
	id := c.Schedule(Every(time.Hour), job)
	c.Start()

	h, err := c.Trigger(id)
	if err != nil {
		t.Fatal(err)
	}
	select {
	case <-job.started:
	case <-time.After(2 * time.Second):
		t.Fatal("manual run did not start")
	}

	ctx := c.Stop()
	select {
	case <-ctx.Done():
		t.Fatal("Stop context completed while admitted manual run was still running")
	case <-time.After(150 * time.Millisecond):
	}

	close(job.release)
	select {
	case <-ctx.Done():
	case <-time.After(2 * time.Second):
		t.Fatal("Stop context did not complete after the manual run finished")
	}
	if err := mfWaitRun(t, h, 2*time.Second); err != nil {
		t.Fatalf("manual handle error: %v", err)
	}
}

// A trigger admitted immediately before Stop is covered by the WaitGroup even
// without synchronizing on job start.
func TestMFStopContextCoversTriggerAdmittedJustBeforeStop(t *testing.T) {
	release := make(chan struct{})
	c := New(WithLogger(DiscardLogger))
	id := c.Schedule(Every(time.Hour), FuncJob(func() { <-release }))
	c.Start()

	h, err := c.Trigger(id)
	if err != nil {
		t.Fatal(err)
	}
	ctx := c.Stop()

	time.Sleep(50 * time.Millisecond)
	select {
	case <-ctx.Done():
		t.Fatal("Stop context done while admitted run blocked")
	default:
	}
	close(release)
	select {
	case <-ctx.Done():
	case <-time.After(2 * time.Second):
		t.Fatal("Stop context did not complete after release")
	}
	<-h.Done()
}

// Concurrent triggers and removals must not race, deadlock, or leave runs
// unaccounted for. Run under -race.
func TestMFConcurrentTriggerAndRemove(t *testing.T) {
	for iteration := 0; iteration < 10; iteration++ {
		release := make(chan struct{})
		var calls int64
		c := New(WithLogger(DiscardLogger))
		id := c.Schedule(Every(time.Hour), FuncJob(func() {
			atomic.AddInt64(&calls, 1)
			<-release
		}))
		c.Start()

		var wg sync.WaitGroup
		for g := 0; g < 8; g++ {
			wg.Add(1)
			go func() {
				defer wg.Done()
				h, err := c.Trigger(id)
				if err != nil {
					return // entry may already be removed / scheduler stopped
				}
				_ = h.Wait(context.Background())
			}()
		}

		time.Sleep(2 * time.Millisecond)
		c.Remove(id)
		close(release)
		wg.Wait()

		ctx := c.Stop()
		select {
		case <-ctx.Done():
		case <-time.After(3 * time.Second):
			t.Fatalf("iteration %d: Stop did not wait for runs", iteration)
		}
	}
}

// Trigger handles are safe to call concurrently from many waiters.
func TestMFRunHandleConcurrentWaiters(t *testing.T) {
	job := newMFBarrierJob()
	c := New(WithLogger(DiscardLogger))
	id := c.Schedule(Every(time.Hour), job)
	c.Start()
	defer c.Stop()

	h, err := c.Trigger(id)
	if err != nil {
		t.Fatal(err)
	}
	<-job.started

	var wg sync.WaitGroup
	errs := make(chan error, 32)
	for i := 0; i < 32; i++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			errs <- h.Wait(context.Background())
		}()
	}
	// Give waiters time to block on Done.
	time.Sleep(50 * time.Millisecond)
	close(job.release)
	wg.Wait()
	close(errs)
	for err := range errs {
		if err != nil {
			t.Fatalf("concurrent waiter error: %v", err)
		}
	}
}
