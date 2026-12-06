package rpc

import (
	"context"
	"encoding/json"
	"errors"
	"reflect"
	"sync"

	"github.com/google/uuid"
	"github.com/pojntfx/panrpc/go/pkg/utils"
)

// Wire envelopes for callback traffic. They are carried inside the regular
// RPC request messages so a single duplex transport stays sufficient.
type (
	callbackEnvelope struct {
		Marker bool `json:"__panrpc_cbframe__"`

		// Invoke is set on request frames.
		Invoke *callbackInvocation `json:"invoke,omitempty"`
		// Return is set on response frames.
		Return *callbackReturn `json:"ret,omitempty"`
	}

	callbackInvocation struct {
		Call  string        `json:"call"`
		Group string        `json:"group"`
		Func  string        `json:"func"`
		Args  []interface{} `json:"args"`
	}

	callbackReturn struct {
		Call     string          `json:"call"`
		Value    json.RawMessage `json:"value"`
		Err      string          `json:"err"`
		Sentinel string          `json:"sentinel,omitempty"`
	}
)

// callbackLinkSession owns the in-flight callback calls of one link and
// serializes outbound frames through the link's request writer.
type callbackLinkSession[T any] struct {
	linkID string

	writeRequest func(T) error
	marshal      func(v any) (T, error)

	lock     sync.Mutex
	pending  map[string]chan callbackReturn
	closed   bool
	closeErr error
}

func newCallbackLinkSession[R, T any](
	linkID string,
	writeRequest func(T) error,
	marshal func(v any) (T, error),
) *callbackLinkSession[T] {
	return &callbackLinkSession[T]{
		linkID:       linkID,
		writeRequest: writeRequest,
		marshal:      marshal,
		pending:      map[string]chan callbackReturn{},
	}
}

// send issues one callback invocation and returns a waiter for its response.
func (s *callbackLinkSession[T]) send(ctx context.Context, invocation callbackInvocation) (func() (callbackReturn, error), error) {
	invocation.Call = uuid.NewString()
	callID := invocation.Call

	ch := make(chan callbackReturn, 1)

	s.lock.Lock()
	if s.closed {
		s.lock.Unlock()

		return nil, s.closeErr
	}

	s.pending[callID] = ch
	s.lock.Unlock()

	frame, err := s.marshal(callbackEnvelope{Marker: true, Invoke: &invocation})
	if err != nil {
		s.remove(callID)

		return nil, err
	}

	if err := s.writeRequest(frame); err != nil {
		s.remove(callID)

		return nil, err
	}

	return func() (callbackReturn, error) {
		select {
		case ret := <-ch:
			return ret, nil
		case <-ctx.Done():
			s.remove(callID)

			return callbackReturn{}, ctx.Err()
		}
	}, nil
}

func (s *callbackLinkSession[T]) remove(callID string) {
	s.lock.Lock()
	delete(s.pending, callID)
	s.lock.Unlock()
}

// deliver hands a response frame to its waiter.
func (s *callbackLinkSession[T]) deliver(ret callbackReturn) {
	s.lock.Lock()
	ch, ok := s.pending[ret.Call]
	if ok {
		delete(s.pending, ret.Call)
	}
	s.lock.Unlock()

	if ok {
		select {
		case ch <- ret:
		default:
		}
	}
}

// close fails every pending waiter; it never blocks on user code.
func (s *callbackLinkSession[T]) close(cause error) {
	if cause == nil {
		cause = ErrCallbackGroupClosed
	}

	s.lock.Lock()
	if s.closed {
		s.lock.Unlock()

		return
	}

	s.closed = true
	s.closeErr = cause

	pending := s.pending
	s.pending = map[string]chan callbackReturn{}
	s.lock.Unlock()

	for _, ch := range pending {
		select {
		case ch <- callbackReturn{Err: cause.Error(), Sentinel: sentinelName(cause)}:
		default:
		}
	}
}

// handleCallbackFrame dispatches one frame recognized as callback traffic.
// Request frames invoke local group functions behind the close barrier;
// response frames wake their waiters.
func (r Registry[R, T]) handleCallbackFrame(
	ctx context.Context,
	data T,
	session *callbackLinkSession[T],
	marshal func(v any) (T, error),
) error {
	raw, err := json.Marshal(data)
	if err != nil {
		return err
	}

	var envelope callbackEnvelope
	if err := json.Unmarshal(raw, &envelope); err != nil {
		return err
	}

	switch {
	case envelope.Invoke != nil:
		go r.serveCallbackInvocation(ctx, envelope.Invoke, session, marshal)

		return nil
	case envelope.Return != nil:
		session.deliver(*envelope.Return)

		return nil
	default:
		return errors.New("empty callback frame")
	}
}

func (r Registry[R, T]) serveCallbackInvocation(
	ctx context.Context,
	inv *callbackInvocation,
	session *callbackLinkSession[T],
	marshal func(v any) (T, error),
) {
	group, entry, ok := r.lookupCallbackFunction(inv.Func)

	ret := callbackReturn{Call: inv.Call}

	if !ok || group == nil {
		ret.Err = ErrCallbackGroupClosed.Error()
		ret.Sentinel = sentinelName(ErrCallbackGroupClosed)

		r.writeCallbackReturn(session, ret, marshal)

		return
	}

	// A sealed group (explicit Close or a dead link) stays dead even if a
	// frame for it reaches a different, still-connected link.
	if group.isClosed() {
		ret.Err = group.closeError().Error()
		ret.Sentinel = sentinelName(ErrCallbackGroupClosed)

		r.writeCallbackReturn(session, ret, marshal)

		return
	}

	if group.boundLink() != session.linkID {
		ret.Err = ErrCallbackLinkMismatch.Error()
		ret.Sentinel = sentinelName(ErrCallbackLinkMismatch)

		r.writeCallbackReturn(session, ret, marshal)

		return
	}

	// Type check against the registered signature before invoking, so a
	// mismatched frame becomes a returned error rather than a panic.
	args, err := coerceCallbackArgs(entry.fnType, inv.Args)
	if err != nil {
		ret.Err = err.Error()
		ret.Sentinel = sentinelName(ErrCallbackTypeMismatch)

		r.writeCallbackReturn(session, ret, marshal)

		return
	}

	// The invoker expects the leading context the registered F declares.
	args[0] = ctx

	value, callErr := group.invoke(inv.Func, args...)
	if callErr != nil {
		ret.Err = callErr.Error()
		ret.Sentinel = sentinelName(callErr)
	}

	if value != nil {
		if encoded, err := json.Marshal(value); err == nil {
			ret.Value = encoded
		}
	}

	r.writeCallbackReturn(session, ret, marshal)
}

func (r Registry[R, T]) writeCallbackReturn(
	session *callbackLinkSession[T],
	ret callbackReturn,
	marshal func(v any) (T, error),
) {
	frame, err := marshal(callbackEnvelope{Marker: true, Return: &ret})
	if err != nil {
		return
	}

	// Best effort: a failed write means the link is already dying and the
	// peer's pending waiters fail through link teardown.
	_ = session.writeRequest(frame)
}

// coerceCallbackArgs rehydrates JSON-decoded values to the registered
// function's parameter types. The leading context is left as a nil
// placeholder for the caller to fill in.
func coerceCallbackArgs(fnType reflect.Type, raw []interface{}) ([]interface{}, error) {
	want := fnType.NumIn() - 1 // context is supplied locally
	if len(raw) != want {
		return nil, errors.Join(ErrCallbackTypeMismatch, ErrInvalidArgsCount)
	}

	args := make([]interface{}, 0, want+1)
	args = append(args, nil) // context placeholder

	for i, v := range raw {
		target := reflect.New(fnType.In(i + 1))

		encoded, err := json.Marshal(v)
		if err != nil {
			return nil, errors.Join(ErrCallbackTypeMismatch, err)
		}

		if err := json.Unmarshal(encoded, target.Interface()); err != nil {
			return nil, errors.Join(ErrCallbackTypeMismatch, err)
		}

		args = append(args, target.Elem().Interface())
	}

	return args, nil
}

func sentinelName(err error) string {
	switch {
	case errors.Is(err, ErrCallbackGroupClosed):
		return "closed"
	case errors.Is(err, ErrCallbackLinkMismatch):
		return "link_mismatch"
	case errors.Is(err, ErrCallbackTypeMismatch):
		return "type_mismatch"
	default:
		return ""
	}
}

// resolveSentinel maps a frame's sentinel tag back to a recognizable error.
func resolveSentinel(name string) error {
	switch name {
	case "closed":
		return ErrCallbackGroupClosed
	case "link_mismatch":
		return ErrCallbackLinkMismatch
	case "type_mismatch":
		return ErrCallbackTypeMismatch
	default:
		return nil
	}
}

// isCallbackFrame reports whether an incoming request-frame payload is
// callback traffic rather than a regular RPC Request.
func isCallbackFrame[T any](data T, unmarshal func(data T, v any) error) bool {
	var probe struct {
		Marker bool `json:"__panrpc_cbframe__"`
	}

	if err := unmarshal(data, &probe); err != nil {
		return false
	}

	return probe.Marker
}

// writeRequestErrorResponse answers a single request with an error so that a
// rejected callback reference never escalates into a connection failure.
func (r Registry[R, T]) writeRequestErrorResponse(
	callID string,
	callErr error,
	marshal func(v any) (T, error),
	writeResponse func(b T) error,
) {
	v, err := marshal(nil)
	if err != nil {
		return
	}

	res := &utils.Response[T]{
		Call:     callID,
		Value:    v,
		Err:      callErr.Error(),
		Sentinel: sentinelName(callErr),
	}

	b, err := res.Marshal(marshal)
	if err != nil {
		return
	}

	_ = writeResponse(b)
}

// teardownCallbackLink seals every group bound to the link and fails its
// pending callback waiters. Already-running local functions keep running to
// completion behind the groups' close barriers.
func (r Registry[R, T]) teardownCallbackLink(linkID string, cause error) {
	r.sealCallbackGroups(linkID, cause)

	r.callbackGroupsLock.Lock()
	session := r.callbackSessions[linkID]
	delete(r.callbackSessions, linkID)
	delete(r.callbackLinks, linkID)
	r.callbackGroupsLock.Unlock()

	if session != nil {
		session.close(cause)
	}
}
