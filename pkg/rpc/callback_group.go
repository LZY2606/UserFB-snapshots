package rpc

import (
	"context"
	"errors"
	"reflect"
	"sync"

	"github.com/google/uuid"
)

var (
	// ErrCallbackGroupClosed is returned when a callback reference that belongs
	// to a closed (or disconnected) group is sent or invoked.
	ErrCallbackGroupClosed = errors.New("callback group closed")

	// ErrCallbackLinkMismatch is returned when a callback reference is used
	// through a link other than the one the group is bound to.
	ErrCallbackLinkMismatch = errors.New("callback group bound to another link")

	// ErrInvalidCallbackType is returned when a callback function does not have
	// a context.Context as its first argument and an error as its last return
	// value.
	ErrInvalidCallbackType = errors.New("invalid callback type, first argument needs to be a context.Context and the last return value needs to be an error")

	// ErrCallbackNotRegistered is returned when a callback reference points to a
	// function that is not registered in its group.
	ErrCallbackNotRegistered = errors.New("callback is not registered in the group")

	// ErrInvalidCallbackGroup is returned when a callback is registered with a
	// nil group.
	ErrInvalidCallbackGroup = errors.New("invalid callback group")
)

// callbackRefProvider is implemented by every CallbackRef. It is used by the
// registry to recognize callback references without relying on the function's
// name or on a user supplied string.
type callbackRefProvider interface {
	callbackRefMeta() callbackMeta
}

// callbackMeta is the transport independent identity of a callback reference.
type callbackMeta struct {
	group   *CallbackGroup
	groupID string
	id      string
}

var callbackRefProviderType = reflect.TypeOf((*callbackRefProvider)(nil)).Elem()

func isCallbackRefType(t reflect.Type) bool {
	return t.Implements(callbackRefProviderType)
}

// CallbackRef is a reference to a function that stays alive independently of
// the RPC invocation that passed it. It can be passed as an RPC argument; the
// receiving side calls it through its Func field.
//
// The fields other than Func are managed by the RPC registry and should not be
// modified by users.
type CallbackRef[F any] struct {
	// Func is the callback function. On the side that registered the callback
	// it is the original function; on the receiving side it is a proxy that
	// performs the callback over the link it arrived on.
	Func F

	Group   *CallbackGroup
	GroupID string
	ID      string
}

func (r CallbackRef[F]) callbackRefMeta() callbackMeta {
	return callbackMeta{
		group:   r.Group,
		groupID: r.GroupID,
		id:      r.ID,
	}
}

// callbackRefWire is the data that actually crosses the wire for a
// CallbackRef.
type callbackRefWire struct {
	Group    string `json:"group"`
	Function string `json:"function"`
}

type callbackEntry struct {
	id string
	fn reflect.Value
}

// CallbackGroup owns a set of callback functions that outlive a single RPC
// invocation. A group is bound to the first link it is successfully sent over
// and can only be used on that link.
type CallbackGroup struct {
	id string

	mu      sync.Mutex
	closed  bool
	entries map[string]*callbackEntry

	registry *closureManager
	linkID   string

	pendingLink string
	pending     int

	inFlight   int
	done       chan struct{}
	doneClosed bool
}

// NewCallbackGroup creates an empty callback group. Register callbacks with
// RegisterCallback and pass the resulting references as RPC arguments.
func NewCallbackGroup() *CallbackGroup {
	return &CallbackGroup{
		id:      uuid.NewString(),
		entries: map[string]*callbackEntry{},
		done:    make(chan struct{}),
	}
}

func (g *CallbackGroup) entry(id string) (*callbackEntry, bool) {
	g.mu.Lock()
	defer g.mu.Unlock()

	e, ok := g.entries[id]

	return e, ok
}

// enter registers a callback invocation. It fails once the group has been
// closed or if the invocation comes from a link other than the bound one.
func (g *CallbackGroup) enter(linkID string) error {
	g.mu.Lock()
	defer g.mu.Unlock()

	if g.closed {
		return ErrCallbackGroupClosed
	}

	// While the first send is still in flight the group is not bound yet, but
	// the receiver may already call back before this RPC returns, so the
	// reserved link counts as a match.
	if g.linkID == "" && g.pendingLink != "" && g.pendingLink == linkID {
		g.inFlight++

		return nil
	}

	if g.linkID == "" || g.linkID != linkID {
		return ErrCallbackLinkMismatch
	}

	g.inFlight++

	return nil
}

func (g *CallbackGroup) leave() {
	g.mu.Lock()
	g.inFlight--
	g.closeDoneLocked()
	g.mu.Unlock()
}

func (g *CallbackGroup) closeDoneLocked() {
	if g.closed && g.inFlight == 0 && !g.doneClosed {
		close(g.done)
		g.doneClosed = true
	}
}

// seal irreversibly forbids new entries. It does not wait for in-flight
// callbacks; Close does.
func (g *CallbackGroup) seal() {
	g.mu.Lock()
	g.closed = true
	m := g.registry
	g.closeDoneLocked()
	g.mu.Unlock()

	if m != nil {
		m.unbindGroup(g)
	}
}

// beginSend validates that the group may be sent over linkID and reserves the
// binding while the send is in progress. The returned function must be called
// with true after a successful send and with false otherwise.
func (g *CallbackGroup) beginSend(m *closureManager, linkID string) (func(bool), error) {
	g.mu.Lock()
	defer g.mu.Unlock()

	if g.closed {
		return nil, ErrCallbackGroupClosed
	}

	if g.registry != nil && g.registry != m {
		return nil, ErrCallbackLinkMismatch
	}

	if g.linkID != "" && g.linkID != linkID {
		return nil, ErrCallbackLinkMismatch
	}

	if g.pendingLink != "" && g.pendingLink != linkID {
		return nil, ErrCallbackLinkMismatch
	}

	g.pendingLink = linkID
	g.pending++

	return func(ok bool) {
		bind := false

		g.mu.Lock()

		g.pending--
		if g.pending == 0 {
			g.pendingLink = ""
		}

		if ok && !g.closed {
			// The first successful send binds the group to this link.
			g.registry = m
			g.linkID = linkID
			bind = true
		}

		g.mu.Unlock()

		// Binding is recorded outside the group lock so that lock ordering is
		// consistent with the link seal path.
		if bind {
			m.bindGroup(g, linkID)
		}
	}, nil
}

// Close irreversibly forbids new callback entries and then waits for all
// callbacks that have already entered to return. If ctx is cancelled only this
// wait ends; the group stays closed.
func (g *CallbackGroup) Close(ctx context.Context) error {
	g.seal()

	select {
	case <-g.done:
		return nil

	case <-ctx.Done():
		return ctx.Err()
	}
}

// RegisterCallback registers fn in group and returns a reference that can be
// passed as an RPC argument. F must be a function type whose first argument is
// a context.Context and whose last return value is an error.
func RegisterCallback[F any](group *CallbackGroup, fn F) (CallbackRef[F], error) {
	if group == nil {
		return CallbackRef[F]{}, ErrInvalidCallbackGroup
	}

	typ := reflect.TypeOf(fn)
	if typ == nil || typ.Kind() != reflect.Func {
		return CallbackRef[F]{}, ErrNotAFunction
	}

	fnValue := reflect.ValueOf(fn)
	if fnValue.IsNil() {
		return CallbackRef[F]{}, ErrNotAFunction
	}

	if !isValidCallbackType(typ) {
		return CallbackRef[F]{}, ErrInvalidCallbackType
	}

	id := uuid.NewString()

	group.mu.Lock()
	if group.closed {
		group.mu.Unlock()

		return CallbackRef[F]{}, ErrCallbackGroupClosed
	}
	group.entries[id] = &callbackEntry{id: id, fn: fnValue}
	group.mu.Unlock()

	return CallbackRef[F]{
		Func:    fn,
		Group:   group,
		GroupID: group.id,
		ID:      id,
	}, nil
}

func isValidCallbackType(typ reflect.Type) bool {
	if typ.Kind() != reflect.Func {
		return false
	}

	if typ.NumIn() < 1 || !typ.In(0).Implements(contextType) {
		return false
	}

	if typ.NumOut() < 1 || typ.NumOut() > 2 {
		return false
	}

	return typ.Out(typ.NumOut() - 1).Implements(errorType)
}

func callbackMetaFromValue(arg reflect.Value) (callbackMeta, bool) {
	if arg.Kind() != reflect.Struct {
		return callbackMeta{}, false
	}

	if !arg.Type().Implements(callbackRefProviderType) {
		return callbackMeta{}, false
	}

	provider, ok := arg.Interface().(callbackRefProvider)
	if !ok {
		return callbackMeta{}, false
	}

	return provider.callbackRefMeta(), true
}

// decodeRemoteError preserves the identity of well known callback errors
// across the wire so that callers can use errors.Is.
func decodeRemoteError(message string) error {
	if message == "" {
		return nil
	}

	switch message {
	case ErrCallbackGroupClosed.Error():
		return ErrCallbackGroupClosed

	case ErrCallbackLinkMismatch.Error():
		return ErrCallbackLinkMismatch

	case ErrCallbackNotRegistered.Error():
		return ErrCallbackNotRegistered

	case ErrClosureDoesNotExist.Error():
		return ErrClosureDoesNotExist
	}

	return errors.New(message)
}
