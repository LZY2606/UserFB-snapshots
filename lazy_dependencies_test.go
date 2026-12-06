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
	"bytes"
	"errors"
	"fmt"
	"reflect"
	"strings"
	"testing"

	"go.uber.org/dig"
	"go.uber.org/dig/task_support/taskcheck"
)

// ---------------------------------------------------------------------------
// Shared fixture types for TestLazyDependencies.
// ---------------------------------------------------------------------------

type ldPlanB struct{ V string }
type ldPlanA struct{}
type ldPlanPlainA struct{}

type ldMixA struct{ B func() (*ldMixB, error) }
type ldMixB struct{ A *ldMixA }

type ldStrongA struct{}
type ldStrongB struct{}

type ldResItem struct{ ID string }
type ldResSingleIn struct {
	dig.In
	B func() (*ldResItem, error) `lazy:"true"`
}
type ldResHolder struct {
	B func() (*ldResItem, error)
}

type ldMissing struct{ V string }
type ldMissingHolder struct {
	M func() (*ldMissing, error)
}

type ldOpt struct{}
type ldOptHolder struct {
	O func() (*ldOpt, error)
}
type ldOptIn struct {
	dig.In
	O func() (*ldOpt, error) `lazy:"true" optional:"true"`
}

type ldGroupHolder struct {
	W func() ([]string, error)
	E func() ([]string, error)
	S func() ([]string, error)
}

type ldStrongGroupUser struct {
	dig.In
	Items []string `group:"ldsoft"`
}
type ldStrongGroupResult struct {
	Items []string
}

type ldScopeCfg struct{ Value string }
type ldRootSvc struct {
	C func() (*ldScopeCfg, error)
}
type ldChildSvc struct {
	C func() (*ldScopeCfg, error)
}

type ldFlaky struct{ OK bool }
type ldFlakyHolder struct {
	F func() (*ldFlaky, error)
}
type ldFlakyIn struct {
	dig.In
	F func() (*ldFlaky, error) `lazy:"true"`
}

type rcA struct {
	B func() (*rcB, error)
}
type rcB struct {
	A *rcA
}
type rcAIn struct {
	dig.In
	LB func() (*rcB, error) `lazy:"true"`
}

type dcA struct {
	Tag string
	LB  func() (*dcB, error)
}
type dcB struct {
	A *dcA
}
type dcAIn struct {
	dig.In
	LB func() (*dcB, error) `lazy:"true"`
}

type pcThing struct{}
type pcHolder struct {
	P func() (*pcThing, error)
}
type pcHolderIn struct {
	dig.In
	P func() (*pcThing, error) `lazy:"true"`
}

type pdX struct{}

type pnX struct{}
type pnY struct{}
type pnHolder struct {
	P func() (*pnY, error)
}
type pnHolderIn struct {
	dig.In
	P func() (*pnY, error) `lazy:"true"`
}

func ldErrString(err error) string {
	if err == nil {
		return "<nil>"
	}
	return err.Error()
}

// TestLazyDependencies exercises the explicit lazy:"true" dig.In tag:
// planning-time validation and graph diagnostics, resolution semantics
// (names, groups/soft groups, scopes, decorators, late registration, retries)
// and the runtime dynamic-cycle path with stack recovery.
func TestLazyDependencies(t *testing.T) {
	t.Run("planning", testLazyPlanning)
	t.Run("resolution", testLazyResolution)
	t.Run("runtime_cycle", testLazyRuntimeCycle)
}

// ---------------------------------------------------------------------------
// planning: tag/signature validation, static strong-vs-weak graph, diagnostics
// and regression for ordinary function-typed dependency keys.
// ---------------------------------------------------------------------------

func testLazyPlanning(t *testing.T) {
	taskcheck.Run(t, func(check taskcheck.Check) {
		// --- Invalid lazy tag values and signatures must fail at Provide. ---
		bad := dig.New()

		err := bad.Provide(func(in struct {
			dig.In
			B func() (*ldPlanB, error) `lazy:"maybe"`
		}) *ldPlanA {
			return &ldPlanA{}
		})
		check(err != nil, "invalid lazy tag value must error at Provide")
		check(strings.Contains(ldErrString(err), `invalid value "maybe" for "lazy" tag`),
			"error names the bad lazy tag value, got: "+ldErrString(err))

		badCases := []struct {
			name string
			ctor interface{}
		}{
			{"field is not a function", func(in struct {
				dig.In
				B *ldPlanB `lazy:"true"`
			}) *ldPlanA {
				return &ldPlanA{}
			}},
			{"handle takes arguments", func(in struct {
				dig.In
				B func(ldPlanA) (*ldPlanB, error) `lazy:"true"`
			}) *ldPlanA {
				return &ldPlanA{}
			}},
			{"handle returns only T", func(in struct {
				dig.In
				B func() *ldPlanB `lazy:"true"`
			}) *ldPlanA {
				return &ldPlanA{}
			}},
			{"handle second result is not error", func(in struct {
				dig.In
				B func() (*ldPlanB, string) `lazy:"true"`
			}) *ldPlanA {
				return &ldPlanA{}
			}},
			{"lazy group first result is not a slice", func(in struct {
				dig.In
				G func() (*[]string, error) `group:"ldg" lazy:"true"`
			}) *ldPlanA {
				return &ldPlanA{}
			}},
			{"name combined with group", func(in struct {
				dig.In
				B func() (*ldPlanB, error) `name:"x" group:"ldg" lazy:"true"`
			}) *ldPlanA {
				return &ldPlanA{}
			}},
			{"group combined with optional", func(in struct {
				dig.In
				G func() ([]string, error) `group:"ldg" optional:"true" lazy:"true"`
			}) *ldPlanA {
				return &ldPlanA{}
			}},
			{"flatten on consuming group", func(in struct {
				dig.In
				G func() ([]string, error) `group:"ldg,flatten" lazy:"true"`
			}) *ldPlanA {
				return &ldPlanA{}
			}},
			{"unknown group option", func(in struct {
				dig.In
				G func() ([]string, error) `group:"ldg,bogus" lazy:"true"`
			}) *ldPlanA {
				return &ldPlanA{}
			}},
		}
		for _, tc := range badCases {
			err := bad.Provide(tc.ctor)
			check(err != nil, "invalid lazy signature/combo rejected: "+tc.name)
		}

		// The same parameter checks run for Invoke functions carrying In
		// structs.
		type badInvokeIn struct {
			dig.In
			B func() (*ldPlanB, error) `lazy:"bad-value"`
		}
		err = bad.Invoke(func(in badInvokeIn) {})
		check(err != nil, "invalid lazy tag also errors at Invoke parameter check")

		// lazy:"false" is an explicit opt-out: the field follows the normal
		// rules for its function type (an ordinary dependency key).
		optOut := dig.New()
		check(optOut.Provide(func() func() string {
			return func() string { return "opt-out-fn" }
		}) == nil, "provide function-typed key for lazy:false field")
		var optOutFn func() string
		check(optOut.Invoke(func(in struct {
			dig.In
			F func() string `lazy:"false"`
		}) {
			optOutFn = in.F
		}) == nil, "lazy:false field is treated as ordinary dependency")
		check(optOutFn != nil && optOutFn() == "opt-out-fn", "lazy:false function dependency is callable")

		// --- Static graph distinguishes weak lazy edges from strong edges. ---
		mix := dig.New()
		check(mix.Provide(func(in struct {
			dig.In
			B func() (*ldMixB, error) `lazy:"true"`
		}) *ldMixA {
			return &ldMixA{B: in.B}
		}) == nil, "A with lazy B registers")
		check(mix.Provide(func(a *ldMixA) *ldMixB {
			return &ldMixB{A: a}
		}) == nil, "B with strong A registers (mixed weak/strong ring is allowed)")
		var mixA *ldMixA
		check(mix.Invoke(func(a *ldMixA) { mixA = a }) == nil,
			"mixed ring completes A construction without evaluating the lazy edge")
		check(mixA != nil && mixA.B != nil, "lazy handle is injected even though B was never built")

		strong := dig.New()
		check(strong.Provide(func(*ldStrongB) *ldStrongA { return &ldStrongA{} }) == nil,
			"strong A provided")
		err = strong.Provide(func(*ldStrongA) *ldStrongB { return &ldStrongB{} })
		check(err != nil && dig.IsCycleDetected(err),
			"pure strong cycle is still rejected at Provide and recognized as cycle")

		// --- FillProvideInfo reports T and the Lazy flag. ---
		diag := dig.New()
		check(diag.Provide(func() *ldPlanB { return &ldPlanB{V: "b"} }, dig.Name("b")) == nil,
			"named target B provided for diagnostics")
		var info dig.ProvideInfo
		check(diag.Provide(func(in struct {
			dig.In
			B func() (*ldPlanB, error) `name:"b" lazy:"true"`
		}) *ldPlanA {
			return &ldPlanA{}
		}, dig.FillProvideInfo(&info)) == nil,
			"lazy constructor provided with FillProvideInfo")
		check(len(info.Inputs) == 1, "exactly one flattened input recorded")
		in0 := info.Inputs[0]
		check(in0.Lazy, "ProvideInfo Input.Lazy is true for lazy field")
		check(strings.Contains(in0.String(), "ldPlanB") && !strings.Contains(in0.String(), "func()"),
			"ProvideInfo target is T rather than the handle function type: "+in0.String())
		check(strings.Contains(in0.String(), `name = "b"`) && strings.Contains(in0.String(), "lazy"),
			"ProvideInfo preserves name and lazy marker: "+in0.String())

		plainDiag := dig.New()
		var plainInfo dig.ProvideInfo
		check(plainDiag.Provide(func(in struct {
			dig.In
			B *ldPlanB `name:"b"`
		}) *ldPlanPlainA {
			return &ldPlanPlainA{}
		}, dig.FillProvideInfo(&plainInfo)) == nil,
			"ordinary constructor with FillProvideInfo")
		check(!plainInfo.Inputs[0].Lazy, "ordinary Input.Lazy defaults to false")

		var plainDotBuf bytes.Buffer
		check(dig.Visualize(plainDiag, &plainDotBuf) == nil, "Visualize ordinary graph")
		plainDot := plainDotBuf.String()
		check(strings.Contains(plainDot, "ldPlanB"), "ordinary strong edge still points at its type")
		check(!strings.Contains(plainDot, "style=dashed"),
			"ordinary strong edge keeps the original solid style: "+plainDot)

		// --- Visualize marks lazy edges dashed and keeps the T target. ---
		var dot bytes.Buffer
		check(dig.Visualize(diag, &dot) == nil, "Visualize succeeds for lazy graph")
		dotText := dot.String()
		check(strings.Contains(dotText, "style=dashed"), "lazy edge is rendered dashed")
		check(strings.Contains(dotText, "ldPlanB"), "visualized lazy edge points at T")
		check(!strings.Contains(dotText, "func()"), "visualization never exposes the handle func type")

		// A lazy group edge is dashed too and points at the group node.
		gdot := dig.New()
		check(gdot.Provide(func() string { return "g1" }, dig.Group("ldviz")) == nil, "group member provided")
		var gbuf bytes.Buffer
		check(gdot.Provide(func(in struct {
			dig.In
			G func() ([]string, error) `group:"ldviz" lazy:"true"`
		}) *ldPlanPlainA {
			return &ldPlanPlainA{}
		}) == nil, "lazy group consumer provided")
		check(dig.Visualize(gdot, &gbuf) == nil, "Visualize lazy group graph")
		gdotText := gbuf.String()
		check(strings.Count(gdotText, "style=dashed") >= 1 && strings.Contains(gdotText, `group=ldviz`),
			"lazy group edge is dashed to the group node: "+gdotText)

		// --- Regression: a function-typed field without lazy tag is an
		// ordinary dependency key and existing entry points are unchanged. ---
		fnC := dig.New()
		innerCalls := 0
		check(fnC.Provide(func() func() string {
			return func() string { innerCalls++; return "plain-fn-value" }
		}) == nil, "function-typed value provided as ordinary key")
		var plainFn func() string
		check(fnC.Invoke(func(in struct {
			dig.In
			F func() string
		}) {
			plainFn = in.F
		}) == nil, "Invoke injects ordinary function-typed dependency")
		check(plainFn != nil && plainFn() == "plain-fn-value" && innerCalls == 1,
			"ordinary function dependency behaves as before")
	})
}

// ---------------------------------------------------------------------------
// resolution: handle calls go through the normal scope/cache/decorator/group
// lookup on every invocation, with retry and late-registration semantics.
// ---------------------------------------------------------------------------

func testLazyResolution(t *testing.T) {
	taskcheck.Run(t, func(check taskcheck.Check) {
		// --- Basic lazy single: handle injection, resolution and cache. ---
		c := dig.New()
		bCalls := 0
		check(c.Provide(func() *ldResItem {
			bCalls++
			return &ldResItem{ID: "item-1"}
		}) == nil, "lazy target provided")
		check(c.Provide(func(in ldResSingleIn) *ldResHolder {
			return &ldResHolder{B: in.B}
		}) == nil, "holder with lazy handle provided")
		var h *ldResHolder
		check(c.Invoke(func(x *ldResHolder) { h = x }) == nil, "holder Invoke succeeds")
		check(h != nil && h.B != nil, "handle is injected without constructing T")

		b1, err := h.B()
		check(err == nil && b1 != nil && b1.ID == "item-1", "first handle call resolves T")
		b2, err := h.B()
		check(err == nil && b2 == b1, "repeated handle call reuses the cached instance")
		check(bCalls == 1, "target constructor ran once (Dig cache, not a handle-private cache)")

		// --- Non-optional missing target: injection OK, call returns zero
		// T and the original recognizable missing-dependency error; a later
		// Provide is picked up on the next evaluation. ---
		mc := dig.New()
		mh := &ldMissingHolder{}
		check(mc.Provide(func(in struct {
			dig.In
			M func() (*ldMissing, error) `lazy:"true"`
		}) *ldMissingHolder {
			mh.M = in.M
			return mh
		}) == nil, "holder for missing lazy target provided")
		check(mc.Invoke(func(x *ldMissingHolder) { _ = x }) == nil,
			"holder injection succeeds while target is absent")
		m, err := mh.M()
		check(m == nil, "missing non-optional target returns zero T")
		check(err != nil && strings.Contains(err.Error(), "missing type"),
			"missing error keeps the recognizable missing-type message: "+ldErrString(err))
		var digErr dig.Error
		check(errors.As(err, &digErr), "missing error is a dig.Error in the chain")
		check(!dig.IsCycleDetected(err), "missing dependency is not reported as a cycle")

		check(mc.Provide(func() *ldMissing { return &ldMissing{V: "late"} }) == nil,
			"target registered after the failed handle call")
		m2, err := mh.M()
		check(err == nil && m2 != nil && m2.V == "late",
			"handle retries through the live provider table and finds the late target")

		// --- Optional lazy target missing: zero T, nil error. ---
		oc := dig.New()
		var oh *ldOptHolder
		check(oc.Provide(func(in ldOptIn) *ldOptHolder { return &ldOptHolder{O: in.O} }) == nil,
			"optional lazy holder provided")
		check(oc.Invoke(func(x *ldOptHolder) { oh = x }) == nil, "optional holder Invoke")
		o, err := oh.O()
		check(o == nil && err == nil, "optional lazy miss returns zero T and nil error")

		// --- Lazy groups: active group construction, non-nil empty slice,
		// cache reuse and soft observe-only behavior. ---
		gc := dig.New()
		wCalls := map[string]int{}
		check(gc.Provide(func() string { wCalls["a"]++; return "worker-a" }, dig.Group("ldworkers")) == nil,
			"group member a")
		check(gc.Provide(func() string { wCalls["b"]++; return "worker-b" }, dig.Group("ldworkers")) == nil,
			"group member b")
		softCalls := map[string]int{}
		check(gc.Provide(func() string { softCalls["s1"]++; return "soft-1" }, dig.Group("ldsoft")) == nil,
			"soft group member s1")
		check(gc.Provide(func() string { softCalls["s2"]++; return "soft-2" }, dig.Group("ldsoft")) == nil,
			"soft group member s2")
		var gh *ldGroupHolder
		check(gc.Provide(func(in struct {
			dig.In
			W func() ([]string, error) `group:"ldworkers" lazy:"true"`
			E func() ([]string, error) `group:"ldempty" lazy:"true"`
			S func() ([]string, error) `group:"ldsoft,soft" lazy:"true"`
		}) *ldGroupHolder {
			return &ldGroupHolder{W: in.W, E: in.E, S: in.S}
		}) == nil, "lazy group holder provided")
		check(gc.Invoke(func(x *ldGroupHolder) { gh = x }) == nil, "group holder Invoke")

		w, err := gh.W()
		check(err == nil && w != nil && len(w) == 2, "non-soft lazy group returns all members")
		wSet := map[string]bool{}
		for _, s := range w {
			wSet[s] = true
		}
		check(wSet["worker-a"] && wSet["worker-b"], "lazy group contains both members")
		_, err = gh.W()
		check(err == nil && wCalls["a"] == 1 && wCalls["b"] == 1,
			"repeated lazy group calls reuse constructed providers")

		e, err := gh.E()
		check(err == nil && e != nil && len(e) == 0,
			"lazy group with no members returns a non-nil empty slice and nil error")

		s0, err := gh.S()
		check(err == nil && s0 != nil && len(s0) == 0,
			"soft lazy group initially returns non-nil empty slice")
		check(softCalls["s1"] == 0 && softCalls["s2"] == 0,
			"soft group handle must not actively construct providers")

		errSGU := gc.Provide(func(in ldStrongGroupUser) *ldStrongGroupResult {
			return &ldStrongGroupResult{Items: in.Items}
		})
		check(errSGU == nil, "strong consumer of the same soft group provided: "+ldErrString(errSGU))
		var sgu *ldStrongGroupResult
		errSGUInvoke := gc.Invoke(func(x *ldStrongGroupResult) { sgu = x })
		check(errSGUInvoke == nil, "strong group consumer Invoke constructs group members: "+ldErrString(errSGUInvoke))
		check(sgu != nil && len(sgu.Items) == 2 && softCalls["s1"] == 1 && softCalls["s2"] == 1,
			"strong group resolution constructed the soft members")
		s1, err := gh.S()
		check(err == nil && len(s1) == 2,
			"soft lazy handle observes members constructed elsewhere on later call")
		sSet := map[string]bool{}
		for _, s := range s1 {
			sSet[s] = true
		}
		check(sSet["soft-1"] && sSet["soft-2"], "soft lazy handle sees the observed members")
		check(softCalls["s1"] == 1 && softCalls["s2"] == 1,
			"soft lazy handle still never constructs providers itself")

		// --- Parent/child scope ownership and decorator path binding. ---
		sc := dig.New()
		check(sc.Provide(func() *ldScopeCfg { return &ldScopeCfg{Value: "root-cfg"} }, dig.Name("cfg")) == nil,
			"root named config")
		check(sc.Provide(func(in struct {
			dig.In
			C func() (*ldScopeCfg, error) `name:"cfg" lazy:"true"`
		}) *ldRootSvc {
			return &ldRootSvc{C: in.C}
		}) == nil, "root-provided service with lazy named config")

		child := sc.Scope("ld-child")
		check(child.Provide(func() *ldScopeCfg { return &ldScopeCfg{Value: "child-cfg"} }, dig.Name("cfg")) == nil,
			"child named config shadows root")
		check(child.Provide(func(in struct {
			dig.In
			C func() (*ldScopeCfg, error) `name:"cfg" lazy:"true"`
		}) *ldChildSvc {
			return &ldChildSvc{C: in.C}
		}) == nil, "child-provided service with lazy named config")
		check(child.Decorate(func(in struct {
			dig.In
			C *ldScopeCfg `name:"cfg"`
		}) struct {
			dig.Out
			C *ldScopeCfg `name:"cfg"`
		} {
			return struct {
				dig.Out
				C *ldScopeCfg `name:"cfg"`
			}{C: &ldScopeCfg{Value: in.C.Value + "+child-deco"}}
		}) == nil, "child decorator for named config")

		var rs *ldRootSvc
		check(child.Invoke(func(x *ldRootSvc) { rs = x }) == nil,
			"child requests root-provided service")
		rv, err := rs.C()
		check(err == nil && rv != nil && rv.Value == "root-cfg",
			"root constructor lazy handle stays bound to root OrigScope (child decorator/name shadow not applied): got "+ldErrString(err))
		rvAgain, err := rs.C()
		check(err == nil && rvAgain == rv, "root-bound handle reuses cached root config")

		var cs *ldChildSvc
		check(child.Invoke(func(x *ldChildSvc) { cs = x }) == nil,
			"child requests child-provided service")
		cv, err := cs.C()
		check(err == nil && cv != nil && cv.Value == "child-cfg+child-deco",
			"child constructor lazy handle captures child scope and traverses the child decorator: got "+ldErrString(err))

		// A root-scope Invoke of the root service also binds root.
		var rsRoot *ldRootSvc
		check(sc.Invoke(func(x *ldRootSvc) { rsRoot = x }) == nil, "root Invoke root service")
		rvRoot, err := rsRoot.C()
		check(err == nil && rvRoot.Value == "root-cfg", "root Invoke handle resolves root config")

		// --- Construction failure of the target is retryable; no once. ---
		fc := dig.New()
		flakyCalls := 0
		check(fc.Provide(func() (*ldFlaky, error) {
			flakyCalls++
			if flakyCalls == 1 {
				return nil, errors.New("external construction condition not ready")
			}
			return &ldFlaky{OK: true}, nil
		}) == nil, "flaky target provided")
		var fh *ldFlakyHolder
		check(fc.Provide(func(in ldFlakyIn) *ldFlakyHolder { return &ldFlakyHolder{F: in.F} }) == nil,
			"flaky holder provided")
		check(fc.Invoke(func(x *ldFlakyHolder) { fh = x }) == nil, "flaky holder Invoke")
		f1, err := fh.F()
		check(f1 == nil && err != nil && strings.Contains(err.Error(), "not ready"),
			"first handle call surfaces the construction failure")
		check(flakyCalls == 1, "failed constructor attempted once")
		f2, err := fh.F()
		check(err == nil && f2 != nil && f2.OK, "second handle call retries the failed constructor")
		check(flakyCalls == 2, "constructor retried after failure")
		f3, err := fh.F()
		check(err == nil && f3 == f2 && flakyCalls == 2, "successful result is cached on later calls")
	})
}

// ---------------------------------------------------------------------------
// runtime_cycle: early lazy evaluation during construction must produce
// *dig.LazyCycleError with an ordered Path, be recognized by
// dig.IsCycleDetected, and leave no stale inflight state after failure or
// panic recovery. Decorator paths and the no-panic-conversion convention are
// covered as well.
// ---------------------------------------------------------------------------

func testLazyRuntimeCycle(t *testing.T) {
	taskcheck.Run(t, func(check taskcheck.Check) {
		// --- Canonical mixed ring: A owns lazy B, B strongly depends on A.
		// Calling the handle while A is still constructing closes the cycle. ---
		rcRoot := dig.New()
		rc := rcRoot.Scope("rc-cycle")
		early := true
		rcBCalls := 0

		check(rc.Provide(func(a *rcA) *rcB {
			rcBCalls++
			return &rcB{A: a}
		}) == nil, "rcB strongly depends on rcA")
		check(rc.Provide(func(in rcAIn) (*rcA, error) {
			a := &rcA{B: in.LB}
			if early {
				if _, err := in.LB(); err != nil {
					return nil, err
				}
			}
			return a, nil
		}) == nil, "rcA owns lazy rcB and may evaluate it early")

		err := rc.Invoke(func(a *rcA) { _ = a })
		var lce *dig.LazyCycleError
		check(err != nil && errors.As(err, &lce),
			"early lazy evaluation returns *dig.LazyCycleError, got: "+ldErrString(err))
		check(dig.IsCycleDetected(err), "dynamic lazy cycle is recognized by IsCycleDetected")
		check(lce != nil && len(lce.Path) >= 3, "cycle error carries an ordered evaluation Path")

		if lce != nil && len(lce.Path) > 0 {
			check(lce.Path[0].Type == reflect.TypeOf((*rcA)(nil)),
				"path starts at the closing construction identity rcA: "+lce.Path[0].Target())
			check(lce.Path[len(lce.Path)-1].Type == reflect.TypeOf((*rcA)(nil)),
				"path closes back at rcA")
			lazyIdx := -1
			for i, step := range lce.Path {
				if step.Lazy {
					lazyIdx = i
					check(step.Type == reflect.TypeOf((*rcB)(nil)),
						"lazy path step targets rcB: "+step.Target())
				}
				check(step.Scope == rc, "every path step records its owning scope")
			}
			check(lazyIdx > 0 && lazyIdx < len(lce.Path)-1,
				"the lazy edge sits between the strong rcA/rcA steps")
		}
		check(strings.Contains(ldErrString(err), "lazy dependency cycle"),
			"cycle error message explains the dynamic lazy cycle")

		// --- Stack/state recovery: switch the mode, re-Invoke A without
		// early evaluation, then call the handle after construction. ---
		early = false
		var recoveredA *rcA
		check(rc.Invoke(func(a *rcA) { recoveredA = a }) == nil,
			"next Invoke after the cycle failure constructs A cleanly")
		check(recoveredA != nil && recoveredA.B != nil, "recovered A carries its handle")
		b, err := recoveredA.B()
		check(err == nil && b != nil, "post-construction handle call succeeds after cycle")
		check(b.A == recoveredA, "B resolves against the same cached rcA construction identity")
		var staleCycle *dig.LazyCycleError
		check(!errors.As(err, &staleCycle), "no stale LazyCycleError on the valid call")
		check(rcBCalls == 1, "rcB constructor runs exactly once after recovery")

		// --- Decorator path: the cycle is reported while resolution goes
		// through a decorator lookup, and tracking resets for a retry. ---
		dc := dig.New()
		dcEarly := true
		check(dc.Provide(func(in dcAIn) (*dcA, error) {
			a := &dcA{Tag: "dc-a", LB: in.LB}
			if dcEarly {
				if _, err := in.LB(); err != nil {
					return nil, err
				}
			}
			return a, nil
		}) == nil, "decorator-scenario dcA provided")
		check(dc.Provide(func(a *dcA) *dcB { return &dcB{A: a} }) == nil,
			"decorator-scenario dcB strongly depends on dcA")
		check(dc.Decorate(func(a *dcA) *dcA {
			return &dcA{Tag: "decorated"}
		}) == nil, "decorator on dcA registered")

		err = dc.Invoke(func(a *dcA) { _ = a })
		var lceD *dig.LazyCycleError
		check(err != nil && errors.As(err, &lceD),
			"cycle through decorator path yields *dig.LazyCycleError: "+ldErrString(err))
		check(dig.IsCycleDetected(err), "decorator-path cycle is cycle-detected")
		check(lceD != nil && len(lceD.Path) >= 2, "decorator-path cycle records evaluation steps")

		dcEarly = false
		var dcGot *dcA
		check(dc.Invoke(func(a *dcA) { dcGot = a }) == nil,
			"retry after decorator-path cycle does not report an old cycle")
		check(dcGot != nil && dcGot.LB != nil, "dcA rebuilt on retry with handle")
		dcb, err := dcGot.LB()
		check(err == nil && dcb != nil && dcb.A == dcGot,
			"handle after decorator-cycle recovery resolves and closes on cached dcA")

		// --- RecoverFromPanics: a panic inside the lazy target is converted
		// to dig.PanicError and the inflight/trail state resets so the
		// handle can retry after the external condition is fixed. ---
		pc := dig.New(dig.RecoverFromPanics())
		panicGate := &struct {
			panicNow bool
			calls    int
		}{panicNow: true}
		check(pc.Provide(func() (*pcThing, error) {
			panicGate.calls++
			if panicGate.panicNow {
				panic("lazy-target-boom")
			}
			return &pcThing{}, nil
		}) == nil, "panic-prone lazy target provided")
		var ph *pcHolder
		check(pc.Provide(func(in pcHolderIn) *pcHolder { return &pcHolder{P: in.P} }) == nil,
			"panic-scenario holder provided")
		check(pc.Invoke(func(x *pcHolder) { ph = x }) == nil,
			"holder construction succeeds; the target is not built yet")

		pv, perr := ph.P()
		check(pv == nil, "panicked target call returns zero T")
		var pe dig.PanicError
		check(perr != nil && errors.As(perr, &pe), "panic is converted to dig.PanicError")
		check(strings.Contains(ldErrString(perr), "lazy-target-boom"), "converted panic keeps its message")
		check(panicGate.calls == 1, "panic constructor attempted once")

		panicGate.panicNow = false
		pv2, perr2 := ph.P()
		check(perr2 == nil && pv2 != nil, "handle retries successfully after recovered panic and fixed condition")
		check(panicGate.calls == 2, "constructor re-attempted after panic")
		pv3, perr3 := ph.P()
		check(perr3 == nil && pv3 == pv2 && panicGate.calls == 2,
			"post-retry success is cached")

		// A panicking decorator is converted too and its Call markers reset.
		pd := dig.New(dig.RecoverFromPanics())
		decPanic := true
		check(pd.Provide(func() *pdX { return &pdX{} }) == nil, "decorator target provider")
		check(pd.Decorate(func(x *pdX) *pdX {
			if decPanic {
				panic("decorator-boom")
			}
			return x
		}) == nil, "panicking decorator registered")
		derr := pd.Invoke(func(x *pdX) { _ = x })
		var pe2 dig.PanicError
		check(derr != nil && errors.As(derr, &pe2) && strings.Contains(ldErrString(derr), "decorator-boom"),
			"decorator panic is converted to PanicError: "+ldErrString(derr))
		check(pd.Invoke(func(x *pdX) { _ = x }) == nil,
			"next Invoke after decorator panic completes without stale cycle state")

		// --- Without RecoverFromPanics the original panic convention is
		// preserved: the panic propagates through the handle call, and the
		// reset defers still allow a subsequent retry. ---
		pn := dig.New()
		rawGate := true
		check(pn.Provide(func() *pnX { return &pnX{} }) == nil, "pnX provider")
		check(pn.Provide(func() (*pnY, error) {
			if rawGate {
				panic("raw-boom")
			}
			return &pnY{}, nil
		}) == nil, "raw panic target provided")
		var nh *pnHolder
		check(pn.Provide(func(in pnHolderIn) *pnHolder { return &pnHolder{P: in.P} }) == nil,
			"raw-panic holder provided")
		check(pn.Invoke(func(x *pnHolder) { nh = x }) == nil, "holder Invoke before handle call")

		panicked := false
		func() {
			defer func() {
				if r := recover(); r != nil {
					panicked = strings.Contains(fmt.Sprint(r), "raw-boom")
				}
			}()
			_, _ = nh.P()
		}()
		check(panicked, "without RecoverFromPanics the original panic propagates through the handle")

		rawGate = false
		ry, rerr := nh.P()
		check(rerr == nil && ry != nil, "handle usable again after unwound panic (markers reset)")
	})
}
