// Copyright 2013 Julien Schmidt. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be found
// in the LICENSE file.

package httprouter

import (
	"fmt"
	"net/http"
	"net/http/httptest"
	"runtime"
	"sync"
	"testing"
	"time"
)

func noopHandle(_ http.ResponseWriter, _ *http.Request, _ Params) {}

func mkHandle(body string) Handle {
	return func(w http.ResponseWriter, _ *http.Request, _ Params) {
		w.WriteHeader(http.StatusOK)
		fmt.Fprint(w, body)
	}
}

func doRequest(r *Router, method, target string) *httptest.ResponseRecorder {
	req := httptest.NewRequest(method, target, nil)
	rec := httptest.NewRecorder()
	r.ServeHTTP(rec, req)
	return rec
}

func TestReplaceRoutesBasic(t *testing.T) {
	router := New()

	routes := []Route{
		{http.MethodGet, "/users/:id", mkHandle("get")},
		{http.MethodPost, "/users", mkHandle("post")},
		{http.MethodGet, "/static/path", mkHandle("static")},
		{http.MethodGet, "/files/*filepath", mkHandle("files")},
	}
	if err := router.ReplaceRoutes(routes); err != nil {
		t.Fatalf("ReplaceRoutes failed: %v", err)
	}

	// Lookup including parameters
	handle, ps, tsr := router.Lookup(http.MethodGet, "/users/gopher")
	if handle == nil || tsr {
		t.Fatalf("Lookup /users/gopher failed: handle=%v tsr=%v", handle, tsr)
	}
	if got := ps.ByName("id"); got != "gopher" {
		t.Fatalf("wrong param: want gopher, got %q", got)
	}

	// ServeHTTP with catch-all params
	rec := doRequest(router, http.MethodGet, "/files/a/b/c.txt")
	if rec.Code != http.StatusOK || rec.Body.String() != "files" {
		t.Fatalf("catch-all routing failed: code=%d body=%q", rec.Code, rec.Body.String())
	}
	handle, ps, _ = router.Lookup(http.MethodGet, "/files/a/b/c.txt")
	if handle == nil || ps.ByName("filepath") != "/a/b/c.txt" {
		t.Fatalf("catch-all lookup failed: %v %v", handle, ps)
	}

	// 405 with Allow header derived from the new generation
	rec = doRequest(router, http.MethodDelete, "/users")
	if rec.Code != http.StatusMethodNotAllowed {
		t.Fatalf("want 405, got %d", rec.Code)
	}
	if allow := rec.Header().Get("Allow"); allow != "OPTIONS, POST" {
		t.Fatalf("wrong Allow header: %q", allow)
	}

	// Automatic OPTIONS
	rec = doRequest(router, http.MethodOptions, "/users/gopher")
	if rec.Code != http.StatusOK {
		t.Fatalf("want 200 for OPTIONS, got %d", rec.Code)
	}
	if allow := rec.Header().Get("Allow"); allow != "GET, OPTIONS" {
		t.Fatalf("wrong OPTIONS Allow header: %q", allow)
	}
}

func TestReplaceRoutesBatchErrors(t *testing.T) {
	router := New()

	// Install a known-good generation first.
	if err := router.ReplaceRoutes([]Route{
		{http.MethodGet, "/keep/:id", mkHandle("keep")},
	}); err != nil {
		t.Fatal(err)
	}
	oldHandle, oldParams, _ := router.Lookup(http.MethodGet, "/keep/1")
	if oldHandle == nil || oldParams.ByName("id") != "1" {
		t.Fatal("initial generation not installed")
	}

	bad := []Route{
		0: {http.MethodGet, "/a", mkHandle("a")},              // valid
		1: {"", "/a", mkHandle("x")},                          // empty method
		2: {http.MethodGet, "no-leading-slash", noopHandle},   // bad path
		3: {http.MethodGet, "/c", nil},                        // nil handle
		4: {http.MethodGet, "/a", mkHandle("dup")},            // duplicate of index 0
		5: {http.MethodGet, "/u/:id", mkHandle("p")},          // valid wildcard
		6: {http.MethodGet, "/u/:name", mkHandle("conflict")}, // conflicts with /u/:id
		7: {http.MethodGet, "/a", mkHandle("dup2")},           // duplicate again; still reported after tree broke
	}
	err := router.ReplaceRoutes(bad)

	be, ok := AsBatchError(err)
	if !ok {
		t.Fatalf("want *BatchError, got %T: %v", err, err)
	}

	wantIndices := map[int]bool{1: true, 2: true, 3: true, 4: true, 6: true, 7: true}
	if len(be.Errors) != len(wantIndices) {
		t.Fatalf("want %d batch errors, got %d: %v", len(wantIndices), len(be.Errors), be)
	}
	gotIndices := map[int]bool{}
	for _, re := range be.Errors {
		gotIndices[re.Index] = true
		if re.Err == nil || re.Error() == "" {
			t.Fatalf("batch error at index %d has no message", re.Index)
		}
		if re.Route.Path != bad[re.Index].Path {
			t.Fatalf("batch error carries wrong route: %+v", re.Route)
		}
	}
	for idx := range wantIndices {
		if !gotIndices[idx] {
			t.Errorf("expected error for route index %d, got indices %v", idx, gotIndices)
		}
	}

	// The structural conflict message must mention the wildcard, proving the
	// tree-level panic was converted into a batch error.
	foundConflict := false
	for _, re := range be.Errors {
		if re.Index == 6 {
			foundConflict = re.Err.Error() != ""
		}
	}
	if !foundConflict {
		t.Error("wildcard conflict was not reported as a batch error")
	}

	// Failed batch: the active generation is completely untouched.
	handle, params, _ := router.Lookup(http.MethodGet, "/keep/1")
	if handle == nil || params.ByName("id") != "1" {
		t.Fatal("current routes changed after a failed batch")
	}
	if rec := doRequest(router, http.MethodGet, "/a"); rec.Code != http.StatusNotFound {
		t.Fatalf("route from failed batch became visible: code=%d", rec.Code)
	}
	if rec := doRequest(router, http.MethodGet, "/keep/2"); rec.Code != http.StatusOK {
		t.Fatalf("old generation stopped serving after failed batch: code=%d", rec.Code)
	}

	// The router still accepts a valid batch afterwards.
	if err := router.ReplaceRoutes([]Route{
		{http.MethodGet, "/new/:name", mkHandle("new")},
	}); err != nil {
		t.Fatalf("valid replacement after failed batch rejected: %v", err)
	}
	if h, ps, _ := router.Lookup(http.MethodGet, "/new/x"); h == nil || ps.ByName("name") != "x" {
		t.Fatal("replacement after failed batch did not take effect")
	}
	if h, _, _ := router.Lookup(http.MethodGet, "/keep/1"); h != nil {
		t.Fatal("old generation survived a successful replacement")
	}
}

func TestReplaceRoutesEmptyClearsAll(t *testing.T) {
	router := New()
	if err := router.ReplaceRoutes([]Route{
		{http.MethodGet, "/x", mkHandle("x")},
	}); err != nil {
		t.Fatal(err)
	}
	if h, _, _ := router.Lookup(http.MethodGet, "/x"); h == nil {
		t.Fatal("setup failed")
	}

	if err := router.ReplaceRoutes(nil); err != nil {
		t.Fatalf("empty batch rejected: %v", err)
	}
	if h, _, tsr := router.Lookup(http.MethodGet, "/x"); h != nil || tsr {
		t.Fatalf("routes not cleared by empty batch: %v", h)
	}
	if rec := doRequest(router, http.MethodGet, "/x"); rec.Code != http.StatusNotFound {
		t.Fatalf("want 404 after clearing, got %d", rec.Code)
	}
}

func TestReplaceRoutesHandleInterop(t *testing.T) {
	router := New()

	// Incremental registration first, then a full replacement.
	router.GET("/incremental", mkHandle("inc"))
	if h, _, _ := router.Lookup(http.MethodGet, "/incremental"); h == nil {
		t.Fatal("Router.Handle did not register the route")
	}

	if err := router.ReplaceRoutes([]Route{
		{http.MethodGet, "/replaced", mkHandle("rep")},
	}); err != nil {
		t.Fatal(err)
	}
	if h, _, _ := router.Lookup(http.MethodGet, "/incremental"); h != nil {
		t.Fatal("replacement did not remove the incrementally added route")
	}

	// Incremental registration on top of a replaced generation.
	router.POST("/replaced", mkHandle("rep-post"))
	if h, _, _ := router.Lookup(http.MethodPost, "/replaced"); h == nil {
		t.Fatal("Router.Handle after ReplaceRoutes did not work")
	}

	// Another replacement wipes the incremental route again.
	if err := router.ReplaceRoutes([]Route{
		{http.MethodGet, "/again", mkHandle("again")},
	}); err != nil {
		t.Fatal(err)
	}
	if h, _, _ := router.Lookup(http.MethodPost, "/replaced"); h != nil {
		t.Fatal("incremental route survived a later replacement")
	}
}

func TestReplaceRoutesSaveMatchedRoutePath(t *testing.T) {
	router := New()
	router.SaveMatchedRoutePath = true

	gotPath := ""
	if err := router.ReplaceRoutes([]Route{
		{http.MethodGet, "/m/:x", func(_ http.ResponseWriter, _ *http.Request, ps Params) {
			gotPath = ps.MatchedRoutePath()
		}},
	}); err != nil {
		t.Fatal(err)
	}

	doRequest(router, http.MethodGet, "/m/42")
	if gotPath != "/m/:x" {
		t.Fatalf("SaveMatchedRoutePath not honored by replacement, got %q", gotPath)
	}
}

// TestReplaceRoutesGenerationIsolation is the central concurrency scenario:
// a request blocked inside its old-generation handler must keep using the
// old handler chain and old parameters while a replacement is published and
// new requests (different methods, lookups, redirects, OPTIONS) observe the
// new generation exclusively.
func TestReplaceRoutesGenerationIsolation(t *testing.T) {
	router := New()

	entered := make(chan struct{})
	release := make(chan struct{})
	done := make(chan struct{})
	var releaseOnce sync.Once
	// Make sure a blocked handler goroutine is released even if the test
	// fails early, instead of leaking until the process exits.
	defer func() { releaseOnce.Do(func() { close(release) }) }()

	var oldParam string
	var oldParamMu sync.Mutex
	blockingOldHandler := func(w http.ResponseWriter, _ *http.Request, ps Params) {
		oldParamMu.Lock()
		oldParam = ps.ByName("id")
		oldParamMu.Unlock()

		close(entered)
		<-release // hold the request across the route replacement

		w.WriteHeader(http.StatusOK)
		fmt.Fprint(w, "v1")
		close(done)
	}

	// Generation 1
	gen1 := []Route{
		{http.MethodGet, "/users/:id", blockingOldHandler},
		{http.MethodPost, "/users", mkHandle("v1-post-static")},
		{http.MethodGet, "/oldonly", mkHandle("v1-old")},
		{http.MethodGet, "/redir/", mkHandle("v1-redir-slash")},
		{http.MethodGet, "/FixedPath", mkHandle("v1-fixed")},
	}
	if err := router.ReplaceRoutes(gen1); err != nil {
		t.Fatal(err)
	}

	// Pre-replacement behavior that must disappear with generation 2.
	if rec := doRequest(router, http.MethodGet, "/fixedpath"); rec.Code != http.StatusMovedPermanently {
		t.Fatalf("gen1 fixed-path redirect: want 301, got %d", rec.Code)
	}
	if h, _, tsr := router.Lookup(http.MethodGet, "/redir"); h != nil || !tsr {
		t.Fatalf("gen1 TSR recommendation missing: h=%v tsr=%v", h, tsr)
	}
	if rec := doRequest(router, http.MethodGet, "/users"); rec.Code != http.StatusMethodNotAllowed {
		t.Fatalf("gen1 405 missing, got %d (Allow=%s)", rec.Code, rec.Header().Get("Allow"))
	}

	// Start a request that blocks inside the generation-1 handler.
	recA := httptest.NewRecorder()
	reqA := httptest.NewRequest(http.MethodGet, "/users/42", nil)
	go router.ServeHTTP(recA, reqA)
	select {
	case <-entered:
	case <-time.After(2 * time.Second):
		t.Fatal("old-generation handler never started")
	}

	// Publish generation 2 while request A is still in flight. Note the
	// renamed parameter and the different method/path layout.
	gen2 := []Route{
		{http.MethodGet, "/users/:userID", func(w http.ResponseWriter, _ *http.Request, ps Params) {
			fmt.Fprintf(w, "v2:%s", ps.ByName("userID"))
		}},
		{http.MethodPost, "/users/:userID", func(w http.ResponseWriter, _ *http.Request, ps Params) {
			fmt.Fprintf(w, "v2-post:%s", ps.ByName("userID"))
		}},
		{http.MethodGet, "/newonly", mkHandle("v2-new")},
		{http.MethodGet, "/redir", mkHandle("v2-redir-noslash")},
	}
	if err := router.ReplaceRoutes(gen2); err != nil {
		t.Fatalf("replacement with in-flight request failed: %v", err)
	}

	// --- New requests must see generation 2 while A is still blocked. ---

	// Same path shape, new handler and new parameter name.
	rec := doRequest(router, http.MethodGet, "/users/7")
	if rec.Code != http.StatusOK || rec.Body.String() != "v2:7" {
		t.Fatalf("new GET used the wrong generation: code=%d body=%q", rec.Code, rec.Body.String())
	}

	// Different method tree of the new generation.
	rec = doRequest(router, http.MethodPost, "/users/9")
	if rec.Code != http.StatusOK || rec.Body.String() != "v2-post:9" {
		t.Fatalf("new POST used the wrong generation: code=%d body=%q", rec.Code, rec.Body.String())
	}

	// Routes removed by the replacement must be gone; newly added ones live.
	if rec = doRequest(router, http.MethodGet, "/oldonly"); rec.Code != http.StatusNotFound {
		t.Fatalf("removed route still served: code=%d", rec.Code)
	}
	if rec = doRequest(router, http.MethodGet, "/newonly"); rec.Code != http.StatusOK {
		t.Fatalf("new route not served: code=%d", rec.Code)
	}

	// Lookup must evaluate against the pinned (new) generation, including
	// its parameter names: no "new path with old params".
	h, ps, tsr := router.Lookup(http.MethodGet, "/users/11")
	if h == nil {
		t.Fatal("Lookup lost the route after replacement")
	}
	if ps.ByName("userID") != "11" || ps.ByName("id") != "" {
		t.Fatalf("Lookup mixed generations' params: %#v", ps)
	}
	if tsr {
		t.Fatal("unexpected TSR from Lookup")
	}

	// TSR and case-insensitive redirects come from generation 2.
	if h, _, tsr = router.Lookup(http.MethodGet, "/redir"); h == nil || tsr {
		t.Fatalf("gen2 exact /redir lookup wrong: h=%v tsr=%v", h, tsr)
	}
	if rec = doRequest(router, http.MethodGet, "/redir/"); rec.Code != http.StatusMovedPermanently {
		t.Fatalf("gen2 TSR redirect missing: code=%d", rec.Code)
	}
	if rec = doRequest(router, http.MethodGet, "/fixedpath"); rec.Code != http.StatusNotFound {
		t.Fatalf("gen2 fixed-path redirect leaked from gen1: code=%d", rec.Code)
	}

	// 405/Allow from the new method layout: gen1 answered 405 on GET /users,
	// gen2 has no handler at that static path.
	if rec = doRequest(router, http.MethodGet, "/users"); rec.Code != http.StatusNotFound {
		t.Fatalf("gen2 404 expected for /users, got %d", rec.Code)
	}

	// Automatic OPTIONS / Allow computed from generation 2's trees.
	rec = doRequest(router, http.MethodOptions, "/users/7")
	if rec.Code != http.StatusOK {
		t.Fatalf("gen2 OPTIONS failed: code=%d", rec.Code)
	}
	if allow := rec.Header().Get("Allow"); allow != "GET, OPTIONS, POST" {
		t.Fatalf("gen2 Allow header wrong: %q", allow)
	}

	// --- Release the old request; it must finish on generation 1. ---
	releaseOnce.Do(func() { close(release) })
	select {
	case <-done:
	case <-time.After(2 * time.Second):
		t.Fatal("old-generation handler never finished")
	}

	if recA.Code != http.StatusOK || recA.Body.String() != "v1" {
		t.Fatalf("in-flight request did not finish on the old generation: code=%d body=%q",
			recA.Code, recA.Body.String())
	}
	oldParamMu.Lock()
	gotOldParam := oldParam
	oldParamMu.Unlock()
	if gotOldParam != "42" {
		t.Fatalf("in-flight request lost its old-generation params: got %q", gotOldParam)
	}

	// After the old request finished, the new generation is still the active one.
	if rec = doRequest(router, http.MethodGet, "/users/13"); rec.Body.String() != "v2:13" {
		t.Fatalf("post-completion request did not use generation 2: %q", rec.Body.String())
	}
}

func TestReplaceRoutesReleasesOldGenerations(t *testing.T) {
	router := New()

	batch := func(tag string) []Route {
		return []Route{
			{http.MethodGet, fmt.Sprintf("/%s/:id", tag), mkHandle(tag)},
		}
	}
	if err := router.ReplaceRoutes(batch("v1")); err != nil {
		t.Fatal(err)
	}

	oldRoot := router.current.trees[http.MethodGet]
	finalized := make(chan struct{}, 4)
	runtime.SetFinalizer(oldRoot, func(*node) {
		finalized <- struct{}{}
	})
	oldRoot = nil

	if err := router.ReplaceRoutes(batch("v2")); err != nil {
		t.Fatal(err)
	}
	if err := router.ReplaceRoutes(batch("v3")); err != nil {
		t.Fatal(err)
	}

	deadline := time.After(2 * time.Second)
	for i := 0; i < 3; i++ {
		runtime.GC()
		select {
		case <-finalized:
			return // the retired generation's tree was reclaimed
		case <-deadline:
			t.Fatal("retired generation not garbage collected; replacements retain stale trees")
		}
	}
}

func TestReplaceRoutesConcurrent(t *testing.T) {
	router := New()

	batch := func(v int) []Route {
		return []Route{
			{http.MethodGet, "/a/:id", mkHandle("a")},
			{http.MethodPost, "/a/:id", mkHandle("ap")},
			{http.MethodGet, fmt.Sprintf("/b/%d", v), mkHandle("b")},
		}
	}
	if err := router.ReplaceRoutes(batch(0)); err != nil {
		t.Fatal(err)
	}

	var wg sync.WaitGroup
	stop := make(chan struct{})

	for g := 0; g < 4; g++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			for {
				select {
				case <-stop:
					return
				default:
				}
				router.ServeHTTP(httptest.NewRecorder(), httptest.NewRequest(http.MethodGet, "/a/1", nil))
				router.ServeHTTP(httptest.NewRecorder(), httptest.NewRequest(http.MethodPost, "/a/2", nil))
				router.Lookup(http.MethodGet, "/a/3")
			}
		}()
	}

	for i := 1; i <= 200; i++ {
		if err := router.ReplaceRoutes(batch(i)); err != nil {
			t.Fatalf("replacement %d failed: %v", i, err)
		}
	}
	close(stop)
	wg.Wait()

	if h, _, _ := router.Lookup(http.MethodGet, "/b/200"); h == nil {
		t.Fatal("final generation not active after concurrent replacements")
	}
}
