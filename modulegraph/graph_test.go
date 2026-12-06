package modulegraph_test

import (
	"errors"
	"strings"
	"sync"
	"sync/atomic"
	"testing"

	"go.starlark.net/modulegraph"
	"go.starlark.net/starlark"
	"go.starlark.net/task_support/taskcheck"
)

func strptr(s string) *string { return &s }

// printRecorder counts top-level print calls per module.
type printRecorder struct {
	mu     sync.Mutex
	counts map[string]int
}

func newPrintRecorder() *printRecorder { return &printRecorder{counts: make(map[string]int)} }

func (p *printRecorder) print(module, _ string) {
	p.mu.Lock()
	p.counts[module]++
	p.mu.Unlock()
}

func (p *printRecorder) count(module string) int {
	p.mu.Lock()
	defer p.mu.Unlock()
	return p.counts[module]
}

// callFn calls a zero-argument Starlark function from a snapshot module.
func callFn(snap *modulegraph.Snapshot, module, fn string) (starlark.Value, error) {
	g, ok := snap.Globals(module)
	if !ok {
		return nil, errors.New("module not in snapshot: " + module)
	}
	f, ok := g[fn]
	if !ok {
		return nil, errors.New("function not in module: " + fn)
	}
	return starlark.Call(&starlark.Thread{Name: "request"}, f, nil, nil)
}

// TestGraphInvalidation uses a diamond dependency with top-level
// prints to verify precise recomputation and value identity.
func TestGraphInvalidation(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		rec := newPrintRecorder()
		sources := map[string]string{
			"leaf.star":  "print(\"leaf\")\nvalue = 1\nbox = []\n",
			"left.star":  "load(\"leaf.star\", base=\"value\")\nprint(\"left\")\nvalue = base * 2\n",
			"right.star": "load(\"leaf.star\", base=\"value\")\nprint(\"right\")\nvalue = base * 3\n",
			"app.star": "load(\"left.star\", left=\"value\")\n" +
				"load(\"right.star\", right=\"value\")\n" +
				"\ndef handle():\n    return left + right\n",
			"util.star":   "print(\"util\")\ntag = \"u\"\n\ndef get():\n    return tag\n",
			"orphan.star": "value = 999\n",
		}
		mgr, err := modulegraph.New(sources, []string{"app.star", "util.star"}, modulegraph.Options{Print: rec.print})
		c.Check(err == nil, "New failed: %v", err)
		if err != nil {
			return
		}

		snap1 := mgr.Current()
		c.Check(snap1.Version() == 1, "initial version = %d, want 1", snap1.Version())
		c.Check(rec.count("leaf.star") == 1, "shared leaf initialized %d times in diamond, want 1", rec.count("leaf.star"))
		c.Check(rec.count("left.star") == 1 && rec.count("right.star") == 1 && rec.count("util.star") == 1,
			"initial prints: left=%d right=%d util=%d, want 1 each",
			rec.count("left.star"), rec.count("right.star"), rec.count("util.star"))

		v, err := callFn(snap1, "app.star", "handle")
		c.Check(err == nil && v.String() == "5", "handle() = %v (%v), want 5", v, err)

		// Mutating the caller's source map after New must not leak in.
		sources["app.star"] = "def handle():\n    return 999\n"
		delete(sources, "leaf.star")
		v, err = callFn(mgr.Current(), "app.star", "handle")
		c.Check(err == nil && v.String() == "5", "after caller mutation handle() = %v (%v), want 5", v, err)

		util1, ok := snap1.Globals("util.star")
		c.Check(ok, "util.star must be reachable")
		leaf1, _ := snap1.Globals("leaf.star")

		// Change only the leaf of the diamond.
		leaf2src := "print(\"leaf\")\nvalue = 10\nbox = []\n"
		snap2, err := mgr.Reload(1, map[string]*string{"leaf.star": strptr(leaf2src)})
		c.Check(err == nil, "reload failed: %v", err)
		if err != nil {
			return
		}
		c.Check(snap2.Version() == 2, "version after reload = %d, want 2", snap2.Version())
		c.Check(mgr.Current() == snap2, "Current must return the new snapshot")

		// Precise recomputation: leaf and its transitive dependents
		// re-run; the unrelated util module does not.
		c.Check(rec.count("leaf.star") == 2, "leaf initialized %d times, want 2", rec.count("leaf.star"))
		c.Check(rec.count("left.star") == 2 && rec.count("right.star") == 2,
			"dependents re-initialized: left=%d right=%d, want 2 each",
			rec.count("left.star"), rec.count("right.star"))
		c.Check(rec.count("util.star") == 1, "unaffected util initialized %d times, want 1", rec.count("util.star"))

		v, _ = callFn(snap2, "app.star", "handle")
		c.Check(v.String() == "50", "new handle() = %v, want 50", v)
		v, _ = callFn(snap1, "app.star", "handle")
		c.Check(v.String() == "5", "old snapshot handle() = %v, want 5", v)

		// Value identity: untouched modules reuse the same frozen
		// exports; changed modules get fresh values.
		util2, _ := snap2.Globals("util.star")
		c.Check(util1["get"] == util2["get"], "unchanged module must reuse frozen export identity")
		leaf2, _ := snap2.Globals("leaf.star")
		c.Check(leaf1["box"] != leaf2["box"], "changed module must export fresh values")

		// Globals returns a copy: caller mutations must not pollute.
		util2["tag"] = starlark.String("corrupt")
		delete(util2, "get")
		again, _ := snap2.Globals("util.star")
		c.Check(again["tag"] == starlark.String("u"), "caller mutation polluted the snapshot")
		_, ok = again["get"]
		c.Check(ok, "caller delete removed a snapshot entry")

		// Exported values are frozen; unreachable modules are hidden.
		c.Check(leaf2["box"].(*starlark.List).Append(starlark.None) != nil,
			"exported values must be frozen")
		_, ok = snap2.Globals("orphan.star")
		c.Check(!ok, "unreachable module must not be exposed")

		// Empty updates: same content, or deleting a nonexistent
		// source, return the same snapshot without re-execution.
		same, err := mgr.Reload(2, map[string]*string{"leaf.star": strptr(leaf2src), "ghost.star": nil})
		c.Check(err == nil && same == snap2, "empty update must return the same snapshot (err=%v)", err)
		c.Check(rec.count("leaf.star") == 2, "empty update re-executed modules")
		c.Check(mgr.Current().Version() == 2, "empty update bumped the version")
	})
}

// TestGraphPublication verifies whole-graph publication: import edge
// addition and removal, retry after failure, and two updates with the
// same base.
func TestGraphPublication(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		rec := newPrintRecorder()
		appV1 := "load(\"a.star\", a=\"value\")\nprint(\"app\")\n\ndef handle():\n    return a\n"
		mgr, err := modulegraph.New(map[string]string{
			"app.star": appV1,
			"a.star":   "print(\"a\")\nvalue = 1\n",
			"b.star":   "print(\"b\")\nvalue = 100\n",
		}, []string{"app.star"}, modulegraph.Options{Print: rec.print})
		c.Check(err == nil, "New failed: %v", err)
		if err != nil {
			return
		}
		snap1 := mgr.Current()
		v, _ := callFn(snap1, "app.star", "handle")
		c.Check(v.String() == "1", "handle() = %v, want 1", v)
		_, ok := snap1.Globals("b.star")
		c.Check(!ok, "unreachable b.star must not be exposed")
		c.Check(rec.count("b.star") == 0, "unreachable module was initialized")

		// Import edge swap: app now loads b instead of a.
		appV2 := "load(\"b.star\", b=\"value\")\nprint(\"app\")\n\ndef handle():\n    return b\n"
		snap2, err := mgr.Reload(1, map[string]*string{"app.star": strptr(appV2)})
		c.Check(err == nil && snap2.Version() == 2, "edge swap: snap=%v err=%v", snap2, err)
		c.Check(rec.count("b.star") == 1, "newly reachable b initialized %d times, want 1", rec.count("b.star"))
		_, ok = snap2.Globals("a.star")
		c.Check(!ok, "unreachable a.star still exposed")
		v, _ = callFn(snap2, "app.star", "handle")
		c.Check(v.String() == "100", "handle() = %v after edge swap, want 100", v)

		// Deleting the now-unreachable a.star changes sources but
		// must not re-initialize app: the invalidation closure
		// follows the new graph, where a is not a dependency.
		appPrints := rec.count("app.star")
		snap3, err := mgr.Reload(2, map[string]*string{"a.star": nil})
		c.Check(err == nil && snap3.Version() == 3, "delete: snap=%v err=%v", snap3, err)
		c.Check(rec.count("app.star") == appPrints, "invalidation closure must follow the new graph")
		v, _ = callFn(snap3, "app.star", "handle")
		c.Check(v.String() == "100", "handle() = %v, want 100", v)

		// Changing b, a dependency in the new graph, invalidates app.
		snap4, err := mgr.Reload(3, map[string]*string{"b.star": strptr("print(\"b\")\nvalue = 200\n")})
		c.Check(err == nil && snap4.Version() == 4, "dep change: snap=%v err=%v", snap4, err)
		c.Check(rec.count("app.star") == appPrints+1, "dependent not re-initialized after dep change")
		v, _ = callFn(snap4, "app.star", "handle")
		c.Check(v.String() == "200", "handle() = %v, want 200", v)

		// A missing dependency fails the whole update with the full
		// import path; nothing is published or executed.
		bPrints := rec.count("b.star")
		_, err = mgr.Reload(4, map[string]*string{"b.star": strptr("load(\"ghost.star\", g=\"value\")\nvalue = g\n")})
		c.Check(err != nil, "missing dependency must fail the update")
		if err != nil {
			c.Check(strings.Contains(err.Error(), "app.star") &&
				strings.Contains(err.Error(), "b.star") &&
				strings.Contains(err.Error(), "ghost.star"),
				"error must carry the full import path, got: %v", err)
		}
		c.Check(mgr.Current() == snap4, "failed update changed the published snapshot")
		c.Check(rec.count("b.star") == bPrints, "failed link still executed modules")

		// An initialization failure publishes nothing; the retry
		// re-executes the unpublished initialization.
		boom := "print(\"b\")\nvalue = 1 // 0\n"
		_, err = mgr.Reload(4, map[string]*string{"b.star": strptr(boom)})
		c.Check(err != nil, "failing initialization must fail the update")
		c.Check(rec.count("b.star") == bPrints+1, "top-level print should have run once, ran %d", rec.count("b.star")-bPrints)
		c.Check(mgr.Current() == snap4, "failed init changed the published snapshot")
		_, err = mgr.Reload(4, map[string]*string{"b.star": strptr(boom)})
		c.Check(err != nil, "retry of failing init must fail again")
		c.Check(rec.count("b.star") == bPrints+2, "retry must re-execute unpublished initialization")

		// The fixed graph publishes as a whole.
		snap5, err := mgr.Reload(4, map[string]*string{"b.star": strptr("print(\"b\")\nvalue = 7\n")})
		c.Check(err == nil && snap5.Version() == 5, "recovery: snap=%v err=%v", snap5, err)
		v, _ = callFn(snap5, "app.star", "handle")
		c.Check(v.String() == "7", "handle() = %v after recovery, want 7", v)

		// Two updates with the same base: the second one is stale.
		won, err := mgr.Reload(5, map[string]*string{"b.star": strptr("print(\"b\")\nvalue = 10\n")})
		c.Check(err == nil && won.Version() == 6, "first same-base update: snap=%v err=%v", won, err)
		_, err = mgr.Reload(5, map[string]*string{"b.star": strptr("print(\"b\")\nvalue = 20\n")})
		c.Check(errors.Is(err, modulegraph.ErrStale), "second same-base update: err = %v, want ErrStale", err)
		_, err = mgr.Reload(3, map[string]*string{"b.star": strptr("print(\"b\")\nvalue = 30\n")})
		c.Check(errors.Is(err, modulegraph.ErrStale), "old base: err = %v, want ErrStale", err)
		v, _ = callFn(mgr.Current(), "app.star", "handle")
		c.Check(v.String() == "10", "stale update must not be published, handle() = %v", v)

		// Cycles are rejected with the full import path.
		_, err = modulegraph.New(map[string]string{
			"x.star": "load(\"y.star\", y=\"v\")\nv = y\n",
			"y.star": "load(\"x.star\", x=\"v\")\nv = x\n",
		}, []string{"x.star"}, modulegraph.Options{})
		c.Check(err != nil && strings.Contains(err.Error(), "x.star") && strings.Contains(err.Error(), "y.star"),
			"cycle error must carry the import path, got: %v", err)

		// Loads must not escape the virtual root.
		_, err = modulegraph.New(map[string]string{
			"app.star": "load(\"../outside.star\", x=\"v\")\n",
		}, []string{"app.star"}, modulegraph.Options{})
		c.Check(err != nil, "load escaping the virtual root must fail")
	})
}

// TestGraphSnapshots schedules builds against in-flight requests with
// channel barriers and calls Starlark functions from old and new
// snapshots.
func TestGraphSnapshots(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		var handler atomic.Value // func(module, msg string); nil means pass through
		opts := modulegraph.Options{Print: func(module, msg string) {
			if h := handler.Load(); h != nil {
				h.(func(string, string))(module, msg)
			}
		}}
		mgr, err := modulegraph.New(map[string]string{
			"leaf.star": "value = 1\nbox = []\n",
			"app.star": "load(\"leaf.star\", v=\"value\", box=\"box\")\n" +
				"\ndef handle():\n    return v\n" +
				"\ndef items():\n    return box\n",
		}, []string{"app.star"}, opts)
		c.Check(err == nil, "New failed: %v", err)
		if err != nil {
			return
		}

		snap1 := mgr.Current()
		leaf1, _ := snap1.Globals("leaf.star")

		// Block a reload mid-build inside the print callback.
		entered := make(chan struct{})
		release := make(chan struct{})
		handler.Store(func(module, _ string) {
			if module == "leaf.star" {
				close(entered)
				<-release
			}
		})
		type reloadResult struct {
			snap *modulegraph.Snapshot
			err  error
		}
		done := make(chan reloadResult, 1)
		go func() {
			snap, err := mgr.Reload(1, map[string]*string{
				"leaf.star": strptr("print(\"leaf-v2\")\nvalue = 2\nbox = []\n"),
			})
			done <- reloadResult{snap, err}
		}()
		<-entered // the build is now blocked inside the print callback

		// Current must still serve the published graph, and an
		// in-flight request on it sees the complete old generation.
		mid := mgr.Current()
		c.Check(mid.Version() == 1, "Current during build has version %d, want 1", mid.Version())
		v, err := callFn(mid, "app.star", "handle")
		c.Check(err == nil && v.String() == "1", "in-flight request saw %v (%v), want 1", v, err)

		handler.Store(func(string, string) {}) // disarm before releasing
		close(release)
		r := <-done
		c.Check(r.err == nil && r.snap.Version() == 2, "reload: snap=%v err=%v", r.snap, r.err)

		snap2 := mgr.Current()
		v, _ = callFn(snap2, "app.star", "handle")
		c.Check(v.String() == "2", "new snapshot handle() = %v, want 2", v)
		v, _ = callFn(snap1, "app.star", "handle")
		c.Check(v.String() == "1", "old snapshot handle() = %v, want 1", v)

		// Each snapshot is internally consistent: no mixing of the
		// two generations' exports.
		leaf2, _ := snap2.Globals("leaf.star")
		it1, _ := callFn(snap1, "app.star", "items")
		it2, _ := callFn(snap2, "app.star", "items")
		c.Check(it1 == leaf1["box"], "old snapshot mixes generations")
		c.Check(it2 == leaf2["box"], "new snapshot mixes generations")
		c.Check(it1 != it2, "generations must have distinct values")

		// Two concurrent updates with the same base: both build, the
		// barrier releases them together, exactly one publishes.
		var mu sync.Mutex
		arrived := 0
		both := make(chan struct{})
		handler.Store(func(module, _ string) {
			if module != "leaf.star" {
				return
			}
			mu.Lock()
			arrived++
			if arrived == 2 {
				close(both)
			}
			mu.Unlock()
			<-both
		})
		results := make(chan error, 2)
		go func() {
			_, err := mgr.Reload(2, map[string]*string{"leaf.star": strptr("print(\"leaf\")\nvalue = 30\nbox = []\n")})
			results <- err
		}()
		go func() {
			_, err := mgr.Reload(2, map[string]*string{"leaf.star": strptr("print(\"leaf\")\nvalue = 40\nbox = []\n")})
			results <- err
		}()
		err1, err2 := <-results, <-results
		win1, win2 := err1 == nil, err2 == nil
		c.Check(win1 != win2, "exactly one same-base update must win: %v, %v", err1, err2)
		c.Check(errors.Is(err1, modulegraph.ErrStale) || errors.Is(err2, modulegraph.ErrStale),
			"loser must see ErrStale: %v, %v", err1, err2)
		c.Check(mgr.Current().Version() == 3, "version = %d, want 3", mgr.Current().Version())

		// Old snapshots stay usable after several publications.
		v, _ = callFn(snap1, "app.star", "handle")
		c.Check(v.String() == "1", "oldest snapshot handle() = %v, want 1", v)
		v, _ = callFn(snap2, "app.star", "handle")
		c.Check(v.String() == "2", "middle snapshot handle() = %v, want 2", v)
		v, _ = callFn(mgr.Current(), "app.star", "handle")
		c.Check(v.String() == "30" || v.String() == "40", "winner's value must be published, got %v", v)
	})
}
