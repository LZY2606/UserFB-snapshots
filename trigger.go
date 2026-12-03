package cron

import (
	"context"
	"errors"
	"fmt"
	"sync"
	"sync/atomic"
	"time"
)

// Sentinel errors returned by the manual trigger API.
var (
	// ErrEntryNotFound is returned when a trigger addresses an EntryID that
	// is not currently registered with the Cron.
	ErrEntryNotFound = errors.New("cron: entry not found")

	// ErrNotRunning is returned when a trigger is requested while the
	// scheduler loop is not running (before Start/Run or after Stop).
	ErrNotRunning = errors.New("cron: scheduler is not running")

	// ErrRunRemoved is delivered to a Run handle when Remove rejects an
	// execution that had been admitted but had not started yet.
	ErrRunRemoved = errors.New("cron: run rejected because its entry was removed before the run started")

	// ErrSchedulerStopped is delivered to runs that were still pending when
	// the scheduler loop stopped. Already-started runs are never canceled;
	// Stop's returned context waits for them.
	ErrSchedulerStopped = errors.New("cron: scheduler stopped before the run started")
)

// JobWithError is an optional interface that a Job may implement to report
// the outcome of an invocation. Jobs that only implement Job keep working
// unchanged.
//
// When a JobWithError is executed by Cron (on schedule or via Trigger), the
// returned error becomes the final error of the corresponding Run handle.
// The job still passes through the configured JobWrapper chain, so wrappers
// such as Recover or SkipIfStillRunning apply exactly as they do to ordinary
// Jobs. A wrapper that recovers a panic (or otherwise contains the failure)
// owns the outcome according to its own semantics.
type JobWithError interface {
	Run() error
}

// FuncJobWithError is an adapter that turns a func() error into a
// JobWithError.
type FuncJobWithError func() error

// Run implements JobWithError.
func (f FuncJobWithError) Run() error { return f() }

// TriggerOption configures a manual trigger request.
type TriggerOption func(*triggerConfig)

type triggerConfig struct {
	// at is the planned scheduled moment the request merges into.
	at time.Time
	// merge reports whether at was explicitly supplied.
	merge bool
}

// WithScheduledTime associates a manual trigger with the stable run identity
// (entry ID, at). The scheduled activation whose planned time equals at and
// every other trigger carrying the same at share a single execution and the
// same Run result.
//
// Callers normally pass the Entry.Next value observed before the targeted
// firing. Without this option, Trigger starts an independent immediate run
// with a unique identity.
func WithScheduledTime(at time.Time) TriggerOption {
	return func(cfg *triggerConfig) {
		cfg.at = at
		cfg.merge = true
	}
}

// WithScheduledAt is an alias for WithScheduledTime.
func WithScheduledAt(at time.Time) TriggerOption { return WithScheduledTime(at) }

// WithTriggerTime is an alias for WithScheduledTime.
func WithTriggerTime(at time.Time) TriggerOption { return WithScheduledTime(at) }

// Run state machine.
const (
	runPending int32 = iota // admitted, execution goroutine not launched yet
	runStarted              // launch claimed the run; the job goroutine is running
	runDone                 // the execution has finished (or was rejected)
)

// runKey is the stable identity of one execution.
//
// Scheduled firings and merge requests use tag == 0 and the planned
// activation time as at, so a tick and a manual request targeting the same
// scheduled moment resolve to the same key. Ad-hoc immediate triggers use a
// unique non-zero tag so that repeated "run now" clicks never coalesce with
// each other.
type runKey struct {
	entry EntryID
	at    time.Time
	tag   uint64
}

// Run is a handle to a single (possibly shared) execution of an Entry.
//
// All requests that resolve to the same runKey receive the same *Run and
// therefore wait on the same completion and observe the same final error.
// Canceling a Wait call (or its context) only stops the caller from waiting;
// it never cancels the shared execution.
type Run struct {
	key runKey

	done      chan struct{}
	closeOnce sync.Once

	mu  sync.Mutex
	err error

	state int32

	// tickSeen is set by the scheduler loop once the tick for this identity
	// has been processed. It is only accessed from the run loop goroutine.
	tickSeen bool

	// doneAt is the unix nano timestamp at which the run completed; it is
	// used to evict finished merge identities whose scheduled tick never
	// arrives.
	doneAt int64
}

// RunHandle is an alias for Run, the execution handle returned by Trigger.
type RunHandle = Run

func newRun(key runKey) *Run {
	return &Run{
		key:  key,
		done: make(chan struct{}),
	}
}

// Done returns a channel that is closed once the execution has completed or
// was rejected before it started.
func (r *Run) Done() <-chan struct{} { return r.done }

// Err returns the final error of the execution. It returns nil while the
// run is still in progress and after a successful execution. It is safe to
// call at any time.
func (r *Run) Err() error {
	r.mu.Lock()
	defer r.mu.Unlock()
	return r.err
}

// Wait blocks until the run completes or ctx is canceled. If ctx is canceled
// first, Wait returns ctx.Err(); the shared execution itself is unaffected
// and other waiters keep observing the same result.
//
// Calling Wait with no arguments waits without a deadline.
func (r *Run) Wait(ctx ...context.Context) error {
	var c context.Context
	if len(ctx) > 0 && ctx[0] != nil {
		c = ctx[0]
	} else {
		c = context.Background()
	}
	select {
	case <-r.done:
		return r.Err()
	case <-c.Done():
		return c.Err()
	}
}

// Result blocks until the run completes and returns its final error.
func (r *Run) Result() error {
	<-r.done
	return r.Err()
}

func (r *Run) isDone() bool { return atomic.LoadInt32(&r.state) == runDone }

func (r *Run) markTickSeen() { r.tickSeen = true }

func (r *Run) completedAt() time.Time {
	if n := atomic.LoadInt64(&r.doneAt); n != 0 {
		return time.Unix(0, n)
	}
	return time.Time{}
}

// launch starts the chain-wrapped job exactly once for this Run. The CAS
// makes a tick and a trigger that acquired the same identity race-safe:
// the first caller launches the goroutine, the other joins the same Run.
// It reports whether this call performed the launch.
//
// The WaitGroup Add happens before the goroutine is created and before the
// triggering request is replied to, so Stop's returned context always covers
// every admitted run.
func (r *Run) launch(c *Cron, j Job) bool {
	if !atomic.CompareAndSwapInt32(&r.state, runPending, runStarted) {
		return false
	}
	c.jobWaiter.Add(1)
	go func() {
		defer c.jobWaiter.Done()
		c.executeRun(r, j)
	}()
	return true
}

// reject fails a run that is still pending. It returns true only when the
// caller won the pending->done transition; an already started run is left
// alone so it can run to completion.
func (r *Run) reject(cause error) bool {
	if !atomic.CompareAndSwapInt32(&r.state, runPending, runDone) {
		return false
	}
	r.complete(cause)
	return true
}

// complete records the final result and closes Done exactly once.
func (r *Run) complete(err error) {
	r.mu.Lock()
	r.err = err
	r.mu.Unlock()
	atomic.StoreInt64(&r.doneAt, time.Now().UnixNano())
	atomic.StoreInt32(&r.state, runDone)
	r.closeOnce.Do(func() { close(r.done) })
}

// jobErrorPanic carries an error returned by a JobWithError across the
// fire-and-forget Job.Run boundary of configured JobWrappers. Cron's run
// boundary converts it back into the Run's final error. Wrappers that recover
// panics (e.g. Recover) retain their own handling.
type jobErrorPanic struct {
	err error
}

func (p jobErrorPanic) Error() string { return p.err.Error() }
func (p jobErrorPanic) Unwrap() error { return p.err }

// errorJobBridge adapts a JobWithError to the Job interface consumed by the
// Chain. It is the stable leaf wrapped once per entry, so stateful wrappers
// (SkipIfStillRunning, DelayIfStillRunning) keep their per-entry state and
// see exactly one invocation per execution.
type errorJobBridge struct {
	job JobWithError
}

func (b errorJobBridge) Run() {
	if err := b.job.Run(); err != nil {
		panic(jobErrorPanic{err: err})
	}
}

// executeRun invokes the configured chain-wrapped job on the run's goroutine
// and records the outcome on r. A panic escaping the chain (for example from
// a job when no Recover wrapper is configured) is captured as the run error
// instead of crashing the process; a Recover wrapper already handled it.
func (c *Cron) executeRun(r *Run, j Job) {
	var runErr error
	defer func() {
		if rec := recover(); rec != nil {
			switch v := rec.(type) {
			case jobErrorPanic:
				runErr = v.err
			case error:
				runErr = v
			default:
				runErr = fmt.Errorf("%v", rec)
			}
			c.logger.Error(runErr, "cron: job run failed", "entry", r.key.entry)
		}
		r.complete(runErr)
	}()
	j.Run()
}

// runRegistry owns the active and recently completed Runs keyed by runKey.
// It is accessed exclusively by the scheduler run loop goroutine.
type runRegistry struct {
	runs map[runKey]*Run
	seq  uint64
}

func newRunRegistry() *runRegistry {
	return &runRegistry{runs: make(map[runKey]*Run)}
}

// acquire returns the existing Run for key or registers a new pending one.
func (r *runRegistry) acquire(key runKey) *Run {
	if run, ok := r.runs[key]; ok {
		return run
	}
	run := newRun(key)
	r.runs[key] = run
	return run
}

// nextAdHocKey returns a unique identity for an immediate manual trigger.
func (r *runRegistry) nextAdHocKey(id EntryID) runKey {
	r.seq++
	return runKey{entry: id, tag: r.seq}
}

// rejectEntry rejects every still-pending run belonging to id. Runs that
// have already started (or completed) are untouched.
func (r *runRegistry) rejectEntry(id EntryID, cause error) {
	for key, run := range r.runs {
		if key.entry != id {
			continue
		}
		if run.reject(cause) {
			delete(r.runs, key)
		}
	}
}

// rejectAllPending rejects all still-pending runs, used when the loop stops.
func (r *runRegistry) rejectAllPending(cause error) {
	for key, run := range r.runs {
		if run.reject(cause) {
			delete(r.runs, key)
		}
	}
}

// runRetention bounds how long a finished merge identity whose scheduled tick
// never arrives (e.g. an explicit TriggerAt with an arbitrary time) stays in
// the registry.
const runRetention = 10 * time.Minute

// sweep drops completed runs that can no longer merge a future request:
// ad-hoc identities are unique per request, and scheduled identities are
// dropped once their tick has been processed (or after the retention window).
func (r *runRegistry) sweep() {
	now := time.Now()
	for key, run := range r.runs {
		if !run.isDone() {
			continue
		}
		if key.tag != 0 || run.tickSeen {
			delete(r.runs, key)
			continue
		}
		if doneAt := run.completedAt(); !doneAt.IsZero() && now.Sub(doneAt) > runRetention {
			delete(r.runs, key)
		}
	}
}

// triggerRequest is sent to the scheduler loop to admit a manual run.
type triggerRequest struct {
	id     EntryID
	config triggerConfig
	reply  chan triggerReply
}

type triggerReply struct {
	run *Run
	err error
}

// Trigger runs the entry identified by id immediately and returns a handle
// to the execution. The job is invoked through the Cron's configured Chain,
// so every installed JobWrapper (recovery, skip/delay-if-still-running,
// logging, ...) applies to manual runs exactly as it does to scheduled ones.
//
// The returned *Run is shared by any concurrent trigger that resolves to the
// same stable identity; use TriggerAt to merge into a specific scheduled
// moment. Admission errors (unknown id, scheduler not running) are returned
// directly; the Run's Err carries the job's final error (including a panic
// that escaped the chain).
func (c *Cron) Trigger(id EntryID, opts ...TriggerOption) (*Run, error) {
	cfg := triggerConfig{}
	for _, opt := range opts {
		if opt != nil {
			opt(&cfg)
		}
	}
	return c.admitTrigger(id, cfg)
}

// TriggerAt triggers the entry identified by id and binds the execution to
// the stable identity (id, at). Multiple TriggerAt calls with the same at,
// and the scheduled firing whose planned time is at, share exactly one
// execution; all returned handles complete with the same result.
//
// Pass the Entry.Next value observed before the targeted firing as at. The
// execution starts immediately (the manual request is itself a trigger) and
// the competing tick joins the same Run instead of starting a second one.
func (c *Cron) TriggerAt(id EntryID, at time.Time) (*Run, error) {
	return c.Trigger(id, WithScheduledTime(at))
}

// RunNow is an alias for Trigger that reads naturally from an application's
// "Run now" button handler.
func (c *Cron) RunNow(id EntryID) (*Run, error) { return c.Trigger(id) }

// TriggerNow is an alias for Trigger.
func (c *Cron) TriggerNow(id EntryID) (*Run, error) { return c.Trigger(id) }

// TriggerJob is an alias for Trigger.
func (c *Cron) TriggerJob(id EntryID) (*Run, error) { return c.Trigger(id) }

// TriggerEntry is an alias for Trigger.
func (c *Cron) TriggerEntry(id EntryID) (*Run, error) { return c.Trigger(id) }

// RunEntry is an alias for Trigger.
func (c *Cron) RunEntry(id EntryID) (*Run, error) { return c.Trigger(id) }

// admitTrigger serializes admission with the scheduler loop via the same
// runningMu/channel discipline used by Add, Remove and Entries. Holding
// runningMu for the round trip also serializes against Stop, so a run is
// either fully admitted (and counted in jobWaiter) before Stop proceeds or
// the caller observes ErrNotRunning after Stop.
func (c *Cron) admitTrigger(id EntryID, cfg triggerConfig) (*Run, error) {
	c.runningMu.Lock()
	defer c.runningMu.Unlock()
	if !c.running {
		return nil, ErrNotRunning
	}
	req := triggerRequest{
		id:     id,
		config: cfg,
		reply:  make(chan triggerReply, 1),
	}
	c.trigger <- req
	reply := <-req.reply
	return reply.run, reply.err
}

// handleTrigger runs on the scheduler loop goroutine and resolves the request
// against the current entry set and run registry.
func (c *Cron) handleTrigger(req triggerRequest) {
	entry := c.findEntry(req.id)
	if entry == nil {
		req.reply <- triggerReply{err: fmt.Errorf("%w: %d", ErrEntryNotFound, req.id)}
		return
	}

	var key runKey
	if req.config.merge {
		key = runKey{entry: entry.ID, at: req.config.at}
	} else {
		key = c.runs.nextAdHocKey(entry.ID)
	}

	run := c.runs.acquire(key)
	started := run.launch(c, entry.WrappedJob)
	c.logger.Info("trigger", "entry", entry.ID, "identity", key.at, "joined", !started)
	req.reply <- triggerReply{run: run}
}

// findEntry returns the registered entry with the given ID, or nil. It must
// be called from the scheduler loop goroutine.
func (c *Cron) findEntry(id EntryID) *Entry {
	for _, entry := range c.entries {
		if entry.ID == id {
			return entry
		}
	}
	return nil
}

// AddFuncWithError adds a func() error to the Cron to be run on the given
// schedule. Every invocation (scheduled and via Trigger) reports the returned
// error through its Run handle. The func is wrapped with the configured
// Chain like AddFunc.
func (c *Cron) AddFuncWithError(spec string, cmd func() error) (EntryID, error) {
	return c.AddJobWithError(spec, FuncJobWithError(cmd))
}

// AddJobWithError adds a JobWithError to the Cron to be run on the given
// schedule. The job is wrapped with the configured Chain like AddJob.
func (c *Cron) AddJobWithError(spec string, cmd JobWithError) (EntryID, error) {
	schedule, err := c.parser.Parse(spec)
	if err != nil {
		return 0, err
	}
	return c.ScheduleWithError(schedule, cmd), nil
}

// ScheduleWithError adds a JobWithError to the Cron to be run on the given
// schedule. The error-returning job is adapted to the Chain's Job interface
// so that all configured wrappers apply unchanged.
func (c *Cron) ScheduleWithError(schedule Schedule, cmd JobWithError) EntryID {
	c.runningMu.Lock()
	defer c.runningMu.Unlock()
	c.nextID++
	entry := &Entry{
		ID:         c.nextID,
		Schedule:   schedule,
		WrappedJob: c.chain.Then(errorJobBridge{job: cmd}),
		Job:        errorJobBridge{job: cmd},
	}
	if !c.running {
		c.entries = append(c.entries, entry)
	} else {
		c.add <- entry
	}
	return entry.ID
}
