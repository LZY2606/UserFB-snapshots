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
	"bytes"
	"errors"
	"strings"
	"testing"

	"go.uber.org/dig"
	"go.uber.org/dig/task_support/taskcheck"
)

// --- shared types -----------------------------------------------------------

// Mixed-cycle types: planA lazily depends on planB, planB strongly depends
// on planA. The lazy edge keeps this graph acyclic for static planning.
type planA struct {
	Handle func() (*planB, error)
}

type planB struct {
	A *planA
}

type planAIn struct {
	dig.In
	Handle func() (*planB, error) `lazy:"true"`
}

// Both edges strong: this graph must keep being rejected.
type strongA struct{ B *strongB }
type strongB struct{ A *strongA }

type planDep struct{ Value string }

type planInfoIn struct {
	dig.In
	Dep   func() (*planDep, error) `lazy:"true"`
	Items func() ([]int, error)    `group:"nums" lazy:"true"`
	Plain func() (int, error)      `lazy:"false"`
}

type rsConfig struct{ Who string }
type rsService struct {
	Handle func() (*rsConfig, error)
}
type rsServiceIn struct {
	dig.In
	Config func() (*rsConfig, error) `name:"cfg" lazy:"true"`
}
type rsChildService struct {
	Handle func() (*rsConfig, error)
}

type rsNum struct{ N int }
type rsNumIn struct {
	dig.In
	Num func() (*rsNum, error) `lazy:"true"`
}

type rsMissing struct{ ID int }
type rsMissingIn struct {
	dig.In
	M func() (*rsMissing, error) `lazy:"true"`
}
type rsOptionalIn struct {
	dig.In
	M func() (*rsMissing, error) `lazy:"true" optional:"true"`
}

type rsFlaky struct{ Attempt int }
type rsFlakyIn struct {
	dig.In
	F func() (*rsFlaky, error) `lazy:"true"`
}

type rsGroupIn struct {
	dig.In
	Items func() ([]string, error) `group:"things" lazy:"true"`
}

type rsSoftIn struct {
	dig.In
	Items []string `group:"workers,soft"`
}
type rsSoftConsumer struct{ Items []string }

type rsFuncValue func() (int, error)
type rsFuncIn struct {
	dig.In
	F rsFuncValue
}

// Runtime-cycle types.
type rcA struct {
	Handle func() (*rcB, error)
}
type rcB struct{ A *rcA }
type rcAIn struct {
	dig.In
	Handle func() (*rcB, error) `lazy:"true"`
}

type rcNamedA struct {
	Handle func() (*rcNamedB, error)
}
type rcNamedB struct{ A *rcNamedA }
type rcNamedAIn struct {
	dig.In
	Handle func() (*rcNamedB, error) `name:"b" lazy:"true"`
}

type rcGroupA struct {
	Handle func() ([]*rcGroupItem, error)
}
type rcGroupItem struct{ A *rcGroupA }
type rcGroupAIn struct {
	dig.In
	Handle func() ([]*rcGroupItem, error) `group:"items" lazy:"true"`
}

type rcDecA struct {
	Handle func() (*rcDecB, error)
}
type rcDecB struct{ A *rcDecA }
type rcDecAIn struct {
	dig.In
	Handle func() (*rcDecB, error) `lazy:"true"`
}

type rcPanic struct{ Attempt int }
type rcPanicIn struct {
	dig.In
	P func() (*rcPanic, error) `lazy:"true"`
}

// --- the test ---------------------------------------------------------------

func TestLazyDependencies(t *testing.T) {
	t.Run("planning", func(t *testing.T) {
		taskcheck.Run(t, func(check taskcheck.Check) {
			// A lazy B plus B strong A is a weak edge and must register.
			mixed := dig.New()
			check(mixed.Provide(func(in planAIn) *planA {
				return &planA{Handle: in.Handle}
			}) == nil, "mixed lazy/strong graph must register (A side)")
			check(mixed.Provide(func(a *planA) *planB {
				return &planB{A: a}
			}) == nil, "mixed lazy/strong graph must register (B side)")

			// The same shape with both edges strong stays rejected.
			strong := dig.New()
			check(strong.Provide(func(b *strongB) *strongA {
				return &strongA{B: b}
			}) == nil, "first strong node registers")
			err := strong.Provide(func(a *strongA) *strongB {
				return &strongB{A: a}
			})
			check(err != nil && dig.IsCycleDetected(err),
				"all-strong cycle must still be rejected by static planning")

			// Malformed lazy handle signatures fail parameter validation.
			bad := dig.New()
			type noErrorResult struct {
				dig.In
				F func() int `lazy:"true"`
			}
			check(bad.Provide(func(in noErrorResult) int { return 0 }) != nil,
				"handle without error result must fail Provide")

			type withArgs struct {
				dig.In
				F func(int) (int, error) `lazy:"true"`
			}
			check(bad.Provide(func(in withArgs) int { return 0 }) != nil,
				"handle taking arguments must fail Provide")

			type badBool struct {
				dig.In
				F func() (int, error) `lazy:"maybe"`
			}
			check(bad.Provide(func(in badBool) int { return 0 }) != nil,
				"invalid lazy tag value must fail Provide")

			type inOrOut struct {
				dig.In
				InObj  func() (dig.In, error)  `lazy:"true"`
				OutObj func() (dig.Out, error) `lazy:"true"`
			}
			check(bad.Provide(func(in inOrOut) int { return 0 }) != nil,
				"dig.In/dig.Out objects cannot be lazy targets")

			// Pre-existing illegal tag combinations keep failing.
			type nameAndGroup struct {
				dig.In
				F func() (int, error) `name:"n" group:"g" lazy:"true"`
			}
			check(bad.Provide(func(in nameAndGroup) int { return 0 }) != nil,
				"name + group combination must still be rejected")

			type groupNotSlice struct {
				dig.In
				F func() (int, error) `group:"g" lazy:"true"`
			}
			check(bad.Provide(func(in groupNotSlice) int { return 0 }) != nil,
				"lazy group target must be a slice")

			// The same parameter validation applies to Invoke and Decorate.
			check(bad.Invoke(func(in badBool) {}) != nil,
				"invalid lazy tag value must fail Invoke parameter checks")
			check(bad.Decorate(func(in withArgs) int { return 0 }) != nil,
				"illegal lazy handle signature must fail Decorate parameter checks")

			// FillProvideInfo reports the target T and the Lazy flag.
			infoC := dig.New()
			var info dig.ProvideInfo
			perr := infoC.Provide(func(in planInfoIn) string { return "" },
				dig.FillProvideInfo(&info))
			check(perr == nil && len(info.Inputs) == 3,
				"FillProvideInfo lists every In field")
			var sawLazyTarget, sawLazyGroup, plainEager bool
			for _, in := range info.Inputs {
				switch {
				case in.Lazy && strings.Contains(in.String(), "planDep") &&
					!strings.Contains(in.String(), "func"):
					sawLazyTarget = true
				case in.Lazy && strings.Contains(in.String(), `group = "nums"`):
					sawLazyGroup = true
				case !in.Lazy:
					plainEager = true
				}
			}
			check(sawLazyTarget, "lazy input target must be T, not the handle func")
			check(sawLazyGroup, "lazy group input must be marked lazy")
			check(plainEager, "fields without the lazy tag stay eager in info")

			// Visualize draws lazy edges dashed and leaves normal edges alone.
			vis := dig.New()
			type visEager struct{ Name string }
			type visIn struct {
				dig.In
				Lazy  func() (*planDep, error) `lazy:"true"`
				Eager *visEager
			}
			check(vis.Provide(func() *planDep { return &planDep{Value: "x"} }) == nil,
				"visualize setup: lazy target provider")
			check(vis.Provide(func() *visEager { return &visEager{Name: "e"} }) == nil,
				"visualize setup: eager target provider")
			check(vis.Provide(func(in visIn) string { return "" }) == nil,
				"visualize setup: consumer")
			var dot bytes.Buffer
			check(dig.Visualize(vis, &dot) == nil &&
				strings.Contains(dot.String(), "style=dashed"),
				"lazy edges are rendered dashed in the DOT graph")
			check(strings.Count(dot.String(), "style=dashed") == 1,
				"the eager edge keeps its original solid style")
		})
	})

	t.Run("resolution", func(t *testing.T) {
		taskcheck.Run(t, func(check taskcheck.Check) {
			// The dependency is not constructed until the handle runs.
			c := dig.New()
			depCalls := 0
			check(c.Provide(func() *planDep {
				depCalls++
				return &planDep{Value: "ready"}
			}) == nil, "register target provider")

			var handle func() (*planDep, error)
			type holderIn struct {
				dig.In
				Dep func() (*planDep, error) `lazy:"true"`
			}
			check(c.Invoke(func(in holderIn) { handle = in.Dep }) == nil,
				"injecting the handle never builds the target")
			check(depCalls == 0, "target must stay unbuilt at construction time")

			first, err := handle()
			check(err == nil && first != nil && first.Value == "ready",
				"first handle evaluation builds the target")
			second, err := handle()
			check(err == nil && second == first && depCalls == 1,
				"later evaluations reuse Dig's cached instance, not a private cache")

			// Named lazy values resolve the named target.
			named := dig.New()
			check(named.Provide(func() *rsConfig { return &rsConfig{Who: "named"} },
				dig.Name("cfg")) == nil, "register named config")
			var namedHandle func() (*rsConfig, error)
			check(named.Invoke(func(in rsServiceIn) { namedHandle = in.Config }) == nil,
				"named lazy handle injects")
			cfg, err := namedHandle()
			check(err == nil && cfg.Who == "named", "handle resolves the named T")

			// Groups: empty, populated and cached.
			groupC := dig.New()
			var groupHandle func() ([]string, error)
			check(groupC.Invoke(func(in rsGroupIn) { groupHandle = in.Items }) == nil,
				"group handle injects without any members")
			empty, err := groupHandle()
			check(err == nil && empty != nil && len(empty) == 0,
				"empty group returns a non-nil empty slice and nil error")

			workerCalls := 0
			groupC.Provide(func() string { workerCalls++; return "a" }, dig.Group("things"))
			groupC.Provide(func() string { workerCalls++; return "b" }, dig.Group("things"))
			members, err := groupHandle()
			seen := map[string]bool{}
			for _, m := range members {
				seen[m] = true
			}
			check(err == nil && len(members) == 2 && seen["a"] && seen["b"],
				"group handle evaluates all providers")
			again, err := groupHandle()
			check(err == nil && len(again) == 2 && workerCalls == 2,
				"group providers run at most once across handle calls")

			// Soft groups only observe already-constructed members.
			softC := dig.New()
			softBuilt := 0
			softC.Provide(func() string { softBuilt++; return "worker" },
				dig.Group("workers"))
			check(softC.Provide(func(in rsSoftIn) *rsSoftConsumer {
				return &rsSoftConsumer{Items: in.Items}
			}) == nil, "register soft group consumer")
			var consumer *rsSoftConsumer
			check(softC.Invoke(func(c *rsSoftConsumer) { consumer = c }) == nil &&
				len(consumer.Items) == 0 && softBuilt == 0,
				"soft group must not actively construct providers")

			// Soft rules are preserved for lazy group handles too.
			softLazyC := dig.New()
			softLazyBuilt := 0
			softLazyC.Provide(func() string { softLazyBuilt++; return "late" },
				dig.Group("lazyworkers"))
			type softLazyConsumer struct{ H func() ([]string, error) }
			type softLazyConsumerIn struct {
				dig.In
				Items func() ([]string, error) `group:"lazyworkers,soft" lazy:"true"`
			}
			check(softLazyC.Provide(func(in softLazyConsumerIn) *softLazyConsumer {
				return &softLazyConsumer{H: in.Items}
			}) == nil, "register soft lazy group consumer")
			var softLazySvc *softLazyConsumer
			check(softLazyC.Invoke(func(s *softLazyConsumer) { softLazySvc = s }) == nil,
				"soft lazy group consumer constructs without group members")
			softLazyMembers, err := softLazySvc.H()
			check(err == nil && len(softLazyMembers) == 0 && softLazyBuilt == 0,
				"the soft lazy handle observes no member and builds nothing")
			// Once the provider is constructed through another request, the
			// handle observes the committed member on the next evaluation.
			var direct []string
			type directGroupIn struct {
				dig.In
				Items []string `group:"lazyworkers"`
			}
			check(softLazyC.Invoke(func(in directGroupIn) { direct = in.Items }) == nil &&
				len(direct) == 1 && softLazyBuilt == 1,
				"a strong group request constructs the provider once")
			observed, err := softLazySvc.H()
			check(err == nil && len(observed) == 1 && observed[0] == "late",
				"the soft lazy handle later observes the already-built member")

			// Optional missing target: zero T, nil error. Non-optional:
			// zero T plus the recognizable missing-dependency error.
			optC := dig.New()
			var optIn rsOptionalIn
			check(optC.Invoke(func(in rsOptionalIn) { optIn = in }) == nil,
				"optional lazy handle injects with no provider")
			optVal, optErr := optIn.M()
			check(optVal == nil && optErr == nil,
				"optional missing lazy target returns zero T, nil")

			missC := dig.New()
			var missIn rsMissingIn
			check(missC.Invoke(func(in rsMissingIn) { missIn = in }) == nil,
				"required lazy handle injects even while the target is absent")
			missVal, missErr := missIn.M()
			check(missVal == nil && missErr != nil &&
				strings.Contains(missErr.Error(), "missing type"),
				"required missing lazy target returns zero T and the missing dependency error")

			// Late registration becomes visible on the next evaluation.
			check(missC.Provide(func() *rsMissing { return &rsMissing{ID: 7} }) == nil,
				"register the previously missing target later")
			late, err := missIn.M()
			check(err == nil && late.ID == 7,
				"the bound scope is not frozen: later Provide calls are found")

			// Failures are retryable instead of being cached forever.
			flakyC := dig.New()
			flakyAttempt := 0
			flakyC.Provide(func() (*rsFlaky, error) {
				flakyAttempt++
				if flakyAttempt == 1 {
					return nil, errors.New("transient startup failure")
				}
				return &rsFlaky{Attempt: flakyAttempt}, nil
			})
			var flakyIn rsFlakyIn
			check(flakyC.Invoke(func(in rsFlakyIn) { flakyIn = in }) == nil,
				"flaky target handle injects")
			_, failErr := flakyIn.F()
			check(failErr != nil && strings.Contains(failErr.Error(),
				"transient startup failure"), "first evaluation surfaces the constructor error")
			recovered, err := flakyIn.F()
			check(err == nil && recovered.Attempt == 2 && flakyAttempt == 2,
				"the handle retries through normal resolution after a failure")

			// Root/child ownership: root constructors keep binding the root
			// scope even when first requested from a child scope.
			root := dig.New()
			check(root.Provide(func() *rsConfig { return &rsConfig{Who: "root"} },
				dig.Name("cfg")) == nil, "root named config")
			check(root.Provide(func(in rsServiceIn) *rsService {
				return &rsService{Handle: in.Config}
			}) == nil, "root service with lazy handle")
			child := root.Scope("request")
			check(child.Provide(func() *rsConfig { return &rsConfig{Who: "child"} },
				dig.Name("cfg")) == nil, "child named config override")
			var svc *rsService
			check(child.Invoke(func(s *rsService) { svc = s }) == nil,
				"child requests the root-provided service")
			rootCfg, err := svc.Handle()
			check(err == nil && rootCfg.Who == "root",
				"root constructor lazy field follows OrigScope and binds the root")
			check(child.Provide(func(in rsServiceIn) *rsChildService {
				return &rsChildService{Handle: in.Config}
			}) == nil, "child-provided service with lazy handle")
			var childSvc *rsChildService
			check(child.Invoke(func(s *rsChildService) { childSvc = s }) == nil,
				"child requests its own service")
			childCfg, err := childSvc.Handle()
			check(err == nil && childCfg.Who == "child",
				"child constructor lazy field captures the child scope")

			// Decorators are applied on every handle evaluation.
			check(root.Provide(func() *rsNum { return &rsNum{N: 1} }) == nil,
				"register plain number")
			check(child.Decorate(func(n *rsNum) *rsNum { return &rsNum{N: n.N + 10} }) == nil,
				"child decorates the number")
			var numHandle func() (*rsNum, error)
			check(child.Invoke(func(in rsNumIn) { numHandle = in.Num }) == nil,
				"lazy number handle injects in child")
			decorated, err := numHandle()
			check(err == nil && decorated.N == 11,
				"handle evaluation passes through the child decorator")
			var plain *rsNum
			check(root.Invoke(func(n *rsNum) { plain = n }) == nil && plain.N == 1,
				"the root scope stays unaffected by the child decorator")

			// Regression: a function type without the lazy tag is still a
			// normal dependency key.
			fnC := dig.New()
			check(fnC.Provide(func() rsFuncValue {
				return func() (int, error) { return 7, nil }
			}) == nil, "provide a plain function-typed value")
			var fnIn rsFuncIn
			check(fnC.Invoke(func(in rsFuncIn) { fnIn = in }) == nil,
				"plain function dependency is injected as before")
			n, err := fnIn.F()
			check(err == nil && n == 7, "plain function dependency still behaves as a value")
		})
	})

	t.Run("runtime_cycle", func(t *testing.T) {
		taskcheck.Run(t, func(check taskcheck.Check) {
			// Calling the handle while A is still constructing, with B
			// depending on A, must report a LazyCycleError instead of
			// recursing forever.
			c := dig.New()
			var earlyErr error
			check(c.Provide(func(in rcAIn) *rcA {
				_, earlyErr = in.Handle() // probe while A is on the stack
				return &rcA{Handle: in.Handle}
			}) == nil, "register A with the lazy edge")
			check(c.Provide(func(a *rcA) *rcB { return &rcB{A: a} }) == nil,
				"register B with the strong back-edge")
			var a *rcA
			check(c.Invoke(func(got *rcA) { a = got }) == nil,
				"A itself still constructs after the early probe failed")
			var lce *dig.LazyCycleError
			check(errors.As(earlyErr, &lce),
				"early handle evaluation returns *dig.LazyCycleError")
			check(earlyErr != nil && dig.IsCycleDetected(earlyErr),
				"the lazy cycle is recognized by dig.IsCycleDetected")
			check(len(lce.Path) >= 2 &&
				lce.Path[0].Func != nil &&
				lce.Path[0].Func == lce.Path[len(lce.Path)-1].Func,
				"the path closes on the same constructor identity")
			check(lce.Path[0].Type != nil && lce.Path[0].Type.String() != "",
				"path entries carry the dependency type")

			// Once construction finished, the handle works: no stale frames.
			b, err := a.Handle()
			check(err == nil && b.A == a,
				"after A completes, the same handle resolves B normally")

			// A second, fully valid invocation must not see the old cycle.
			var again *rcB
			check(c.Invoke(func(got *rcB) { again = got }) == nil && again == b,
				"inflight stack is reset between top-level invocations")

			// Named dependency: the path carries the name.
			namedC := dig.New()
			var namedEarly error
			namedC.Provide(func(in rcNamedAIn) *rcNamedA {
				_, namedEarly = in.Handle()
				return &rcNamedA{Handle: in.Handle}
			})
			namedC.Provide(func(a *rcNamedA) *rcNamedB { return &rcNamedB{A: a} },
				dig.Name("b"))
			check(namedC.Invoke(func(a *rcNamedA) {}) == nil,
				"named lazy graph constructs")
			var namedLCE *dig.LazyCycleError
			check(errors.As(namedEarly, &namedLCE),
				"named lazy back-edge produces a LazyCycleError")
			hasName := false
			for _, e := range namedLCE.Path {
				if e.Name == "b" {
					hasName = true
				}
			}
			check(hasName, "the named path entry keeps its name")

			// Group dependency: the path carries the group key.
			groupC := dig.New()
			var groupEarly error
			groupC.Provide(func(in rcGroupAIn) *rcGroupA {
				_, groupEarly = in.Handle()
				return &rcGroupA{Handle: in.Handle}
			})
			groupC.Provide(func(a *rcGroupA) *rcGroupItem { return &rcGroupItem{A: a} },
				dig.Group("items"))
			check(groupC.Invoke(func(a *rcGroupA) {}) == nil,
				"group lazy graph constructs")
			var groupLCE *dig.LazyCycleError
			check(errors.As(groupEarly, &groupLCE),
				"group lazy back-edge produces a LazyCycleError")
			hasGroup := false
			for _, e := range groupLCE.Path {
				if e.Group == "items" {
					hasGroup = true
				}
			}
			check(hasGroup, "the path entry keeps the value group name")

			// The decorator path is guarded by the same inflight stack.
			decC := dig.New()
			var decEarly error
			decC.Provide(func(in rcDecAIn) *rcDecA {
				_, decEarly = in.Handle()
				return &rcDecA{Handle: in.Handle}
			})
			decC.Provide(func(a *rcDecA) *rcDecB { return &rcDecB{A: a} })
			check(decC.Decorate(func(a *rcDecA) *rcDecB {
				return &rcDecB{A: a}
			}) == nil, "decorate the lazily reachable type")
			var decA *rcDecA
			check(decC.Invoke(func(got *rcDecA) { decA = got }) == nil,
				"decoration runs despite the early lazy re-entry")
			var decLCE *dig.LazyCycleError
			check(errors.As(decEarly, &decLCE),
				"re-entering a running decorator reports a LazyCycleError")
			decB, err := decA.Handle()
			check(err == nil && decB.A == decA,
				"decorator frames are popped before the next evaluation")

			// Recovered panics must reset the stack as well, and the next
			// valid attempt must not be mistaken for a cycle.
			panicC := dig.New(dig.RecoverFromPanics())
			panicAttempt := 0
			panicC.Provide(func() *rcPanic {
				panicAttempt++
				if panicAttempt == 1 {
					panic("kaboom")
				}
				return &rcPanic{Attempt: panicAttempt}
			})
			var panicIn rcPanicIn
			check(panicC.Invoke(func(in rcPanicIn) { panicIn = in }) == nil,
				"panic target handle injects")
			_, panicErr := panicIn.P()
			var pe dig.PanicError
			check(errors.As(panicErr, &pe) && pe.Panic == "kaboom",
				"the first evaluation surfaces the converted PanicError")
			recovered, err := panicIn.P()
			check(err == nil && recovered.Attempt == 2,
				"after the recovered panic the handle retries with a clean stack")

			// The path records the scope that owns each constructor. A pair
			// provided to a child scope reports the child's name.
			childC := dig.New().Scope("request")
			var childEarly error
			check(childC.Provide(func(in rcAIn) *rcA {
				_, childEarly = in.Handle()
				return &rcA{Handle: in.Handle}
			}) == nil, "child registers A with the lazy edge")
			check(childC.Provide(func(a *rcA) *rcB { return &rcB{A: a} }) == nil,
				"child registers B with the strong back-edge")
			check(childC.Invoke(func(a *rcA) {}) == nil,
				"child constructs A after the early probe")
			var childLCE *dig.LazyCycleError
			check(errors.As(childEarly, &childLCE),
				"child-scope re-entry produces a LazyCycleError")
			allChildScope := len(childLCE.Path) > 0
			for _, e := range childLCE.Path {
				if e.Scope != "request" {
					allChildScope = false
				}
			}
			check(allChildScope, "every path entry names the owning scope")
		})
	})
}
