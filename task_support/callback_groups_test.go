package task_support

import (
	"context"
	"encoding/json"
	"errors"
	"net"
	"sync"
	"testing"
	"time"

	"github.com/pojntfx/panrpc/go/pkg/rpc"
	"github.com/pojntfx/panrpc/go/task_support/taskcheck"
)

// hangGuard only protects against hangs; the tests themselves synchronize with
// channels instead of sleeping.
const hangGuard = 15 * time.Second

// ProgressCallback is the callback shape used by the job service: a
// context.Context first and an error last.
type ProgressCallback = func(context.Context, int) error

type groupRemote struct {
	Submit func(context.Context, rpc.CallbackRef[ProgressCallback]) (int, error)
	Push   func(context.Context, int, int) error
	Double func(context.Context, int) (int, error)

	UsePlain  func(context.Context, func(context.Context, int) (int, error)) (int, error)
	SavePlain func(context.Context, func(context.Context, int) (int, error)) error
	CallPlain func(context.Context) (int, error)

	Identify func(context.Context) (string, error)

	Nested groupNestedRemote
}

type groupNestedRemote struct {
	Ping func(context.Context) (string, error)
}

type groupNestedServer struct{}

func (groupNestedServer) Ping(context.Context) (string, error) {
	return "pong", nil
}

type groupJobServer struct {
	mu         sync.Mutex
	next       int
	jobs       map[int]rpc.CallbackRef[ProgressCallback]
	savedPlain func(context.Context, int) (int, error)

	Nested groupNestedServer
}

func (s *groupJobServer) Submit(_ context.Context, cb rpc.CallbackRef[ProgressCallback]) (int, error) {
	if cb.Func == nil {
		return 0, errors.New("nil callback")
	}

	s.mu.Lock()
	defer s.mu.Unlock()

	s.next++
	id := s.next
	if s.jobs == nil {
		s.jobs = map[int]rpc.CallbackRef[ProgressCallback]{}
	}
	s.jobs[id] = cb

	return id, nil
}

func (s *groupJobServer) Push(ctx context.Context, job, progress int) error {
	s.mu.Lock()
	cb, ok := s.jobs[job]
	s.mu.Unlock()

	if !ok {
		return errors.New("unknown job")
	}

	return cb.Func(ctx, progress)
}

func (s *groupJobServer) Double(_ context.Context, v int) (int, error) {
	return v * 2, nil
}

func (s *groupJobServer) UsePlain(ctx context.Context, cb func(context.Context, int) (int, error)) (int, error) {
	return cb(ctx, 7)
}

func (s *groupJobServer) SavePlain(_ context.Context, cb func(context.Context, int) (int, error)) error {
	s.mu.Lock()
	s.savedPlain = cb
	s.mu.Unlock()

	return nil
}

func (s *groupJobServer) CallPlain(ctx context.Context) (int, error) {
	s.mu.Lock()
	cb := s.savedPlain
	s.mu.Unlock()

	return cb(ctx, 1)
}

func (s *groupJobServer) Identify(context.Context) (string, error) {
	return "jobs", nil
}

// serverToClient lets the server act as a caller of the client's closure
// manager, which is how a second connection would try to invoke a group
// callback directly.
type serverToClient struct {
	CallClosure func(context.Context, string, []interface{}) (interface{}, error)
}

// linker is the common, registry-type independent shape of LinkStream.
type linker interface {
	LinkStream(
		context.Context,
		func(v rpc.Message[json.RawMessage]) error,
		func(v *rpc.Message[json.RawMessage]) error,
		func(v any) (json.RawMessage, error),
		func(data json.RawMessage, v any) error,
		*rpc.LinkHooks,
	) error
}

type testConn struct {
	left, right net.Conn
	dones       <-chan error

	// clientRemote is the ID under which the client registry knows the server.
	clientRemote string
	// serverRemote is the ID under which the server registry knows the client.
	serverRemote string
}

type harness struct {
	ctx context.Context

	client *rpc.Registry[groupRemote, json.RawMessage]
	server *rpc.Registry[serverToClient, json.RawMessage]

	clientConnects chan string
	serverConnects chan string
}

func newHarness(ctx context.Context) *harness {
	clientConnects := make(chan string, 16)
	serverConnects := make(chan string, 16)

	client := rpc.NewRegistry[groupRemote, json.RawMessage](
		struct{}{},
		&rpc.RegistryHooks{OnClientConnect: func(id string) { clientConnects <- id }},
	)

	server := rpc.NewRegistry[serverToClient, json.RawMessage](
		&groupJobServer{},
		&rpc.RegistryHooks{OnClientConnect: func(id string) { serverConnects <- id }},
	)

	return &harness{
		ctx: ctx,

		client: client,
		server: server,

		clientConnects: clientConnects,
		serverConnects: serverConnects,
	}
}

// connect opens an in-memory two-ended link. It waits for both registries to
// report the new remote before returning, so callers never race the setup.
func (h *harness) connect(t *testing.T) *testConn {
	t.Helper()

	left, right := net.Pipe()

	done := make(chan error, 2)

	marshal := func(v any) (json.RawMessage, error) { return json.Marshal(v) }
	unmarshal := func(data json.RawMessage, v any) error { return json.Unmarshal(data, v) }

	run := func(l linker, conn net.Conn) {
		var mu sync.Mutex

		enc, dec := json.NewEncoder(conn), json.NewDecoder(conn)

		done <- l.LinkStream(
			h.ctx,

			func(v rpc.Message[json.RawMessage]) error {
				mu.Lock()
				defer mu.Unlock()

				return enc.Encode(v)
			},
			func(v *rpc.Message[json.RawMessage]) error { return dec.Decode(v) },

			marshal,
			unmarshal,

			nil,
		)
	}

	go run(h.client, left)
	go run(h.server, right)

	conn := &testConn{left: left, right: right, dones: done}

	conn.clientRemote = mustReceive(t, h.clientConnects, "client connect")
	conn.serverRemote = mustReceive(t, h.serverConnects, "server connect")

	return conn
}

func (c *testConn) close(t *testing.T) {
	t.Helper()

	_ = c.left.Close()
	_ = c.right.Close()

	for i := 0; i < 2; i++ {
		mustReceive(t, c.dones, "link shutdown")
	}
}

func (h *harness) clientRemote(t *testing.T, id string) groupRemote {
	t.Helper()

	var (
		out   groupRemote
		found bool
	)

	if err := h.client.ForRemotes(func(remoteID string, remote groupRemote) error {
		if remoteID == id {
			out = remote
			found = true
		}

		return nil
	}); err != nil {
		t.Fatalf("iterate client remotes: %v", err)
	}

	if !found {
		t.Fatalf("client remote %q not found", id)
	}

	return out
}

func (h *harness) serverRemote(t *testing.T, id string) serverToClient {
	t.Helper()

	var (
		out   serverToClient
		found bool
	)

	if err := h.server.ForRemotes(func(remoteID string, remote serverToClient) error {
		if remoteID == id {
			out = remote
			found = true
		}

		return nil
	}); err != nil {
		t.Fatalf("iterate server remotes: %v", err)
	}

	if !found {
		t.Fatalf("server remote %q not found", id)
	}

	return out
}

func mustReceive[T any](t *testing.T, ch <-chan T, what string) T {
	t.Helper()

	select {
	case v := <-ch:
		return v

	case <-time.After(hangGuard):
		t.Fatalf("timed out waiting for %s", what)
	}

	return *new(T)
}

func mustNotReceive[T any](t *testing.T, ch <-chan T, what string) {
	t.Helper()

	select {
	case v := <-ch:
		t.Fatalf("%s arrived unexpectedly: %v", what, v)

	default:
	}
}

func mustErrIs(t *testing.T, err, target error, what string) {
	t.Helper()

	if !errors.Is(err, target) {
		t.Fatalf("%s: got %v, want errors.Is %v", what, err, target)
	}
}

// TestCallbackLifetime covers the job subscription example: a callback group
// survives the Submit call, multiple callbacks can live in one group, the same
// group can be shared by several jobs, and closing one group does not affect
// another.
func TestCallbackLifetime(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		ctx, cancel := context.WithTimeout(context.Background(), hangGuard)
		defer cancel()

		h := newHarness(ctx)
		conn := h.connect(t)
		defer conn.close(t)

		remote := h.clientRemote(t, conn.clientRemote)

		// A single group owning several functions.
		group := rpc.NewCallbackGroup()

		progress := make(chan int, 8)

		progressRef, err := rpc.RegisterCallback[ProgressCallback](group, func(_ context.Context, v int) error {
			progress <- v

			return nil
		})
		c.Check(err == nil, "register progress callback: %v", err)

		audit := make(chan int, 8)
		auditRef, err := rpc.RegisterCallback[ProgressCallback](group, func(_ context.Context, v int) error {
			audit <- v

			return nil
		})
		c.Check(err == nil, "register audit callback: %v", err)
		c.Check(auditRef.ID != progressRef.ID, "callbacks in one group have distinct IDs")

		// Job 1 is subscribed before Submit returns; the reference must stay
		// usable afterwards.
		job1, err := remote.Submit(ctx, progressRef)
		c.Check(err == nil && job1 != 0, "submit job 1: job=%d err=%v", job1, err)

		// The same group (and a second function of it) can be shared with
		// another job on the same connection.
		job2, err := remote.Submit(ctx, auditRef)
		c.Check(err == nil && job2 != 0, "submit job 2: job=%d err=%v", job2, err)

		// Re-sending the same reference along the bound connection is allowed.
		job1Again, err := remote.Submit(ctx, progressRef)
		c.Check(err == nil && job1Again != job1, "resend group on its link: job=%d err=%v", job1Again, err)

		// Progress arrives after the submission has returned.
		c.Check(remote.Push(ctx, job1, 10) == nil, "push 10 to job 1")
		c.Check(mustReceive(t, progress, "progress 10") == 10, "job 1 received progress 10")

		c.Check(remote.Push(ctx, job1Again, 20) == nil, "push 20 to resent job")
		c.Check(mustReceive(t, progress, "progress 20") == 20, "resent job received progress 20")

		c.Check(remote.Push(ctx, job2, 99) == nil, "push to second function's job")
		c.Check(mustReceive(t, audit, "audit 99") == 99, "second function received its own progress")

		// Normal unary RPCs are unaffected.
		v, err := remote.Double(ctx, 6)
		c.Check(err == nil && v == 12, "unary after callbacks: value=%d err=%v", v, err)

		// Closing the group makes further pushes fail with a recognizable
		// error without breaking the connection.
		c.Check(group.Close(ctx) == nil, "close group")

		err = remote.Push(ctx, job1, 40)
		mustErrIs(t, err, rpc.ErrCallbackGroupClosed, "push after group close")

		// The connection is still healthy.
		v, err = remote.Double(ctx, 7)
		c.Check(err == nil && v == 14, "unary after closed-group push: value=%d err=%v", v, err)

		// A different group keeps working and receives further progress.
		otherGroup := rpc.NewCallbackGroup()

		otherProgress := make(chan int, 4)

		otherRef, err := rpc.RegisterCallback[ProgressCallback](otherGroup, func(_ context.Context, val int) error {
			otherProgress <- val

			return nil
		})
		c.Check(err == nil, "register callback in other group: %v", err)

		job3, err := remote.Submit(ctx, otherRef)
		c.Check(err == nil && job3 != 0, "submit job to other group: job=%d err=%v", job3, err)

		c.Check(remote.Push(ctx, job3, 30) == nil, "push 30 to other group")
		c.Check(mustReceive(t, otherProgress, "progress 30") == 30, "other group received progress 30")

		c.Check(otherGroup.Close(ctx) == nil, "close other group")

		t.Log("EXAMPLE submit returned, progress 10 then 20, closed group rejected 40, other group received 30")
	})
}

// TestCallbackDrain covers the Close barrier: irreversible entry prohibition
// first, then draining of everything that already entered. It also covers
// concurrent Close calls, a cancelled waiter, and a callback that re-enters
// the group by closing itself.
func TestCallbackDrain(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		ctx, cancel := context.WithTimeout(context.Background(), hangGuard)
		defer cancel()

		h := newHarness(ctx)
		conn := h.connect(t)
		defer conn.close(t)

		remote := h.clientRemote(t, conn.clientRemote)

		group := rpc.NewCallbackGroup()

		var (
			entered = make(chan int, 1)
			release = make(chan struct{})
			exited  = make(chan struct{}, 1)
		)

		ref, err := rpc.RegisterCallback[ProgressCallback](group, func(_ context.Context, v int) error {
			entered <- v

			<-release

			exited <- struct{}{}

			return nil
		})
		c.Check(err == nil, "register blocking callback: %v", err)

		job, err := remote.Submit(ctx, ref)
		c.Check(err == nil && job != 0, "submit blocking job: job=%d err=%v", job, err)

		pushErr := make(chan error, 1)

		go func() {
			pushErr <- remote.Push(ctx, job, 10)
		}()

		c.Check(mustReceive(t, entered, "callback entry") == 10, "callback entered with progress 10")

		// Two concurrent Close calls must both wait for the same drain.
		waiter1 := make(chan error, 1)
		waiter2 := make(chan error, 1)

		go func() {
			waiter1 <- group.Close(ctx)
		}()

		go func() {
			waiter2 <- group.Close(ctx)
		}()

		// Close with an already-cancelled context: seal takes effect, the
		// waiter stops waiting, but the entered callback is not killed and the
		// group is not reopened.
		cancelledCtx, cancelWait := context.WithCancel(ctx)
		cancelWait()

		c.Check(errors.Is(group.Close(cancelledCtx), context.Canceled), "cancelled Close waiter returns context.Canceled")

		// New entries are already forbidden while the callback is still in flight.
		_, regErr := rpc.RegisterCallback[ProgressCallback](group, func(context.Context, int) error { return nil })
		mustErrIs(t, regErr, rpc.ErrCallbackGroupClosed, "register after Close")

		// Neither waiter may have returned while the callback is still running.
		mustNotReceive(t, waiter1, "first Close waiter")
		mustNotReceive(t, waiter2, "second Close waiter")

		// Let the in-flight callback finish; both waiters observe the same drain.
		close(release)

		mustReceive(t, exited, "callback exit")

		c.Check(mustReceive(t, waiter1, "first Close waiter") == nil, "first Close drains")
		c.Check(mustReceive(t, waiter2, "second Close waiter") == nil, "second Close shares the drained result")

		c.Check(mustReceive(t, pushErr, "in-flight push result") == nil, "in-flight callback returned successfully")

		// Everything is closed now; a plain Close returns immediately.
		c.Check(group.Close(ctx) == nil, "Close after drained")

		// The connection remains usable and the closed group reports a
		// recognizable error rather than a missing method.
		err = remote.Push(ctx, job, 11)
		mustErrIs(t, err, rpc.ErrCallbackGroupClosed, "push after drained close")

		v, err := remote.Double(ctx, 9)
		c.Check(err == nil && v == 18, "unary after drain: value=%d err=%v", v, err)

		// A callback may make a normal RPC and close its own group with a
		// cancelled context. This must neither deadlock nor leave the group
		// open.
		reentrantGroup := rpc.NewCallbackGroup()

		var reentered = make(chan struct{}, 1)

		reentrantRef, err := rpc.RegisterCallback[ProgressCallback](reentrantGroup, func(cbCtx context.Context, _ int) error {
			v, callErr := remote.Double(cbCtx, 21)
			if callErr != nil {
				return callErr
			}
			if v != 42 {
				return errors.New("unexpected unary result")
			}

			selfCtx, selfCancel := context.WithCancel(context.Background())
			selfCancel()

			if closeErr := reentrantGroup.Close(selfCtx); !errors.Is(closeErr, context.Canceled) {
				return closeErr
			}

			reentered <- struct{}{}

			return nil
		})
		c.Check(err == nil, "register reentrant callback: %v", err)

		reJob, err := remote.Submit(ctx, reentrantRef)
		c.Check(err == nil && reJob != 0, "submit reentrant job: job=%d err=%v", reJob, err)

		c.Check(remote.Push(ctx, reJob, 5) == nil, "reentrant push completes")
		mustReceive(t, reentered, "reentrant callback")

		// Closing took effect from inside the callback.
		err = remote.Push(ctx, reJob, 6)
		mustErrIs(t, err, rpc.ErrCallbackGroupClosed, "push after reentrant close")

		v, err = remote.Double(ctx, 8)
		c.Check(err == nil && v == 16, "unary after reentrant close: value=%d err=%v", v, err)

		t.Log("DRAIN two concurrent Close waiters shared one drain; cancelled waiter returned without reopening")
	})
}

// TestCallbackLink covers link isolation, disconnect sealing, reconnect
// behaviour, type validation, and the preserved plain-callback lifetime.
func TestCallbackLink(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		ctx, cancel := context.WithTimeout(context.Background(), hangGuard)
		defer cancel()

		h := newHarness(ctx)

		connA := h.connect(t)
		connB := h.connect(t)

		remoteA := h.clientRemote(t, connA.clientRemote)
		remoteB := h.clientRemote(t, connB.clientRemote)

		srvA := h.serverRemote(t, connA.serverRemote)
		srvB := h.serverRemote(t, connB.serverRemote)

		group := rpc.NewCallbackGroup()

		progress := make(chan int, 8)

		ref, err := rpc.RegisterCallback[ProgressCallback](group, func(_ context.Context, v int) error {
			progress <- v

			return nil
		})
		c.Check(err == nil, "register link callback: %v", err)

		job, err := remoteA.Submit(ctx, ref)
		c.Check(err == nil && job != 0, "submit on link A: job=%d err=%v", job, err)

		c.Check(remoteA.Push(ctx, job, 10) == nil, "push on link A")
		c.Check(mustReceive(t, progress, "progress 10 on A") == 10, "link A callback received 10")

		// Calling the closure directly on the bound link is allowed.
		_, err = srvA.CallClosure(ctx, ref.ID, []interface{}{15})
		c.Check(err == nil, "CallClosure on bound link: %v", err)
		c.Check(mustReceive(t, progress, "progress 15 on A") == 15, "raw callback on bound link received 15")

		// Passing the group over another connection of the same registry must
		// fail recognizably and must not execute anything.
		_, err = remoteB.Submit(ctx, ref)
		mustErrIs(t, err, rpc.ErrCallbackLinkMismatch, "submit group on other link")
		mustNotReceive(t, progress, "callback after cross-link pass")

		// Invoking it over the other link must also fail without executing the
		// callback.
		_, err = srvB.CallClosure(ctx, ref.ID, []interface{}{16})
		mustErrIs(t, err, rpc.ErrCallbackLinkMismatch, "CallClosure on other link")
		mustNotReceive(t, progress, "callback after cross-link call")

		// Both connections survive the rejection.
		v, err := remoteB.Double(ctx, 3)
		c.Check(err == nil && v == 6, "unary on link B after rejection: value=%d err=%v", v, err)

		v, err = remoteA.Double(ctx, 4)
		c.Check(err == nil && v == 8, "unary on link A after rejection: value=%d err=%v", v, err)

		// Registration validation happens without panics.
		_, err = rpc.RegisterCallback[func(int) error](rpc.NewCallbackGroup(), func(int) error { return nil })
		mustErrIs(t, err, rpc.ErrInvalidCallbackType, "register callback without context")

		_, err = rpc.RegisterCallback[func(context.Context, int) int](rpc.NewCallbackGroup(), func(context.Context, int) int { return 0 })
		mustErrIs(t, err, rpc.ErrInvalidCallbackType, "register callback without error return")

		// A zero reference (no group) is rejected at send time, not by tearing
		// down the connection.
		_, err = remoteA.Submit(ctx, rpc.CallbackRef[ProgressCallback]{})
		c.Check(err != nil, "submit zero callback reference returns an error: %v", err)
		_, err = srvA.CallClosure(ctx, "missing", []interface{}{1})
		mustErrIs(t, err, rpc.ErrClosureDoesNotExist, "CallClosure for unknown closure")

		// A callback invoked with an argument of the wrong type fails at
		// decode/call time with an error instead of panicking the connection.
		_, err = srvA.CallClosure(ctx, ref.ID, []interface{}{"not-an-int"})
		c.Check(err != nil, "CallClosure with mismatched argument type returns an error: %v", err)

		v, err = remoteA.Double(ctx, 5)
		c.Check(err == nil && v == 10, "unary after send-time rejections: value=%d err=%v", v, err)

		// Disconnecting link A seals every group bound to it.
		connA.close(t)

		// Reconnect the same registry/service pair on a fresh link.
		connC := h.connect(t)
		defer connC.close(t)

		remoteC := h.clientRemote(t, connC.clientRemote)

		// The old reference must not come back to life, even though the same
		// services are reachable again.
		_, err = remoteC.Submit(ctx, ref)
		mustErrIs(t, err, rpc.ErrCallbackGroupClosed, "submit old group after reconnect")

		// The old group also reports itself closed locally.
		c.Check(group.Close(ctx) == nil, "old group Close after disconnect")

		v, err = remoteC.Double(ctx, 6)
		c.Check(err == nil && v == 12, "unary on reconnect: value=%d err=%v", v, err)

		// A fresh group binds to the new link and works normally.
		fresh := rpc.NewCallbackGroup()

		freshProgress := make(chan int, 4)

		freshRef, err := rpc.RegisterCallback[ProgressCallback](fresh, func(_ context.Context, val int) error {
			freshProgress <- val

			return nil
		})
		c.Check(err == nil, "register fresh callback: %v", err)

		freshJob, err := remoteC.Submit(ctx, freshRef)
		c.Check(err == nil && freshJob != 0, "submit fresh group: job=%d err=%v", freshJob, err)

		c.Check(remoteC.Push(ctx, freshJob, 30) == nil, "push 30 on fresh group")
		c.Check(mustReceive(t, freshProgress, "progress 30") == 30, "fresh group received 30")

		// The existing plain-callback path still releases closures when the
		// enclosing call returns.
		plain, err := remoteC.UsePlain(ctx, func(_ context.Context, n int) (int, error) {
			return n + 1, nil
		})
		c.Check(err == nil && plain == 8, "plain callback within call: value=%d err=%v", plain, err)

		c.Check(remoteC.SavePlain(ctx, func(_ context.Context, n int) (int, error) {
			return n + 1, nil
		}) == nil, "save plain callback")

		_, err = remoteC.CallPlain(ctx)
		mustErrIs(t, err, rpc.ErrClosureDoesNotExist, "plain callback expired after enclosing call")

		// Unary and nested services remain intact throughout.
		ident, err := remoteC.Identify(ctx)
		c.Check(err == nil && ident == "jobs", "unary identify: value=%q err=%v", ident, err)

		pong, err := remoteC.Nested.Ping(ctx)
		c.Check(err == nil && pong == "pong", "nested service: value=%q err=%v", pong, err)

		v, err = remoteC.Double(ctx, 7)
		c.Check(err == nil && v == 14, "unary at end: value=%d err=%v", v, err)

		t.Log("LINK cross-link pass/call rejected, disconnect sealed old group, reconnect did not revive it")
	})
}
