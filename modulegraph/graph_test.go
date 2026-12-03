package modulegraph_test

import (
	"errors"
	"strconv"
	"strings"
	"sync"
	"sync/atomic"
	"testing"

	"go.starlark.net/modulegraph"
	"go.starlark.net/starlark"
	"go.starlark.net/task_support/taskcheck"
)

// strPtr returns a pointer to s, for building Reload change sets.
func strPtr(s string) *string { return &s }

// callHandle invokes the module's handle global on a fresh request thread and
// returns its string result. The thread has no Load function: a published
// function must run entirely against the frozen globals of its own snapshot.
func callHandle(t *testing.T, globals starlark.StringDict) string {
	t.Helper()
	handle, ok := globals["handle"]
	if !ok {
		t.Fatal("module has no handle global")
	}
	v, err := starlark.Call(&starlark.Thread{Name: "request"}, handle, nil, nil)
	if err != nil {
		t.Fatalf("handle failed: %v", err)
	}
	return v.String()
}

func mustGlobals(t *testing.T, snap *modulegraph.Snapshot, name string) starlark.StringDict {
	t.Helper()
	g, ok := snap.Globals(name)
	if !ok {
		t.Fatalf("snapshot v%d does not expose module %q", snap.Version(), name)
	}
	return g
}

// printRecorder is a thread-safe Options.Print sink.
type printRecorder struct {
	mu   sync.Mutex
	msgs []string
}

func (p *printRecorder) callback() func(module, message string) {
	return func(module, message string) {
		p.mu.Lock()
		defer p.mu.Unlock()
		p.msgs = append(p.msgs, module+": "+message)
	}
}

func (p *printRecorder) messages() []string {
	p.mu.Lock()
	defer p.mu.Unlock()
	out := make([]string, len(p.msgs))
	copy(out, p.msgs)
	return out
}

func (p *printRecorder) count(module string) int {
	prefix := module + ":"
	n := 0
	for _, m := range p.messages() {
		if strings.HasPrefix(m, prefix) {
			n++
		}
	}
	return n
}

// diamondSources is a four-module graph with a shared leaf:
// app -> {svc/left, svc/right} -> lib/leaf. Every module prints once at
// initialization and exports a pointer-typed value (a list) so value
// identity across generations is observable.
func diamondSources(leafValue int) map[string]string {
	return map[string]string{
		"lib/leaf.star": `
print("leaf init")
value = ` + itoa(leafValue) + `
box = []
`,
		"svc/left.star": `
load("../lib/leaf.star", "value")
print("left init")
doubled = value * 2
mark = []
`,
		"svc/right.star": `
load("../lib/leaf.star", "value")
print("right init")
doubled = value * 2
mark = []
`,
		"app.star": `
load("./svc/left.star", left="doubled")
load("./svc/right.star", right="doubled")
print("app init")
def handle():
    return left + right
`,
	}
}

func itoa(i int) string { return strconv.Itoa(i) }

// TestGraphInvalidation verifies precise recomputation: only modules whose
// bytes changed, plus their reverse-reachable dependents, are re-initialized;
// everything else keeps its frozen export identity and does not print again.
func TestGraphInvalidation(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		rec := &printRecorder{}
		mgr, err := modulegraph.New(diamondSources(1), []string{"app.star"},
			modulegraph.Options{Print: rec.callback()})
		if err != nil {
			t.Fatalf("New: %v", err)
		}

		snap1 := mgr.Current()
		c.Check(snap1.Version() == 1, "first published version is 1, got %d", snap1.Version())
		c.Check(callHandle(t, mustGlobals(t, snap1, "app.star")) == "4",
			"diamond v1 handle returns 4")

		// First candidate build: each module prints exactly once, the shared
		// leaf is initialized once despite two importers (diamond), and roots
		// drive dependency order.
		msgs := rec.messages()
		c.Check(len(msgs) == 4, "four top-level prints on first build, got %v", msgs)
		c.Check(rec.count("lib/leaf.star") == 1, "shared leaf initialized once")
		c.Check(rec.count("svc/left.star") == 1 && rec.count("svc/right.star") == 1,
			"both branches initialized once")
		c.Check(rec.count("app.star") == 1, "app initialized once")
		c.Check(strings.Join(msgs, "|") ==
			"lib/leaf.star: leaf init|svc/left.star: left init|"+
				"svc/right.star: right init|app.star: app init",
			"prints follow root/dependency order, got %v", msgs)

		leafBox1 := mustGlobals(t, snap1, "lib/leaf.star")["box"]
		leftMark1 := mustGlobals(t, snap1, "svc/left.star")["mark"]
		rightMark1 := mustGlobals(t, snap1, "svc/right.star")["mark"]
		handle1 := mustGlobals(t, snap1, "app.star")["handle"]

		// Change only the shared leaf: its reverse-reachable closure is the
		// whole graph, so every module is re-initialized.
		snap2, err := mgr.Reload(1, map[string]*string{
			"lib/leaf.star": strPtr(diamondSources(2)["lib/leaf.star"]),
		})
		if err != nil {
			t.Fatalf("leaf reload: %v", err)
		}
		c.Check(snap2.Version() == 2, "effective reload publishes version 2")
		c.Check(callHandle(t, mustGlobals(t, snap2, "app.star")) == "8",
			"unchanged entry function sees the new dependency")

		c.Check(rec.count("lib/leaf.star") == 2, "leaf re-initialized")
		c.Check(rec.count("svc/left.star") == 2, "left is a reverse dependent")
		c.Check(rec.count("svc/right.star") == 2, "right is a reverse dependent")
		c.Check(rec.count("app.star") == 2, "app is a reverse dependent")

		leafBox2 := mustGlobals(t, snap2, "lib/leaf.star")["box"]
		leftMark2 := mustGlobals(t, snap2, "svc/left.star")["mark"]
		rightMark2 := mustGlobals(t, snap2, "svc/right.star")["mark"]
		handle2 := mustGlobals(t, snap2, "app.star")["handle"]
		c.Check(leafBox2 != leafBox1, "re-initialized leaf gets fresh export value")
		c.Check(leftMark2 != leftMark1 && rightMark2 != rightMark1,
			"re-initialized dependents get fresh export values")
		c.Check(handle2 != handle1, "re-initialized app gets a fresh function")

		// The old snapshot's function still closes over the old module graph.
		c.Check(callHandle(t, mustGlobals(t, snap1, "app.star")) == "4",
			"old function still uses the old graph after publication")

		// Change only the entry module: leaf and both branches are untouched,
		// so their frozen export identities are reused and they do not print.
		appV3 := `
load("./svc/left.star", left="doubled")
load("./svc/right.star", right="doubled")
print("app init")
def handle():
    return left + right + 100
`
		snap3, err := mgr.Reload(2, map[string]*string{"app.star": strPtr(appV3)})
		if err != nil {
			t.Fatalf("app-only reload: %v", err)
		}
		c.Check(snap3.Version() == 3, "app-only change publishes version 3")
		c.Check(callHandle(t, mustGlobals(t, snap3, "app.star")) == "108",
			"new handle computes against reused branch values")
		c.Check(rec.count("app.star") == 3, "app re-initialized")
		c.Check(rec.count("lib/leaf.star") == 2 && rec.count("svc/left.star") == 2 &&
			rec.count("svc/right.star") == 2, "unchanged modules are not re-executed")

		c.Check(mustGlobals(t, snap3, "lib/leaf.star")["box"] == leafBox2,
			"leaf keeps identical frozen export identity")
		c.Check(mustGlobals(t, snap3, "svc/left.star")["mark"] == leftMark2,
			"left keeps identical frozen export identity")
		c.Check(mustGlobals(t, snap3, "svc/right.star")["mark"] == rightMark2,
			"right keeps identical frozen export identity")
		c.Check(mustGlobals(t, snap3, "app.star")["handle"] != handle2,
			"changed app gets a new function")

		// Empty update: same-content replacement plus deletion of an absent
		// module returns the very same snapshot and runs nothing.
		printsBefore := len(rec.messages())
		snapEmpty, err := mgr.Reload(3, map[string]*string{
			"lib/leaf.star": strPtr(diamondSources(2)["lib/leaf.star"]),
			"ghost.star":    nil,
		})
		if err != nil {
			t.Fatalf("empty reload: %v", err)
		}
		c.Check(snapEmpty == snap3, "empty update returns the same snapshot")
		c.Check(snapEmpty.Version() == 3, "empty update does not bump the version")
		c.Check(len(rec.messages()) == printsBefore, "empty update executes no module")

		// Roots are loaded in the caller's order.
		orderRec := &printRecorder{}
		orderMgr, err := modulegraph.New(map[string]string{
			"z/root.star": `print("z root")`,
			"a/root.star": `print("a root")`,
		}, []string{"z/root.star", "a/root.star"}, modulegraph.Options{Print: orderRec.callback()})
		if err != nil {
			t.Fatalf("ordered roots New: %v", err)
		}
		c.Check(strings.Join(orderRec.messages(), "|") ==
			"z/root.star: z root|a/root.star: a root",
			"roots load in the caller's order, got %v", orderRec.messages())
		_, zOK := orderMgr.Current().Globals("z/root.star")
		_, aOK := orderMgr.Current().Globals("a/root.star")
		c.Check(zOK && aOK, "both roots are exposed by the snapshot")
	})
}

// TestGraphPublication verifies whole-graph publication semantics: import
// edge changes, failure atomicity with retry, and stale-base rejection under
// concurrent updates.
func TestGraphPublication(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		// --- import edge add/remove and new-graph invalidation closure ---
		rec := &printRecorder{}
		sources := map[string]string{
			"lib/leaf.star": `
print("leaf init")
value = 1
box = []
`,
			"svc/left.star": `
load("../lib/leaf.star", "value")
print("left init")
l = value
mark = []
`,
			"svc/right.star": `
load("../lib/leaf.star", "value")
print("right init")
r = value
`,
			"app.star": `
load("./svc/left.star", left="l")
print("app init")
def handle():
    return left
`,
		}
		mgr, err := modulegraph.New(sources, []string{"app.star"},
			modulegraph.Options{Print: rec.callback()})
		if err != nil {
			t.Fatalf("New: %v", err)
		}
		snap1 := mgr.Current()
		_, rightReachable := snap1.Globals("svc/right.star")
		c.Check(!rightReachable, "unreachable module is not exposed")
		leafBox1 := mustGlobals(t, snap1, "lib/leaf.star")["box"]
		c.Check(callHandle(t, mustGlobals(t, snap1, "app.star")) == "1", "v1 handle")

		// Add an import edge: the new branch is initialized, the unchanged
		// shared leaf is reused (same identity, no extra print).
		appWithRight := `
load("./svc/left.star", left="l")
load("./svc/right.star", right="r")
print("app init")
def handle():
    return left + right
`
		snap2, err := mgr.Reload(1, map[string]*string{"app.star": strPtr(appWithRight)})
		if err != nil {
			t.Fatalf("edge add reload: %v", err)
		}
		c.Check(snap2.Version() == 2, "edge add published")
		c.Check(callHandle(t, mustGlobals(t, snap2, "app.star")) == "2",
			"newly linked branch contributes to the result")
		_, rightReachable = snap2.Globals("svc/right.star")
		c.Check(rightReachable, "newly reachable module is exposed")
		c.Check(mustGlobals(t, snap2, "lib/leaf.star")["box"] == leafBox1,
			"unchanged shared leaf keeps its export identity across the edge change")
		c.Check(rec.count("lib/leaf.star") == 1, "leaf not re-executed on edge add")
		c.Check(rec.count("svc/right.star") == 1, "newly reachable right initialized once")
		c.Check(rec.count("app.star") == 2, "edge-changing app re-initialized")

		// Remove the edge again: right disappears from the published graph.
		snap3, err := mgr.Reload(2, map[string]*string{"app.star": strPtr(sources["app.star"])})
		if err != nil {
			t.Fatalf("edge remove reload: %v", err)
		}
		_, rightReachable = snap3.Globals("svc/right.star")
		c.Check(!rightReachable, "edge removal hides the module again")
		c.Check(rec.count("svc/right.star") == 1,
			"unreachable module is not initialized on the next build")

		// Under the new graph, a leaf change invalidates leaf/left/app only.
		leafV2 := strings.Replace(sources["lib/leaf.star"], "value = 1", "value = 2", 1)
		snap4, err := mgr.Reload(3, map[string]*string{"lib/leaf.star": strPtr(leafV2)})
		if err != nil {
			t.Fatalf("leaf reload after edge change: %v", err)
		}
		c.Check(snap4.Version() == 4, "leaf change published")
		c.Check(callHandle(t, mustGlobals(t, snap4, "app.star")) == "2",
			"invalidation follows the new import graph")
		c.Check(rec.count("svc/right.star") == 1,
			"closure computed from the new graph: unreachable right untouched")
		c.Check(rec.count("svc/left.star") == 2 && rec.count("app.star") == 4,
			"reverse dependents in the new graph are re-initialized")

		// --- failures publish nothing and cache nothing ---
		failRec := &printRecorder{}
		failMgr, err := modulegraph.New(map[string]string{
			"lib/leaf.star": `print("leaf init")
value = 1
box = []`,
			"svc/left.star": `load("../lib/leaf.star", "value")
print("left init")
doubled = value * 2`,
			"app.star": `load("./svc/left.star", x="doubled")
print("app init")
def handle():
    return x`,
		}, []string{"app.star"}, modulegraph.Options{Print: failRec.callback()})
		if err != nil {
			t.Fatalf("failure-scenario New: %v", err)
		}
		before := failMgr.Current()
		c.Check(before.Version() == 1, "starting at version 1")

		// Runtime failure: the print already happened (external side effects
		// are not rolled back), but publication must not happen.
		boomLeaf := `print("leaf attempt")
fail("boom")
`
		_, err = failMgr.Reload(1, map[string]*string{"lib/leaf.star": strPtr(boomLeaf)})
		c.Check(err != nil && strings.Contains(err.Error(), "boom"),
			"runtime failure is reported, got %v", err)
		c.Check(failMgr.Current() == before && failMgr.Current().Version() == 1,
			"failed reload leaves the published snapshot in place")
		c.Check(failRec.count("lib/leaf.star") == 2,
			"failed candidate did run its top-level print")

		// Retry: nothing from the failed candidate was cached, so leaf is
		// re-executed from scratch and the build now succeeds.
		fixedLeaf := `print("leaf retry")
value = 5
box = []
`
		retrySnap, err := failMgr.Reload(1, map[string]*string{"lib/leaf.star": strPtr(fixedLeaf)})
		if err != nil {
			t.Fatalf("retry after failure: %v", err)
		}
		c.Check(retrySnap.Version() == 2, "retry publishes version 2")
		c.Check(failRec.count("lib/leaf.star") == 3,
			"failed candidate was not cached: retry re-executes leaf")
		c.Check(callHandle(t, mustGlobals(t, retrySnap, "app.star")) == "10",
			"retry build is fully functional")
		c.Check(failMgr.Current() == retrySnap, "retry snapshot is now current")

		// Parse failure: no module initializes, no print escapes.
		printsBefore := len(failRec.messages())
		_, err = failMgr.Reload(2, map[string]*string{"app.star": strPtr("def broken(")})
		c.Check(err != nil, "syntax error is reported, got nil")
		c.Check(failMgr.Current().Version() == 2, "parse failure publishes nothing")
		c.Check(len(failRec.messages()) == printsBefore,
			"parse failure runs no top-level code")

		// Missing dependency and cycle errors carry the full import path.
		_, err = failMgr.Reload(2, map[string]*string{
			"app.star": strPtr(`load("ghost.star", "x")
def handle():
    return x`),
		})
		c.Check(err != nil && strings.Contains(err.Error(), "app.star") &&
			strings.Contains(err.Error(), "ghost.star"),
			"missing-module error names the full import path, got %v", err)
		c.Check(failMgr.Current().Version() == 2, "missing-dependency failure publishes nothing")

		_, err = modulegraph.New(map[string]string{
			"a.star": `load("b.star", "x")`,
			"b.star": `load("a.star", "y")`,
		}, []string{"a.star"}, modulegraph.Options{})
		c.Check(err != nil && strings.Contains(err.Error(), "a.star -> b.star -> a.star"),
			"cycle error names the full import path, got %v", err)

		// A missing module nested several imports down reports the whole chain,
		// and deleting a still-reachable module fails atomically.
		deepMgr, err := modulegraph.New(map[string]string{
			"lib/leaf.star": `value = 1`,
			"svc/left.star": `load("../lib/missing.star", "value")`,
			"app.star":      `load("./svc/left.star", x="value")`,
		}, []string{"app.star"}, modulegraph.Options{})
		c.Check(err != nil && strings.Contains(err.Error(),
			"app.star -> svc/left.star -> lib/missing.star"),
			"nested missing-module error names the full import path, got %v", err)
		c.Check(deepMgr == nil, "New returns no manager on failure")

		delMgr, err := modulegraph.New(diamondSources(1), []string{"app.star"}, modulegraph.Options{})
		if err != nil {
			t.Fatalf("delete-scenario New: %v", err)
		}
		delSnap, err := delMgr.Reload(1, map[string]*string{"lib/leaf.star": nil})
		c.Check(err != nil && strings.Contains(err.Error(), "lib/leaf.star"),
			"deleting a reachable module is reported, got %v", err)
		c.Check(delSnap == nil && delMgr.Current().Version() == 1,
			"failed deletion publishes nothing")
		// The same deletion applied after the edge is removed is an empty-ish
		// update for the reachable graph and succeeds via a later change.
		singleApp := `print("app init")
def handle():
    return 0
`
		single, err := delMgr.Reload(1, map[string]*string{
			"app.star":      strPtr(singleApp),
			"lib/leaf.star": nil,
		})
		if err != nil {
			t.Fatalf("delete after edge removal: %v", err)
		}
		c.Check(single.Version() == 2 && callHandle(t, mustGlobals(t, single, "app.star")) == "0",
			"deleting an unreachable module together with an effective change publishes")
		_, stillThere := single.Globals("lib/leaf.star")
		c.Check(!stillThere, "deleted module is absent from the new snapshot")

		// Multiple roots sharing one module initialize it only once.
		sharedRec := &printRecorder{}
		sharedMgr, err := modulegraph.New(map[string]string{
			"lib/common.star": `print("common init")
shared = []`,
			"r1.star": `load("./lib/common.star", s="shared")`,
			"r2.star": `load("./lib/common.star", s="shared")`,
		}, []string{"r1.star", "r2.star"}, modulegraph.Options{Print: sharedRec.callback()})
		if err != nil {
			t.Fatalf("shared-root New: %v", err)
		}
		c.Check(sharedRec.count("lib/common.star") == 1,
			"module shared by two roots initializes once")
		g1, _ := sharedMgr.Current().Globals("r1.star")
		g2, _ := sharedMgr.Current().Globals("r2.star")
		c.Check(g1 != nil && g2 != nil, "both roots are reachable")

		// --- path validation ---
		for _, bad := range []string{"", ".", "..", "../escape.star", "/abs.star",
			"dir//x.star", "dir/../x.star", "x/"} {
			_, err = modulegraph.New(map[string]string{bad: "x = 1"},
				[]string{"app.star"}, modulegraph.Options{})
			c.Check(err != nil, "invalid source key %q rejected", bad)
		}
		_, err = modulegraph.New(map[string]string{"app.star": "x=1"},
			[]string{"a/../app.star"}, modulegraph.Options{})
		c.Check(err != nil, "unclean root rejected")
		_, err = modulegraph.New(map[string]string{
			"svc/left.star": `load("../../escape.star", "x")`,
			"app.star":      `load("./svc/left.star", x="x")`,
		}, []string{"app.star"}, modulegraph.Options{})
		c.Check(err != nil && strings.Contains(err.Error(), "escapes the virtual root"),
			"load escaping the virtual root rejected, got %v", err)

		// --- stale base and concurrent same-base updates ---
		staleMgr, err := modulegraph.New(diamondSources(1), []string{"app.star"},
			modulegraph.Options{Print: (&printRecorder{}).callback()})
		if err != nil {
			t.Fatalf("stale-scenario New: %v", err)
		}
		_, err = staleMgr.Reload(99, map[string]*string{"app.star": strPtr("x=1")})
		c.Check(errors.Is(err, modulegraph.ErrStale), "wrong base returns ErrStale, got %v", err)
		c.Check(staleMgr.Current().Version() == 1, "rejected stale reload changes nothing")

		type result struct {
			snap *modulegraph.Snapshot
			err  error
		}
		results := make(chan result, 2)
		var wg sync.WaitGroup
		wg.Add(2)
		go func() {
			defer wg.Done()
			s, e := staleMgr.Reload(1, map[string]*string{
				"lib/leaf.star": strPtr(diamondSources(7)["lib/leaf.star"]),
			})
			results <- result{s, e}
		}()
		go func() {
			defer wg.Done()
			s, e := staleMgr.Reload(1, map[string]*string{
				"lib/leaf.star": strPtr(diamondSources(9)["lib/leaf.star"]),
			})
			results <- result{s, e}
		}()
		wg.Wait()
		close(results)
		wins, stale := 0, 0
		var winner *modulegraph.Snapshot
		for r := range results {
			if errors.Is(r.err, modulegraph.ErrStale) {
				stale++
			} else if r.err == nil {
				wins++
				winner = r.snap
			} else {
				t.Fatalf("unexpected reload error: %v", r.err)
			}
		}
		c.Check(wins == 1 && stale == 1,
			"exactly one same-base update wins; the other gets ErrStale (wins=%d stale=%d)", wins, stale)
		c.Check(staleMgr.Current().Version() == 2, "concurrent updates are never merged")
		c.Check(winner == staleMgr.Current(), "winner is the published snapshot")
	})
}

// TestGraphSnapshots verifies snapshot isolation under concurrent reloads and
// in-flight requests, using channel barriers instead of sleeps.
func TestGraphSnapshots(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		// A Print callback that blocks inside the first print of the next
		// candidate build, letting the initial build's four prints through.
		var prints atomic.Int64
		entered := make(chan struct{})
		release := make(chan struct{})
		blockingPrint := func(module, message string) {
			if prints.Add(1) == 5 {
				close(entered)
				<-release
			}
		}

		mgr, err := modulegraph.New(diamondSources(1), []string{"app.star"},
			modulegraph.Options{Print: blockingPrint})
		if err != nil {
			t.Fatalf("New: %v", err)
		}
		snap1 := mgr.Current()
		app1 := mustGlobals(t, snap1, "app.star")
		c.Check(callHandle(t, app1) == "4", "v1 request result")

		// Start a reload that blocks inside the first top-level print while
		// holding the build lock.
		done := make(chan struct {
			snap *modulegraph.Snapshot
			err  error
		}, 1)
		go func() {
			s, e := mgr.Reload(1, map[string]*string{
				"lib/leaf.star": strPtr(diamondSources(2)["lib/leaf.star"]),
			})
			done <- struct {
				snap *modulegraph.Snapshot
				err  error
			}{s, e}
		}()
		<-entered

		// Current must stay available while a build (and its Print callback)
		// is blocked, and an in-flight request on the old graph completes.
		cur := mgr.Current()
		c.Check(cur == snap1 && cur.Version() == 1,
			"Current returns the published graph during a blocked build")
		c.Check(callHandle(t, mustGlobals(t, snap1, "app.star")) == "4",
			"in-flight request keeps using the complete old graph")

		// Publish the blocked generation, then publish two more on top of it.
		close(release)
		r := <-done
		if r.err != nil {
			t.Fatalf("blocked reload: %v", r.err)
		}
		snap2 := r.snap
		c.Check(snap2.Version() == 2 && callHandle(t, mustGlobals(t, snap2, "app.star")) == "8",
			"new requests use the new graph")

		snap3, err := mgr.Reload(2, map[string]*string{
			"lib/leaf.star": strPtr(diamondSources(3)["lib/leaf.star"]),
		})
		if err != nil {
			t.Fatalf("v3 reload: %v", err)
		}
		snap4, err := mgr.Reload(3, map[string]*string{
			"lib/leaf.star": strPtr(diamondSources(4)["lib/leaf.star"]),
		})
		if err != nil {
			t.Fatalf("v4 reload: %v", err)
		}
		c.Check(snap3.Version() == 3 && snap4.Version() == 4, "generations advance")

		// Several publications later, functions from each generation still
		// answer against their own module graph; the two generations never mix.
		c.Check(callHandle(t, mustGlobals(t, snap1, "app.star")) == "4",
			"snapshot v1 function after 3 more publications")
		c.Check(callHandle(t, mustGlobals(t, snap2, "app.star")) == "8",
			"snapshot v2 function after 2 more publications")
		c.Check(callHandle(t, mustGlobals(t, snap3, "app.star")) == "12",
			"snapshot v3 function after 1 more publication")
		c.Check(callHandle(t, mustGlobals(t, snap4, "app.star")) == "16",
			"current snapshot function")
		c.Check(mgr.Current() == snap4, "Current tracks the latest publication")

		// Globals hands out a mutable copy of the dict; frozen values inside
		// it are shared and cannot be mutated.
		g1 := mustGlobals(t, snap4, "app.star")
		origHandle := g1["handle"]
		g1["handle"] = starlark.None
		g2 := mustGlobals(t, snap4, "app.star")
		c.Check(g2["handle"] == origHandle, "mutating the returned dict cannot pollute the snapshot")

		leaf := mustGlobals(t, snap4, "lib/leaf.star")
		c.Check(leaf["box"].(*starlark.List).Append(starlark.MakeInt(1)) != nil,
			"exported values are frozen")
		leaf2 := mustGlobals(t, snap4, "lib/leaf.star")
		c.Check(leaf2["box"] == leaf["box"], "frozen value identity is stable across Globals calls")
		_, ok := snap4.Globals("does/not/exist.star")
		c.Check(!ok, "unknown module reports false")

		// The manager copies inputs and never aliases caller-owned maps,
		// slices or string pointers.
		src := diamondSources(1)
		roots := []string{"app.star"}
		isoMgr, err := modulegraph.New(src, roots, modulegraph.Options{})
		if err != nil {
			t.Fatalf("isolation New: %v", err)
		}
		src["app.star"] = "def handle():\n    return 'hijacked'"
		roots[0] = "lib/leaf.star"
		c.Check(callHandle(t, mustGlobals(t, isoMgr.Current(), "app.star")) == "4",
			"later mutation of caller sources and roots is invisible")

		change := map[string]*string{
			"lib/leaf.star": strPtr(diamondSources(2)["lib/leaf.star"]),
		}
		isoSnap, err := isoMgr.Reload(1, change)
		if err != nil {
			t.Fatalf("isolation reload: %v", err)
		}
		*change["lib/leaf.star"] = "value = 999\nbox = []"
		delete(change, "lib/leaf.star")
		c.Check(callHandle(t, mustGlobals(t, isoSnap, "app.star")) == "8",
			"later mutation of caller change set is invisible")
	})
}
