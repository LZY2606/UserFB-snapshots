package modulegraph_test

import (
	"strconv"
	"strings"
	"sync"
	"testing"
	"time"

	"go.starlark.net/modulegraph"
	"go.starlark.net/starlark"
	"go.starlark.net/task_support/taskcheck"
)

// recorder collects top-level print callbacks as "module:message" events.
type recorder struct {
	mu     sync.Mutex
	events []string
}

func (r *recorder) print(module, message string) {
	r.mu.Lock()
	r.events = append(r.events, module+":"+message)
	r.mu.Unlock()
}

func (r *recorder) snapshot() []string {
	r.mu.Lock()
	defer r.mu.Unlock()
	return append([]string{}, r.events...)
}

func (r *recorder) count(module string) int {
	prefix := module + ":"
	n := 0
	for _, ev := range r.snapshot() {
		if strings.HasPrefix(ev, prefix) {
			n++
		}
	}
	return n
}

func (r *recorder) indexOf(event string) int {
	for i, ev := range r.snapshot() {
		if ev == event {
			return i
		}
	}
	return -1
}

func ptr(s string) *string { return &s }

// diamondSources builds the classic diamond: app -> {left, right} -> leaf,
// plus an unrelated util module that a correct invalidation must leave
// untouched when only the leaf changes.
func diamondSources(leafValue int) map[string]string {
	return map[string]string{
		"lib/leaf.star":  "print(\"leaf\")\nvalue = " + strconv.Itoa(leafValue) + "\nbox = []",
		"lib/left.star":  "load(\"leaf.star\", base=\"value\")\nprint(\"left\")\nvalue = base * 2",
		"lib/right.star": "load(\"leaf.star\", base=\"value\")\nprint(\"right\")\nvalue = base * 2",
		"lib/util.star":  "print(\"util\")\nfactor = 10\nmarks = []",
		"app.star": "load(\"lib/left.star\", left=\"value\")\n" +
			"load(\"lib/right.star\", right=\"value\")\n" +
			"load(\"lib/util.star\", factor=\"factor\")\n" +
			"print(\"app\")\n" +
			"def handle():\n    return left + right\n",
		"other.star": "print(\"other\")\ndef handle():\n    return \"other\"\n",
	}
}

func callHandle(c *taskcheck.C, snap *modulegraph.Snapshot, module string) string {
	g, ok := snap.Globals(module)
	c.Check(ok, "snapshot v%d exposes module %q", snap.Version(), module)
	if !ok || g["handle"] == nil {
		return ""
	}
	thread := &starlark.Thread{Name: "test-request"}
	v, err := starlark.Call(thread, g["handle"], nil, nil)
	c.Check(err == nil, "call %s.handle in v%d: %v", module, snap.Version(), err)
	if err != nil {
		return ""
	}
	if s, ok := v.(starlark.String); ok {
		return s.GoString() // String.String would return a quoted literal
	}
	return v.String()
}

func newDiamondManager(c *taskcheck.C, rec *recorder) *modulegraph.Manager {
	m, err := modulegraph.New(diamondSources(1),
		[]string{"app.star", "other.star"},
		modulegraph.Options{Print: rec.print})
	c.Check(err == nil, "initial build: %v", err)
	c.Check(m != nil && m.Current().Version() == 1, "first published version is 1, got err=%v", err)
	return m
}

// TestGraphInvalidation covers precise recomputation of a diamond: only the
// changed leaf and its reverse dependents re-run, unaffected modules keep
// their frozen export identity, and empty updates do nothing.
func TestGraphInvalidation(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		rec := &recorder{}
		m := newDiamondManager(c, rec)
		snap1 := m.Current()

		// Every reachable module printed exactly once, roots in input order.
		for _, mod := range []string{"lib/leaf.star", "lib/left.star", "lib/right.star", "lib/util.star", "app.star", "other.star"} {
			c.Check(rec.count(mod) == 1, "module %q initialized once, got %d", mod, rec.count(mod))
		}
		c.Check(rec.indexOf("app.star:app") >= 0 && rec.indexOf("other.star:other") > rec.indexOf("app.star:app"),
			"roots load in input order: %v", rec.snapshot())
		// The shared leaf runs once even though two modules load it.
		c.Check(rec.count("lib/leaf.star") == 1, "diamond leaf initialized once")

		// Only modules reachable from the roots are exposed.
		_, ok := snap1.Globals("lib/leaf.star")
		c.Check(ok, "reachable leaf is exposed")
		_, ok = snap1.Globals("does/not/exist.star")
		c.Check(!ok, "unreachable or missing module is not exposed")

		// Globals returns a frozen copy: mutating the dict and the values
		// cannot pollute the snapshot.
		g, ok := snap1.Globals("lib/leaf.star")
		c.Check(ok && g["value"].String() == "1", "leaf value starts at 1")
		box, isList := g["box"].(*starlark.List)
		c.Check(isList && box.Append(starlark.None) != nil, "exported list is frozen")
		delete(g, "value")
		g["value"] = starlark.String("tampered")
		g2, _ := snap1.Globals("lib/leaf.star")
		c.Check(g2["value"].String() == "1", "returned dict is a copy; snapshot unchanged")
		util1, _ := snap1.Globals("lib/util.star")
		marks1 := util1["marks"]

		c.Check(callHandle(c, snap1, "app.star") == "4", "v1 diamond result 4")
		c.Check(callHandle(c, snap1, "other.star") == "other", "second root callable")

		// Replace only the leaf source.
		snap2, err := m.Reload(1, map[string]*string{
			"lib/leaf.star": ptr("print(\"leaf\")\nvalue = 2\nbox = []"),
		})
		c.Check(err == nil && snap2.Version() == 2, "leaf reload publishes v2: %v", err)
		c.Check(callHandle(c, snap2, "app.star") == "8", "v2 diamond result 8")

		// Exact invalidation: leaf once more (diamond still shares it), both
		// parents and the root re-run, util does not.
		c.Check(rec.count("lib/leaf.star") == 2, "leaf re-initialized exactly once")
		c.Check(rec.count("lib/left.star") == 2, "left is a reverse dependent")
		c.Check(rec.count("lib/right.star") == 2, "right is a reverse dependent")
		c.Check(rec.count("app.star") == 2, "app is a reverse dependent")
		c.Check(rec.count("lib/util.star") == 1, "unaffected util is not re-initialized")
		c.Check(rec.count("other.star") == 1, "unaffected root is not re-initialized")

		// Unaffected module keeps the identical frozen export value.
		util2, ok := snap2.Globals("lib/util.star")
		c.Check(ok && util2["marks"] == marks1, "util export identity is reused across generations")

		// Now change only the root module: nothing below it re-runs, and the
		// leaf's frozen exports are reused by identity.
		leaf2, _ := snap2.Globals("lib/leaf.star")
		leafBox2 := leaf2["box"]
		snap3, err := m.Reload(2, map[string]*string{
			"app.star": ptr("load(\"lib/left.star\", left=\"value\")\n" +
				"load(\"lib/right.star\", right=\"value\")\n" +
				"print(\"app\")\n" +
				"def handle():\n    return left + right + 1\n"),
		})
		c.Check(err == nil && snap3.Version() == 3, "root-only reload publishes v3: %v", err)
		c.Check(callHandle(c, snap3, "app.star") == "9", "v3 result reflects new root code")
		c.Check(rec.count("app.star") == 3, "only app re-initialized")
		c.Check(rec.count("lib/leaf.star") == 2 && rec.count("lib/left.star") == 2 &&
			rec.count("lib/right.star") == 2 && rec.count("lib/util.star") == 1,
			"dependencies of a changed root are not re-initialized: %v", rec.snapshot())
		leaf3, _ := snap3.Globals("lib/leaf.star")
		c.Check(leaf3["box"] == leafBox2, "leaf export identity reused when root changes")

		// Empty updates: identical replacement and deletion of an unknown
		// source return the same snapshot without executing anything.
		same, err := m.Reload(3, map[string]*string{"lib/leaf.star": ptr("print(\"leaf\")\nvalue = 2\nbox = []")})
		c.Check(err == nil && same == snap3, "identical replacement is an empty update")
		gone, err := m.Reload(3, map[string]*string{"never/seen.star": nil})
		c.Check(err == nil && gone == snap3, "deleting an unknown source is an empty update")
		c.Check(m.Current().Version() == 3, "empty updates do not bump the version")
		c.Check(rec.count("lib/leaf.star") == 2, "empty updates execute no module")

		// The manager copies its inputs: mutating a caller string after
		// Reload cannot change a published snapshot.
		p := ptr("value = 41\nbox = []\nprint(\"leaf\")")
		_, err = m.Reload(3, map[string]*string{"lib/leaf.star": p})
		c.Check(err == nil, "reload with caller-owned string")
		*p = "value = 999"
		cur, _ := m.Current().Globals("lib/leaf.star")
		c.Check(cur["value"].String() == "41", "published graph keeps its own source copy")

		// Invalid module names and loads escaping the virtual root.
		for _, bad := range []string{"", "../escape.star", "/abs.star", "a//b.star", "a/../b.star", "x/../../y.star"} {
			_, err := modulegraph.New(map[string]string{bad: "v = 1"}, []string{"r.star"}, modulegraph.Options{})
			c.Check(err != nil, "bad source key %q rejected", bad)
		}
		_, err = modulegraph.New(map[string]string{"r.star": "v = 1"}, []string{"../r.star"}, modulegraph.Options{})
		c.Check(err != nil, "bad root path rejected")
		_, err = modulegraph.New(
			map[string]string{"r.star": "load(\"../outside.star\", x=\"x\")\nz = 1"},
			[]string{"r.star"}, modulegraph.Options{})
		c.Check(err != nil && strings.Contains(err.Error(), "escapes"), "escaping load rejected: %v", err)

		// Internal "." and ".." segments resolve against the importer's
		// directory and are allowed while they stay inside the root.
		rel, err := modulegraph.New(map[string]string{
			"pkg/sib.star":       "v = 41\n",
			"pkg/sub/inner.star": "load(\"../sib.star\", v=\"v\")\nn = v + 1\n",
			"pkg/main.star":      "load(\"./sub/inner.star\", n=\"n\")\ndef handle():\n    return n\n",
		}, []string{"pkg/main.star"}, modulegraph.Options{})
		c.Check(err == nil, "relative loads inside the root resolve: %v", err)
		if err == nil {
			c.Check(callHandle(c, rel.Current(), "pkg/main.star") == "42", "relative load wiring works")
		}

		// A missing module behind several load edges reports the full path.
		_, err = modulegraph.New(map[string]string{
			"a.star": "load(\"b.star\", bv=\"v\")\nav = bv\n",
			"b.star": "load(\"ghost.star\", gv=\"v\")\nbv = gv\n",
		}, []string{"a.star"}, modulegraph.Options{})
		c.Check(err != nil && strings.Contains(err.Error(), "a.star -> b.star -> ghost.star"),
			"transitive missing module error shows full import path: %v", err)
	})
}

// TestGraphPublication covers whole-graph publication: import edge
// add/remove, failed builds that publish nothing (and whose successful
// candidate modules are not cached), retry after failure, cycle and missing
// dependency errors, and non-mergeable concurrent reloads at the same base.
func TestGraphPublication(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		rec := &recorder{}
		src := map[string]string{
			"a.star": "print(\"a\")\ndef handle():\n    return \"a\"\n",
			"b.star": "print(\"b\")\ndef handle():\n    return \"b\"\n",
		}
		m, err := modulegraph.New(src, []string{"a.star"}, modulegraph.Options{Print: rec.print})
		c.Check(err == nil, "initial build: %v", err)
		snap := m.Current()
		c.Check(snap.Version() == 1, "first version 1")
		_, exposed := snap.Globals("b.star")
		c.Check(!exposed, "unreachable b is not in the snapshot")

		// Add an import edge: b becomes reachable and gets initialized.
		snap, err = m.Reload(1, map[string]*string{
			"a.star": ptr("load(\"b.star\", b=\"handle\")\nprint(\"a\")\n" +
				"def handle():\n    return \"a->\" + b()\n"),
		})
		c.Check(err == nil && snap.Version() == 2, "edge add publishes v2: %v", err)
		_, exposed = snap.Globals("b.star")
		c.Check(exposed, "b is reachable after edge add")
		c.Check(rec.count("b.star") == 1, "newly reachable b initialized once")
		c.Check(callHandle(c, snap, "a.star") == "a->b", "new edge is wired in")

		// Remove the edge while keeping b's source: b leaves the snapshot
		// and nothing re-initializes it.
		snap, err = m.Reload(2, map[string]*string{
			"a.star": ptr("print(\"a\")\ndef handle():\n    return \"a2\"\n"),
		})
		c.Check(err == nil && snap.Version() == 3, "edge remove publishes v3: %v", err)
		_, exposed = snap.Globals("b.star")
		c.Check(!exposed, "b is unreachable after edge remove")
		c.Check(rec.count("b.star") == 1, "unreachable b does not re-run")
		c.Check(callHandle(c, snap, "a.star") == "a2", "root works after edge remove")

		// Missing dependency: the error carries the full import path and
		// nothing is published.
		failSnap, err := m.Reload(3, map[string]*string{
			"a.star": ptr("load(\"ghost.star\", g=\"x\")\nprint(\"a\")\n"),
		})
		c.Check(err != nil, "missing dependency fails")
		c.Check(err != nil && strings.Contains(err.Error(), "a.star") && strings.Contains(err.Error(), "ghost.star"),
			"missing module error shows import path: %v", err)
		c.Check(failSnap == m.Current() && m.Current().Version() == 3, "failed build publishes nothing")
		c.Check(callHandle(c, m.Current(), "a.star") == "a2", "published graph still serves requests")

		// Init-time failure in a candidate. extra initializes successfully
		// first, then bad fails; the print side effects are visible but the
		// whole candidate stays unpublished.
		_, err = m.Reload(3, map[string]*string{
			"a.star": ptr("load(\"extra.star\", e=\"value\")\n" +
				"load(\"bad.star\", b=\"value\")\n" +
				"print(\"a\")\n" +
				"def handle():\n    return e + b\n"),
			"extra.star": ptr("print(\"extra\")\nvalue = 3\n"),
			"bad.star":   ptr("print(\"bad\")\nfail(\"boom\")\n"),
		})
		c.Check(err != nil && strings.Contains(err.Error(), "boom"), "init failure reported: %v", err)
		c.Check(m.Current().Version() == 3, "failed init publishes nothing")
		c.Check(rec.count("extra.star") == 1 && rec.count("bad.star") == 1,
			"candidate side effects happened before the failure")

		// Retry with the bad module fixed. Every unpublished initialization
		// re-runs, including the previously successful extra: no candidate
		// state leaked into a cache.
		snap, err = m.Reload(3, map[string]*string{
			"a.star": ptr("load(\"extra.star\", e=\"value\")\n" +
				"load(\"bad.star\", b=\"value\")\n" +
				"print(\"a\")\n" +
				"def handle():\n    return e + b\n"),
			"extra.star": ptr("print(\"extra\")\nvalue = 3\n"),
			"bad.star":   ptr("print(\"bad\")\nvalue = 4\n"),
		})
		c.Check(err == nil && snap.Version() == 4, "retry publishes v4: %v", err)
		c.Check(rec.count("extra.star") == 2, "unpublished extra re-initialized on retry")
		c.Check(rec.count("bad.star") == 2, "fixed bad re-initialized on retry")
		c.Check(callHandle(c, snap, "a.star") == "7", "retry graph is consistent")

		// A parse error is also a non-publication.
		_, err = m.Reload(4, map[string]*string{"a.star": ptr("def handle(:\n")})
		c.Check(err != nil && m.Current().Version() == 4, "parse error publishes nothing: %v", err)

		// Deleting a source that is still reachable fails the build atomically
		// and leaves the published graph and source table intact.
		before := m.Current()
		_, err = m.Reload(4, map[string]*string{"a.star": nil})
		c.Check(err != nil && strings.Contains(err.Error(), "a.star"), "deleting reachable source fails: %v", err)
		c.Check(m.Current() == before && m.Current().Version() == 4, "reachable deletion publishes nothing")
		c.Check(callHandle(c, m.Current(), "a.star") == "7", "graph still served after failed deletion")

		// A stale base is rejected.
		_, err = m.Reload(99, map[string]*string{"b.star": ptr("print(\"b\")\n")})
		c.Check(err == modulegraph.ErrStale, "stale base at start returns ErrStale")

		// Import cycles report the complete cycle path.
		_, err = modulegraph.New(
			map[string]string{
				"c.star": "load(\"d.star\", x=\"dy\")\ncx = 1\n",
				"d.star": "load(\"c.star\", y=\"cx\")\ndy = 2\n",
			}, []string{"c.star"}, modulegraph.Options{})
		c.Check(err != nil && strings.Contains(err.Error(), "c.star -> d.star -> c.star"),
			"cycle error shows full path: %v", err)

		// Concurrent reloads on the same base are serialized, never merged:
		// a blocking print callback holds the build while Current must still
		// serve the published snapshot, and the losing reload gets ErrStale.
		gate := make(chan struct{})
		entered := make(chan struct{})
		var once sync.Once
		gateRec := &recorder{}
		gm, err := modulegraph.New(
			map[string]string{"slow.star": "print(\"slow\")\nvalue = 1\n",
				"app.star": "print(\"app\")\ndef handle():\n    return 0\n"},
			[]string{"app.star"},
			modulegraph.Options{Print: func(mod, msg string) {
				if mod == "slow.star" {
					once.Do(func() { close(entered) })
					<-gate
				}
				gateRec.print(mod, msg)
			}})
		c.Check(err == nil, "gate manager build: %v", err)
		base := gm.Current().Version()

		changes := func(leaf int) map[string]*string {
			return map[string]*string{
				"slow.star": ptr("print(\"slow\")\nvalue = " + strconv.Itoa(leaf) + "\n"),
				"app.star": ptr("load(\"slow.star\", v=\"value\")\nprint(\"app\")\n" +
					"def handle():\n    return v\n"),
			}
		}
		type result struct {
			snap *modulegraph.Snapshot
			err  error
		}
		res := make(chan result, 2)
		go func() { s, e := gm.Reload(base, changes(3)); res <- result{s, e} }()
		go func() { s, e := gm.Reload(base, changes(4)); res <- result{s, e} }()

		select {
		case <-entered:
		case <-time.After(10 * time.Second):
			c.Check(false, "build never reached the blocking print")
			close(gate)
			return
		}

		// While the build is blocked, Current stays available and unchanged.
		cur := gm.Current()
		c.Check(cur.Version() == base, "Current is readable during a blocked build")
		c.Check(callHandle(c, cur, "app.star") == "0", "in-flight published graph still serves")

		close(gate)
		r1 := <-res
		r2 := <-res
		successes, stale := 0, 0
		for _, r := range []result{r1, r2} {
			if r.err == nil {
				successes++
			} else if r.err == modulegraph.ErrStale {
				stale++
				c.Check(r.snap != nil && r.snap.Version() == base+1, "stale reload returns the published snapshot")
			}
		}
		c.Check(successes == 1 && stale == 1, "exactly one concurrent reload wins, other is stale")
		c.Check(gm.Current().Version() == base+1, "only one new generation published")
		c.Check(gateRec.count("slow.star") == 1, "losing candidate never built; no merged execution")
		got := callHandle(c, gm.Current(), "app.star")
		c.Check(got == "3" || got == "4", "published graph holds one winner's change, got %q", got)
	})
}

// TestGraphSnapshots verifies that old snapshots keep their own module graph
// across many publications: functions captured before a reload still run the
// old code afterwards, and an in-flight request straddling reloads completes
// against its original generation.
func TestGraphSnapshots(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		rec := &recorder{}
		m := newDiamondManager(c, rec)
		snap1 := m.Current()
		fn1, ok := snap1.Globals("app.star")
		c.Check(ok, "app present in v1")
		handle1 := fn1["handle"]

		// Second generation: leaf value changes.
		snap2, err := m.Reload(1, map[string]*string{
			"lib/leaf.star": ptr("print(\"leaf\")\nvalue = 2\nbox = []"),
		})
		c.Check(err == nil && snap2.Version() == 2, "v2 published: %v", err)

		// Third generation: add a new reachable module and another edge.
		snap3, err := m.Reload(2, map[string]*string{
			"lib/extra.star": ptr("print(\"extra\")\nbonus = 1\n"),
			"app.star": ptr("load(\"lib/left.star\", left=\"value\")\n" +
				"load(\"lib/right.star\", right=\"value\")\n" +
				"load(\"lib/extra.star\", bonus=\"bonus\")\n" +
				"print(\"app\")\n" +
				"def handle():\n    return left + right + bonus\n"),
		})
		c.Check(err == nil && snap3.Version() == 3, "v3 published: %v", err)
		_, hasExtra := snap3.Globals("lib/extra.star")
		c.Check(hasExtra, "new module reachable in v3")
		_, hadExtra := snap2.Globals("lib/extra.star")
		c.Check(!hadExtra, "old snapshot does not gain modules retroactively")

		// All three generations remain independently callable and frozen.
		c.Check(callHandle(c, snap1, "app.star") == "4", "snapshot v1 still computes 4")
		c.Check(callHandle(c, snap2, "app.star") == "8", "snapshot v2 still computes 8")
		c.Check(callHandle(c, snap3, "app.star") == "9", "snapshot v3 computes 9")
		leaf1, _ := snap1.Globals("lib/leaf.star")
		leaf2, _ := snap2.Globals("lib/leaf.star")
		c.Check(leaf1["value"].String() == "1" && leaf2["value"].String() == "2",
			"each snapshot keeps its own generation's exports")
		for _, s := range []*modulegraph.Snapshot{snap1, snap2, snap3} {
			g, present := s.Globals("app.star")
			c.Check(present, "snapshot v%d exposes app", s.Version())
			g["injected"] = starlark.MakeInt(0)
			again, _ := s.Globals("app.star")
			c.Check(again["injected"] == nil, "snapshot v%d globals copy is isolated", s.Version())
		}

		// A function captured from v1 is the same closure after reloads.
		thread := &starlark.Thread{Name: "late-request"}
		v, err := starlark.Call(thread, handle1, nil, nil)
		c.Check(err == nil && v.String() == "4", "captured v1 function still uses the v1 graph: %v", err)

		// In-flight request: the request goroutine holds a v1 function while
		// two publications happen, then completes on the old graph.
		gotFn := make(chan struct{})
		release := make(chan struct{})
		result := make(chan string, 1)
		go func() {
			t := &starlark.Thread{Name: "in-flight"}
			close(gotFn)
			<-release
			out, callErr := starlark.Call(t, handle1, nil, nil)
			c.Check(callErr == nil, "in-flight call: %v", callErr)
			result <- out.String()
		}()
		<-gotFn
		_, err = m.Reload(3, map[string]*string{
			"lib/leaf.star": ptr("print(\"leaf\")\nvalue = 5\nbox = []"),
		})
		c.Check(err == nil, "reload while request is in flight: %v", err)
		_, err = m.Reload(4, map[string]*string{
			"lib/leaf.star": ptr("print(\"leaf\")\nvalue = 6\nbox = []"),
		})
		c.Check(err == nil, "second reload while request is in flight: %v", err)
		c.Check(m.Current().Version() == 5, "two more generations published")
		c.Check(callHandle(c, m.Current(), "app.star") != "4", "new requests use the new graph")
		close(release)
		c.Check(<-result == "4", "in-flight request completes against its original snapshot")
	})
}
