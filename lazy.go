// Copyright (c) 2026 Uber Technologies, Inc.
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
	"bytes"
	"fmt"
	"io"
	"reflect"
	"strconv"

	"go.uber.org/dig/internal/digreflect"
)

const _lazyTag = "lazy"

// LazyCycleEntry is a single step in the evaluation path recorded by a
// [LazyCycleError]. Each entry describes one constructor that was entered
// while a lazy dependency handle was being evaluated.
type LazyCycleEntry struct {
	// Type is the dependency type being requested at this step.
	Type reflect.Type

	// Name is the name of the dependency, or empty for unnamed values.
	Name string

	// Group is the value group name of the dependency, or empty when the
	// dependency is not a group.
	Group string

	// Scope is the name of the scope in which the dependency was resolved.
	// The root scope reports the empty string.
	Scope string

	// Func is the constructor that was running at this step. It is nil for
	// synthetic entries such as the closing entry of a closed cycle path.
	Func *digreflect.Func
}

func (e LazyCycleEntry) String() string {
	k := key{t: e.Type, name: e.Name, group: e.Group}
	if e.Func == nil {
		return fmt.Sprintf("%v", k)
	}
	return fmt.Sprintf("%v provided by %v", k, e.Func)
}

// LazyCycleError reports that evaluating a lazy dependency handle re-entered a
// constructor that was still running. Lazy edges are ignored by static graph
// cycle detection, so such a cycle can only be observed at runtime, when a
// handle is called while its owning constructor has not finished yet.
//
// The error supports [errors.As] and is also recognized by [IsCycleDetected].
type LazyCycleError struct {
	// Path lists the constructors in actual evaluation order. The first and
	// last entries close on the same constructor identity.
	Path []LazyCycleEntry

	scope *Scope
	cycle errCycleDetected
}

var _ digError = (*LazyCycleError)(nil)

// Error implements error.
func (e *LazyCycleError) Error() string {
	b := new(bytes.Buffer)
	if e.scope != nil && e.scope.name != "" {
		fmt.Fprintf(b, "[scope %q]\n", e.scope.name)
	}
	b.WriteString("lazy dependency cycle detected")
	for i, entry := range e.Path {
		if i == 0 {
			fmt.Fprintf(b, "\n\t%v", entry)
			continue
		}
		fmt.Fprintf(b, "\n\tdepends on %v", entry)
	}
	return b.String()
}

func (e *LazyCycleError) writeMessage(w io.Writer, _ string) {
	fmt.Fprint(w, e.Error())
}

// Format implements fmt.Formatter.
func (e *LazyCycleError) Format(w fmt.State, c rune) {
	formatError(e, w, c)
}

// Unwrap exposes the cycle as an errCycleDetected so that IsCycleDetected
// recognizes runtime lazy cycles as well.
func (e *LazyCycleError) Unwrap() error {
	return e.cycle
}

// isFieldLazy parses the lazy tag on a dig.In field. An empty tag means the
// field is not lazy. A malformed boolean value is reported as an input error.
func isFieldLazy(f reflect.StructField) (bool, error) {
	tag := f.Tag.Get(_lazyTag)
	if tag == "" {
		return false, nil
	}
	lazy, err := strconv.ParseBool(tag)
	if err != nil {
		return false, newErrInvalidInput(
			fmt.Sprintf("invalid value %q for %q tag on field %v", tag, _lazyTag, f.Name), err)
	}
	return lazy, nil
}
