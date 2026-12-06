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

package dig_test

import (
	"errors"
	"fmt"
	"reflect"
	"strings"

	"go.uber.org/dig"
)

// leTypeName renders a reflect.Type without its package qualifier so example
// output stays stable across module paths.
func leTypeName(t reflect.Type) string {
	s := t.String()
	star := strings.HasPrefix(s, "*")
	if i := strings.LastIndex(s, "."); i >= 0 {
		s = s[i+1:]
	}
	if star && !strings.HasPrefix(s, "*") {
		return "*" + s
	}
	return s
}

type leB struct{ Name string }
type leA struct {
	LazyB func() (*leB, error)
}

// ExampleIn_lazy shows that a lazy:"true" field on a dig.In struct receives a
// handle without constructing the target, and that calling the handle after
// the owner has been constructed resolves the target through Dig's normal
// cache (the constructor runs at most once).
func ExampleIn_lazy() {
	c := dig.New()
	ctorCalls := 0

	if err := c.Provide(func() *leB {
		ctorCalls++
		return &leB{Name: "database"}
	}); err != nil {
		fmt.Println("provide B:", err)
		return
	}
	if err := c.Provide(func(in struct {
		dig.In
		B func() (*leB, error) `lazy:"true"`
	}) *leA {
		return &leA{LazyB: in.B}
	}); err != nil {
		fmt.Println("provide A:", err)
		return
	}

	var a *leA
	if err := c.Invoke(func(x *leA) { a = x }); err != nil {
		fmt.Println("invoke A:", err)
		return
	}

	b1, err := a.LazyB()
	fmt.Printf("first call: b=%s err=%v ctorCalls=%d\n", b1.Name, err, ctorCalls)

	b2, err := a.LazyB()
	fmt.Printf("second call: sameInstance=%v err=%v ctorCalls=%d\n", b1 == b2, err, ctorCalls)

	// Output:
	// first call: b=database err=<nil> ctorCalls=1
	// second call: sameInstance=true err=<nil> ctorCalls=1
}

type leCycleA struct {
	B func() (*leCycleB, error)
}
type leCycleB struct {
	A *leCycleA
}

// ExampleLazyCycleError shows the dynamic cycle: A owns a lazy B while B
// strongly depends on A. Registering the graph is allowed because the lazy
// edge is weak for static cycle detection, but calling the handle while A is
// still being constructed returns a *dig.LazyCycleError with the evaluation
// path, and dig.IsCycleDetected recognizes it.
func ExampleLazyCycleError() {
	c := dig.New()

	if err := c.Provide(func(a *leCycleA) *leCycleB {
		return &leCycleB{A: a}
	}); err != nil {
		fmt.Println("provide B:", err)
		return
	}
	if err := c.Provide(func(in struct {
		dig.In
		LB func() (*leCycleB, error) `lazy:"true"`
	}) (*leCycleA, error) {
		// Early evaluation: the handle is called from inside A's own
		// constructor, while A is still on the construction stack.
		if _, err := in.LB(); err != nil {
			return nil, err
		}
		return &leCycleA{}, nil
	}); err != nil {
		fmt.Println("provide A:", err)
		return
	}

	err := c.Invoke(func(a *leCycleA) { _ = a })

	var lazyCycle *dig.LazyCycleError
	if !errors.As(err, &lazyCycle) {
		fmt.Println("expected *dig.LazyCycleError, got:", err)
		return
	}

	fmt.Println("IsCycleDetected:", dig.IsCycleDetected(err))
	for i, step := range lazyCycle.Path {
		fmt.Printf("step %d: lazy=%v target=%s scope=%q\n",
			i+1, step.Lazy, leTypeName(step.Type), step.Scope.Name())
	}

	// Output:
	// IsCycleDetected: true
	// step 1: lazy=false target=*leCycleA scope=""
	// step 2: lazy=true target=*leCycleB scope=""
	// step 3: lazy=false target=*leCycleA scope=""
}

type leCfg struct{ Value string }
type leRootSvc struct {
	C func() (*leCfg, error)
}
type leChildSvc struct {
	C func() (*leCfg, error)
}

// ExampleScope_lazy shows that a lazy handle is bound to the resolution scope
// captured when its parameter was built: a root-provided constructor first
// requested from a child scope keeps resolving the root named config (and
// root/ancestor decorators), while a constructor provided by the child
// captures the child scope and sees the child's named value and decorator.
func ExampleScope_lazy() {
	root := dig.New()

	if err := root.Provide(func() *leCfg {
		return &leCfg{Value: "root-config"}
	}, dig.Name("cfg")); err != nil {
		fmt.Println("root cfg:", err)
		return
	}
	if err := root.Provide(func(in struct {
		dig.In
		C func() (*leCfg, error) `name:"cfg" lazy:"true"`
	}) *leRootSvc {
		return &leRootSvc{C: in.C}
	}); err != nil {
		fmt.Println("root svc:", err)
		return
	}

	child := root.Scope("request")

	if err := child.Provide(func() *leCfg {
		return &leCfg{Value: "child-config"}
	}, dig.Name("cfg")); err != nil {
		fmt.Println("child cfg:", err)
		return
	}
	if err := child.Provide(func(in struct {
		dig.In
		C func() (*leCfg, error) `name:"cfg" lazy:"true"`
	}) *leChildSvc {
		return &leChildSvc{C: in.C}
	}); err != nil {
		fmt.Println("child svc:", err)
		return
	}

	// Decorate the named cfg in the child scope with a dig.Out result so the
	// decorator itself requests the named value.
	if err := child.Decorate(func(in struct {
		dig.In
		C *leCfg `name:"cfg"`
	}) struct {
		dig.Out
		C *leCfg `name:"cfg"`
	} {
		return struct {
			dig.Out
			C *leCfg `name:"cfg"`
		}{C: &leCfg{Value: in.C.Value + "+child-decorated"}}
	}); err != nil {
		fmt.Println("decorate:", err)
		return
	}

	var rootSvc *leRootSvc
	if err := child.Invoke(func(s *leRootSvc) { rootSvc = s }); err != nil {
		fmt.Println("invoke root svc from child:", err)
		return
	}
	rootCfg, err := rootSvc.C()
	fmt.Printf("root-provided handle (requested via child): %s err=%v\n", rootCfg.Value, err)

	var childSvc *leChildSvc
	if err := child.Invoke(func(s *leChildSvc) { childSvc = s }); err != nil {
		fmt.Println("invoke child svc:", err)
		return
	}
	childCfg, err := childSvc.C()
	fmt.Printf("child-provided handle: %s err=%v\n", childCfg.Value, err)

	// Output:
	// root-provided handle (requested via child): root-config err=<nil>
	// child-provided handle: child-config+child-decorated err=<nil>
}
