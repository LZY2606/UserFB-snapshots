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

package dig_test

import (
	"errors"
	"fmt"

	"go.uber.org/dig"
)

// ExampleLazyCycleError shows the intended lifecycle of a lazy handle:
// the handle is injected while A is constructed without building B; calling
// it after A finished constructing builds B normally. Calling the same
// handle early, while A is still on the construction stack and B strongly
// depends on A, closes a dynamic cycle reported as *dig.LazyCycleError.
func ExampleLazyCycleError() {
	// Happy path: A stores the handle and calls it after construction.
	type exB struct{ Name string }
	type exA struct {
		B func() (*exB, error)
	}
	type exAIn struct {
		dig.In
		B func() (*exB, error) `lazy:"true"`
	}

	c := dig.New()
	if err := c.Provide(func() *exB { return &exB{Name: "b-value"} }); err != nil {
		panic(err)
	}
	if err := c.Provide(func(in exAIn) *exA { return &exA{B: in.B} }); err != nil {
		panic(err)
	}

	var a *exA
	if err := c.Invoke(func(x *exA) { a = x }); err != nil {
		panic(err)
	}
	b, err := a.B()
	fmt.Printf("after construction: b=%s err=%v\n", b.Name, err)

	// Early path: A calls the handle from inside its own constructor.
	early := dig.New()
	if err := early.Provide(func(in exAIn) (*exA, error) {
		a := &exA{B: in.B}
		if _, err := in.B(); err != nil {
			return nil, err
		}
		return a, nil
	}); err != nil {
		panic(err)
	}
	if err := early.Provide(func(a *exA) *exB { return &exB{Name: "cyclic"} }); err != nil {
		panic(err)
	}

	invokeErr := early.Invoke(func(*exA) {})
	var lce *dig.LazyCycleError
	asLazy := errors.As(invokeErr, &lce)
	pathSteps := 0
	if lce != nil {
		pathSteps = len(lce.Path)
	}
	fmt.Printf("early cycle: asLazy=%v isCycle=%v pathSteps=%d\n",
		asLazy, dig.IsCycleDetected(invokeErr), pathSteps)

	// Output:
	// after construction: b=b-value err=<nil>
	// early cycle: asLazy=true isCycle=true pathSteps=3
}

// ExampleLazyCycleError_scopeOwnership shows that a lazy handle captures
// the resolution scope that was active when its field was built: a
// constructor provided to the root Container and first requested from a
// child scope still binds the root (original provisioning scope), while a
// constructor provided directly to the child captures the child - including
// child named values and child decorators.
func ExampleLazyCycleError_scopeOwnership() {
	type exCfg struct{ Value string }

	type exRootIn struct {
		dig.In
		Cfg   func() (*exCfg, error) `lazy:"true"`
		Named func() (*exCfg, error) `name:"named" lazy:"true"`
	}
	type exRootSvc struct {
		Cfg   func() (*exCfg, error)
		Named func() (*exCfg, error)
	}
	newRootSvc := func(in exRootIn) *exRootSvc {
		return &exRootSvc{Cfg: in.Cfg, Named: in.Named}
	}

	type exChildIn struct {
		dig.In
		Cfg   func() (*exCfg, error) `lazy:"true"`
		Named func() (*exCfg, error) `name:"named" lazy:"true"`
	}
	type exChildSvc struct {
		Cfg   func() (*exCfg, error)
		Named func() (*exCfg, error)
	}
	newChildSvc := func(in exChildIn) *exChildSvc {
		return &exChildSvc{Cfg: in.Cfg, Named: in.Named}
	}

	root := dig.New()
	if err := root.Provide(func() *exCfg { return &exCfg{Value: "root"} }); err != nil {
		panic(err)
	}
	if err := root.Provide(func() *exCfg { return &exCfg{Value: "root-named"} }, dig.Name("named")); err != nil {
		panic(err)
	}
	if err := root.Provide(newRootSvc); err != nil {
		panic(err)
	}

	child := root.Scope("request")
	if err := child.Provide(func() *exCfg { return &exCfg{Value: "child"} }); err != nil {
		panic(err)
	}
	if err := child.Provide(func() *exCfg { return &exCfg{Value: "child-named"} }, dig.Name("named")); err != nil {
		panic(err)
	}
	// The child decorator only affects resolutions bound to the child.
	if err := child.Decorate(func(c *exCfg) *exCfg {
		return &exCfg{Value: c.Value + "!decorated"}
	}); err != nil {
		panic(err)
	}
	if err := child.Provide(newChildSvc); err != nil {
		panic(err)
	}

	var rs *exRootSvc
	var cs *exChildSvc
	if err := child.Invoke(func(r *exRootSvc, c *exChildSvc) {
		rs = r
		cs = c
	}); err != nil {
		panic(err)
	}

	rootCfg, _ := rs.Cfg()
	rootNamed, _ := rs.Named()
	childCfg, _ := cs.Cfg()
	childNamed, _ := cs.Named()

	fmt.Printf("root handle: cfg=%s named=%s\n", rootCfg.Value, rootNamed.Value)
	fmt.Printf("child handle: cfg=%s named=%s\n", childCfg.Value, childNamed.Value)

	// Output:
	// root handle: cfg=root named=root-named
	// child handle: cfg=child!decorated named=child-named
}
