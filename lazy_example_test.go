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

package dig_test

import (
	"errors"
	"fmt"

	"go.uber.org/dig"
)

// exampleA lazily depends on exampleB: the handle is injected, exampleB is
// not constructed until the handle is called.
type exampleA struct {
	GetB func() (*exampleB, error)
}

type exampleB struct{ Label string }

type exampleAIn struct {
	dig.In
	GetB func() (*exampleB, error) `lazy:"true"`
}

// Example_lazyDependency shows that calling the lazy handle while the owning
// constructor is still running reports a dynamic cycle, whereas calling it
// once construction finished resolves the dependency normally.
func Example_lazyDependency() {
	c := dig.New()

	_ = c.Provide(func(in exampleAIn) *exampleA {
		// Calling the handle before this constructor returns would need B,
		// which in turn needs the A still under construction.
		if _, err := in.GetB(); err != nil {
			var lce *dig.LazyCycleError
			if errors.As(err, &lce) {
				fmt.Println("early call: lazy dependency cycle detected")
				fmt.Println("cycle recognized by dig.IsCycleDetected:", dig.IsCycleDetected(err))
			}
		}
		return &exampleA{GetB: in.GetB}
	})
	_ = c.Provide(func(a *exampleA) *exampleB {
		return &exampleB{Label: "B built after A"}
	})

	var a *exampleA
	if err := c.Invoke(func(got *exampleA) { a = got }); err != nil {
		panic(err)
	}

	// After A is fully constructed the same handle resolves B through the
	// ordinary cached resolution path.
	b, err := a.GetB()
	if err != nil {
		panic(err)
	}
	fmt.Println("later call:", b.Label)

	// Output:
	// early call: lazy dependency cycle detected
	// cycle recognized by dig.IsCycleDetected: true
	// later call: B built after A
}

// exampleConfig is a named value provided at both the root and a child scope.
type exampleConfig struct{ Source string }

type exampleServiceIn struct {
	dig.In
	Config func() (*exampleConfig, error) `name:"env" lazy:"true"`
}

type exampleRootService struct {
	GetCfg func() (*exampleConfig, error)
}
type exampleChildService struct {
	GetCfg func() (*exampleConfig, error)
}

// exampleSetting is an unnamed value used to demonstrate decoration.
type exampleSetting struct{ Value int }

type exampleSettingIn struct {
	dig.In
	Setting func() (*exampleSetting, error) `lazy:"true"`
}

// Example_lazyDependency_scopeOwnership shows which scope a lazy handle is
// bound to: a constructor provided at the root keeps resolving through the
// root even when it is first requested from a child, while a constructor
// provided by the child captures the child. A child decorator is observed
// on every handle evaluation without affecting the root.
func Example_lazyDependency_scopeOwnership() {
	root := dig.New()
	_ = root.Provide(func() *exampleConfig {
		return &exampleConfig{Source: "root config"}
	}, dig.Name("env"))
	_ = root.Provide(func() *exampleSetting {
		return &exampleSetting{Value: 1}
	})

	// Root-provided service: its lazy field follows the constructor's
	// original scope and binds the root.
	_ = root.Provide(func(in exampleServiceIn) *exampleRootService {
		return &exampleRootService{GetCfg: in.Config}
	})

	child := root.Scope("request")
	_ = child.Provide(func() *exampleConfig {
		return &exampleConfig{Source: "child config"}
	}, dig.Name("env"))

	// Child-provided service: its lazy field captures the child scope.
	_ = child.Provide(func(in exampleServiceIn) *exampleChildService {
		return &exampleChildService{GetCfg: in.Config}
	})

	var rootSvc *exampleRootService
	var childSvc *exampleChildService
	if err := child.Invoke(func(r *exampleRootService, cs *exampleChildService) {
		rootSvc, childSvc = r, cs
	}); err != nil {
		panic(err)
	}

	rootCfg, err := rootSvc.GetCfg()
	if err != nil {
		panic(err)
	}
	childCfg, err := childSvc.GetCfg()
	if err != nil {
		panic(err)
	}
	fmt.Printf("root service sees %q\n", rootCfg.Source)
	fmt.Printf("child service sees %q\n", childCfg.Source)

	// A child decorator runs each time the handle evaluates, and leaves the
	// root untouched.
	_ = child.Decorate(func(s *exampleSetting) *exampleSetting {
		return &exampleSetting{Value: s.Value + 10}
	})
	var childSettingHandle func() (*exampleSetting, error)
	var rootSettingHandle func() (*exampleSetting, error)
	if err := child.Invoke(func(in exampleSettingIn) {
		childSettingHandle = in.Setting
	}); err != nil {
		panic(err)
	}
	if err := root.Invoke(func(in exampleSettingIn) {
		rootSettingHandle = in.Setting
	}); err != nil {
		panic(err)
	}
	childSetting, err := childSettingHandle()
	if err != nil {
		panic(err)
	}
	rootSetting, err := rootSettingHandle()
	if err != nil {
		panic(err)
	}
	fmt.Printf("child handle after Decorate: %d\n", childSetting.Value)
	fmt.Printf("root handle after Decorate: %d\n", rootSetting.Value)

	// Output:
	// root service sees "root config"
	// child service sees "child config"
	// child handle after Decorate: 11
	// root handle after Decorate: 1
}
