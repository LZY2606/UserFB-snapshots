// Copyright (c) 2025 Uber Technologies, Inc.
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
	"strings"

	"go.uber.org/dig/internal/dot"
)

// LazyCyclePathEntry is one step on the evaluation path that led to a
// [LazyCycleError]. Steps are recorded in actual evaluation order.
type LazyCyclePathEntry struct {
	// Type is the dependency target of this step: T for a lazy single
	// handle func() (T, error), or the group element type T for a lazy
	// group handle func() ([]T, error).
	Type reflect.Type

	// Name is the named value requested by this step, if any.
	Name string

	// Group is the value group requested by this step, if any.
	Group string

	// Scope is the resolution scope from which this step started. For a
	// handle injected into a provided constructor this is the constructor's
	// original scope (OrigScope), even when that constructor was first
	// requested from a child scope.
	Scope *Scope

	// Lazy reports whether this step traversed a lazy (weak) edge, i.e. a
	// call of an injected lazy handle.
	Lazy bool
}

// Target renders the dependency key of this entry using Dig's usual key
// formatting, e.g. "*pkg.T[name=\"x\"]" or "pkg.T[group=\"g\"]".
func (e LazyCyclePathEntry) Target() string {
	return key{t: e.Type, name: e.Name, group: e.Group}.String()
}

// LazyCycleError is returned when a lazy dependency handle is evaluated while
// the target graph is already being constructed and the evaluation re-enters
// a construction identity (a provided constructor or decorator) that is
// still on the construction stack.
//
// Such a cycle cannot be seen by static cycle detection because lazy edges
// are weak: constructing the owner only creates the handle and does not build
// the target. The cycle is therefore reported at the moment the handle is
// called early, with Path describing the evaluation order that closed the
// cycle at the same construction identity.
//
// Use [errors.As] to match this error and [IsCycleDetected] to recognize both
// static and lazy cycles.
type LazyCycleError struct {
	// Path is the ordered chain of dependency steps leading back to the
	// construction identity that was already in progress. The first and
	// last steps refer to the same closing construction identity.
	Path []LazyCyclePathEntry

	// Scope is the root scope of the scope tree in which the cycle was
	// detected.
	Scope *Scope
}

// Error implements error.
func (e *LazyCycleError) Error() string {
	var b strings.Builder
	scopeName := ""
	if e.Scope != nil {
		scopeName = e.Scope.Name()
	}
	fmt.Fprintf(&b, "lazy dependency cycle detected")
	if scopeName != "" {
		fmt.Fprintf(&b, " in scope %q", scopeName)
	}
	b.WriteString(":\n")
	for i, step := range e.Path {
		fmt.Fprintf(&b, "\t%d. ", i+1)
		if step.Lazy {
			b.WriteString("lazy handle -> ")
		} else {
			b.WriteString("dependency -> ")
		}
		b.WriteString(step.Target())
		if step.Scope != nil && step.Scope.Name() != "" {
			fmt.Fprintf(&b, " [scope %q]", step.Scope.Name())
		}
		b.WriteByte('\n')
	}
	b.WriteString("\tThe path closes at a constructor or decorator that is already being constructed.")
	return b.String()
}

// lazyParamKind distinguishes lazy single handles from lazy group handles.
type lazyParamKind int

const (
	lazySingleParam lazyParamKind = iota
	lazyGroupParam
)

// paramLazy is a dig.In field tagged with `lazy:"true"`.
//
// Unlike paramSingle/paramGroupedSlice, its Build does not resolve the target
// and does not construct anything: it returns a handle of the declared field
// function type. The handle captures the containerStore (resolution scope)
// passed to Build, which is the scope the owning constructor's arguments are
// built against (the constructor's OrigScope for provided constructors).
// Every call of the handle re-runs the normal parameter resolution for the
// captured scope and key, so cache, decorator, late registration and retry
// behavior are exactly those of an ordinary dependency.
type paramLazy struct {
	kind lazyParamKind

	// ft is the declared handle type, exactly the struct field type:
	// func() (T, error) or func() ([]T, error).
	ft reflect.Type

	// target is the dependency target type reported to diagnostics:
	// T for singles; the group element type for groups.
	target reflect.Type

	// Name is the named target for lazy single fields.
	name string

	// Optional follows the ordinary optional dependency rules.
	optional bool

	// Group is the value group name for lazy group fields.
	group string

	// Soft preserves the soft group rule: members are only observed, never
	// actively constructed by the group resolution.
	soft bool

	// single resolves lazy single targets through the normal paramSingle
	// logic (without its trail instrumentation).
	single paramSingle

	// grouped resolves lazy group targets through the normal
	// paramGroupedSlice logic (without its trail instrumentation).
	grouped paramGroupedSlice
}

var _ param = paramLazy{}

// DotParam returns the dot parameter(s) for this lazy field. The reported node
// type is the actual target (T or []T), never the handle function type, and
// Lazy is set so visualization and ProvideInfo can mark the weak edge.
func (l paramLazy) DotParam() []*dot.Param {
	p := &dot.Param{Lazy: true}
	if l.kind == lazyGroupParam {
		p.Node = &dot.Node{Type: l.grouped.Type, Group: l.group}
	} else {
		p.Node = &dot.Node{Type: l.target, Name: l.name}
		p.Optional = l.optional
	}
	return []*dot.Param{p}
}

func (l paramLazy) String() string {
	if l.kind == lazyGroupParam {
		return fmt.Sprintf("%v[group=%q, lazy]", l.grouped.Type.Elem(), l.group)
	}

	toks := []string{"lazy"}
	if l.optional {
		toks = append(toks, "optional")
	}
	if l.name != "" {
		toks = append(toks, fmt.Sprintf("name=%q", l.name))
	}
	return fmt.Sprintf("%v[%s]", l.target, strings.Join(toks, ", "))
}

// Build creates the lazy handle. It never resolves the target.
func (l paramLazy) Build(c containerStore) (reflect.Value, error) {
	captured := c
	handleType := l.ft

	handle := reflect.MakeFunc(handleType, func([]reflect.Value) []reflect.Value {
		v, err := l.evaluate(captured)

		out0 := v
		if !out0.IsValid() || (out0.Type() != handleType.Out(0) &&
			!out0.Type().AssignableTo(handleType.Out(0))) {
			if out0.IsValid() && out0.Type().ConvertibleTo(handleType.Out(0)) {
				out0 = out0.Convert(handleType.Out(0))
			} else {
				out0 = reflect.Zero(handleType.Out(0))
			}
		}

		if err != nil {
			return []reflect.Value{out0, reflect.ValueOf(err)}
		}
		return []reflect.Value{out0, reflect.Zero(_errType)}
	})

	return handle, nil
}

// evaluate resolves the lazy target once, re-entering the normal Dig
// resolution path for the captured scope. A lazy trail step is recorded so
// that a dynamic cycle can report the actual evaluation order.
func (l paramLazy) evaluate(c containerStore) (reflect.Value, error) {
	rt := lazyRuntimeFromStore(c)
	sc := scopeFromStore(c)

	var k key
	if l.kind == lazyGroupParam {
		k = key{t: l.grouped.Type.Elem(), group: l.group}
	} else {
		k = key{t: l.target, name: l.name}
	}
	pop := rt.pushStep(k, sc, true)
	defer pop()

	switch l.kind {
	case lazyGroupParam:
		return l.grouped.build(c)
	default:
		return l.single.build(c)
	}
}

// newParamLazyField validates a `lazy:"true"` In field and builds its param.
//
// The field type must be a zero-argument function returning exactly two
// values, the first being the ordinary target T (or a []T slice for groups)
// and the second being the error interface. All pre-existing tag combination
// rules (name+group, optional+group, flatten on consume, invalid group
// options) are enforced unchanged.
func newParamLazyField(f reflect.StructField) (paramLazy, error) {
	lp := paramLazy{ft: f.Type}

	if f.Type.Kind() != reflect.Func {
		return lp, newErrInvalidInput(fmt.Sprintf(
			"lazy field %q must be a function with no arguments returning (T, error), got %v",
			f.Name, f.Type), nil)
	}
	if f.Type.NumIn() != 0 {
		return lp, newErrInvalidInput(fmt.Sprintf(
			"lazy field %q must be a function with no arguments returning (T, error): %v accepts %d input argument(s)",
			f.Name, f.Type, f.Type.NumIn()), nil)
	}
	if f.Type.NumOut() != 2 || f.Type.Out(1) != _errType {
		return lp, newErrInvalidInput(fmt.Sprintf(
			"lazy field %q must have signature func() (T, error): got %v",
			f.Name, f.Type), nil)
	}

	target := f.Type.Out(0)
	lp.target = target

	name := f.Tag.Get(_nameTag)
	groupTag := f.Tag.Get(_groupTag)

	optional, err := isFieldOptional(f)
	if err != nil {
		return lp, err
	}

	if groupTag != "" {
		g, err := parseGroupString(groupTag)
		if err != nil {
			return lp, err
		}

		switch {
		case g.Flatten:
			return lp, newErrInvalidInput(fmt.Sprintf(
				"cannot use flatten in parameter value groups: field %q (%v) specifies flatten",
				f.Name, f.Type), nil)
		case name != "":
			return lp, newErrInvalidInput(fmt.Sprintf(
				"cannot use named values with value groups: name:%q requested with group:%q",
				name, g.Name), nil)
		case optional:
			return lp, newErrInvalidInput("value groups cannot be optional", nil)
		case target.Kind() != reflect.Slice:
			return lp, newErrInvalidInput(fmt.Sprintf(
				"lazy value group field %q (%v) must return a slice []T as its first result",
				f.Name, f.Type), nil)
		}

		lp.kind = lazyGroupParam
		lp.group = g.Name
		lp.soft = g.Soft
		lp.grouped = paramGroupedSlice{
			Group:  g.Name,
			Type:   target,
			Soft:   g.Soft,
			orders: make(map[*Scope]int),
		}
		return lp, nil
	}

	lp.kind = lazySingleParam
	lp.name = name
	lp.optional = optional
	lp.single = paramSingle{
		Name:     name,
		Optional: optional,
		Type:     target,
	}
	return lp, nil
}

// lazyRuntime holds the serial evaluation state needed to detect dynamic lazy
// cycles. Dig's resolution follows the existing serial use convention, so no
// locking is required. The state is owned by the root scope and shared by the
// whole scope tree.
type lazyRuntime struct {
	root *Scope

	// nodes is the stack of constructor/decorator identities currently
	// executing a Call.
	nodes []lazyNodeFrame

	// trail is the stack of active dependency-resolution steps in evaluation
	// order.
	trail []lazyTrailStep
}

type lazyNodeFrame struct {
	// identity is the *constructorNode or *decoratorNode pointer.
	identity any

	// trailStart is the index in trail of the step that led into this node.
	trailStart int

	scope *Scope
}

type lazyTrailStep struct {
	key   key
	scope *Scope
	lazy  bool
}

func newLazyRuntime(root *Scope) *lazyRuntime {
	return &lazyRuntime{root: root}
}

func scopeFromStore(c containerStore) *Scope {
	if s, ok := c.(*Scope); ok {
		return s
	}
	return nil
}

func lazyRuntimeFromStore(c containerStore) *lazyRuntime {
	if s := scopeFromStore(c); s != nil {
		return s.lazyState()
	}
	// Defensive fallback for containerStore implementations outside the
	// Scope tree; all real Dig call sites pass a *Scope.
	return newLazyRuntime(nil)
}

func (rt *lazyRuntime) pushStep(k key, sc *Scope, lazy bool) func() {
	rt.trail = append(rt.trail, lazyTrailStep{key: k, scope: sc, lazy: lazy})
	return func() {
		if n := len(rt.trail); n > 0 {
			rt.trail = rt.trail[:n-1]
		}
	}
}

// enterNode marks a construction identity as active. If the same identity is
// already on the stack, a LazyCycleError describing the closing evaluation
// path is returned and the duplicate frame is not pushed.
func (rt *lazyRuntime) enterNode(identity any, sc *Scope) error {
	for i := range rt.nodes {
		if rt.nodes[i].identity == identity {
			return rt.cycleError(i)
		}
	}
	rt.nodes = append(rt.nodes, lazyNodeFrame{
		identity:   identity,
		trailStart: len(rt.trail) - 1,
		scope:      sc,
	})
	return nil
}

// exitNode removes the top construction frame. It is always called via defer
// so failures and recovered panics reset the marker.
func (rt *lazyRuntime) exitNode() {
	if n := len(rt.nodes); n > 0 {
		rt.nodes = rt.nodes[:n-1]
	}
}

// cycleError builds the dynamic cycle error from the trail segment that led
// to the first activation of the closing identity.
func (rt *lazyRuntime) cycleError(frameIdx int) *LazyCycleError {
	frame := rt.nodes[frameIdx]
	start := frame.trailStart
	if start < 0 || start > len(rt.trail) {
		start = 0
	}

	segment := rt.trail[start:]
	path := make([]LazyCyclePathEntry, 0, len(segment))
	for _, step := range segment {
		path = append(path, LazyCyclePathEntry{
			Type:  step.key.t,
			Name:  step.key.name,
			Group: step.key.group,
			Scope: step.scope,
			Lazy:  step.lazy,
		})
	}

	return &LazyCycleError{Path: path, Scope: rt.root}
}
