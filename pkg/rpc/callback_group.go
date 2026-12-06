package rpc

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"reflect"
	"strings"
	"sync"

	"github.com/google/uuid"
)

// Sentinels returned by the callback group machinery. They are wrapped with
// context when needed, so callers should always inspect them with errors.Is.
var (
	// ErrCallbackGroupClosed is returned through a CallbackRef once its group
	// has been closed (explicitly or because its link went away).
	ErrCallbackGroupClosed = errors.New("callback group is closed")

	// ErrCallbackLinkMismatch is returned when a CallbackRef is sent or
	// invoked over a different link than the one it was bound to.
	ErrCallbackLinkMismatch = errors.New("callback reference is bound to a different link")

	// ErrCallbackTypeMismatch is returned at registration or decode time when
	// a callback's function type does not match what the peer expects.
	ErrCallbackTypeMismatch = errors.New("callback reference type does not match")

	// ErrCallbackBadRequest wraps malformed callback payloads so that a single
	// bad request can be rejected without tearing down the whole connection.
	ErrCallbackBadRequest = errors.New("invalid callback request")
)

// CallbackRefBase carries the wire identity of a callback and, on the
// receiver side, everything the generated stub needs to call back.
type CallbackRefBase struct {
	// ID is the per-function identifier inside the group.
	ID string

	groupID string
	typeStr string

	// group is non-nil only on the process that owns the group.
	group *CallbackGroup

	// linkID records the link a reference arrived on (receiver side).
	linkID string
}

func (b *CallbackRefBase) MarshalJSON() ([]byte, error) {
	if b == nil || b.group == nil {
		return nil, fmt.Errorf("%w: callback reference was never registered", ErrCallbackTypeMismatch)
	}

	return json.Marshal(struct {
		Marker bool   `json:"__panrpc_cb__"`
		Group  string `json:"g"`
		Func   string `json:"f"`
		Type   string `json:"t"`
	}{
		Marker: true,
		Group:  b.group.id,
		Func:   b.ID,
		Type:   b.typeStr,
	})
}

func (b *CallbackRefBase) UnmarshalJSON(data []byte) error {
	if b == nil {
		return fmt.Errorf("%w: nil callback reference", ErrCallbackTypeMismatch)
	}

	var wire struct {
		Marker bool   `json:"__panrpc_cb__"`
		Group  string `json:"g"`
		Func   string `json:"f"`
		Type   string `json:"t"`
	}

	if err := json.Unmarshal(data, &wire); err != nil {
		return fmt.Errorf("%w: %v", ErrCallbackBadRequest, err)
	}

	if !wire.Marker {
		return fmt.Errorf("%w: payload is not a callback reference", ErrCallbackTypeMismatch)
	}

	b.ID = wire.Func
	b.groupID = wire.Group
	b.typeStr = wire.Type

	return nil
}

// CallbackRef is a typed, long-lived callback handle. It is safe to pass as an
// RPC argument; the receiver invokes the peer through Func without ever
// building a method name itself.
type CallbackRef[F any] struct {
	*CallbackRefBase

	// Func is either the locally registered function (owner side) or a
	// typed stub that performs the call over the link the ref arrived on.
	Func F
}

// MarshalJSON emits the reference's wire identity; the registered function
// itself never leaves the process that owns the group.
func (r CallbackRef[F]) MarshalJSON() ([]byte, error) {
	if r.CallbackRefBase == nil {
		return nil, fmt.Errorf("%w: callback reference was never registered", ErrCallbackTypeMismatch)
	}

	return r.CallbackRefBase.MarshalJSON()
}

type groupFunction struct {
	fn      any
	fnType  reflect.Type
	invoker func(args ...interface{}) (interface{}, error)
}

// CallbackGroup is a collection of registered callback functions whose
// lifetime is independent of any single outer RPC. A group binds to the first
// link it is successfully sent over and is sealed when that link drops or
// when Close is called.
type CallbackGroup struct {
	id string

	// lock guards every field below. It must never be held while running a
	// user function or doing network I/O, so callbacks may freely perform
	// nested RPCs or close their own group.
	lock sync.Mutex

	registryID string
	linkID     string

	closed   bool
	closeErr error
	inFlight int

	closeDone chan struct{}
	closeOnce sync.Once

	refs map[string]*groupFunction
}

// NewCallbackGroup creates an empty, unbound callback group.
func NewCallbackGroup() *CallbackGroup {
	return &CallbackGroup{
		id:        uuid.NewString(),
		closeDone: make(chan struct{}),
		refs:      map[string]*groupFunction{},
	}
}

// RegisterCallback adds a function to the group and returns a typed
// reference. F must take a context.Context as its first argument and return
// an error as its last result.
func RegisterCallback[F any](group *CallbackGroup, fn F) (CallbackRef[F], error) {
	if group == nil {
		return CallbackRef[F]{}, fmt.Errorf("%w: nil callback group", ErrCallbackTypeMismatch)
	}

	fnType := reflect.TypeOf((*F)(nil)).Elem()
	if err := validateCallbackFuncType(fnType); err != nil {
		return CallbackRef[F]{}, err
	}

	fnValue := reflect.ValueOf(fn)
	if !fnValue.IsValid() || fnValue.Kind() != reflect.Func || fnValue.IsNil() {
		return CallbackRef[F]{}, ErrNotAFunction
	}

	invoker, err := createClosure(fn)
	if err != nil {
		return CallbackRef[F]{}, err
	}

	id := uuid.NewString()

	group.lock.Lock()
	defer group.lock.Unlock()

	if group.closed {
		return CallbackRef[F]{}, group.closeErr
	}

	group.refs[id] = &groupFunction{
		fn:      fn,
		fnType:  fnType,
		invoker: invoker,
	}

	return CallbackRef[F]{
		CallbackRefBase: &CallbackRefBase{
			ID:      id,
			group:   group,
			typeStr: fnType.String(),
		},
		Func: fn,
	}, nil
}

// Close is a shutdown barrier: it first forbids new callback entries
// irreversibly, then waits for every callback that already entered to return.
// Cancelling ctx only ends this wait; it neither reopens the group nor kills
// in-flight functions. Concurrent Close calls observe the same completion.
func (g *CallbackGroup) Close(ctx context.Context) error {
	g.lock.Lock()
	if !g.closed {
		g.closed = true
		g.closeErr = ErrCallbackGroupClosed

		if g.inFlight == 0 {
			g.finishLocked()
		}
	}

	done := g.closeDone
	g.lock.Unlock()

	select {
	case <-done:
		return nil
	case <-ctx.Done():
		return ctx.Err()
	}
}

// begin reserves a slot for an incoming callback. It fails once the group is
// closing or sealed.
func (g *CallbackGroup) begin() error {
	g.lock.Lock()
	defer g.lock.Unlock()

	if g.closed {
		return g.closeErr
	}

	g.inFlight++

	return nil
}

// end releases a slot reserved by begin and completes the drain when the last
// in-flight callback returns after closing.
func (g *CallbackGroup) end() {
	g.lock.Lock()
	g.inFlight--

	if g.closed && g.inFlight == 0 {
		g.finishLocked()
	}
	g.lock.Unlock()
}

// seal marks the group dead because its link went away. In-flight functions
// are still allowed to finish.
func (g *CallbackGroup) seal(cause error) {
	g.lock.Lock()
	defer g.lock.Unlock()

	if g.closed {
		return
	}

	g.closed = true
	if cause == nil {
		g.closeErr = ErrCallbackGroupClosed
	} else {
		g.closeErr = fmt.Errorf("%w: %v", ErrCallbackGroupClosed, cause)
	}

	if g.inFlight == 0 {
		g.finishLocked()
	}
}

func (g *CallbackGroup) finishLocked() {
	g.closeOnce.Do(func() {
		close(g.closeDone)
	})
}

// invoke runs a registered function behind the close barrier.
func (g *CallbackGroup) invoke(id string, args ...interface{}) (interface{}, error) {
	if err := g.begin(); err != nil {
		return nil, err
	}
	defer g.end()

	g.lock.Lock()
	entry, ok := g.refs[id]
	g.lock.Unlock()

	if !ok {
		return nil, fmt.Errorf("%w: callback function no longer registered", ErrCallbackGroupClosed)
	}

	return entry.invoker(args...)
}

func (g *CallbackGroup) boundLink() string {
	g.lock.Lock()
	defer g.lock.Unlock()

	return g.linkID
}

func (g *CallbackGroup) isClosed() bool {
	g.lock.Lock()
	defer g.lock.Unlock()

	return g.closed
}

// IsClosed reports whether the group has been closed explicitly or had its
// link torn down. A closed group never becomes usable again.
func (g *CallbackGroup) IsClosed() bool {
	return g.isClosed()
}

func (g *CallbackGroup) closeError() error {
	g.lock.Lock()
	defer g.lock.Unlock()

	if g.closeErr != nil {
		return g.closeErr
	}

	return ErrCallbackGroupClosed
}

// bind attaches the group to a concrete link on its first successful send.
// Registries are not comparable (they contain maps), so identity is passed as
// a stable string token instead of the Registry value.
func (g *CallbackGroup) bind(registryID, linkID string) error {
	g.lock.Lock()
	defer g.lock.Unlock()

	if g.closed {
		return g.closeErr
	}

	if g.registryID == "" {
		g.registryID = registryID
	} else if g.registryID != registryID {
		return fmt.Errorf("%w: group belongs to a different registry", ErrCallbackLinkMismatch)
	}

	if g.linkID == "" {
		g.linkID = linkID
	} else if g.linkID != linkID {
		return ErrCallbackLinkMismatch
	}

	return nil
}

func validateCallbackFuncType(fnType reflect.Type) error {
	if fnType.Kind() != reflect.Func {
		return fmt.Errorf("%w: %v is not a function", ErrCallbackTypeMismatch, fnType)
	}

	if fnType.NumIn() < 1 || !fnType.In(0).Implements(contextType) {
		return fmt.Errorf("%w: first argument of %v must be a context.Context", ErrCallbackTypeMismatch, fnType)
	}

	if fnType.NumOut() < 1 || fnType.NumOut() > 2 ||
		!fnType.Out(fnType.NumOut()-1).Implements(errorType) {
		return fmt.Errorf("%w: last result of %v must be an error", ErrCallbackTypeMismatch, fnType)
	}

	return nil
}

// isCallbackRefType reports whether t is an instantiated CallbackRef[F]
// (optionally behind a pointer).
func isCallbackRefType(t reflect.Type) (reflect.Type, bool) {
	if t.Kind() == reflect.Ptr {
		t = t.Elem()
	}

	if t.Kind() != reflect.Struct || !strings.HasPrefix(t.Name(), "CallbackRef[") {
		return nil, false
	}

	if t.PkgPath() != "github.com/pojntfx/panrpc/go/pkg/rpc" {
		return nil, false
	}

	// Structural confirmation: the generic instantiation must embed the
	// wire-identity type and expose a Func field.
	if _, found := t.FieldByName("CallbackRefBase"); !found {
		return nil, false
	}

	if _, found := t.FieldByName("Func"); !found {
		return nil, false
	}

	return t, true
}

type callbackFuncEntry struct {
	group *CallbackGroup
	fn    *groupFunction
}

func (r Registry[R, T]) rememberCallbackGroup(g *CallbackGroup) {
	r.callbackGroupsLock.Lock()
	defer r.callbackGroupsLock.Unlock()

	if _, ok := r.callbackGroups[g.id]; ok {
		return
	}

	r.callbackGroups[g.id] = g

	g.lock.Lock()
	for id, fn := range g.refs {
		r.callbackFunctions[id] = callbackFuncEntry{group: g, fn: fn}
	}
	g.lock.Unlock()
}

func (r Registry[R, T]) lookupCallbackGroup(id string) *CallbackGroup {
	r.callbackGroupsLock.Lock()
	defer r.callbackGroupsLock.Unlock()

	return r.callbackGroups[id]
}

func (r Registry[R, T]) lookupCallbackFunction(id string) (*CallbackGroup, *groupFunction, bool) {
	r.callbackGroupsLock.Lock()
	defer r.callbackGroupsLock.Unlock()

	entry, ok := r.callbackFunctions[id]
	if !ok {
		return nil, nil, false
	}

	return entry.group, entry.fn, true
}

func (r Registry[R, T]) bindCallbackLink(linkID string) {
	r.callbackGroupsLock.Lock()
	r.callbackLinks[linkID] = struct{}{}
	r.callbackGroupsLock.Unlock()
}

func (r Registry[R, T]) sealCallbackGroups(linkID string, cause error) {
	r.callbackGroupsLock.Lock()
	groups := make([]*CallbackGroup, 0, len(r.callbackGroups))
	for _, g := range r.callbackGroups {
		if g.boundLink() == linkID {
			groups = append(groups, g)
		}
	}
	r.callbackGroupsLock.Unlock()

	for _, g := range groups {
		g.seal(cause)
	}
}

// isCallbackRequestError classifies errors that invalidate a single request
// rather than the whole connection.
func isCallbackRequestError(err error) bool {
	return errors.Is(err, ErrCallbackTypeMismatch) ||
		errors.Is(err, ErrCallbackLinkMismatch) ||
		errors.Is(err, ErrCallbackGroupClosed) ||
		errors.Is(err, ErrCallbackBadRequest)
}
