package modulegraph

import (
	"reflect"
	"strings"
	"sync"
	"testing"
	"time"

	"go.starlark.net/starlark"
	"go.starlark.net/task_support/taskcheck"
)

// barrierGuard caps how long a test waits for a build to reach the barrier.
// A broken barrier fails the test instead of hanging the suite.
var barrierGuard = 30 * time.Second

// printHook records top-level print messages and can block builds on a
// channel so tests can arrange publication races without sleeping.
type printHook struct {
	mu       sync.Mutex
	counts   map[string]int
	messages map[string]int
	events   []string
	gate     chan struct{} // if non-nil, every print blocks until it is closed
	entered  chan struct{} // non-blocking notification of a print call
}

func newPrintHook() *printHook {
	return &printHook{counts: make(map[string]int), messages: make(map[string]int), entered: make(chan struct{}, 64)}
}

func (h *printHook) Handle(module, message string) {
	h.mu.Lock()
	h.counts[module]++
	h.messages[message]++
	h.events = append(h.events, module+":"+message)
	gate := h.gate
	h.mu.Unlock()
	if gate != nil {
		select {
		case h.entered <- struct{}{}:
		default:
		}
		<-gate
	}
}

func (h *printHook) count(module string) int {
	h.mu.Lock()
	defer h.mu.Unlock()
	return h.counts[module]
}

func (h *printHook) messageCount(message string) int {
	h.mu.Lock()
	defer h.mu.Unlock()
	return h.messages[message]
}

func (h *printHook) eventOrder() []string {
	h.mu.Lock()
	defer h.mu.Unlock()
	return append([]string(nil), h.events...)
}

func (h *printHook) setGate(gate chan struct{}) {
	h.mu.Lock()
	h.gate = gate
	h.mu.Unlock()
}

func mustCall(c *taskcheck.C, dict starlark.StringDict, name string) string {
	c.Check(dict != nil, "cannot call %s: module globals missing", name)
	if dict == nil {
		return ""
	}
	v, ok := dict[name]
	c.Check(ok, "exported global %q is missing", name)
	if !ok {
		return ""
	}
	result, err := starlark.Call(&starlark.Thread{Name: "request"}, v, nil, nil)
	c.Check(err == nil, "calling %s failed: %v", name, err)
	if err != nil {
		return ""
	}
	return result.String()
}

func funcValue(c *taskcheck.C, dict starlark.StringDict, name string) *starlark.Function {
	v, ok := dict[name]
	c.Check(ok, "exported function %q is missing", name)
	if !ok {
		return nil
	}
	fn, ok := v.(*starlark.Function)
	c.Check(ok, "global %q is not a function", name)
	return fn
}

func sameFunction(a, b *starlark.Function) bool {
	return reflect.ValueOf(a).Pointer() == reflect.ValueOf(b).Pointer()
}

func copyInt(c *taskcheck.C, dict starlark.StringDict, name string) string {
	v, ok := dict[name]
	c.Check(ok, "exported global %q is missing", name)
	if !ok {
		return ""
	}
	return v.String()
}

func TestGraphInvalidation(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		hook := newPrintHook()
		sources := map[string]string{
			"leaf.star":   "print(\"leaf\")\nvalue = 1\nbox = []\ndef ident():\n    return \"leaf\"\n",
			"left.star":   "load(\"leaf.star\", base=\"value\")\nprint(\"left\")\nvalue = base * 2\ndef ident():\n    return \"left\"\n",
			"right.star":  "load(\"leaf.star\", base=\"value\")\nprint(\"right\")\nvalue = base * 3\ndef ident():\n    return \"right\"\n",
			"app.star":    "load(\"left.star\", l=\"value\")\nload(\"right.star\", r=\"value\")\nprint(\"app\")\ndef handle():\n    return l + r\ndef ident():\n    return \"app\"\n",
			"lonely.star": "print(\"lonely\")\nvalue = 99\n",
		}
		m, err := New(sources, []string{"app.star"}, Options{Print: hook.Handle})
		c.Check(err == nil, "New failed: %v", err)
		if err != nil {
			return
		}

		snap1 := m.Current()
		c.Check(snap1.Version() == 1, "first version = %d, want 1", snap1.Version())
		c.Check(mustCall(c, globals(c, snap1, "app.star"), "handle") == "5", "initial handle result")
		c.Check(hook.count("leaf.star") == 1, "leaf print count = %d, want 1 (diamond must initialize once)", hook.count("leaf.star"))
		c.Check(hook.count("left.star") == 1 && hook.count("right.star") == 1 && hook.count("app.star") == 1, "initial print counts")
		wantOrder := []string{"leaf.star:leaf", "left.star:left", "right.star:right", "app.star:app"}
		c.Check(reflect.DeepEqual(hook.eventOrder(), wantOrder), "initialization order = %v, want dependencies before dependents %v", hook.eventOrder(), wantOrder)
		_, ok := snap1.Globals("lonely.star")
		c.Check(!ok, "unreachable module must not be exposed")

		leafIdent1 := funcValue(c, globals(c, snap1, "leaf.star"), "ident")
		leftIdent1 := funcValue(c, globals(c, snap1, "left.star"), "ident")
		appIdent1 := funcValue(c, globals(c, snap1, "app.star"), "ident")
		rightIdent1 := funcValue(c, globals(c, snap1, "right.star"), "ident")

		// Mutating the returned dictionary must not affect the snapshot.
		d := globals(c, snap1, "leaf.star")
		d["value"] = starlark.MakeInt(999)
		delete(d, "ident")
		d2 := globals(c, snap1, "leaf.star")
		c.Check(copyInt(c, d2, "value") == "1", "fresh Globals must not reflect caller mutation")
		c.Check(d2.Has("ident"), "deleting from returned dict must not affect snapshot")

		// Exported values must be frozen.
		box, _ := d2["box"].(*starlark.List)
		c.Check(box != nil, "leaf box is not a list")
		if box != nil {
			c.Check(box.Append(starlark.None) != nil, "exported list must be frozen")
		}

		// Change only right.star: right (source changed) and app (old-graph
		// dependent) rerun; leaf and left are reused by identity.
		rightChange := "load(\"leaf.star\", base=\"value\")\nprint(\"right-2\")\nvalue = base * 3\ndef ident():\n    return \"right-2\"\n"
		rightSrc := rightChange
		snap2, err := m.Reload(snap1.Version(), map[string]*string{"right.star": &rightSrc})
		c.Check(err == nil, "Reload(right) failed: %v", err)
		if err != nil {
			return
		}
		c.Check(snap2.Version() == 2, "version after right change = %d, want 2", snap2.Version())
		c.Check(hook.count("leaf.star") == 1, "leaf reran during right-only change")
		c.Check(hook.count("left.star") == 1, "left reran during right-only change")
		c.Check(hook.count("right.star") == 2, "right print count = %d, want 2", hook.count("right.star"))
		c.Check(hook.count("app.star") == 2, "app print count = %d, want 2", hook.count("app.star"))

		leafIdent2 := funcValue(c, globals(c, snap2, "leaf.star"), "ident")
		leftIdent2 := funcValue(c, globals(c, snap2, "left.star"), "ident")
		rightIdent2 := funcValue(c, globals(c, snap2, "right.star"), "ident")
		appIdent2 := funcValue(c, globals(c, snap2, "app.star"), "ident")
		c.Check(sameFunction(leafIdent1, leafIdent2), "unchanged leaf export identity changed")
		c.Check(sameFunction(leftIdent1, leftIdent2), "unchanged left export identity changed")
		c.Check(!sameFunction(rightIdent1, rightIdent2), "changed right export identity was reused")
		c.Check(!sameFunction(appIdent1, appIdent2), "reinitialized app export identity was reused")
		c.Check(mustCall(c, globals(c, snap2, "app.star"), "handle") == "5", "handle after right-only change")
		c.Check(mustCall(c, globals(c, snap2, "right.star"), "ident") == "\"right-2\"", "changed right source must be visible through new exports")
		c.Check(mustCall(c, globals(c, snap2, "leaf.star"), "ident") == "\"leaf\"", "reused leaf identity must keep its old source")

		// Change leaf: the whole old-graph reverse closure (leaf, left,
		// right, app) must rerun.
		leafChange := "print(\"leaf-2\")\nvalue = 2\nbox = []\ndef ident():\n    return \"leaf-2\"\n"
		leafSrc := leafChange
		snap3, err := m.Reload(snap2.Version(), map[string]*string{"leaf.star": &leafSrc})
		c.Check(err == nil, "Reload(leaf) failed: %v", err)
		if err != nil {
			return
		}
		c.Check(snap3.Version() == 3, "version after leaf change = %d, want 3", snap3.Version())
		c.Check(hook.count("leaf.star") == 2, "leaf print count = %d, want 2", hook.count("leaf.star"))
		c.Check(hook.count("left.star") == 2, "left print count = %d, want 2", hook.count("left.star"))
		c.Check(hook.count("right.star") == 3, "right print count = %d, want 3", hook.count("right.star"))
		c.Check(hook.count("app.star") == 3, "app print count = %d, want 3", hook.count("app.star"))
		c.Check(mustCall(c, globals(c, snap3, "app.star"), "handle") == "10", "handle after leaf change = 2*2 + 2*3")

		// Empty updates: same source bytes and deletion of an absent module.
		sameSrc := leafChange
		unchanged, err := m.Reload(snap3.Version(), map[string]*string{"leaf.star": &sameSrc})
		c.Check(err == nil, "no-op Reload failed: %v", err)
		c.Check(unchanged == snap3, "no-op Reload did not return the same snapshot")
		c.Check(unchanged.Version() == 3, "no-op Reload changed the version")
		missingDel := map[string]*string{"absent.star": nil}
		unchanged2, err := m.Reload(snap3.Version(), missingDel)
		c.Check(err == nil, "deleting absent module failed: %v", err)
		c.Check(unchanged2 == snap3, "deleting absent module must be a no-op")
		c.Check(hook.count("app.star") == 3, "no-op Reload reinitialized modules")

		// A stale base is rejected even for otherwise empty updates.
		_, err = m.Reload(snap3.Version()-1, map[string]*string{})
		c.Check(err == ErrStale, "stale base error = %v, want ErrStale", err)
	})
}

func globals(c *taskcheck.C, s *Snapshot, module string) starlark.StringDict {
	g, ok := s.Globals(module)
	c.Check(ok, "snapshot does not expose reachable module %q", module)
	return g
}

func TestGraphPublication(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		hook := newPrintHook()
		sources := map[string]string{
			"leaf.star":  "print(\"leaf\")\nvalue = 1\ndef leaf_id():\n    return value\n",
			"mid.star":   "load(\"leaf.star\", base=\"value\")\nprint(\"mid\")\nvalue = base * 2\n",
			"sub.star":   "print(\"sub\")\nvalue = 3\n",
			"extra.star": "load(\"sub.star\", s=\"value\")\nprint(\"extra\")\nvalue = s + 2\n",
			"app.star":   "load(\"mid.star\", m=\"value\")\nprint(\"app\")\ndef handle():\n    return m\n",
		}
		m, err := New(sources, []string{"app.star"}, Options{Print: hook.Handle})
		c.Check(err == nil, "New failed: %v", err)
		if err != nil {
			return
		}
		s1 := m.Current()
		c.Check(s1.Version() == 1, "initial version = %d, want 1", s1.Version())

		// Import edge added: extra becomes reachable and initialized.
		appWithExtra := "load(\"mid.star\", m=\"value\")\nload(\"extra.star\", e=\"value\")\nprint(\"app-2\")\ndef handle():\n    return m + e\n"
		appSrc := appWithExtra
		s2, err := m.Reload(s1.Version(), map[string]*string{"app.star": &appSrc})
		c.Check(err == nil, "adding import edge failed: %v", err)
		if err != nil {
			return
		}
		c.Check(s2.Version() == 2, "version after added edge = %d, want 2", s2.Version())
		c.Check(hook.count("extra.star") == 1, "newly reachable extra print count = %d, want 1", hook.count("extra.star"))
		c.Check(hook.count("sub.star") == 1, "newly reachable extra's dependency sub print count = %d, want 1", hook.count("sub.star"))
		c.Check(hook.count("mid.star") == 1, "unchanged dependency mid reran")
		c.Check(hook.count("app.star") == 2, "app print count = %d, want 2", hook.count("app.star"))
		c.Check(mustCall(c, globals(c, s2, "app.star"), "handle") == "7", "app handle with extra (2 + 5)")
		_, ok := s2.Globals("extra.star")
		c.Check(ok, "newly reachable module is not exposed")
		_, ok = s2.Globals("sub.star")
		c.Check(ok, "transitive dependency of a newly reachable module is not exposed")

		// Import edge removed: extra becomes unreachable and hidden.
		appNoExtra := "load(\"extra.star\", e=\"value\")\nprint(\"app-3\")\ndef handle():\n    return e\n"
		appSrc = appNoExtra
		s3, err := m.Reload(s2.Version(), map[string]*string{"app.star": &appSrc})
		c.Check(err == nil, "removing import edge failed: %v", err)
		if err != nil {
			return
		}
		c.Check(s3.Version() == 3, "version after removed edge = %d, want 3", s3.Version())
		_, ok = s3.Globals("mid.star")
		c.Check(!ok, "mid.star is still exposed after removing its only import")
		_, ok = s3.Globals("extra.star")
		c.Check(ok, "extra.star must remain reachable through app.star")
		c.Check(hook.count("extra.star") == 1, "unchanged extra reran")
		c.Check(mustCall(c, globals(c, s3, "app.star"), "handle") == "5", "app handle after edge removal")

		// The next update's invalidation closure must use the new graph:
		// mid is no longer imported by app, so touching mid must not rerun app.
		midSrc := "load(\"leaf.star\", base=\"value\")\nprint(\"mid-2\")\nvalue = base * 4\n"
		s4, err := m.Reload(s3.Version(), map[string]*string{"mid.star": &midSrc})
		c.Check(err == nil, "touching now-unreachable mid failed: %v", err)
		if err != nil {
			return
		}
		c.Check(s4.Version() == 4, "version after touching unreachable mid = %d, want 4", s4.Version())
		c.Check(hook.count("mid.star") == 1, "unreachable mid was initialized")
		c.Check(hook.count("app.star") == 3, "app reran based on the old import graph")
		c.Check(mustCall(c, globals(c, s4, "app.star"), "handle") == "5", "app must be untouched by unreachable mid")

		// Failure while initializing a dependent after an earlier module in
		// the candidate already succeeded: nothing is published or cached.
		leafNew := "print(\"leaf-new\")\nvalue = 2\ndef leaf_id():\n    return value\n"
		appBroken := "load(\"leaf.star\", base=\"value\")\nprint(\"app-broken\")\nvalue = base * 2\nboom = 1 / 0\ndef handle():\n    return value\n"
		leafSrc := leafNew
		appSrc = appBroken
		_, err = m.Reload(s4.Version(), map[string]*string{"leaf.star": &leafSrc, "app.star": &appSrc})
		c.Check(err != nil, "initialization failure unexpectedly succeeded")
		c.Check(m.Current() == s4, "failed build published a partial snapshot")
		c.Check(m.Current().Version() == 4, "failed build changed the version")
		c.Check(hook.count("leaf.star") == 2, "candidate leaf with a new source did not initialize before app failed")
		c.Check(hook.messageCount("leaf-new") == 1, "successful candidate leaf print was not observed before failure")

		// Retry must rerun the not-yet-published leaf initialization.
		appFixed := "load(\"leaf.star\", base=\"value\")\nprint(\"app-fixed\")\nvalue = base * 3\ndef handle():\n    return value\n"
		leafSrc = leafNew
		appSrc = appFixed
		s5, err := m.Reload(s4.Version(), map[string]*string{"leaf.star": &leafSrc, "app.star": &appSrc})
		c.Check(err == nil, "retry after failure failed: %v", err)
		if err != nil {
			return
		}
		c.Check(s5.Version() == 5, "version after retry = %d, want 5", s5.Version())
		c.Check(hook.messageCount("leaf-new") == 2, "retry reused un-published candidate leaf (print count = %d, want 2)", hook.messageCount("leaf-new"))
		c.Check(mustCall(c, globals(c, s5, "app.star"), "handle") == "6", "retry result")

		// A missing dependency reports the full import path and publishes nothing.
		appNeedsLeaf := appFixed
		appSrc = appNeedsLeaf
		_, err = m.Reload(s5.Version(), map[string]*string{"leaf.star": nil})
		c.Check(err != nil, "deleting a loaded module unexpectedly succeeded")
		if err != nil {
			c.Check(strings.Contains(err.Error(), "missing module"), "missing error lacks module name: %v", err)
			c.Check(strings.Contains(err.Error(), "app.star -> leaf.star"), "missing error lacks import path: %v", err)
		}
		c.Check(m.Current() == s5, "missing dependency published a snapshot")

		// Cycle detection reports the full path as well.
		leftCycle := "load(\"app.star\", x=\"value\")\nvalue = x\n"
		appCycle := "load(\"leaf.star\", base=\"value\")\nload(\"left.star\", l=\"value\")\nvalue = base\n"
		leftSrc := leftCycle
		appSrc = appCycle
		_, err = m.Reload(s5.Version(), map[string]*string{"left.star": &leftSrc, "app.star": &appSrc})
		c.Check(err != nil, "import cycle unexpectedly succeeded")
		if err != nil {
			c.Check(strings.Contains(err.Error(), "cycle"), "cycle error lacks description: %v", err)
			c.Check(strings.Contains(err.Error(), "app.star -> left.star -> app.star"), "cycle error lacks import path: %v", err)
		}
		c.Check(m.Current() == s5, "cycle published a snapshot")

		// Two concurrent updates against the same base: exactly one may win,
		// and neither may be silently merged into the other.
		base := m.Current()
		gate := make(chan struct{})
		hook.setGate(gate)
		defer hook.setGate(nil)

		leafA := "print(\"leaf-A\")\nvalue = 10\ndef leaf_id():\n    return value\n"
		appB := "load(\"leaf.star\", base=\"value\")\nprint(\"app-B\")\nvalue = base * 2\ntag = \"B\"\ndef handle():\n    return value\n"
		type outcome struct {
			label string
			snap  *Snapshot
			err   error
		}
		results := make(chan outcome, 2)
		start := make(chan struct{})
		var ready sync.WaitGroup
		ready.Add(2)
		go func() {
			ready.Done()
			<-start
			leafSrc := leafA
			s, err := m.Reload(base.Version(), map[string]*string{"leaf.star": &leafSrc})
			results <- outcome{"A", s, err}
		}()
		go func() {
			ready.Done()
			<-start
			appSrc := appB
			s, err := m.Reload(base.Version(), map[string]*string{"app.star": &appSrc})
			results <- outcome{"B", s, err}
		}()
		ready.Wait()
		close(start)
		// Both builds must reach their first top-level print before either is
		// allowed to publish, so both really race on the same base.
		for i := 0; i < 2; i++ {
			select {
			case <-hook.entered:
			case <-time.After(barrierGuard):
				c.Check(false, "concurrent builds did not reach the barrier")
				return
			}
		}
		close(gate)

		var wins, stales int
		var winner outcome
		for i := 0; i < 2; i++ {
			r := <-results
			if r.err == ErrStale {
				stales++
				c.Check(r.snap == nil, "stale Reload returned a snapshot")
				continue
			}
			c.Check(r.err == nil, "%s Reload error = %v", r.label, r.err)
			wins++
			winner = r
		}
		c.Check(wins == 1, "concurrent same-base updates: %d winners, want 1", wins)
		c.Check(stales == 1, "concurrent same-base updates: %d ErrStale, want 1", stales)
		c.Check(m.Current() == winner.snap, "published snapshot is not the winner")

		// Detect a forbidden merge: a merge would show leaf=10 *and* app tag.
		leafVal := copyInt(c, globals(c, m.Current(), "leaf.star"), "value")
		appGlobals := globals(c, m.Current(), "app.star")
		tag := appGlobals.Has("tag")
		handle := mustCall(c, appGlobals, "handle")
		if winner.label == "A" {
			c.Check(leafVal == "10" && !tag, "winner A snapshot was merged: leaf=%s tag=%v", leafVal, tag)
			c.Check(handle == "30", "winner A handle = %s, want 30", handle)
		} else {
			c.Check(leafVal == "2" && tag, "winner B snapshot was merged: leaf=%s tag=%v", leafVal, tag)
			c.Check(handle == "4", "winner B handle = %s, want 4", handle)
		}
	})
}

func TestGraphSnapshots(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		hook := newPrintHook()
		sources := map[string]string{
			"leaf.star": "print(\"leaf\")\nvalue = 1\ndef ident():\n    return \"leaf-1\"\n",
			"app.star":  "load(\"leaf.star\", base=\"value\")\nprint(\"app\")\nvalue = base * 4\ndef handle():\n    return value\ndef ident():\n    return \"app-1\"\n",
		}
		m, err := New(sources, []string{"app.star"}, Options{Print: hook.Handle})
		c.Check(err == nil, "New failed: %v", err)
		if err != nil {
			return
		}
		s1 := m.Current()
		c.Check(s1.Version() == 1, "initial version = %d, want 1", s1.Version())
		c.Check(mustCall(c, globals(c, s1, "app.star"), "handle") == "4", "initial request")

		// Publish generation 2 while an old-snapshot build holds the print
		// barrier. Current and the in-flight request must keep using s1.
		gate := make(chan struct{})
		hook.setGate(gate)
		defer hook.setGate(nil)
		leaf2 := "print(\"leaf-2\")\nvalue = 2\ndef ident():\n    return \"leaf-2\"\n"
		type reloadResult struct {
			snap *Snapshot
			err  error
		}
		built := make(chan reloadResult, 1)
		go func() {
			leafSrc := leaf2
			s, err := m.Reload(s1.Version(), map[string]*string{"leaf.star": &leafSrc})
			built <- reloadResult{s, err}
		}()
		select {
		case <-hook.entered:
		case <-time.After(barrierGuard):
			c.Check(false, "build did not reach the barrier")
			return
		}

		// Build is blocked now. Current must still expose the published graph.
		c.Check(m.Current() == s1, "Current changed while a build was in progress")
		c.Check(m.Current().Version() == 1, "Current version changed while building")

		// An in-flight request arranged over a channel uses the old graph.
		requestRun := make(chan struct{})
		requestResult := make(chan string, 1)
		go func() {
			<-requestRun
			requestResult <- mustCall(c, globals(c, s1, "app.star"), "handle")
		}()
		close(requestRun)
		c.Check(<-requestResult == "4", "in-flight request observed a candidate graph")

		close(gate)
		r := <-built
		c.Check(r.err == nil, "Reload while serving requests failed: %v", r.err)
		if r.err != nil {
			return
		}
		s2 := r.snap
		c.Check(s2.Version() == 2, "generation 2 version = %d, want 2", s2.Version())
		c.Check(m.Current() == s2, "generation 2 was not published")
		c.Check(mustCall(c, globals(c, s2, "app.star"), "handle") == "8", "new request must use the new graph")

		// The old snapshot still works after publication.
		c.Check(mustCall(c, globals(c, s1, "app.star"), "handle") == "4", "old snapshot after publication")
		c.Check(hook.count("leaf.star") == 2, "leaf print count = %d, want 2", hook.count("leaf.star"))
		c.Check(hook.count("app.star") == 2, "app print count = %d, want 2", hook.count("app.star"))

		// Publish a third generation and interleave calls across all three
		// snapshots; each function keeps its own module generation.
		leaf3 := "print(\"leaf-3\")\nvalue = 3\ndef ident():\n    return \"leaf-3\"\n"
		leafSrc := leaf3
		s3, err := m.Reload(s2.Version(), map[string]*string{"leaf.star": &leafSrc})
		c.Check(err == nil, "generation 3 Reload failed: %v", err)
		if err != nil {
			return
		}
		c.Check(s3.Version() == 3, "generation 3 version = %d, want 3", s3.Version())
		c.Check(mustCall(c, globals(c, s3, "app.star"), "handle") == "12", "generation 3 request")
		c.Check(mustCall(c, globals(c, s1, "app.star"), "handle") == "4", "generation 1 after three publications")
		c.Check(mustCall(c, globals(c, s2, "app.star"), "handle") == "8", "generation 2 after three publications")
		c.Check(mustCall(c, globals(c, s3, "app.star"), "handle") == "12", "generation 3 request repeated")
		// Identity across generations: unchanged app functions in s2 and s3?
		// app is a dependent of leaf, so every leaf replacement reinitializes
		// it, but leaf itself is new each generation and the old exports stay
		// alive independently for old snapshots.
		leafIdent1 := funcValue(c, globals(c, s1, "leaf.star"), "ident")
		leafIdent2 := funcValue(c, globals(c, s2, "leaf.star"), "ident")
		leafIdent3 := funcValue(c, globals(c, s3, "leaf.star"), "ident")
		c.Check(!sameFunction(leafIdent1, leafIdent2), "s2 unexpectedly reused s1 leaf export")
		c.Check(!sameFunction(leafIdent2, leafIdent3), "s3 unexpectedly reused s2 leaf export")
		c.Check(mustCall(c, globals(c, s1, "leaf.star"), "ident") == "\"leaf-1\"", "old leaf ident value")
		c.Check(mustCall(c, globals(c, s2, "leaf.star"), "ident") == "\"leaf-2\"", "s2 leaf ident value")
		c.Check(mustCall(c, globals(c, s3, "leaf.star"), "ident") == "\"leaf-3\"", "s3 leaf ident value")
		// A stale base noticed at publication time returns ErrStale and
		// leaves the newer publication intact.
		_, err = m.Reload(s3.Version()-1, map[string]*string{})
		c.Check(err == ErrStale, "old base error = %v, want ErrStale", err)
		c.Check(m.Current() == s3, "stale call changed the published snapshot")
	})
}
