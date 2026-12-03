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
	"strings"
	"testing"

	"go.uber.org/dig"
	"go.uber.org/dig/task_support/taskcheck"
)

// All types in this file use the lz prefix to avoid colliding with the
// types declared in di_baseline_test.go (same package dig_test).

// ---------------------------------------------------------------------------
// Planning types
// ---------------------------------------------------------------------------

type lzPlanB struct{ Name string }
type lzPlanA struct {
	HB func() (*lzPlanB, error)
}
type lzPlanAIn struct {
	dig.In
	HB func() (*lzPlanB, error) `lazy:"true"`
}
type lzPlanBIn struct {
	dig.In
	A *lzPlanA
}
type lzDummy struct{}

type lzStrongA struct{}
type lzStrongB struct{}

type lzGroupItem struct{ Name string }

type lzBadNonFuncIn struct {
	dig.In
	X int `lazy:"true"`
}
type lzBadArgsIn struct {
	dig.In
	F func(int) (*lzPlanB, error) `lazy:"true"`
}
type lzBadOneOutIn struct {
	dig.In
	F func() *lzPlanB `lazy:"true"`
}
type lzBadErrOutIn struct {
	dig.In
	F func() (*lzPlanB, int) `lazy:"true"`
}
type lzBadTagValueIn struct {
	dig.In
	F func() (*lzPlanB, error) `lazy:"maybe"`
}
type lzBadNameGroupIn struct {
	dig.In
	F func() ([]lzGroupItem, error) `lazy:"true" name:"x" group:"lz-bad-name-group"`
}
type lzBadGroupSliceIn struct {
	dig.In
	F func() (lzGroupItem, error) `lazy:"true" group:"lz-bad-group-slice"`
}
type lzBadGroupOptionalIn struct {
	dig.In
	F func() ([]lzGroupItem, error) `lazy:"true" group:"lz-bad-group-optional" optional:"true"`
}
type lzBadGroupOptionIn struct {
	dig.In
	F func() ([]lzGroupItem, error) `lazy:"true" group:"lz-bad-group-option,bogus"`
}

type lzPlainFuncIn struct {
	dig.In
	F func() int
}
type lzLazyFalseIn struct {
	dig.In
	F func() int `lazy:"false"`
}

// ---------------------------------------------------------------------------
// Resolution types
// ---------------------------------------------------------------------------

type lzCfg struct{ V string }
type lzNamedCfg struct{ V string }

type lzNope struct{}
type lzMissingOpt struct{}
type lzFlaky struct{ Ok bool }

type lzSvcIn struct {
	dig.In
	Cfg   func() (*lzCfg, error)        `lazy:"true"`
	Named func() (*lzNamedCfg, error)   `name:"lz-named" lazy:"true"`
	Items func() ([]lzGroupItem, error) `group:"lz-items" lazy:"true"`
	Soft  func() ([]lzGroupItem, error) `group:"lz-soft,soft" lazy:"true"`
	Empty func() ([]lzGroupItem, error) `group:"lz-empty" lazy:"true"`
	Miss  func() (*lzNope, error)       `lazy:"true"`
	Opt   func() (*lzMissingOpt, error) `optional:"true" lazy:"true"`
}

type lzSvc struct {
	Cfg   func() (*lzCfg, error)
	Named func() (*lzNamedCfg, error)
	Items func() ([]lzGroupItem, error)
	Soft  func() ([]lzGroupItem, error)
	Empty func() ([]lzGroupItem, error)
	Miss  func() (*lzNope, error)
	Opt   func() (*lzMissingOpt, error)
}

func newLzSvc(in lzSvcIn) *lzSvc {
	return &lzSvc{
		Cfg:   in.Cfg,
		Named: in.Named,
		Items: in.Items,
		Soft:  in.Soft,
		Empty: in.Empty,
		Miss:  in.Miss,
		Opt:   in.Opt,
	}
}

type lzStrongSoftIn struct {
	dig.In
	Items []lzGroupItem `group:"lz-soft"`
}

type lzFlakyIn struct {
	dig.In
	F func() (*lzFlaky, error) `lazy:"true"`
}
type lzFlakyHolder struct {
	F func() (*lzFlaky, error)
}

type lzDecLazyIn struct {
	dig.In
	Cfg func() (*lzCfg, error) `lazy:"true"`
}

// lzRootOnlyIn is provided only to the root scope; it is requested from a
// child to verify the OrigScope binding rule for lazy handles.
type lzRootOnlyIn struct {
	dig.In
	Cfg   func() (*lzCfg, error)      `lazy:"true"`
	Named func() (*lzNamedCfg, error) `name:"lz-named" lazy:"true"`
}
type lzRootOnly struct {
	Cfg   func() (*lzCfg, error)
	Named func() (*lzNamedCfg, error)
}

type lzVisGroupIn struct {
	dig.In
	Items func() ([]lzGroupItem, error) `group:"lz-vis-g" lazy:"true"`
}

func lzNameSet(items []lzGroupItem) map[string]bool {
	m := make(map[string]bool, len(items))
	for _, it := range items {
		m[it.Name] = true
	}
	return m
}

// ---------------------------------------------------------------------------
// Runtime cycle types
// ---------------------------------------------------------------------------

type lzCyA struct {
	HB func() (*lzCyB, error)
}
type lzCyAIn struct {
	dig.In
	HB func() (*lzCyB, error) `lazy:"true"`
}
type lzCyB struct{ A *lzCyA }

type lzNCyA struct {
	HB func() (*lzNCyB, error)
}
type lzNCyAIn struct {
	dig.In
	HB func() (*lzNCyB, error) `name:"lz-nb" lazy:"true"`
}
type lzNCyB struct{ A *lzNCyA }
type lzNCyBIn struct {
	dig.In
	A *lzNCyA `name:"lz-na"`
}
type lzNCyInvokeIn struct {
	dig.In
	A *lzNCyA `name:"lz-na"`
}

type lzGCyA struct {
	HG func() ([]*lzGCyItem, error)
}
type lzGCyAIn struct {
	dig.In
	HG func() ([]*lzGCyItem, error) `group:"lz-gc" lazy:"true"`
}
type lzGCyItem struct{ A *lzGCyA }

type lzPCyA struct {
	HB func() (*lzPCyB, error)
}
type lzPCyAIn struct {
	dig.In
	HB func() (*lzPCyB, error) `lazy:"true"`
}
type lzPCyB struct{ A *lzPCyA }

type lzPanicA struct{}
type lzPanicAIn struct {
	dig.In
	HB func() (*lzPanicB, error) `lazy:"true"`
}
type lzPanicB struct{}

type lzDCyA struct {
	HB func() (*lzDCyB, error)
}
type lzDCyAIn struct {
	dig.In
	HB func() (*lzDCyB, error) `lazy:"true"`
}
type lzDCyB struct{ A *lzDCyA }
type lzDCyDecIn struct {
	dig.In
	A *lzDCyA
}

// ---------------------------------------------------------------------------
// TestLazyDependencies is the required entry point. It is split into
// planning, resolution and runtime_cycle groups, each asserting real
// behavior through task_support/taskcheck.
// ---------------------------------------------------------------------------

func TestLazyDependencies(t *testing.T) {
	t.Run("planning", func(t *testing.T) {
		taskcheck.Run(t, testLazyPlanning)
	})
	t.Run("resolution", func(t *testing.T) {
		taskcheck.Run(t, testLazyResolution)
	})
	t.Run("runtime_cycle", func(t *testing.T) {
		taskcheck.Run(t, testLazyRuntimeCycle)
	})
}

func testLazyPlanning(ck taskcheck.Check) {
	// A holds a lazy B while B strongly depends on A: the mixed cycle must
	// register because lazy edges are weak for static verification.
	var info dig.ProvideInfo
	c := dig.New()
	errA := c.Provide(func(in lzPlanAIn) *lzPlanA {
		return &lzPlanA{HB: in.HB}
	}, dig.FillProvideInfo(&info))
	ck(errA == nil, "planning: lazy A provider accepted: "+fmt.Sprint(errA))

	errB := c.Provide(func(in lzPlanBIn) *lzPlanB {
		return &lzPlanB{Name: "b"}
	})
	ck(errB == nil, "planning: strong B -> A edge plus lazy A -> B registers: "+fmt.Sprint(errB))

	ck(len(info.Inputs) == 1, fmt.Sprintf("planning: ProvideInfo has one flattened input, got %d", len(info.Inputs)))
	if len(info.Inputs) == 1 {
		in := info.Inputs[0]
		ck(in.Lazy, "planning: Input.Lazy is true for the lazy field")
		s := in.String()
		ck(strings.Contains(s, "lzPlanB"), "planning: FillProvideInfo target is T not the handle func: "+s)
		ck(!strings.Contains(s, "func()"), "planning: FillProvideInfo hides the handle function type: "+s)
	}

	var dotBuf strings.Builder
	ck(dig.Visualize(c, &dotBuf) == nil, "planning: Visualize succeeds")
	dotS := dotBuf.String()
	ck(strings.Contains(dotS, "style=dashed"), "planning: DOT output marks lazy edge dashed")
	ck(strings.Contains(dotS, "lzPlanB"), "planning: DOT lazy edge target is T")
	ck(!strings.Contains(dotS, "func()"), "planning: DOT output does not leak the handle function type")

	// Lazy group edges are dashed too, with the group node labelled by T.
	vg := dig.New()
	ck(vg.Provide(func(in lzVisGroupIn) *lzDummy { return &lzDummy{} }) == nil,
		"planning: lazy group visualizer container provided")
	var vgDot strings.Builder
	ck(dig.Visualize(vg, &vgDot) == nil, "planning: Visualize lazy group succeeds")
	vgS := vgDot.String()
	ck(strings.Contains(vgS, "group=lz-vis-g"), "planning: DOT renders the lazy group node")
	ck(strings.Contains(vgS, "style=dashed"), "planning: DOT marks lazy group edge dashed")

	var planA *lzPlanA
	ck(c.Invoke(func(x *lzPlanA) { planA = x }) == nil && planA != nil,
		"planning: mixed graph constructs A without evaluating the handle")

	// A and B both strongly dependent: the old static cycle rejection
	// must be unchanged.
	strong := dig.New()
	ck(strong.Provide(func(*lzStrongB) *lzStrongA { return &lzStrongA{} }) == nil,
		"planning: strong-cycle container first provider")
	strongErr := strong.Provide(func(*lzStrongA) *lzStrongB { return &lzStrongB{} })
	ck(strongErr != nil && dig.IsCycleDetected(strongErr),
		"planning: pure strong cycle is still rejected with IsCycleDetected: "+fmt.Sprint(strongErr))

	// With deferred acyclic verification, the Invoke-time graph check must
	// likewise ignore lazy weak edges and accept the mixed graph.
	deferred := dig.New(dig.DeferAcyclicVerification())
	ck(deferred.Provide(func(in lzPlanAIn) *lzPlanA { return &lzPlanA{HB: in.HB} }) == nil,
		"planning: deferred container accepts lazy A")
	ck(deferred.Provide(func(in lzPlanBIn) *lzPlanB { return &lzPlanB{Name: "b"} }) == nil,
		"planning: deferred container accepts strong B edge")
	ck(deferred.Invoke(func(a *lzPlanA) { _ = a }) == nil,
		"planning: deferred Invoke-time cycle check accepts mixed lazy/strong graph")

	// Invalid signatures, tag values and historically illegal tag
	// combinations must fail at Provide parameter checking.
	badCases := []struct {
		name string
		ctor interface{}
		want string
	}{
		{"lazy on non-function", func(in lzBadNonFuncIn) *lzDummy { return &lzDummy{} }, "function"},
		{"lazy func with parameters", func(in lzBadArgsIn) *lzDummy { return &lzDummy{} }, "no parameters"},
		{"lazy func with one return", func(in lzBadOneOutIn) *lzDummy { return &lzDummy{} }, "(T, error)"},
		{"lazy func wrong error return", func(in lzBadErrOutIn) *lzDummy { return &lzDummy{} }, "(T, error)"},
		{"invalid lazy tag value", func(in lzBadTagValueIn) *lzDummy { return &lzDummy{} }, `invalid value "maybe"`},
		{"lazy name+group combo", func(in lzBadNameGroupIn) *lzDummy { return &lzDummy{} }, "named values with value groups"},
		{"lazy group non-slice return", func(in lzBadGroupSliceIn) *lzDummy { return &lzDummy{} }, "slices only"},
		{"lazy group+optional combo", func(in lzBadGroupOptionalIn) *lzDummy { return &lzDummy{} }, "value groups cannot be optional"},
		{"lazy group bad option", func(in lzBadGroupOptionIn) *lzDummy { return &lzDummy{} }, `invalid option "bogus"`},
	}
	for _, tc := range badCases {
		bad := dig.New()
		err := bad.Provide(tc.ctor)
		ck(err != nil && strings.Contains(err.Error(), tc.want),
			"planning: "+tc.name+" rejected at Provide with "+tc.want+": "+fmt.Sprint(err))
	}

	// The same validation runs for Invoke parameter checking.
	invokeBad := dig.New()
	invokeErr := invokeBad.Invoke(func(in lzBadTagValueIn) {})
	ck(invokeErr != nil && strings.Contains(invokeErr.Error(), `lazy`),
		"planning: invalid lazy tag rejected at Invoke parameter check: "+fmt.Sprint(invokeErr))

	// Regression: a function-typed dependency without lazy is an ordinary
	// dependency key, both as a direct parameter and as an In field.
	funcC := dig.New()
	ck(funcC.Provide(func() func() int { return func() int { return 42 } }) == nil,
		"planning: function-typed value can be provided")
	var directGot int
	ck(funcC.Invoke(func(f func() int) { directGot = f() }) == nil && directGot == 42,
		"planning: bare function type remains an ordinary dependency key")

	plainC := dig.New()
	ck(plainC.Provide(func() func() int { return func() int { return 7 } }) == nil,
		"planning: provider for func() int key")
	var plainGot int
	ck(plainC.Invoke(func(in lzPlainFuncIn) { plainGot = in.F() }) == nil && plainGot == 7,
		"planning: non-lazy func In field resolves as ordinary key")

	var invokeInfo dig.InvokeInfo
	ck(plainC.Invoke(func(in lzPlainFuncIn) {}, dig.FillInvokeInfo(&invokeInfo)) == nil &&
		len(invokeInfo.Inputs) == 1 && !invokeInfo.Inputs[0].Lazy,
		"planning: InvokeInfo reports ordinary function input with Lazy=false")

	falseC := dig.New()
	ck(falseC.Provide(func() func() int { return func() int { return 99 } }) == nil,
		"planning: provider for lazy:false regression")
	var falseGot int
	ck(falseC.Invoke(func(in lzLazyFalseIn) { falseGot = in.F() }) == nil && falseGot == 99,
		"planning: lazy:\"false\" keeps ordinary function-key semantics")
}

func testLazyResolution(ck taskcheck.Check) {
	root := dig.New()
	ck(root.Provide(func() *lzCfg { return &lzCfg{V: "root-cfg"} }) == nil,
		"resolution: root unnamed config provided")
	ck(root.Provide(func() *lzNamedCfg { return &lzNamedCfg{V: "root-named"} }, dig.Name("lz-named")) == nil,
		"resolution: root named config provided")

	itemACalls := 0
	ck(root.Provide(func() lzGroupItem {
		itemACalls++
		return lzGroupItem{Name: "a"}
	}, dig.Group("lz-items")) == nil, "resolution: root group member a")

	softCalls := 0
	ck(root.Provide(func() lzGroupItem {
		softCalls++
		return lzGroupItem{Name: "soft-1"}
	}, dig.Group("lz-soft")) == nil, "resolution: root soft-group member provider")

	ck(root.Provide(newLzSvc) == nil, "resolution: root service with all lazy handles")

	// A root-only constructor (no child copy) whose lazy fields must keep
	// binding root even when first requested through the child scope.
	ck(root.Provide(func(in lzRootOnlyIn) *lzRootOnly {
		return &lzRootOnly{Cfg: in.Cfg, Named: in.Named}
	}) == nil, "resolution: root-only lazy service provided")

	child := root.Scope("request")
	ck(child.Provide(func() *lzCfg { return &lzCfg{V: "child-cfg"} }) == nil,
		"resolution: child unnamed config shadows root")
	ck(child.Provide(func() *lzNamedCfg { return &lzNamedCfg{V: "child-named"} }, dig.Name("lz-named")) == nil,
		"resolution: child named config shadows root")
	ck(child.Provide(func() lzGroupItem { return lzGroupItem{Name: "b"} }, dig.Group("lz-items")) == nil,
		"resolution: child group member b")
	ck(child.Decorate(func(c *lzCfg) *lzCfg {
		return &lzCfg{V: c.V + "+dec"}
	}) == nil, "resolution: child config decorator registered")
	ck(child.Provide(newLzSvc) == nil, "resolution: child own service captures child scope")

	var rs, cs *lzSvc
	ck(root.Invoke(func(s *lzSvc) { rs = s }) == nil && rs != nil,
		"resolution: root Invoke builds root service")
	ck(child.Invoke(func(s *lzSvc) { cs = s }) == nil && cs != nil && rs != cs,
		"resolution: child Invoke builds a distinct child service")

	// The critical ownership rule: the root-provided constructor is first
	// requested by the child here, but its lazy handles were created with
	// the constructor's OrigScope (root), so they must resolve root named
	// values and must NOT see the child provider or child decorator.
	var rootOnlyFromChild *lzRootOnly
	ck(child.Invoke(func(x *lzRootOnly) { rootOnlyFromChild = x }) == nil && rootOnlyFromChild != nil,
		"resolution: root-only constructor requested from child succeeds")
	roc, rocErr := rootOnlyFromChild.Cfg()
	ck(rocErr == nil && roc != nil && roc.V == "root-cfg",
		"resolution: root constructor's lazy handle stays bound to root when requested by child: "+fmt.Sprint(roc, rocErr))
	ron, ronErr := rootOnlyFromChild.Named()
	ck(ronErr == nil && ron != nil && ron.V == "root-named",
		"resolution: root constructor's named lazy handle stays bound to root name: "+fmt.Sprint(ronErr))

	// Root-provided constructor's lazy fields bind the root scope even
	// though the service was first requested from the child? Here rs is
	// requested at root; the ownership rule is also exercised by the
	// example and the child-vs-root handle assertions below.
	rc, rErr := rs.Cfg()
	ck(rErr == nil && rc != nil && rc.V == "root-cfg",
		"resolution: root lazy handle resolves root config (no child override/decorator): "+fmt.Sprint(rErr))

	rn, rnErr := rs.Named()
	ck(rnErr == nil && rn != nil && rn.V == "root-named",
		"resolution: root named lazy handle resolves root name: "+fmt.Sprint(rnErr))

	ri, riErr := rs.Items()
	riSet := lzNameSet(ri)
	ck(riErr == nil && len(ri) == 1 && riSet["a"],
		"resolution: root lazy group sees only root members: "+fmt.Sprint(ri, riErr))

	// Soft group: injection/call must not construct providers; only
	// already-committed members are observed.
	softBefore, softErr := rs.Soft()
	ck(softErr == nil && softBefore != nil && len(softBefore) == 0 && softCalls == 0,
		"resolution: soft lazy group returns empty non-nil slice and never constructs providers")

	emptyGroup, emptyErr := rs.Empty()
	ck(emptyErr == nil && emptyGroup != nil && len(emptyGroup) == 0,
		"resolution: lazy group with no members returns non-nil empty slice, nil")

	// A strong group consumer constructs the soft-group providers; the
	// soft lazy handle must observe them on the next evaluation.
	var strongSoft []lzGroupItem
	ck(root.Invoke(func(in lzStrongSoftIn) { strongSoft = in.Items }) == nil &&
		len(strongSoft) == 1 && strongSoft[0].Name == "soft-1" && softCalls == 1,
		"resolution: strong group consumer constructs the soft member")

	softAfter, softAfterErr := rs.Soft()
	ck(softAfterErr == nil && len(softAfter) == 1 && softAfter[0].Name == "soft-1" && softCalls == 1,
		"resolution: soft lazy group observes already-constructed member on next call")

	// Child-provided service's handles capture the child scope, including
	// the child provider and the child decorator path.
	cc, ccErr := cs.Cfg()
	ck(ccErr == nil && cc != nil && cc.V == "child-cfg+dec",
		"resolution: child lazy handle uses child provider and child decorator: "+fmt.Sprint(cc, ccErr))

	cn, cnErr := cs.Named()
	ck(cnErr == nil && cn != nil && cn.V == "child-named",
		"resolution: child named lazy handle resolves child name: "+fmt.Sprint(cnErr))

	ci, ciErr := cs.Items()
	ciSet := lzNameSet(ci)
	ck(ciErr == nil && len(ci) == 2 && ciSet["a"] && ciSet["b"],
		"resolution: child lazy group sees child and root members: "+fmt.Sprint(ci, ciErr))

	// Non-optional missing target: handle injection succeeded above; the
	// call returns zero T plus the original recognizable missing error.
	mv, mvErr := rs.Miss()
	ck(mvErr != nil && mv == nil, "resolution: missing non-optional lazy target returns zero T and error")
	var digErr dig.Error
	ck(errors.As(mvErr, &digErr), "resolution: missing handle error is recognizable as dig.Error")
	ck(strings.Contains(mvErr.Error(), "lzNope") && strings.Contains(mvErr.Error(), "missing type"),
		"resolution: missing error names the target type: "+mvErr.Error())

	ov, ovErr := rs.Opt()
	ck(ovErr == nil && ov == nil, "resolution: optional lazy target missing returns zero T, nil")

	// Late registration after a failed evaluation must be picked up by the
	// next handle call (the handle does not freeze the provider table).
	ck(root.Provide(func() *lzNope { return &lzNope{} }) == nil,
		"resolution: late Provide of previously missing target")
	mv2, mv2Err := rs.Miss()
	ck(mv2Err == nil && mv2 != nil, "resolution: handle finds late-registered target on next call")
	mv3, mv3Err := rs.Miss()
	ck(mv3Err == nil && mv3 == mv2, "resolution: successful lazy target is cached through dig")

	// Constructor failure retry: no sync.Once-style memoization.
	flakyAttempts := 0
	flakyErr := errors.New("lz-flaky-external-boom")
	fc := dig.New()
	ck(fc.Provide(func() (*lzFlaky, error) {
		flakyAttempts++
		if flakyAttempts < 2 {
			return nil, flakyErr
		}
		return &lzFlaky{Ok: true}, nil
	}) == nil, "resolution: flaky constructor provided")
	ck(fc.Provide(func(in lzFlakyIn) *lzFlakyHolder { return &lzFlakyHolder{F: in.F} }) == nil,
		"resolution: flaky lazy holder provided")
	var fh *lzFlakyHolder
	ck(fc.Invoke(func(h *lzFlakyHolder) { fh = h }) == nil && fh != nil,
		"resolution: flaky holder injected")
	fv, fErr := fh.F()
	ck(fErr != nil && errors.Is(fErr, flakyErr) && fv == nil && flakyAttempts == 1,
		"resolution: first handle call returns the constructor failure")
	fv2, fErr2 := fh.F()
	ck(fErr2 == nil && fv2 != nil && fv2.Ok && flakyAttempts == 2,
		"resolution: handle retries constructor after external condition is fixed")
	fv3, fErr3 := fh.F()
	ck(fErr3 == nil && fv3 == fv2 && flakyAttempts == 2,
		"resolution: retry success is cached and constructor not called again")

	// A lazy field inside a decorator's parameter struct resolves through
	// the decorator's own scope and the normal lookup path.
	dc := dig.New()
	ck(dc.Provide(func() *lzCfg { return &lzCfg{V: "dec-base"} }) == nil,
		"resolution: decorator container base config")
	decLazyCalls := 0
	ck(dc.Decorate(func(in lzDecLazyIn, c *lzCfg) *lzCfg {
		decLazyCalls++
		dv, dErr := in.Cfg()
		ck(dErr == nil && dv != nil && dv.V == "dec-base",
			"resolution: lazy handle inside decorator resolves in decorator scope: "+fmt.Sprint(dv, dErr))
		return &lzCfg{V: c.V + "-decorated"}
	}) == nil, "resolution: decorator with lazy field registered")
	var dcfg *lzCfg
	ck(dc.Invoke(func(c *lzCfg) { dcfg = c }) == nil &&
		dcfg != nil && dcfg.V == "dec-base-decorated" && decLazyCalls == 1,
		"resolution: decorator path applies and its lazy field works")
}

func testLazyRuntimeCycle(ck taskcheck.Check) {
	// Canonical dynamic cycle: A calls its lazy B handle while A is still
	// constructing; B strongly depends on A.
	early := true
	cc := dig.New()
	csc := cc.Scope("lz-cycle")
	var cyA *lzCyA
	ck(csc.Provide(func(in lzCyAIn) (*lzCyA, error) {
		a := &lzCyA{HB: in.HB}
		if early {
			if _, e := in.HB(); e != nil {
				return nil, e
			}
		}
		return a, nil
	}) == nil, "runtime_cycle: cyclic-mixed A provider registers")
	ck(csc.Provide(func(a *lzCyA) *lzCyB { return &lzCyB{A: a} }) == nil,
		"runtime_cycle: B strong provider registers")

	cycleErr := csc.Invoke(func(a *lzCyA) { cyA = a })
	ck(cycleErr != nil, "runtime_cycle: early handle evaluation fails Invoke (no recursion/hang)")
	var lce *dig.LazyCycleError
	ck(errors.As(cycleErr, &lce), "runtime_cycle: error chain contains *dig.LazyCycleError")
	ck(dig.IsCycleDetected(cycleErr), "runtime_cycle: IsCycleDetected recognizes the lazy cycle")
	ck(lce != nil && len(lce.Path) >= 3, fmt.Sprintf("runtime_cycle: path has evaluation steps, got %d", func() int {
		if lce != nil {
			return len(lce.Path)
		}
		return 0
	}()))
	if lce != nil {
		pathText := lce.Error()
		ck(strings.Contains(pathText, "lzCyA") && strings.Contains(pathText, "lzCyB"),
			"runtime_cycle: path names dependency types in evaluation order")
		ck(strings.Contains(pathText, `scope "lz-cycle"`), "runtime_cycle: path records the owning scope")
		ck(lce.Path[1].Lazy, "runtime_cycle: the middle step is the lazy edge")
		ck(lce.Path[0].FuncName == lce.Path[len(lce.Path)-1].FuncName,
			"runtime_cycle: path closes at the same construction identity")
		ck(lce.Path[0].Type != nil && lce.Path[0].ScopeName == "lz-cycle",
			"runtime_cycle: path entry carries type and scope")
	}

	// Stack/marker reset: flip the early-call condition and retry in the
	// same container; the old cycle must not be reported again.
	early = false
	cyA = nil
	retryErr := csc.Invoke(func(a *lzCyA) { cyA = a })
	ck(retryErr == nil && cyA != nil,
		"runtime_cycle: next Invoke succeeds after cycle failure (inflight stack reset): "+fmt.Sprint(retryErr))
	b, bErr := cyA.HB()
	ck(bErr == nil && b != nil && b.A == cyA,
		"runtime_cycle: post-construction handle call builds B against the finished A")
	b2, b2Err := cyA.HB()
	ck(b2Err == nil && b2 == b, "runtime_cycle: repeated handle call reuses cached B")

	// Named variant: path entries carry name information.
	nEarly := true
	nc := dig.New()
	ncs := nc.Scope("lz-named-cycle")
	ck(ncs.Provide(func(in lzNCyAIn) (*lzNCyA, error) {
		a := &lzNCyA{HB: in.HB}
		if nEarly {
			if _, e := in.HB(); e != nil {
				return nil, e
			}
		}
		return a, nil
	}, dig.Name("lz-na")) == nil, "runtime_cycle: named cyclic A provided")
	ck(ncs.Provide(func(in lzNCyBIn) *lzNCyB { return &lzNCyB{A: in.A} }, dig.Name("lz-nb")) == nil,
		"runtime_cycle: named cyclic B provided")
	nErr := ncs.Invoke(func(in lzNCyInvokeIn) {})
	var nlce *dig.LazyCycleError
	ck(errors.As(nErr, &nlce), "runtime_cycle: named cycle yields *LazyCycleError")
	if nlce != nil && len(nlce.Path) >= 3 {
		ck(nlce.Path[0].Name == "lz-na", "runtime_cycle: opening path entry carries name lz-na")
		ck(nlce.Path[1].Name == "lz-nb" && nlce.Path[1].Lazy,
			"runtime_cycle: lazy path step carries name lz-nb")
		ck(nlce.Path[len(nlce.Path)-1].Name == "lz-na",
			"runtime_cycle: closing path entry carries name lz-na")
		ck(strings.Contains(nErr.Error(), `name="lz-nb"`),
			"runtime_cycle: error text includes the named dependency")
	}
	nEarly = false
	ck(ncs.Invoke(func(in lzNCyInvokeIn) {}) == nil, "runtime_cycle: named cycle recovers on retry")

	// Group variant: path entries carry group information.
	gEarly := true
	gc := dig.New()
	gcs := gc.Scope("lz-group-cycle")
	ck(gcs.Provide(func(in lzGCyAIn) (*lzGCyA, error) {
		a := &lzGCyA{HG: in.HG}
		if gEarly {
			if _, e := in.HG(); e != nil {
				return nil, e
			}
		}
		return a, nil
	}) == nil, "runtime_cycle: group-cyclic A provided")
	ck(gcs.Provide(func(a *lzGCyA) *lzGCyItem { return &lzGCyItem{A: a} }, dig.Group("lz-gc")) == nil,
		"runtime_cycle: group member provided")
	gErr := gcs.Invoke(func(a *lzGCyA) {})
	var glce *dig.LazyCycleError
	ck(errors.As(gErr, &glce), "runtime_cycle: group cycle yields *LazyCycleError")
	if glce != nil && len(glce.Path) >= 3 {
		ck(glce.Path[1].Group == "lz-gc" && glce.Path[1].Lazy,
			"runtime_cycle: lazy group path step carries group lz-gc")
		ck(strings.Contains(gErr.Error(), `group="lz-gc"`),
			"runtime_cycle: error text includes the group")
		ck(glce.Path[0].FuncName == glce.Path[len(glce.Path)-1].FuncName,
			"runtime_cycle: group cycle closes at same identity")
	}
	gEarly = false
	ck(gcs.Invoke(func(a *lzGCyA) {}) == nil, "runtime_cycle: group cycle recovers on retry")

	// With RecoverFromPanics, a panic raised while evaluating the cycle
	// chain is converted to PanicError and the inflight stack is reset.
	panicCycle := true
	pc := dig.New(dig.RecoverFromPanics())
	pcs := pc.Scope("lz-panic-cycle")
	var pcA *lzPCyA
	ck(pcs.Provide(func(in lzPCyAIn) (*lzPCyA, error) {
		a := &lzPCyA{HB: in.HB}
		if panicCycle {
			_, cycErr := in.HB()
			panic(cycErr)
		}
		return a, nil
	}) == nil, "runtime_cycle: panic-reset A provided")
	ck(pcs.Provide(func(a *lzPCyA) *lzPCyB { return &lzPCyB{A: a} }) == nil,
		"runtime_cycle: panic-reset B provided")
	pErr := pcs.Invoke(func(a *lzPCyA) { pcA = a })
	var pe dig.PanicError
	ck(errors.As(pErr, &pe), "runtime_cycle: panic is converted to dig.PanicError")
	var panicLCE *dig.LazyCycleError
	if payload, ok := pe.Panic.(error); ok {
		ck(errors.As(payload, &panicLCE), "runtime_cycle: cycle chain survives inside panic payload")
	}
	ck(panicLCE != nil && len(panicLCE.Path) >= 3, "runtime_cycle: converted panic carries cycle path")
	panicCycle = false
	pcA = nil
	ck(pcs.Invoke(func(a *lzPCyA) { pcA = a }) == nil && pcA != nil,
		"runtime_cycle: Invoke succeeds after recovered panic (markers reset)")
	pb, pbErr := pcA.HB()
	ck(pbErr == nil && pb != nil && pb.A == pcA,
		"runtime_cycle: handle works after RecoverFromPanics reset")

	// Without RecoverFromPanics the original panic convention is kept:
	// the panic propagates to the caller, and unwind defers reset the
	// tracker so the container remains usable.
	plainPanic := true
	pn := dig.New()
	ck(pn.Provide(func(in lzPanicAIn) (*lzPanicA, error) {
		if plainPanic {
			panic("lz-plain-panic")
		}
		return &lzPanicA{}, nil
	}) == nil, "runtime_cycle: plain-panic A provided")
	ck(pn.Provide(func() *lzPanicB { return &lzPanicB{} }) == nil,
		"runtime_cycle: plain-panic B provided")
	var recovered any
	func() {
		defer func() { recovered = recover() }()
		_ = pn.Invoke(func(a *lzPanicA) {})
	}()
	ck(recovered != nil && fmt.Sprint(recovered) == "lz-plain-panic",
		"runtime_cycle: without panic conversion the original panic propagates")
	plainPanic = false
	var pnA *lzPanicA
	pnErr := pn.Invoke(func(a *lzPanicA) { pnA = a })
	ck(pnErr == nil && pnA != nil,
		"runtime_cycle: container usable after panic unwind (no stale cycle marker)")

	// A cycle reached through a Decorate resolution path is reported the
	// same way; the decorator inflight marker is reset on failure and the
	// next invocation succeeds.
	decEarly := true
	decCalls := 0
	dn := dig.New()
	dcs := dn.Scope("lz-dec-cycle")
	var dcyA *lzDCyA
	ck(dcs.Provide(func(in lzDCyAIn) (*lzDCyA, error) {
		a := &lzDCyA{HB: in.HB}
		if decEarly {
			if _, e := in.HB(); e != nil {
				return nil, e
			}
		}
		return a, nil
	}) == nil, "runtime_cycle: decorator-path cyclic A provided")
	ck(dcs.Provide(func(a *lzDCyA) *lzDCyB { return &lzDCyB{A: a} }) == nil,
		"runtime_cycle: decorator-path B provided")
	ck(dcs.Decorate(func(in lzDCyDecIn) *lzDCyA {
		decCalls++
		return in.A
	}) == nil, "runtime_cycle: decorator registered over cyclic A")
	dErr := dcs.Invoke(func(a *lzDCyA) {})
	var dlce *dig.LazyCycleError
	ck(errors.As(dErr, &dlce) && dig.IsCycleDetected(dErr),
		"runtime_cycle: cycle through Decorate path yields LazyCycleError/IsCycleDetected")
	ck(dlce != nil && len(dlce.Path) >= 3, "runtime_cycle: decorator-path cycle has path")
	ck(decCalls == 0, "runtime_cycle: decorator body not entered while its dependency cycle fails")
	decEarly = false
	dErr2 := dcs.Invoke(func(a *lzDCyA) { dcyA = a })
	ck(dErr2 == nil && dcyA != nil && decCalls == 1,
		"runtime_cycle: decorator path retries successfully after failure reset")
	db, dbErr := dcyA.HB()
	ck(dbErr == nil && db != nil && db.A == dcyA,
		"runtime_cycle: handle after decorator recovery resolves B against decorated A")
}
