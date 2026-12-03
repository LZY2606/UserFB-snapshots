package rpc

import (
	"context"
	"errors"
	"reflect"
	"sync"

	"github.com/google/uuid"
	"github.com/pojntfx/panrpc/go/pkg/utils"
)

var (
	ErrNotAFunction = errors.New("not a function")

	ErrInvalidArgsCount = errors.New("invalid argument count")
	ErrInvalidArg       = errors.New("invalid argument, either the type doesn't match or is too complex and can't be inspected")

	ErrClosureDoesNotExist = errors.New("closure does not exist")
)

type (
	callClosureType = func(ctx context.Context, closureID string, args []interface{}) (interface{}, error)
)

func createClosure(fn interface{}) (func(args ...interface{}) (interface{}, error), error) {
	functionType := reflect.ValueOf(fn).Type()

	if functionType.Kind() != reflect.Func {
		return nil, ErrNotAFunction
	}

	if functionType.NumOut() <= 0 || functionType.NumOut() > 2 {
		return nil, ErrInvalidReturn
	}

	if !functionType.Out(functionType.NumOut() - 1).Implements(errorType) {
		return nil, ErrInvalidReturn
	}

	return func(args ...interface{}) (interface{}, error) {
		if len(args) != functionType.NumIn() {
			return nil, ErrInvalidArgsCount
		}

		in := make([]reflect.Value, len(args))
		for i, arg := range args {
			convertedArgVal, err := convertValue(reflect.ValueOf(arg), functionType.In(i))
			if err != nil {
				return nil, ErrInvalidArg
			}

			in[i] = convertedArgVal
		}

		out, err := utils.Call(reflect.ValueOf(fn), in)
		if err != nil {
			return nil, err
		}

		if len(out) == 1 {
			if out[0].IsValid() && !out[0].IsNil() {
				return nil, out[0].Interface().(error)
			}

			return nil, nil
		}

		if out[1].IsValid() && !out[1].IsNil() {
			return out[0].Interface(), out[1].Interface().(error)
		}

		return out[0].Interface(), nil
	}, nil
}

// closureEntry is a function that can be called remotely through CallClosure.
// If group is set the closure belongs to a CallbackGroup and is only callable
// over the link the group was bound to, for as long as the group is open.
type closureEntry struct {
	call  func(args ...interface{}) (interface{}, error)
	group *CallbackGroup
}

type closureManager struct {
	closuresLock sync.Mutex
	closures     map[string]*closureEntry

	// groups bound through this manager, keyed by the link they are bound to.
	// Keeping the link here (rather than reading it from the group while
	// holding this lock) avoids a lock-order inversion with the group lock.
	groups map[*CallbackGroup]string

	// links that have already gone away, so that groups bound concurrently
	// with a disconnect are still sealed.
	closedLinks map[string]bool
}

func (m *closureManager) CallClosure(ctx context.Context, closureID string, args []interface{}) (interface{}, error) {
	m.closuresLock.Lock()
	entry, ok := m.closures[closureID]
	m.closuresLock.Unlock()

	if !ok {
		return nil, ErrClosureDoesNotExist
	}

	if entry.group != nil {
		linkID, _ := ctx.Value(LinkIDContextKey).(string)

		// Entering is checked against the group's binding and closed state.
		// The group lock is released before the user function runs so that
		// callbacks may call RPCs or close their own group.
		if err := entry.group.enter(linkID); err != nil {
			return nil, err
		}
		defer entry.group.leave()
	}

	var c context.Context = ctx

	return entry.call(append([]interface{}{c}, args...)...)
}

func registerClosure(m *closureManager, fn interface{}) (string, func(), error) {
	cls, err := createClosure(fn)
	if err != nil {
		return "", func() {}, err
	}

	closureID := uuid.New().String()

	m.closuresLock.Lock()
	m.closures[closureID] = &closureEntry{call: cls}
	m.closuresLock.Unlock()

	return closureID, func() {
		m.closuresLock.Lock()
		delete(m.closures, closureID)
		m.closuresLock.Unlock()
	}, nil
}

// registerGroupEntry makes a CallbackGroup function callable through
// CallClosure. The ID is stable for the lifetime of the group, so the entry
// stays resolvable after the group has closed and can report
// ErrCallbackGroupClosed instead of a missing method.
func registerGroupEntry(m *closureManager, group *CallbackGroup, entry *callbackEntry) error {
	if entry == nil {
		return ErrCallbackNotRegistered
	}

	m.closuresLock.Lock()
	_, exists := m.closures[entry.id]
	m.closuresLock.Unlock()

	if exists {
		return nil
	}

	cls, err := createClosure(entry.fn.Interface())
	if err != nil {
		return err
	}

	m.closuresLock.Lock()
	if _, exists := m.closures[entry.id]; !exists {
		m.closures[entry.id] = &closureEntry{call: cls, group: group}
	}
	m.closuresLock.Unlock()

	return nil
}

// unbindGroup stops tracking group once it is closed so that the group and
// the manager do not keep each other alive.
func (m *closureManager) unbindGroup(group *CallbackGroup) {
	m.closuresLock.Lock()
	delete(m.groups, group)
	m.closuresLock.Unlock()
}

// bindGroup records that group is bound to linkID through this manager's link
// so that the group can be sealed when the link goes away.
func (m *closureManager) bindGroup(group *CallbackGroup, linkID string) {
	m.closuresLock.Lock()
	if _, ok := m.closedLinks[linkID]; ok {
		m.closuresLock.Unlock()

		group.seal()

		return
	}

	m.groups[group] = linkID
	m.closuresLock.Unlock()
}

// sealLink irreversibly closes every callback group bound to linkID. Callbacks
// that already entered are still allowed to return.
func (m *closureManager) sealLink(linkID string) {
	m.closuresLock.Lock()
	m.closedLinks[linkID] = true

	groups := make([]*CallbackGroup, 0, len(m.groups))
	for group, boundLinkID := range m.groups {
		if boundLinkID == linkID {
			groups = append(groups, group)
			delete(m.groups, group)
		}
	}
	m.closuresLock.Unlock()

	for _, group := range groups {
		group.seal()
	}
}
