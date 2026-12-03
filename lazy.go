// Copyright (c) 2024 Uber Technologies, Inc.
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in
// all copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
// THE SOFTWARE.

package dig

import (
	"fmt"
	"reflect"
	"strconv"
	"strings"

	"go.uber.org/dig/internal/digreflect"
	"go.uber.org/dig/internal/dot"
)

// _lazyTag is the struct tag used on dig.In fields to request a lazy
// dependency handle. The field type must be a parameterless function
// returning (T, error), or func() ([]T, error) when combined with group.
const _lazyTag = "lazy"

// LazyCyclePathEntry is one step in the evaluation path carried by a
// [LazyCycleError]. Entries are recorded in actual evaluation order.
type LazyCyclePathEntry struct {
	// Type is the dependency type requested at this step (T, not the
	// handle function type).
	Type reflect.Type

	// Name is the named value requested at this step. It is empty for
	// unnamed dependencies.
	Name string

	// Group is the value group requested at this step. It is empty for
	// non-group dependencies.
	Group string

	// Scope is the scope in which the request was resolved. For a lazy
	// handle this is the scope captured when the handle was created,
	// which follows the original provisioning scope of the enclosing
	// constructor (the OrigScope rule).
	Scope *Scope

	// ScopeName is Scope.Name; it is empty for the root scope.
	ScopeName string

	// Lazy reports whether this step traversed a lazy handle.
	Lazy bool

	// FuncName is the constructor or decorator invoked to satisfy this
	// step, rendered as "pkg.Func (file:line)".
	FuncName string

	// identity is the construction node identity (a *constructorNode
	// or *decoratorNode). Two entries close the cycle when their
	// identities are equal.
	identity any
}

// Key returns the graph key requested at this step.
func (e LazyCyclePathEntry) Key() key {
	return key{t: e.Type, name: e.Name, group: e.Group}
}

// LazyCycleError is returned when a lazy dependency handle is evaluated
// while a constructor or decorator that the handle's target depends on is
// still on the construction stack, closing a cycle through a lazy edge.
//
// Lazy edges are weak edges for static cycle verification: a graph in
// which A holds a lazy B and B strongly depends on A is accepted by
// Provide and A can be constructed. The cycle only exists at evaluation
// time if A calls its B handle before A has finished constructing.
//
// LazyCycleError is returned as *LazyCycleError (use errors.As) and is
// also recognized by [IsCycleDetected], alongside static cycle errors.
type LazyCycleError struct {
	// Path is the evaluation order that produced the cycle. The first
	// and last entries identify the same construction.
	Path []LazyCyclePathEntry
}

var _ error = (*LazyCycleError)(nil)

// Error renders the cycle path in evaluation order, including the
// dependency type, optional name/group and the owning scope per step.
func (e *LazyCycleError) Error() string {
	var b strings.Builder
	b.WriteString("lazy dependency cycle detected while evaluating a lazy handle:\n")
	for i, p := range e.Path {
		if i > 0 {
			b.WriteString("\n\t")
			if p.Lazy {
				b.WriteString("--lazy--> ")
			} else {
				b.WriteString("--> ")
			}
		} else {
			b.WriteString("\t")
		}
		fmt.Fprintf(&b, "%v", p.Key())
		if p.ScopeName != "" {
			fmt.Fprintf(&b, " [scope %q]", p.ScopeName)
		}
		if p.Lazy {
			b.WriteString(" (lazy edge)")
		}
		if p.FuncName != "" {
			fmt.Fprintf(&b, " provided by %s", p.FuncName)
		}
	}
	b.WriteString("\n\tcycle closes at the same construction identity")
	return b.String()
}

// lazyCycleFrame is one active construction on the serial evaluation
// stack.
type lazyCycleFrame struct {
	// node is the construction identity: *constructorNode or
	// *decoratorNode.
	node any

	// entry describes the dependency request that reached this node.
	entry LazyCyclePathEntry
}

// lazyCycleTracker tracks constructions currently active on the serial
// resolution stack. Every Scope in a Container tree shares one tracker so
// that a handle bound to one scope can observe constructions owned by any
// scope in the same container.
//
// Dig's resolution contract is serial; no locking is required.
type lazyCycleTracker struct {
	frames []*lazyCycleFrame
}

func newLazyCycleTracker() *lazyCycleTracker {
	return &lazyCycleTracker{}
}

// runCall invokes fn while recording the construction node reached through
// the dependency request described by k. If node is already active on the
// stack, runCall returns a *LazyCycleError describing the cycle without
// invoking fn. The frame is always popped when fn returns or panics, so a
// failed or panic-converted resolution never leaves stale inflight state.
func (t *lazyCycleTracker) runCall(
	node any,
	k key,
	sc *Scope,
	lazy bool,
	loc *digreflect.Func,
	fn func() error,
) error {
	for i, f := range t.frames {
		if f.node == node {
			return t.cycleError(i, node, k, sc, lazy, loc)
		}
	}

	entry := LazyCyclePathEntry{
		Type:      k.t,
		Name:      k.name,
		Group:     k.group,
		Scope:     sc,
		ScopeName: sc.name,
		Lazy:      lazy,
		FuncName:  formatFuncLocation(loc),
		identity:  node,
	}
	t.frames = append(t.frames, &lazyCycleFrame{node: node, entry: entry})
	defer func() {
		t.frames = t.frames[:len(t.frames)-1]
	}()
	return fn()
}

// cycleError builds the path from the first occurrence of the repeating
// construction through the current stack, followed by the closing request
// that re-entered the same identity.
func (t *lazyCycleTracker) cycleError(
	start int,
	closeNode any,
	k key,
	sc *Scope,
	lazy bool,
	loc *digreflect.Func,
) *LazyCycleError {
	path := make([]LazyCyclePathEntry, 0, len(t.frames)-start+1)
	for _, f := range t.frames[start:] {
		path = append(path, f.entry)
	}
	path = append(path, LazyCyclePathEntry{
		Type:      k.t,
		Name:      k.name,
		Group:     k.group,
		Scope:     sc,
		ScopeName: sc.name,
		Lazy:      lazy,
		FuncName:  formatFuncLocation(loc),
		identity:  closeNode,
	})
	return &LazyCycleError{Path: path}
}

func formatFuncLocation(loc *digreflect.Func) string {
	if loc == nil {
		return ""
	}
	return fmt.Sprint(loc)
}

// nodeLocation returns the source location of a tracked construction node.
func nodeLocation(n any) *digreflect.Func {
	switch n := n.(type) {
	case *constructorNode:
		return n.location
	case *decoratorNode:
		return n.location
	default:
		return nil
	}
}

// trackConstruction wraps a provider or decorator Call with lazy-cycle
// tracking. c is the containerStore (always a *Scope inside dig) whose
// parameter resolution triggered the call; k is the requested dependency
// key and lazy marks whether the request traversed a lazy handle.
func trackConstruction(
	c containerStore,
	node any,
	k key,
	lazy bool,
	loc *digreflect.Func,
	fn func() error,
) error {
	sc, ok := c.(*Scope)
	if !ok {
		// containerStore is an internal interface implemented only by
		// *Scope; keep the original behavior for any other implementation.
		return fn()
	}
	return sc.lazyCycles.runCall(node, k, sc, lazy, loc, fn)
}

// parseLazyTag reads and validates the lazy tag on a struct field.
// It returns lazy=true only for an explicit, parseable "true" value.
// A present but unparseable value is reported as an invalid input error.
func parseLazyTag(f reflect.StructField) (lazy bool, present bool, err error) {
	raw, ok := f.Tag.Lookup(_lazyTag)
	if !ok {
		return false, false, nil
	}
	lazy, err = strconv.ParseBool(raw)
	if err != nil {
		return false, true, newErrInvalidInput(
			fmt.Sprintf("invalid value %q for %q tag on field %v", raw, _lazyTag, f.Name), err)
	}
	return lazy, true, nil
}

// newParamLazyField builds the parameter for a field carrying lazy:"true".
//
// Supported shapes:
//
//	Field func() (T, error)                       // optional name/optional tags
//	Field func() ([]T, error) `group:"g"`           // group, honors ,soft
//
// The returned param injects a handle; the target T (or []T) is only
// resolved when the handle is called.
func newParamLazyField(f reflect.StructField) (param, error) {
	ft := f.Type
	if ft.Kind() != reflect.Func {
		return nil, newErrInvalidInput(fmt.Sprintf(
			"lazy tag on field %q requires a function of the form func() (T, error) or func() ([]T, error), got %v",
			f.Name, ft), nil)
	}
	if ft.NumIn() != 0 {
		return nil, newErrInvalidInput(fmt.Sprintf(
			"lazy dependency function %v must take no parameters", ft), nil)
	}
	if ft.NumOut() != 2 || !isError(ft.Out(1)) {
		return nil, newErrInvalidInput(fmt.Sprintf(
			"lazy dependency function %v must return exactly (T, error)", ft), nil)
	}
	outType := ft.Out(0)

	if groupTag := f.Tag.Get(_groupTag); groupTag != "" {
		g, err := parseGroupString(groupTag)
		if err != nil {
			return nil, err
		}
		name := f.Tag.Get(_nameTag)
		optional, err := isFieldOptional(f)
		if err != nil {
			return nil, err
		}
		switch {
		case outType.Kind() != reflect.Slice:
			return nil, newErrInvalidInput(fmt.Sprintf(
				"value groups may be consumed as slices only: lazy field %q (%v) returns %v but has group tag",
				f.Name, ft, outType), nil)
		case g.Flatten:
			return nil, newErrInvalidInput(fmt.Sprintf(
				"cannot use flatten in parameter value groups: field %q (%v) specifies flatten", f.Name, f.Type), nil)
		case name != "":
			return nil, newErrInvalidInput(fmt.Sprintf(
				"cannot use named values with value groups: name:%q requested with group:%q", name, g.Name), nil)
		case optional:
			return nil, newErrInvalidInput("value groups cannot be optional", nil)
		}

		// Reuse the normal group resolution machinery at handle-call time,
		// but do not register a group graph node or static edge: lazy group
		// edges are weak.
		pg := paramGroupedSlice{
			Group:  g.Name,
			Type:   outType,
			Soft:   g.Soft,
			lazy:   true,
			orders: make(map[*Scope]int),
		}
		return paramLazyGroup{target: pg}, nil
	}

	optional, err := isFieldOptional(f)
	if err != nil {
		return nil, err
	}
	return paramLazySingle{
		Name:     f.Tag.Get(_nameTag),
		Optional: optional,
		Type:     outType,
	}, nil
}

// paramLazySingle is a lazy handle field of type func() (T, error).
//
// Build returns a reflect.Value of the exact declared function type whose
// invocation resolves T through the normal parameter path using the scope
// captured at Build time. T is never constructed during Build.
type paramLazySingle struct {
	Name     string
	Optional bool
	Type     reflect.Type // T
}

var _ param = paramLazySingle{}

func (p paramLazySingle) DotParam() []*dot.Param {
	return []*dot.Param{{
		Node:     &dot.Node{Type: p.Type, Name: p.Name},
		Optional: p.Optional,
		Lazy:     true,
	}}
}

func (p paramLazySingle) String() string {
	toks := []string{"lazy"}
	if p.Optional {
		toks = append(toks, "optional")
	}
	if p.Name != "" {
		toks = append(toks, fmt.Sprintf("name=%q", p.Name))
	}
	return fmt.Sprintf("%v[%s]", p.Type, strings.Join(toks, ", "))
}

func (p paramLazySingle) Build(c containerStore) (reflect.Value, error) {
	// Mark the wrapped target as lazy so cycle-path entries record the
	// weak edge when the handle is evaluated.
	target := paramSingle{
		Name:     p.Name,
		Optional: p.Optional,
		Type:     p.Type,
		lazy:     true,
	}
	handleType := reflect.FuncOf(nil, []reflect.Type{p.Type, _errType}, false)
	handle := reflect.MakeFunc(handleType, func([]reflect.Value) []reflect.Value {
		v, err := target.Build(c)
		if err != nil {
			// Return the zero T together with the original resolution
			// error (e.g. the recognizable missing-dependency error).
			return []reflect.Value{reflect.Zero(p.Type), reflect.ValueOf(err)}
		}
		return []reflect.Value{v, reflect.Zero(_errType)}
	})
	return handle, nil
}

// paramLazyGroup is a lazy handle field of type func() ([]T, error) with a
// group tag. It delegates each invocation to the ordinary value-group
// resolution, preserving soft-group behavior and per-call cache/decorator
// lookups.
type paramLazyGroup struct {
	target paramGroupedSlice
}

var _ param = paramLazyGroup{}

func (p paramLazyGroup) DotParam() []*dot.Param {
	return []*dot.Param{{
		Node: &dot.Node{
			Type:  p.target.Type,
			Group: p.target.Group,
		},
		Lazy: true,
	}}
}

func (p paramLazyGroup) String() string {
	return fmt.Sprintf("lazy %v", p.target.String())
}

func (p paramLazyGroup) Build(c containerStore) (reflect.Value, error) {
	target := p.target
	target.lazy = true
	handleType := reflect.FuncOf(nil, []reflect.Type{target.Type, _errType}, false)
	handle := reflect.MakeFunc(handleType, func([]reflect.Value) []reflect.Value {
		v, err := target.Build(c)
		if err != nil {
			return []reflect.Value{reflect.Zero(target.Type), reflect.ValueOf(err)}
		}
		// Group resolution always returns a slice; guarantee the handle
		// yields a non-nil empty slice when the group has no members.
		if !v.IsValid() || (v.Kind() == reflect.Slice && v.IsNil()) {
			v = reflect.MakeSlice(target.Type, 0, 0)
		}
		return []reflect.Value{v, reflect.Zero(_errType)}
	})
	return handle, nil
}
