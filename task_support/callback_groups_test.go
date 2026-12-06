package task_support

import (
	"context"
	"encoding/json"
	"errors"
	"net"
	"strconv"
	"sync"
	"testing"
	"time"

	"github.com/pojntfx/panrpc/go/pkg/rpc"
	"github.com/pojntfx/panrpc/go/task_support/taskcheck"
)

// Callback function shapes. Type aliases keep every CallbackRef instantiation
// of the same shape type-identical across client and server.
type (
	ProgressCB = func(context.Context, int) error
	NoteCB     = func(context.Context, string) error
	TypedCB    = func(context.Context, string) error
)

// nestedAPI exercises the nested-service path alongside callback traffic.
type nestedAPI struct{}

func (nestedAPI) Inner(_ context.Context, v int) (int, error) { return v + 1, nil }

type progressServer struct {
	mu sync.Mutex

	jobs  map[string]rpc.CallbackRef[ProgressCB]
	notes map[int]rpc.CallbackRef[NoteCB]

	legacy func(context.Context, int) (int, error)
}

func newProgressServer() *progressServer {
	return &progressServer{
		jobs:  map[string]rpc.CallbackRef[ProgressCB]{},
		notes: map[int]rpc.CallbackRef[NoteCB]{},
	}
}

// Submit registers a progress callback and returns its server-side job id.
func (s *progressServer) Submit(_ context.Context, ref rpc.CallbackRef[ProgressCB]) (string, error) {
	s.mu.Lock()
	defer s.mu.Unlock()

	job := jobName(len(s.jobs) + 1)
	s.jobs[job] = ref

	return job, nil
}

func (s *progressServer) SubmitNote(_ context.Context, ref rpc.CallbackRef[NoteCB]) (int, error) {
	s.mu.Lock()
	defer s.mu.Unlock()

	key := len(s.notes) + 1
	s.notes[key] = ref

	return key, nil
}

// SubmitTyped deliberately expects a different callback signature than the
// alt client sends, which must surface as a decode-time type mismatch.
func (s *progressServer) SubmitTyped(_ context.Context, _ rpc.CallbackRef[TypedCB]) (int, error) {
	return 1, nil
}

// Emit pushes a value to the callback of one concrete job. A dead group
// surfaces its recognizable error to this single caller.
func (s *progressServer) Emit(ctx context.Context, job string, v int) error {
	s.mu.Lock()
	ref, ok := s.jobs[job]
	s.mu.Unlock()

	if !ok {
		return errors.New("unknown job " + job)
	}

	return ref.Func(ctx, v)
}

// Broadcast fans a value out to every registered job. Groups that have since
// been closed or whose link is gone are skipped so surviving groups keep
// receiving progress.
func (s *progressServer) Broadcast(ctx context.Context, v int) error {
	s.mu.Lock()
	refs := make([]rpc.CallbackRef[ProgressCB], 0, len(s.jobs))
	for _, ref := range s.jobs {
		refs = append(refs, ref)
	}
	s.mu.Unlock()

	for _, ref := range refs {
		if err := ref.Func(ctx, v); err != nil {
			if errors.Is(err, rpc.ErrCallbackGroupClosed) ||
				errors.Is(err, rpc.ErrCallbackLinkMismatch) {
				continue
			}

			return err
		}
	}

	return nil
}

func (s *progressServer) Note(ctx context.Context, msg string) error {
	s.mu.Lock()
	refs := make([]rpc.CallbackRef[NoteCB], 0, len(s.notes))
	for _, ref := range s.notes {
		refs = append(refs, ref)
	}
	s.mu.Unlock()

	for _, ref := range refs {
		if err := ref.Func(ctx, msg); err != nil {
			if errors.Is(err, rpc.ErrCallbackGroupClosed) ||
				errors.Is(err, rpc.ErrCallbackLinkMismatch) {
				continue
			}

			return err
		}
	}

	return nil
}

func (s *progressServer) Ping(_ context.Context) (int, error) { return 1, nil }

func (s *progressServer) WhoAmI(ctx context.Context) (string, error) {
	return rpc.GetRemoteID(ctx), nil
}

func (s *progressServer) Legacy(ctx context.Context, cb func(context.Context, int) (int, error)) (int, error) {
	v, err := cb(ctx, 3)
	if err != nil {
		return 0, err
	}

	s.mu.Lock()
	s.legacy = cb
	s.mu.Unlock()

	return v, nil
}

func (s *progressServer) LegacyPush(ctx context.Context, v int) (int, error) {
	s.mu.Lock()
	cb := s.legacy
	s.mu.Unlock()

	if cb == nil {
		return 0, rpc.ErrClosureDoesNotExist
	}

	return cb(ctx, v)
}

type localAPI struct {
	*progressServer

	Nested nestedAPI
}

type cbRemote struct {
	Submit      func(context.Context, rpc.CallbackRef[ProgressCB]) (string, error)
	SubmitNote  func(context.Context, rpc.CallbackRef[NoteCB]) (int, error)
	SubmitTyped func(context.Context, rpc.CallbackRef[TypedCB]) (int, error)

	Emit      func(context.Context, string, int) error
	Broadcast func(context.Context, int) error
	Note      func(context.Context, string) error

	Ping   func(context.Context) (int, error)
	WhoAmI func(context.Context) (string, error)

	Legacy     func(context.Context, func(context.Context, int) (int, error)) (int, error)
	LegacyPush func(context.Context, int) (int, error)

	Nested struct {
		Inner func(context.Context, int) (int, error)
	}
}

// altRemote declares SubmitTyped with an incompatible callback shape.
type altRemote struct {
	SubmitTyped func(context.Context, rpc.CallbackRef[ProgressCB]) (int, error)
	Ping        func(context.Context) (int, error)
}

func jobName(n int) string { return "job-" + strconv.Itoa(n) }

func cbMarshal(v any) (json.RawMessage, error) { return json.Marshal(v) }

func cbUnmarshal(v json.RawMessage, p any) error { return json.Unmarshal(v, p) }

type linkHandle struct {
	remote cbRemote

	cancel context.CancelFunc
	conns  []net.Conn
	done   chan error

	stopOnce sync.Once
}

// stop tears the link down and waits for both LinkStream calls to return.
// It is safe to call more than once.
func (l *linkHandle) stop(t *testing.T) {
	t.Helper()

	l.stopOnce.Do(func() {
		l.cancel()

		for _, c := range l.conns {
			_ = c.Close()
		}

		for n := 0; n < 2; n++ {
			select {
			case <-l.done:
			case <-time.After(5 * time.Second):
				t.Fatal("link did not stop after teardown")
			}
		}
	})
}

type cbHarness struct {
	t *testing.T

	client   *rpc.Registry[cbRemote, json.RawMessage]
	server   *rpc.Registry[struct{}, json.RawMessage]
	connects chan string
}

func newHarness(t *testing.T) *cbHarness {
	t.Helper()

	h := &cbHarness{t: t, connects: make(chan string, 8)}

	// LinkMessage emits connect events through the registry-wide hooks, so
	// the harness observes each new link there rather than via LinkHooks.
	h.client = rpc.NewRegistry[cbRemote, json.RawMessage](
		struct{}{},
		&rpc.RegistryHooks{
			OnClientConnect: func(id string) { h.connects <- id },
		},
	)
	h.server = rpc.NewRegistry[struct{}, json.RawMessage](
		&localAPI{progressServer: newProgressServer()},
		nil,
	)

	return h
}

// connect brings up one in-memory duplex link between the shared registries
// and returns the client-side remote handle that belongs to this exact link.
func (h *cbHarness) connect(parent context.Context) *linkHandle {
	h.t.Helper()

	left, right := net.Pipe()

	ctx, cancel := context.WithCancel(parent)
	done := make(chan error, 2)

	go h.stream(ctx, left, h.client, done)
	go h.stream(ctx, right, h.server, done)

	var remoteID string
	select {
	case remoteID = <-h.connects:
	case <-parent.Done():
		h.t.Fatal(parent.Err())
	}

	var remote cbRemote
	if err := h.client.ForRemotes(func(id string, r cbRemote) error {
		if id == remoteID {
			remote = r
		}

		return nil
	}); err != nil {
		h.t.Fatal(err)
	}

	if remote.WhoAmI == nil {
		h.t.Fatal("remote handle for new link was not published")
	}

	return &linkHandle{
		remote: remote,
		cancel: cancel,
		conns:  []net.Conn{left, right},
		done:   done,
	}
}

func (h *cbHarness) stream(
	linkCtx context.Context,
	conn net.Conn,
	reg any,
	done chan<- error,
) {
	enc, dec := json.NewEncoder(conn), json.NewDecoder(conn)

	var mu sync.Mutex
	encode := func(v rpc.Message[json.RawMessage]) error {
		mu.Lock()
		defer mu.Unlock()

		return enc.Encode(v)
	}
	decode := func(v *rpc.Message[json.RawMessage]) error { return dec.Decode(v) }

	switch r := reg.(type) {
	case *rpc.Registry[cbRemote, json.RawMessage]:
		done <- r.LinkStream(linkCtx, encode, decode, cbMarshal, cbUnmarshal, nil)
	case *rpc.Registry[struct{}, json.RawMessage]:
		done <- r.LinkStream(linkCtx, encode, decode, cbMarshal, cbUnmarshal, nil)
	}
}

// gatedCallback returns a progress callback whose entry and release are
// driven by channels, plus a signal that fires once it has fully returned.
func gatedCallback() (ProgressCB, <-chan struct{}, chan<- struct{}, <-chan struct{}) {
	entered := make(chan struct{}, 1)
	release := make(chan struct{})
	exited := make(chan struct{}, 1)

	fn := func(_ context.Context, _ int) error {
		entered <- struct{}{}
		<-release
		exited <- struct{}{}

		return nil
	}

	return fn, entered, release, exited
}

func waitSignal(t *testing.T, name string, ch <-chan struct{}) {
	t.Helper()

	select {
	case <-ch:
	case <-time.After(5 * time.Second):
		t.Fatalf("timed out waiting for %s", name)
	}
}

func drainInts(ch <-chan int, n int) []int {
	out := make([]int, 0, n)

	for i := 0; i < n; i++ {
		select {
		case v := <-ch:
			out = append(out, v)
		case <-time.After(5 * time.Second):
			return out
		}
	}

	return out
}

// jobSubscriptionExample walks the canonical long-lived subscription flow
// over an in-memory duplex link: after Submit returns, the server pushes
// progress 10 then 20; once the group is closed a further push reports the
// recognizable closed error, while a second group on the same connection
// still receives 30.
func jobSubscriptionExample(t *testing.T, c *taskcheck.C, remote cbRemote, ctx context.Context) {
	t.Helper()

	first := rpc.NewCallbackGroup()
	progress := make(chan int, 4)

	ref, err := rpc.RegisterCallback(first, func(_ context.Context, val int) error {
		progress <- val

		return nil
	})
	c.Check(err == nil, "example: register first group: %v", err)

	// The job id is returned before any progress is reported.
	job, err := remote.Submit(ctx, ref)
	c.Check(err == nil && job != "", "example: submit returns a job id: %v %v", job, err)

	c.Check(remote.Emit(ctx, job, 10) == nil, "example: push 10")
	c.Check(remote.Emit(ctx, job, 20) == nil, "example: push 20")

	got := drainInts(progress, 2)
	c.Check(len(got) == 2 && got[0] == 10 && got[1] == 20,
		"example: progress observed after submit returned, in order: %v", got)

	// Close the group; a later push must report the recognizable sentinel
	// rather than a missing method or a broken connection.
	c.Check(first.Close(ctx) == nil, "example: close first group")

	err = remote.Emit(ctx, job, 21)
	c.Check(errors.Is(err, rpc.ErrCallbackGroupClosed),
		"example: push after close reports ErrCallbackGroupClosed: %v", err)

	// A second group on the same connection keeps working.
	second := rpc.NewCallbackGroup()
	secondProgress := make(chan int, 2)

	ref2, err := rpc.RegisterCallback(second, func(_ context.Context, val int) error {
		secondProgress <- val

		return nil
	})
	c.Check(err == nil, "example: register second group: %v", err)

	job2, err := remote.Submit(ctx, ref2)
	c.Check(err == nil, "example: submit second group: %v", err)

	c.Check(remote.Emit(ctx, job2, 30) == nil, "example: push 30 to second group")

	select {
	case val := <-secondProgress:
		c.Check(val == 30, "example: second group still receives 30: %d", val)
	case <-time.After(5 * time.Second):
		c.Check(false, "example: timed out waiting for 30")
	}
}

// TestCallbackLifetime covers reference persistence past the outer call,
// multiple callbacks per group, sharing across jobs, reentrant RPCs, the
// legacy plain-func callback path and registration-time validation.
func TestCallbackLifetime(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		ctx, cancel := context.WithTimeout(context.Background(), 10*time.Second)
		defer cancel()

		h := newHarness(t)
		link := h.connect(ctx)
		defer link.stop(t)

		remote := link.remote

		// Registration validation: bad shapes are rejected, never panicked on.
		var noContext func(int) error
		_, err := rpc.RegisterCallback(rpc.NewCallbackGroup(), noContext)
		c.Check(errors.Is(err, rpc.ErrCallbackTypeMismatch), "func without context.Context rejected: %v", err)

		var noError func(context.Context) int
		_, err = rpc.RegisterCallback(rpc.NewCallbackGroup(), noError)
		c.Check(errors.Is(err, rpc.ErrCallbackTypeMismatch), "func without error result rejected: %v", err)

		var nilFunc ProgressCB
		_, err = rpc.RegisterCallback(rpc.NewCallbackGroup(), nilFunc)
		c.Check(errors.Is(err, rpc.ErrNotAFunction), "nil function rejected: %v", err)

		// Unary and nested services keep working.
		pong, err := remote.Ping(ctx)
		c.Check(err == nil && pong == 1, "unary ping works: %v %v", pong, err)

		inner, err := remote.Nested.Inner(ctx, 41)
		c.Check(err == nil && inner == 42, "nested service works: %v %v", inner, err)

		// Legacy plain-func callbacks still die with the outer call.
		legacyCalls := 0
		v, err := remote.Legacy(ctx, func(_ context.Context, x int) (int, error) {
			legacyCalls++

			return x + 1, nil
		})
		c.Check(err == nil && v == 4 && legacyCalls == 1, "legacy callback works inside call: %v %v", v, err)

		_, err = remote.LegacyPush(ctx, 9)
		c.Check(err != nil && err.Error() == rpc.ErrClosureDoesNotExist.Error(),
			"legacy callback released after outer call: %v", err)

		// A long-lived group with two differently typed functions.
		group := rpc.NewCallbackGroup()

		progress := make(chan int, 8)
		progressRef, err := rpc.RegisterCallback(group, func(_ context.Context, val int) error {
			progress <- val

			return nil
		})
		c.Check(err == nil, "register progress callback: %v", err)

		notes := make(chan string, 8)
		noteRef, err := rpc.RegisterCallback(group, func(_ context.Context, msg string) error {
			notes <- msg

			return nil
		})
		c.Check(err == nil, "register note callback: %v", err)

		job1, err := remote.Submit(ctx, progressRef)
		c.Check(err == nil && job1 == jobName(1), "submit returns job id after binding: %v %v", job1, err)

		// Reuse the same reference for a second job on the same connection.
		job2, err := remote.Submit(ctx, progressRef)
		c.Check(err == nil && job2 == jobName(2), "same group reused by another job: %v %v", job2, err)

		if _, err := remote.SubmitNote(ctx, noteRef); err != nil {
			c.Check(false, "submit note callback: %v", err)
		}

		// The reference stays valid after Submit returned: each broadcast is
		// fanned out to both jobs, then the second function type fires.
		if err := remote.Broadcast(ctx, 10); err != nil {
			c.Check(false, "broadcast 10: %v", err)
		}

		got := drainInts(progress, 2)
		c.Check(got[0] == 10 && got[1] == 10, "both jobs received progress 10: %v", got)

		if err := remote.Broadcast(ctx, 20); err != nil {
			c.Check(false, "broadcast 20: %v", err)
		}

		got = drainInts(progress, 2)
		c.Check(got[0] == 20 && got[1] == 20, "both jobs received progress 20: %v", got)

		if err := remote.Note(ctx, "hello"); err != nil {
			c.Check(false, "note emit: %v", err)
		}

		select {
		case msg := <-notes:
			c.Check(msg == "hello", "second function in group callable: %q", msg)
		case <-time.After(5 * time.Second):
			c.Check(false, "timed out waiting for note callback")
		}

		// Reentry: a callback may itself issue an ordinary RPC while the
		// server is blocked waiting for that callback to return.
		reentrant := rpc.NewCallbackGroup()
		reentrantRef, err := rpc.RegisterCallback(reentrant, func(cbCtx context.Context, _ int) error {
			p, perr := remote.Ping(cbCtx)
			c.Check(perr == nil && p == 1, "nested RPC inside callback works: %v %v", p, perr)

			return nil
		})
		c.Check(err == nil, "register reentrant callback: %v", err)

		reentrantJob, err := remote.Submit(ctx, reentrantRef)
		c.Check(err == nil, "submit reentrant: %v", err)

		if err := remote.Emit(ctx, reentrantJob, 1); err != nil {
			c.Check(false, "emit into reentrant callback: %v", err)
		}
	})
}

// TestCallbackDrain covers the close barrier: irreversible sealing, draining
// in-flight callbacks, concurrent closers, cancelled waiter contexts,
// self-closing reentry and isolation between groups.
func TestCallbackDrain(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		ctx, cancel := context.WithTimeout(context.Background(), 15*time.Second)
		defer cancel()

		h := newHarness(t)
		link := h.connect(ctx)
		defer link.stop(t)

		remote := link.remote

		// Canonical job-subscription narrative: 10, 20, then closed, then 30.
		jobSubscriptionExample(t, c, remote, ctx)

		// Group A: a callback blocked inside the server until we release it.
		fn, entered, release, exited := gatedCallback()

		groupA := rpc.NewCallbackGroup()
		refA, err := rpc.RegisterCallback(groupA, fn)
		c.Check(err == nil, "register gated callback: %v", err)

		jobA, err := remote.Submit(ctx, refA)
		c.Check(err == nil, "submit gated callback: %v", err)

		emitErr := make(chan error, 1)
		go func() { emitErr <- remote.Emit(ctx, jobA, 1) }()

		waitSignal(t, "gated callback entry", entered)

		// Two concurrent closers: both must wait for the same drain result.
		closeA := make(chan error, 1)
		closeB := make(chan error, 1)
		go func() { closeA <- groupA.Close(context.Background()) }()
		go func() { closeB <- groupA.Close(context.Background()) }()

		// A third closer whose context is cancelled must stop waiting without
		// reopening the group or touching the in-flight function.
		cancelCtx, cancelWait := context.WithCancel(context.Background())
		cancelledWait := make(chan error, 1)
		go func() { cancelledWait <- groupA.Close(cancelCtx) }()
		cancelWait()

		select {
		case err := <-cancelledWait:
			c.Check(errors.Is(err, context.Canceled), "cancelled closer returns its context error: %v", err)
		case <-time.After(5 * time.Second):
			c.Check(false, "cancelled closer never returned")
		}

		// The barrier is already closed while the callback is still running.
		c.Check(groupA.IsClosed(), "group sealed before in-flight callback returns")

		// New entries are refused even before the drain completes.
		_, err = rpc.RegisterCallback(groupA, func(_ context.Context, _ int) error { return nil })
		c.Check(errors.Is(err, rpc.ErrCallbackGroupClosed),
			"registration after close rejected: %v", err)

		// The background closers must still be blocked (no sleep: the callback
		// is held open by an unreleased channel).
		select {
		case err := <-closeA:
			c.Check(false, "closer returned before drain: %v", err)
		default:
		}

		// Release the in-flight callback; both closers now observe completion.
		close(release)

		for _, ch := range []chan error{closeA, closeB} {
			select {
			case err := <-ch:
				c.Check(err == nil, "closer returns nil after drain: %v", err)
			case <-time.After(5 * time.Second):
				c.Check(false, "closer did not return after drain")
			}
		}

		waitSignal(t, "gated callback exit", exited)

		// The blocked Emit returns once the callback finishes.
		select {
		case <-emitErr:
		case <-time.After(5 * time.Second):
			c.Check(false, "in-flight emit never returned")
		}

		// A closed reference reports the recognizable sentinel through a fresh
		// targeted call rather than "method not found" or a connection error.
		err = remote.Emit(ctx, jobA, 2)
		c.Check(errors.Is(err, rpc.ErrCallbackGroupClosed),
			"post-close emit returns ErrCallbackGroupClosed: %v", err)

		// The connection itself is still healthy and another group works.
		groupOther := rpc.NewCallbackGroup()
		otherProgress := make(chan int, 4)

		refOther, err := rpc.RegisterCallback(groupOther, func(_ context.Context, val int) error {
			otherProgress <- val

			return nil
		})
		c.Check(err == nil, "register second group: %v", err)

		_, err = remote.Submit(ctx, refOther)
		c.Check(err == nil, "submit second group: %v", err)

		// Broadcast tolerates the dead group A and still reaches the new group.
		if err := remote.Broadcast(ctx, 30); err != nil {
			c.Check(false, "broadcast with a dead group: %v", err)
		}

		select {
		case val := <-otherProgress:
			c.Check(val == 30, "other group still receives callbacks: %d", val)
		case <-time.After(5 * time.Second):
			c.Check(false, "timed out waiting for second group")
		}

		pong, err := remote.Ping(ctx)
		c.Check(err == nil && pong == 1, "connection usable after group close: %v %v", pong, err)

		// Self-closing reentry: close with an already-cancelled context from
		// inside the callback, then return normally. The group must be sealed
		// without the callback deadlocking on itself.
		selfGroup := rpc.NewCallbackGroup()

		selfExited := make(chan struct{}, 1)
		selfRef, err := rpc.RegisterCallback(selfGroup, func(_ context.Context, _ int) error {
			cancelled, cancelSelf := context.WithCancel(context.Background())
			cancelSelf()

			closeErr := selfGroup.Close(cancelled)
			c.Check(errors.Is(closeErr, context.Canceled),
				"self-close with cancelled ctx reports cancellation: %v", closeErr)

			selfExited <- struct{}{}

			return nil
		})
		c.Check(err == nil, "register self-closing callback: %v", err)

		selfJob, err := remote.Submit(ctx, selfRef)
		c.Check(err == nil, "submit self-closing callback: %v", err)

		if err := remote.Emit(ctx, selfJob, 7); err != nil {
			c.Check(false, "self-closing emit should return normally: %v", err)
		}

		waitSignal(t, "self-closing callback exit", selfExited)
		c.Check(selfGroup.IsClosed(), "self-close took effect without deadlock")

		err = remote.Emit(ctx, selfJob, 8)
		c.Check(errors.Is(err, rpc.ErrCallbackGroupClosed),
			"self-closed group refuses later calls: %v", err)

		// Closing an already-closed group again is immediate and idempotent.
		c.Check(selfGroup.Close(context.Background()) == nil, "repeat close is idempotent")
	})
}

// TestCallbackLink covers link affinity, isolation between connections,
// disconnect sealing with in-flight finish, no revival on reconnect and
// decode-time type mismatches.
func TestCallbackLink(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		ctx, cancel := context.WithTimeout(context.Background(), 15*time.Second)
		defer cancel()

		h := newHarness(t)

		link1 := h.connect(ctx)
		defer link1.stop(t)

		link2 := h.connect(ctx)
		defer link2.stop(t)

		// Group A binds to link1 on its first successful send.
		groupA := rpc.NewCallbackGroup()
		hitsA := make(chan int, 8)

		refA, err := rpc.RegisterCallback(groupA, func(_ context.Context, val int) error {
			hitsA <- val

			return nil
		})
		c.Check(err == nil, "register link1 group: %v", err)

		jobA, err := link1.remote.Submit(ctx, refA)
		c.Check(err == nil && jobA == jobName(1), "group binds on first send: %v %v", jobA, err)

		// Sending the same reference over the other link is rejected and never
		// executes a callback there; the rejected reference is not stored.
		_, err = link2.remote.Submit(ctx, refA)
		c.Check(errors.Is(err, rpc.ErrCallbackLinkMismatch),
			"cross-link send rejected with ErrCallbackLinkMismatch: %v", err)

		// The bound link still works, and the foreign link is independently fine.
		if err := link1.remote.Emit(ctx, jobA, 10); err != nil {
			c.Check(false, "bound link emit: %v", err)
		}

		select {
		case val := <-hitsA:
			c.Check(val == 10, "bound link still delivers callbacks: %d", val)
		case <-time.After(5 * time.Second):
			c.Check(false, "timed out waiting for bound-link callback")
		}

		pong, err := link2.remote.Ping(ctx)
		c.Check(err == nil && pong == 1, "foreign link stays healthy: %v %v", pong, err)

		// Decode-time type mismatch via a client with an incompatible interface.
		altConnected := make(chan string, 1)
		altClient := rpc.NewRegistry[altRemote, json.RawMessage](
			struct{}{},
			&rpc.RegistryHooks{
				OnClientConnect: func(id string) { altConnected <- id },
			},
		)

		altLeft, altRight := net.Pipe()

		altCtx, altCancel := context.WithCancel(ctx)
		defer altCancel()
		defer altLeft.Close()
		defer altRight.Close()

		altDone := make(chan error, 2)
		go streamAlt(altCtx, altLeft, altClient, altDone)
		go streamAlt(altCtx, altRight, h.server, altDone)

		var alt altRemote
		waitForRemote(t, ctx, altClient, &alt, altConnected)

		altGroup := rpc.NewCallbackGroup()
		altRef, err := rpc.RegisterCallback(altGroup, func(_ context.Context, _ int) error { return nil })
		c.Check(err == nil, "register alt callback: %v", err)

		_, err = alt.SubmitTyped(ctx, altRef)
		c.Check(errors.Is(err, rpc.ErrCallbackTypeMismatch),
			"incompatible callback shape rejected at decode: %v", err)

		pong, err = alt.Ping(ctx)
		c.Check(err == nil && pong == 1, "connection survives bad callback payload: %v %v", pong, err)

		// Disconnect sealing: a callback in flight on link1 is allowed to
		// finish while the group is sealed for every future call.
		fn, entered, release, exited := gatedCallback()

		groupB := rpc.NewCallbackGroup()
		refB, err := rpc.RegisterCallback(groupB, fn)
		c.Check(err == nil, "register disconnect group: %v", err)

		jobB, err := link1.remote.Submit(ctx, refB)
		c.Check(err == nil, "submit disconnect group: %v", err)

		emitErr := make(chan error, 1)
		go func() { emitErr <- link1.remote.Emit(ctx, jobB, 1) }()

		waitSignal(t, "disconnect callback entry", entered)

		link1.stop(t)

		// The local function that already entered still runs to completion.
		close(release)
		waitSignal(t, "disconnect callback exit", exited)

		select {
		case <-emitErr:
			// Its response may be lost with the connection; the function ran.
		case <-time.After(5 * time.Second):
			c.Check(false, "in-flight emit did not settle after disconnect")
		}

		// The sealed group cannot be revived when re-sent over a brand-new
		// connection to the same service.
		c.Check(groupB.IsClosed(), "group sealed when its link dropped")

		link3 := h.connect(ctx)
		defer link3.stop(t)

		_, err = link3.remote.Submit(ctx, refB)
		c.Check(errors.Is(err, rpc.ErrCallbackGroupClosed),
			"old reference cannot be revived on a reconnect: %v", err)

		// A fresh group on the surviving link2 is unaffected.
		groupC := rpc.NewCallbackGroup()
		hitsC := make(chan int, 4)

		refC, err := rpc.RegisterCallback(groupC, func(_ context.Context, val int) error {
			hitsC <- val

			return nil
		})
		c.Check(err == nil, "register surviving group: %v", err)

		jobC, err := link2.remote.Submit(ctx, refC)
		c.Check(err == nil, "submit surviving group: %v", err)

		if err := link2.remote.Emit(ctx, jobC, 30); err != nil {
			c.Check(false, "emit on surviving link: %v", err)
		}

		select {
		case val := <-hitsC:
			c.Check(val == 30, "other group keeps working after a peer link dropped: %d", val)
		case <-time.After(5 * time.Second):
			c.Check(false, "timed out waiting for surviving group")
		}

		altCancel()
		_ = altLeft.Close()
		_ = altRight.Close()
		for n := 0; n < 2; n++ {
			select {
			case <-altDone:
			case <-time.After(5 * time.Second):
				t.Fatal("alt link did not stop")
			}
		}
	})
}

func streamAlt(
	linkCtx context.Context,
	conn net.Conn,
	reg any,
	done chan<- error,
) {
	enc, dec := json.NewEncoder(conn), json.NewDecoder(conn)

	var mu sync.Mutex
	encode := func(v rpc.Message[json.RawMessage]) error {
		mu.Lock()
		defer mu.Unlock()

		return enc.Encode(v)
	}
	decode := func(v *rpc.Message[json.RawMessage]) error { return dec.Decode(v) }

	switch r := reg.(type) {
	case *rpc.Registry[altRemote, json.RawMessage]:
		done <- r.LinkStream(linkCtx, encode, decode, cbMarshal, cbUnmarshal, nil)
	case *rpc.Registry[struct{}, json.RawMessage]:
		done <- r.LinkStream(linkCtx, encode, decode, cbMarshal, cbUnmarshal, nil)
	}
}

func waitForRemote(
	t *testing.T,
	ctx context.Context,
	reg *rpc.Registry[altRemote, json.RawMessage],
	out *altRemote,
	connected <-chan string,
) {
	t.Helper()

	var remoteID string
	select {
	case remoteID = <-connected:
	case <-time.After(5 * time.Second):
		t.Fatal("alt connect event never arrived")
	case <-ctx.Done():
		t.Fatal(ctx.Err())
	}

	if err := reg.ForRemotes(func(id string, r altRemote) error {
		if id == remoteID {
			*out = r
		}

		return nil
	}); err != nil {
		t.Fatal(err)
	}

	if out.Ping == nil {
		t.Fatal("alt remote handle was not published")
	}
}
