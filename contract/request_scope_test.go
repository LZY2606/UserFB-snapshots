// Copyright 2026 Qiang Xue. All rights reserved.
// Use of this source code is governed by a MIT-style
// license that can be found in the LICENSE file.

// Package contract_test contains task contract tests for request-scoped resources.
package contract_test

import (
	"errors"
	"fmt"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"

	routing "github.com/go-ozzo/ozzo-routing/v2"
	"github.com/go-ozzo/ozzo-routing/v2/task_support/taskcheck"
)

// Errors used by the scope test resources.
var (
	errScopeCloseWork   = errors.New("scope: close work failed")
	errScopeCloseFirst  = errors.New("scope: close first failed")
	errScopeCloseSecond = errors.New("scope: close second failed")
	errScopeFlaky       = errors.New("scope: flaky factory failed")
	errScopeCallback    = errors.New("scope: callback failed")
)

// stDB is a fake database connection resource.
type stDB struct{ id int }

// stWork is a fake unit-of-work resource depending on stDB.
type stWork struct {
	db *stDB
	id int
}

// stAudit is a fake audit resource depending on stDB.
type stAudit struct{ db *stDB }

// stSide is a generic resource with no dependencies.
type stSide struct{}

// stFlaky is the resource produced by the retrying factory.
type stFlaky struct{ attempt int }

// stServe performs one request against r with a fresh recorder.
func stServe(r *routing.Router, method, target string) *httptest.ResponseRecorder {
	w := httptest.NewRecorder()
	r.ServeHTTP(w, httptest.NewRequest(method, target, nil))
	return w
}

// stPanic runs fn and reports whether it panicked and the panic message.
func stPanic(fn func()) (msg string, panicked bool) {
	defer func() {
		if rec := recover(); rec != nil {
			panicked = true
			msg = fmt.Sprint(rec)
		}
	}()
	fn()
	return msg, panicked
}

func stAllFalse(bs []bool) bool {
	for _, b := range bs {
		if b {
			return false
		}
	}
	return true
}

func stAllTrue(bs []bool) bool {
	for _, b := range bs {
		if !b {
			return false
		}
	}
	return true
}

// TestScopeLifetime covers registration rejection, normal nested dependency
// construction and reverse release, middleware access after Next, and the
// same close path for Abort / 404 / 405 requests and consecutive requests
// sharing one pooled Router Context.
func TestScopeLifetime(t *testing.T) {
	taskcheck.Run(t, func(tc *taskcheck.C) {
		// Registration happens before serving and rejects invalid names/factories.
		r0 := routing.New()
		_, pEmpty := stPanic(func() {
			r0.RegisterScoped("", func(*routing.Context) (interface{}, func() error, error) {
				return struct{}{}, nil, nil
			})
		})
		tc.Check(pEmpty, "empty resource name must be rejected at registration")
		_, pNil := stPanic(func() { r0.RegisterScoped("nil-factory", nil) })
		tc.Check(pNil, "nil factory must be rejected at registration")
		r0.RegisterScoped("dup", func(*routing.Context) (interface{}, func() error, error) {
			return struct{}{}, nil, nil
		})
		_, pDup := stPanic(func() {
			r0.RegisterScoped("dup", func(*routing.Context) (interface{}, func() error, error) {
				return struct{}{}, nil, nil
			})
		})
		tc.Check(pDup, "duplicate resource name must be rejected at registration")

		// Normal nested dependencies: db is constructed first because work
		// resolves it; release runs in reverse construction order and only
		// after every middleware frame has returned from Next.
		var ev []string
		dbCalls, workCalls := 0, 0
		var dbOne *stDB
		var routeDB, routeWork, mwWork interface{}
		r1 := routing.New()
		r1.RegisterScoped("db", func(*routing.Context) (interface{}, func() error, error) {
			dbCalls++
			ev = append(ev, "create-db")
			dbOne = &stDB{id: dbCalls}
			return dbOne, func() error {
				ev = append(ev, "close-db")
				return nil
			}, nil
		})
		r1.RegisterScoped("work", func(c *routing.Context) (interface{}, func() error, error) {
			dv, err := c.Resolve("db")
			if err != nil {
				return nil, nil, err
			}
			workCalls++
			ev = append(ev, "create-work")
			w := &stWork{db: dv.(*stDB), id: workCalls}
			return w, func() error {
				ev = append(ev, "close-work")
				return nil
			}, nil
		})
		r1.Use(func(c *routing.Context) error {
			ev = append(ev, "mw-before")
			err := c.Next()
			// The outer ServeHTTP has not drained scopes yet, so the instance
			// is still alive and the cached one is returned.
			mwWork, _ = c.Resolve("work")
			ev = append(ev, "mw-after")
			return err
		})
		r1.Get("/work", func(c *routing.Context) error {
			dv, err := c.Resolve("db")
			tc.Check(err == nil, "route resolves db dependency")
			routeDB = dv
			wv, err := c.Resolve("work")
			tc.Check(err == nil, "route resolves work resource")
			routeWork = wv
			wv2, err := c.Resolve("work")
			tc.Check(err == nil && wv2 == wv, "repeated Resolve returns the same cached instance")
			c.Set("request-marker", "set-in-route")
			ev = append(ev, "route")
			return c.Write("ok")
		})
		w1 := stServe(r1, "GET", "/work")
		tc.Check(w1.Code == http.StatusOK, "nested dependency route returns 200")
		tc.Check(w1.Body.String() == "ok", "nested dependency route body")
		tc.Check(strings.Join(ev, ",") == "mw-before,create-db,create-work,route,mw-after,close-work,close-db",
			"construction, handler use, middleware post-Next use and reverse release order")
		tc.Check(dbCalls == 1 && workCalls == 1, "each successful factory runs exactly once per request")
		tc.Check(routeDB == dbOne, "route received the constructed db instance")
		tc.Check(routeWork == mwWork, "middleware after Next receives the same live work instance")
		tc.Check(routeWork.(*stWork).db == dbOne, "work is wired to the resolved db")

		// Abort, 404 and 405 all flow through the same outermost close path.
		var ev2 []string
		reqCreates, reqCloses := 0, 0
		r2 := routing.New()
		r2.RegisterScoped("request", func(*routing.Context) (interface{}, func() error, error) {
			reqCreates++
			ev2 = append(ev2, "create-request")
			return &stSide{}, func() error {
				reqCloses++
				ev2 = append(ev2, "close-request")
				return nil
			}, nil
		})
		r2.Use(func(c *routing.Context) error {
			if _, err := c.Resolve("request"); err != nil {
				return err
			}
			ev2 = append(ev2, "mw")
			return c.Next()
		})
		r2.Get("/abort", func(c *routing.Context) error {
			c.Abort()
			return c.WriteWithStatus("early", http.StatusAccepted)
		})
		r2.Get("/items/<id>", func(c *routing.Context) error {
			return c.Write(c.Param("id"))
		})

		snap := len(ev2)
		wAbort := stServe(r2, "GET", "/abort")
		tc.Check(wAbort.Code == http.StatusAccepted && wAbort.Body.String() == "early", "Abort response keeps its status and body")
		tc.Check(reqCloses == 1, "Abort request releases the scoped resource")
		tc.Check(strings.Join(ev2[snap:], ",") == "create-request,mw,close-request", "Abort request trace includes release")

		snap = len(ev2)
		w404 := stServe(r2, "GET", "/missing")
		tc.Check(w404.Code == http.StatusNotFound, "unknown path yields 404")
		tc.Check(strings.Contains(w404.Body.String(), "Not Found"), "404 uses the default error format")
		tc.Check(reqCloses == 2, "404 request releases the scoped resource")
		tc.Check(strings.Join(ev2[snap:], ",") == "create-request,mw,close-request", "404 request trace includes release")

		snap = len(ev2)
		w405 := stServe(r2, "POST", "/items/7")
		tc.Check(w405.Code == http.StatusMethodNotAllowed, "method mismatch yields 405")
		tc.Check(strings.Contains(w405.Header().Get("Allow"), "GET"), "405 response carries the Allow header")
		tc.Check(reqCloses == 3, "405 request releases the scoped resource")
		tc.Check(strings.Join(ev2[snap:], ",") == "create-request,mw,close-request", "405 request trace includes release")
		tc.Check(reqCreates == 3, "each of Abort/404/405 constructs its own request resource")

		// Consecutive requests on the same Router reuse pooled Contexts; no
		// construction cache, data map or commit flag may survive.
		var ev3 []string
		dbN, workN, closeN := 0, 0, 0
		var dbPtrs []*stDB
		var workPtrs []*stWork
		var beforeCommit []bool
		r3 := routing.New()
		r3.RegisterScoped("db", func(*routing.Context) (interface{}, func() error, error) {
			dbN++
			d := &stDB{id: dbN}
			dbPtrs = append(dbPtrs, d)
			ev3 = append(ev3, "create-db")
			return d, func() error {
				closeN++
				ev3 = append(ev3, "close-db")
				return nil
			}, nil
		})
		r3.RegisterScoped("work", func(c *routing.Context) (interface{}, func() error, error) {
			dv, err := c.Resolve("db")
			if err != nil {
				return nil, nil, err
			}
			workN++
			w := &stWork{db: dv.(*stDB), id: workN}
			workPtrs = append(workPtrs, w)
			ev3 = append(ev3, "create-work")
			return w, func() error {
				closeN++
				ev3 = append(ev3, "close-work")
				return nil
			}, nil
		})
		r3.Get("/r", func(c *routing.Context) error {
			beforeCommit = append(beforeCommit, c.ResponseCommitted())
			tc.Check(c.Get("leak") == nil, "pooled Context Get/Set data does not bleed across requests")
			wv, err := c.Resolve("work")
			tc.Check(err == nil, "consecutive request resolves a fresh work")
			c.Set("leak", "x")
			return c.Write(fmt.Sprintf("req-%d", wv.(*stWork).id))
		})
		for i := 1; i <= 2; i++ {
			w := stServe(r3, "GET", "/r")
			tc.Check(w.Code == http.StatusOK, fmt.Sprintf("consecutive request %d status", i))
			tc.Check(w.Body.String() == fmt.Sprintf("req-%d", i), fmt.Sprintf("consecutive request %d receives its own instance", i))
		}
		tc.Check(dbN == 2 && workN == 2, "factories run once per request across two requests")
		tc.Check(closeN == 4, "all four resource releases run exactly once")
		tc.Check(len(dbPtrs) == 2 && dbPtrs[0] != dbPtrs[1], "db instances are not shared across requests")
		tc.Check(len(workPtrs) == 2 && workPtrs[0] != workPtrs[1], "work instances are not shared across requests")
		tc.Check(len(beforeCommit) == 2 && stAllFalse(beforeCommit), "response commit state resets to false per request")
		wantEv3 := "create-db,create-work,close-work,close-db,create-db,create-work,close-work,close-db"
		tc.Check(strings.Join(ev3, ",") == wantEv3, "independent per-request lifetime traces on the same Router; got=%q want=%q", strings.Join(ev3, ","), wantEv3)
	})
}

// TestScopeReentry covers failed-construction retry (no caching), dependency
// cycles, the canonical close-time error callback that creates a new resource
// depending on a still-open dependency, rejection of released names, draining
// after repeated release failures, and pooled-state isolation across requests
// in the failing-close scenario.
func TestScopeReentry(t *testing.T) {
	taskcheck.Run(t, func(tc *taskcheck.C) {
		// A failed factory is not cached: the next Resolve retries it; the
		// successful result is then memoized.
		flakyCalls := 0
		var firstErr error
		var retryValue interface{}
		r := routing.New()
		r.RegisterScoped("flaky", func(*routing.Context) (interface{}, func() error, error) {
			flakyCalls++
			if flakyCalls == 1 {
				return nil, nil, errScopeFlaky
			}
			return &stFlaky{attempt: flakyCalls}, nil, nil
		})
		r.Get("/retry", func(c *routing.Context) error {
			v1, err := c.Resolve("flaky")
			firstErr = err
			tc.Check(v1 == nil, "failed construction returns nil value")
			tc.Check(errors.Is(err, errScopeFlaky), "factory construction error propagates unchanged and is Is-recognizable")
			v2, err := c.Resolve("flaky")
			retryValue = v2
			tc.Check(err == nil && v2 != nil, "second Resolve retries the factory and succeeds")
			v3, err := c.Resolve("flaky")
			tc.Check(err == nil && v3 == v2, "successful construction is cached for the request")
			_, missErr := c.Resolve("missing-name")
			tc.Check(errors.Is(missErr, routing.ErrDependencyMissing), "unknown name returns ErrDependencyMissing")
			return c.Write("retry-ok")
		})
		wRetry := stServe(r, "GET", "/retry")
		tc.Check(wRetry.Code == http.StatusOK && wRetry.Body.String() == "retry-ok", "retry request renders normally")
		tc.Check(flakyCalls == 2, "failed attempt is not cached; factory runs once more then memoized")
		tc.Check(firstErr != nil && retryValue != nil, "retry observations were recorded")

		// Mutual and self cycles are reported with ErrDependencyCycle.
		var cycleMutual, cycleSelf error
		rc := routing.New()
		rc.RegisterScoped("ca", func(c *routing.Context) (interface{}, func() error, error) {
			if _, err := c.Resolve("cb"); err != nil {
				return nil, nil, err
			}
			return "a", nil, nil
		})
		rc.RegisterScoped("cb", func(c *routing.Context) (interface{}, func() error, error) {
			_, err := c.Resolve("ca")
			return nil, nil, err
		})
		rc.RegisterScoped("self", func(c *routing.Context) (interface{}, func() error, error) {
			_, err := c.Resolve("self")
			return nil, nil, err
		})
		rc.Get("/cycle", func(c *routing.Context) error {
			_, cycleMutual = c.Resolve("ca")
			return c.Write("cycle-done")
		})
		rc.Get("/self", func(c *routing.Context) error {
			_, cycleSelf = c.Resolve("self")
			return c.Write("self-done")
		})
		wCycle := stServe(rc, "GET", "/cycle")
		tc.Check(errors.Is(cycleMutual, routing.ErrDependencyCycle), "mutual dependency cycle is recognized via errors.Is")
		tc.Check(wCycle.Code == http.StatusOK && wCycle.Body.String() == "cycle-done", "handler can absorb a resolution error")
		wSelf := stServe(rc, "GET", "/self")
		tc.Check(errors.Is(cycleSelf, routing.ErrDependencyCycle), "self dependency cycle is recognized via errors.Is")
		tc.Check(wSelf.Code == http.StatusOK && wSelf.Body.String() == "self-done", "self-cycle request completes")

		// Canonical re-entrant close sequence: work (depending on db) fails to
		// release; the error callback creates audit (also depending on the
		// still-open db) and tries to revive the already-released work.
		var ev []string
		var dbInst *stDB
		var workInst *stWork
		var auditInst *stAudit
		var handlerWork interface{}
		ehCalls := 0
		var cbErr error
		var closedErr error
		var dbInCallback interface{}
		rr := routing.New()
		rr.RegisterScoped("db", func(*routing.Context) (interface{}, func() error, error) {
			ev = append(ev, "create-db")
			dbInst = &stDB{id: 1}
			return dbInst, func() error {
				ev = append(ev, "close-db")
				return nil
			}, nil
		})
		rr.RegisterScoped("work", func(c *routing.Context) (interface{}, func() error, error) {
			dv, err := c.Resolve("db")
			if err != nil {
				return nil, nil, err
			}
			ev = append(ev, "create-work")
			workInst = &stWork{db: dv.(*stDB), id: 1}
			return workInst, func() error {
				ev = append(ev, "close-work")
				return errScopeCloseWork
			}, nil
		})
		rr.RegisterScoped("audit", func(c *routing.Context) (interface{}, func() error, error) {
			dv, err := c.Resolve("db")
			if err != nil {
				return nil, nil, err
			}
			ev = append(ev, "create-audit")
			auditInst = &stAudit{db: dv.(*stDB)}
			return auditInst, func() error {
				ev = append(ev, "close-audit")
				return nil
			}, nil
		})
		rr.ScopeErrorHandler = func(c *routing.Context, err error) error {
			ehCalls++
			cbErr = err
			ev = append(ev, "handle-error")
			dbInCallback, _ = c.Resolve("db")
			_, closedErr = c.Resolve("work")
			if _, aerr := c.Resolve("audit"); aerr != nil {
				return aerr
			}
			return nil
		}
		rr.Get("/work", func(c *routing.Context) error {
			wv, err := c.Resolve("work")
			tc.Check(err == nil, "canonical scenario resolves work")
			handlerWork = wv
			return c.Write("worked")
		})
		wCanonical := stServe(rr, "GET", "/work")
		tc.Check(wCanonical.Code == http.StatusOK && wCanonical.Body.String() == "worked", "canonical response is rendered")
		tc.Check(ehCalls == 1, "ScopeErrorHandler runs once for the work release error")
		tc.Check(errors.Is(cbErr, errScopeCloseWork), "callback receives the exact release error")
		tc.Check(errors.Is(closedErr, routing.ErrDependencyClosed), "resolving the released work inside the callback returns ErrDependencyClosed")
		tc.Check(dbInCallback == dbInst, "callback resolves the still-alive db to the original instance")
		tc.Check(handlerWork == workInst, "handler used the same work instance")
		tc.Check(auditInst != nil && auditInst.db == dbInst, "callback-created audit depends on the not-yet-released db")
		wantCanonical := "create-db,create-work,close-work,handle-error,create-audit,close-audit,close-db"
		tc.Check(strings.Join(ev, ",") == wantCanonical, "canonical event order: "+wantCanonical)

		// Draining must not stop after the first release failure, and resources
		// created by an error callback jump ahead of the remaining original stack.
		var evD []string
		var handled []error
		var dbD *stDB
		rd := routing.New()
		rd.RegisterScoped("db", func(*routing.Context) (interface{}, func() error, error) {
			evD = append(evD, "create-db")
			dbD = &stDB{}
			return dbD, func() error {
				evD = append(evD, "close-db")
				return nil
			}, nil
		})
		rd.RegisterScoped("first", func(c *routing.Context) (interface{}, func() error, error) {
			if _, err := c.Resolve("db"); err != nil {
				return nil, nil, err
			}
			evD = append(evD, "create-first")
			return &stSide{}, func() error {
				evD = append(evD, "close-first")
				return errScopeCloseFirst
			}, nil
		})
		rd.RegisterScoped("second", func(c *routing.Context) (interface{}, func() error, error) {
			if _, err := c.Resolve("db"); err != nil {
				return nil, nil, err
			}
			evD = append(evD, "create-second")
			return &stSide{}, func() error {
				evD = append(evD, "close-second")
				return errScopeCloseSecond
			}, nil
		})
		rd.RegisterScoped("extra", func(*routing.Context) (interface{}, func() error, error) {
			evD = append(evD, "create-extra")
			return &stSide{}, func() error {
				evD = append(evD, "close-extra")
				return nil
			}, nil
		})
		rd.ScopeErrorHandler = func(c *routing.Context, err error) error {
			handled = append(handled, err)
			evD = append(evD, "handle")
			switch {
			case errors.Is(err, errScopeCloseSecond):
				_, eerr := c.Resolve("extra")
				tc.Check(eerr == nil, "callback for second failure creates a new resource")
			case errors.Is(err, errScopeCloseFirst):
				_, closed := c.Resolve("second")
				tc.Check(errors.Is(closed, routing.ErrDependencyClosed), "already released second is rejected in the later callback")
				dbv, derr := c.Resolve("db")
				tc.Check(derr == nil && dbv == dbD, "db is still alive while the first failure is handled")
			}
			return nil
		}
		rd.Get("/drain", func(c *routing.Context) error {
			if _, err := c.Resolve("db"); err != nil {
				return err
			}
			if _, err := c.Resolve("first"); err != nil {
				return err
			}
			if _, err := c.Resolve("second"); err != nil {
				return err
			}
			return c.Write("drain-ok")
		})
		wDrain := stServe(rd, "GET", "/drain")
		tc.Check(wDrain.Code == http.StatusOK && wDrain.Body.String() == "drain-ok", "multi-failure drain request renders")
		tc.Check(len(handled) == 2, "every release error is dispatched")
		tc.Check(len(handled) == 2 && errors.Is(handled[0], errScopeCloseSecond) && errors.Is(handled[1], errScopeCloseFirst),
			"release errors are dispatched in reverse release order")
		wantDrain := "create-db,create-first,create-second,close-second,handle,create-extra,close-extra,close-first,handle,close-db"
		tc.Check(strings.Join(evD, ",") == wantDrain, "drain continues and callback resources release first: "+wantDrain)

		// The failing-close + callback path repeated on the same Router must not
		// observe the previous request's released marks or constructed cache.
		var evE []string
		ehE := 0
		var worksE []*stWork
		re := routing.New()
		re.RegisterScoped("db", func(*routing.Context) (interface{}, func() error, error) {
			evE = append(evE, "create-db")
			return &stDB{id: 1}, func() error {
				evE = append(evE, "close-db")
				return nil
			}, nil
		})
		re.RegisterScoped("work", func(c *routing.Context) (interface{}, func() error, error) {
			dv, err := c.Resolve("db")
			if err != nil {
				return nil, nil, err
			}
			evE = append(evE, "create-work")
			w := &stWork{db: dv.(*stDB), id: len(worksE) + 1}
			return w, func() error {
				evE = append(evE, "close-work")
				return errScopeCloseWork
			}, nil
		})
		re.RegisterScoped("audit", func(c *routing.Context) (interface{}, func() error, error) {
			if _, err := c.Resolve("db"); err != nil {
				return nil, nil, err
			}
			evE = append(evE, "create-audit")
			return &stAudit{}, func() error {
				evE = append(evE, "close-audit")
				return nil
			}, nil
		})
		re.ScopeErrorHandler = func(c *routing.Context, err error) error {
			ehE++
			evE = append(evE, "handle")
			_, _ = c.Resolve("audit")
			return nil
		}
		re.Get("/w", func(c *routing.Context) error {
			wv, err := c.Resolve("work")
			tc.Check(err == nil, "each consecutive failing-close request builds a live work")
			worksE = append(worksE, wv.(*stWork))
			return c.Write("w")
		})
		for i := 0; i < 2; i++ {
			w := stServe(re, "GET", "/w")
			tc.Check(w.Code == http.StatusOK && w.Body.String() == "w", "consecutive reentry request response")
		}
		tc.Check(ehE == 2, "callback runs once per request for the release failure")
		tc.Check(len(worksE) == 2 && worksE[0] != worksE[1], "fresh work instances across pooled requests")
		wantOne := "create-db,create-work,close-work,handle,create-audit,close-audit,close-db"
		tc.Check(strings.Join(evE, ",") == wantOne+","+wantOne, "full reentry trace repeats per request without leaked closed state")
	})
}

// TestScopeResponse covers ResponseCommitted tracking across Write,
// WriteWithStatus and direct Response.Write/WriteHeader, isolation of error
// handling writes after commit, default-outlet suppression after commit,
// normal error rendering before commit, callback failure handling without
// re-entry, and Resolve failures not triggering the callback.
func TestScopeResponse(t *testing.T) {
	taskcheck.Run(t, func(tc *taskcheck.C) {
		// ResponseCommitted tracks the first final commit on all write paths.
		var beforeCommit, afterCommit []bool
		r := routing.New()
		r.Get("/write", func(c *routing.Context) error {
			beforeCommit = append(beforeCommit, c.ResponseCommitted())
			if err := c.Write("hello"); err != nil {
				return err
			}
			afterCommit = append(afterCommit, c.ResponseCommitted())
			return nil
		})
		r.Get("/status", func(c *routing.Context) error {
			beforeCommit = append(beforeCommit, c.ResponseCommitted())
			if err := c.WriteWithStatus("created", http.StatusCreated); err != nil {
				return err
			}
			afterCommit = append(afterCommit, c.ResponseCommitted())
			return nil
		})
		r.Get("/direct-write", func(c *routing.Context) error {
			beforeCommit = append(beforeCommit, c.ResponseCommitted())
			_, err := c.Response.Write([]byte("direct"))
			afterCommit = append(afterCommit, c.ResponseCommitted())
			return err
		})
		r.Get("/direct-header", func(c *routing.Context) error {
			beforeCommit = append(beforeCommit, c.ResponseCommitted())
			c.Response.WriteHeader(http.StatusNoContent)
			afterCommit = append(afterCommit, c.ResponseCommitted())
			return nil
		})
		wWrite := stServe(r, "GET", "/write")
		tc.Check(wWrite.Code == http.StatusOK && wWrite.Body.String() == "hello", "Context.Write commits body and 200")
		wStatus := stServe(r, "GET", "/status")
		tc.Check(wStatus.Code == http.StatusCreated && wStatus.Body.String() == "created", "WriteWithStatus commits status and body")
		wDirectWrite := stServe(r, "GET", "/direct-write")
		tc.Check(wDirectWrite.Code == http.StatusOK && wDirectWrite.Body.String() == "direct", "direct Response.Write is tracked")
		wDirectHeader := stServe(r, "GET", "/direct-header")
		tc.Check(wDirectHeader.Code == http.StatusNoContent && wDirectHeader.Body.Len() == 0, "direct Response.WriteHeader is tracked")
		tc.Check(len(beforeCommit) == 4 && stAllFalse(beforeCommit), "ResponseCommitted is false before the first commit")
		tc.Check(len(afterCommit) == 4 && stAllTrue(afterCommit), "ResponseCommitted is true after every commit path")

		// Already committed response + release failure: the callback still runs
		// and can Resolve, but all of its response writes are isolated away.
		cbRuns := 0
		committedInCallback := false
		sideCloses := 0
		rq := routing.New()
		rq.RegisterScoped("early", func(*routing.Context) (interface{}, func() error, error) {
			return &stSide{}, func() error { return errScopeCloseWork }, nil
		})
		rq.RegisterScoped("side", func(*routing.Context) (interface{}, func() error, error) {
			return &stSide{}, func() error {
				sideCloses++
				return nil
			}, nil
		})
		rq.ScopeErrorHandler = func(c *routing.Context, err error) error {
			cbRuns++
			committedInCallback = c.ResponseCommitted()
			_, _ = c.Resolve("side")
			c.Response.Header().Set("X-Callback-Write", "isolated")
			_ = c.Write("callback-body")
			c.Response.WriteHeader(http.StatusInternalServerError)
			_, _ = c.Response.Write([]byte("callback-direct"))
			return nil
		}
		rq.Get("/early", func(c *routing.Context) error {
			if _, err := c.Resolve("early"); err != nil {
				return err
			}
			return c.WriteWithStatus("early-body", http.StatusOK)
		})
		wCommittedCB := stServe(rq, "GET", "/early")
		tc.Check(wCommittedCB.Code == http.StatusOK, "committed status is not rewritten by the callback")
		tc.Check(wCommittedCB.Body.String() == "early-body", "callback body writes are isolated and discarded")
		tc.Check(wCommittedCB.Header().Get("X-Callback-Write") == "", "callback header writes are isolated")
		tc.Check(cbRuns == 1, "release error after commit still invokes the callback")
		tc.Check(committedInCallback, "ResponseCommitted remains true inside the callback")
		tc.Check(sideCloses == 1, "resource created by the committed callback is released")

		// No callback: the default error outlet must not append to a committed body.
		rq2 := routing.New()
		rq2.RegisterScoped("early", func(*routing.Context) (interface{}, func() error, error) {
			return &stSide{}, func() error { return errScopeCloseSecond }, nil
		})
		rq2.Get("/early2", func(c *routing.Context) error {
			_, _ = c.Resolve("early")
			return c.Write("early2-body")
		})
		wCommittedDefault := stServe(rq2, "GET", "/early2")
		tc.Check(wCommittedDefault.Code == http.StatusOK && wCommittedDefault.Body.String() == "early2-body",
			"default error outlet does not append after commit")

		// Callback itself fails after commit: its returned error goes to the
		// default outlet, which must also stay silent; the callback is not re-run.
		cb3 := 0
		rq3 := routing.New()
		rq3.RegisterScoped("early", func(*routing.Context) (interface{}, func() error, error) {
			return &stSide{}, func() error { return errScopeCloseWork }, nil
		})
		rq3.ScopeErrorHandler = func(*routing.Context, error) error {
			cb3++
			return errScopeCallback
		}
		rq3.Get("/early3", func(c *routing.Context) error {
			_, _ = c.Resolve("early")
			return c.Write("early3-body")
		})
		wCommittedCBFail := stServe(rq3, "GET", "/early3")
		tc.Check(wCommittedCBFail.Code == http.StatusOK && wCommittedCBFail.Body.String() == "early3-body",
			"callback failure after commit cannot rewrite the response")
		tc.Check(cb3 == 1, "callback is not re-invoked for its own returned error")

		// Not committed yet: a callback returning nil handles the chain error
		// and writes the response normally.
		chainCB := 0
		var chainSeen error
		rs := routing.New()
		rs.ScopeErrorHandler = func(c *routing.Context, err error) error {
			chainCB++
			chainSeen = err
			return c.WriteWithStatus("custom:"+err.Error(), http.StatusTeapot)
		}
		rs.Get("/boom", func(*routing.Context) error {
			return routing.NewHTTPError(http.StatusInternalServerError, "chain-boom")
		})
		wChainHandled := stServe(rs, "GET", "/boom")
		tc.Check(wChainHandled.Code == http.StatusTeapot, "callback status is written before commit")
		tc.Check(strings.Contains(wChainHandled.Body.String(), "custom:chain-boom"), "callback body is written normally")
		tc.Check(chainCB == 1 && chainSeen != nil, "chain error is delivered to the callback exactly once")

		// Callback returns a non-nil HTTPError before commit: the Router default
		// outlet renders that returned value and the callback is not re-entered.
		cb5 := 0
		rt := routing.New()
		rt.ScopeErrorHandler = func(*routing.Context, error) error {
			cb5++
			return routing.NewHTTPError(http.StatusTeapot, "callback-failed")
		}
		rt.Get("/chain", func(*routing.Context) error {
			return routing.NewHTTPError(http.StatusInternalServerError, "chain-bad")
		})
		wCBHTTPFail := stServe(rt, "GET", "/chain")
		tc.Check(wCBHTTPFail.Code == http.StatusTeapot, "default outlet uses the callback-returned HTTPError status")
		tc.Check(strings.Contains(wCBHTTPFail.Body.String(), "callback-failed"), "default outlet renders the callback error")
		tc.Check(!strings.Contains(wCBHTTPFail.Body.String(), "chain-bad"), "the original chain error is not rendered again")
		tc.Check(cb5 == 1, "callback invoked once; its returned error does not retrigger it")

		// A plain callback error falls back to the 500 default format.
		cb5b := 0
		rt2 := routing.New()
		rt2.ScopeErrorHandler = func(*routing.Context, error) error {
			cb5b++
			return errScopeCallback
		}
		rt2.Get("/chain-plain", func(*routing.Context) error {
			return errors.New("handler-chain")
		})
		wCBPlainFail := stServe(rt2, "GET", "/chain-plain")
		tc.Check(wCBPlainFail.Code == http.StatusInternalServerError, "plain callback error renders 500")
		tc.Check(strings.Contains(wCBPlainFail.Body.String(), "scope: callback failed"), "plain callback error message is rendered")
		tc.Check(cb5b == 1, "plain callback failure does not re-invoke the callback")

		// A Resolve failure only returns the error; it does not trigger the
		// scope error callback by itself.
		missCB := 0
		ru := routing.New()
		ru.ScopeErrorHandler = func(*routing.Context, error) error {
			missCB++
			return nil
		}
		ru.Get("/miss", func(c *routing.Context) error {
			_, err := c.Resolve("does-not-exist")
			tc.Check(errors.Is(err, routing.ErrDependencyMissing), "missing resolve reports the sentinel")
			return c.Write("ok-after-miss")
		})
		wMiss := stServe(ru, "GET", "/miss")
		tc.Check(wMiss.Code == http.StatusOK && wMiss.Body.String() == "ok-after-miss", "request continues after a Resolve failure")
		tc.Check(missCB == 0, "Resolve failure alone does not call ScopeErrorHandler")

		// Without a configured callback the original default error format is kept.
		rv := routing.New()
		rv.Get("/http-error", func(*routing.Context) error {
			return routing.NewHTTPError(http.StatusUnprocessableEntity, "bad-http")
		})
		rv.Get("/plain-error", func(*routing.Context) error {
			return errors.New("plain-boom")
		})
		wHTTPErr := stServe(rv, "GET", "/http-error")
		tc.Check(wHTTPErr.Code == http.StatusUnprocessableEntity && strings.Contains(wHTTPErr.Body.String(), "bad-http"),
			"default HTTPError format is unchanged without a callback")
		wPlainErr := stServe(rv, "GET", "/plain-error")
		tc.Check(wPlainErr.Code == http.StatusInternalServerError && strings.Contains(wPlainErr.Body.String(), "plain-boom"),
			"default plain-error format is unchanged without a callback")
	})
}
