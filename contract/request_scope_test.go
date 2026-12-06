// Copyright 2026 Qiang Xue. All rights reserved.
// Use of this source code is governed by a MIT-style
// license that can be found in the LICENSE file.

package contract_test

import (
	"errors"
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"

	routing "github.com/go-ozzo/ozzo-routing/v2"
	"github.com/go-ozzo/ozzo-routing/v2/task_support/taskcheck"
)

// ---- shared helpers and fixtures -----------------------------------------

var (
	rsErrWorkClose        = errors.New("rs: work release failed")
	rsErrDBClose          = errors.New("rs: db release failed")
	rsErrCallbackReturned = errors.New("rs: scope callback returned failure")
)

// rsDB is a stand-in for a database connection resource.
type rsDB struct {
	id int
}

// rsWork is a stand-in for a unit-of-work resource that depends on rsDB.
type rsWork struct {
	db *rsDB
	id int
}

// rsAudit is a stand-in for an audit-log resource that depends on rsDB.
type rsAudit struct {
	db *rsDB
	id int
}

// rsContractServe runs one request through the router against a fresh recorder.
func rsContractServe(r *routing.Router, method, target string) *httptest.ResponseRecorder {
	w := httptest.NewRecorder()
	r.ServeHTTP(w, httptest.NewRequest(method, target, nil))
	return w
}

// rsContractExpectPanic asserts that fn panics, used for registration rejection.
func rsContractExpectPanic(tc *taskcheck.C, fn func(), message string) {
	defer func() {
		tc.Check(recover() != nil, message)
	}()
	fn()
}

// rsContractIndex returns the index of label in the trace, or -1.
func rsContractIndex(trace []string, label string) int {
	for i, s := range trace {
		if s == label {
			return i
		}
	}
	return -1
}

// ---- TestScopeLifetime -----------------------------------------------------

// TestScopeLifetime covers normal nested dependency construction, the
// outermost-ServeHTTP release boundary, Abort / 404 / 405 shutdown, and
// isolation between consecutive requests on the same Router.
func TestScopeLifetime(t *testing.T) {
	taskcheck.Run(t, func(tc *taskcheck.C) {
		// Registration rejects invalid arguments before serving.
		rsContractExpectPanic(tc, func() {
			routing.New().RegisterScoped("", func(*routing.Context) (interface{}, func() error, error) {
				return nil, nil, nil
			})
		}, "empty scope name must be rejected at registration")
		rsContractExpectPanic(tc, func() {
			routing.New().RegisterScoped("missing-factory", nil)
		}, "nil scope factory must be rejected at registration")

		dup := routing.New()
		dup.RegisterScoped("dup", func(*routing.Context) (interface{}, func() error, error) {
			return "first", nil, nil
		})
		rsContractExpectPanic(tc, func() {
			dup.RegisterScoped("dup", func(*routing.Context) (interface{}, func() error, error) {
				return "second", nil, nil
			})
		}, "duplicate scope name must be rejected at registration")

		// The first registration remains usable after the rejected duplicate.
		dup.Get("/dup", func(c *routing.Context) error {
			v, err := c.Resolve("dup")
			tc.Check(err == nil && v == "first", "original factory survives rejected duplicate")
			return c.Write(v)
		})
		wd := rsContractServe(dup, "GET", "/dup")
		tc.Check(wd.Code == 200 && wd.Body.String() == "first", "duplicate-router request served")

		var trace []string
		dbCreates, workCreates := 0, 0
		var dbCurrent *rsDB
		var workCurrent *rsWork
		var lastCtx *routing.Context
		var middlewareSawErr error
		var abortNextRan bool

		r := routing.New()
		r.RegisterScoped("db", func(c *routing.Context) (interface{}, func() error, error) {
			dbCreates++
			dbCurrent = &rsDB{id: dbCreates}
			trace = append(trace, "create-db")
			return dbCurrent, func() error {
				trace = append(trace, "close-db")
				return nil
			}, nil
		})
		r.RegisterScoped("work", func(c *routing.Context) (interface{}, func() error, error) {
			workCreates++
			dv, err := c.Resolve("db")
			if err != nil {
				return nil, nil, err
			}
			db := dv.(*rsDB)
			workCurrent = &rsWork{db: db, id: workCreates}
			trace = append(trace, "create-work")
			return workCurrent, func() error {
				trace = append(trace, "close-work")
				return nil
			}, nil
		})

		// Router-level middleware resolves a resource before Next and keeps
		// using the same instance after the inner chain returns.
		var mwDB *rsDB
		r.Use(func(c *routing.Context) error {
			lastCtx = c
			dv, err := c.Resolve("db")
			tc.Check(err == nil, "middleware resolves db before Next")
			mwDB = dv.(*rsDB)
			trace = append(trace, "mw-before")

			middlewareSawErr = c.Next()

			trace = append(trace, "mw-after")
			dvAfter, err := c.Resolve("db")
			tc.Check(err == nil, "db remains resolvable after a nested Next")
			tc.Check(dvAfter == mwDB, "middleware sees the same db instance after Next")
			return middlewareSawErr
		})

		r.Get("/life/<id>", func(c *routing.Context) error {
			trace = append(trace, "route")
			tc.Check(!c.ResponseCommitted(), "pooled Context starts each request with uncommitted response")
			wv, err := c.Resolve("work")
			tc.Check(err == nil, "route resolves work")
			w := wv.(*rsWork)
			tc.Check(w.db == mwDB, "work depends on the middleware's db instance")
			dv, err := c.Resolve("db")
			tc.Check(err == nil && dv == dbCurrent, "repeat Resolve returns the cached instance")
			return c.Write("life-" + c.Param("id"))
		})

		r.Get("/abort", func(c *routing.Context) error {
			trace = append(trace, "abort-route")
			_, err := c.Resolve("work")
			tc.Check(err == nil, "resource resolvable on Abort route")
			c.Abort()
			return c.WriteWithStatus("aborted", http.StatusAccepted)
		}, func(c *routing.Context) error {
			abortNextRan = true
			trace = append(trace, "abort-next")
			return nil
		})

		// --- Request 1: normal nested dependency lifetime ---
		trace = nil
		w1 := rsContractServe(r, "GET", "/life/7")
		tc.Check(w1.Code == 200, "life request status 200, got %d", w1.Code)
		tc.Check(w1.Body.String() == "life-7", "life request body, got %q", w1.Body.String())
		wantOrder := "create-db,mw-before,route,create-work,mw-after,close-work,close-db"
		tc.Check(strings.Join(trace, ",") == wantOrder,
			"nested construction and reverse release order:\n got %s\nwant %s", strings.Join(trace, ","), wantOrder)
		tc.Check(dbCreates == 1 && workCreates == 1, "each factory ran once in request 1 (db=%d work=%d)", dbCreates, workCreates)
		db1, work1 := dbCurrent, workCurrent

		// The boundary is the outermost ServeHTTP return: afterwards names
		// are released and must be rejected.
		_, afterErr := lastCtx.Resolve("db")
		tc.Check(errors.Is(afterErr, routing.ErrDependencyClosed), "Resolve after ServeHTTP reports ErrDependencyClosed: %v", afterErr)

		// --- Request 2 on the same Router: fresh per-request instances ---
		trace = nil
		w2 := rsContractServe(r, "GET", "/life/9")
		tc.Check(w2.Code == 200 && w2.Body.String() == "life-9", "second life request served")
		tc.Check(strings.Join(trace, ",") == wantOrder, "second request repeats the same lifetime order: %s", strings.Join(trace, ","))
		tc.Check(dbCreates == 2 && workCreates == 2, "factories run again for the new request (db=%d work=%d)", dbCreates, workCreates)
		tc.Check(dbCurrent != db1, "db instance is not shared across requests")
		tc.Check(workCurrent != work1, "work instance is not shared across requests")
		tc.Check(workCurrent.db == dbCurrent, "new work wires to the new db")

		// --- Abort: remaining handlers skipped, scope still drained ---
		trace = nil
		abortNextRan = false
		wa := rsContractServe(r, "GET", "/abort")
		tc.Check(wa.Code == http.StatusAccepted, "Abort response keeps 202, got %d", wa.Code)
		tc.Check(wa.Body.String() == "aborted", "Abort body, got %q", wa.Body.String())
		tc.Check(!abortNextRan, "handler after Abort is skipped")
		tc.Check(rsContractIndex(trace, "abort-next") == -1, "aborted handler did not record an event")
		idxAbortWorkClose := rsContractIndex(trace, "close-work")
		idxAbortDBClose := rsContractIndex(trace, "close-db")
		tc.Check(idxAbortWorkClose >= 0 && idxAbortDBClose >= 0 && idxAbortWorkClose < idxAbortDBClose,
			"Abort still releases work before db: %s", strings.Join(trace, ","))
		tc.Check(rsContractIndex(trace, "close-db") >= 0, "Abort request releases db")

		// --- 404: not-found chain and error response share the shutdown ---
		trace = nil
		middlewareSawErr = nil
		w404 := rsContractServe(r, "GET", "/missing")
		tc.Check(w404.Code == http.StatusNotFound, "404 status, got %d", w404.Code)
		tc.Check(strings.Contains(w404.Body.String(), http.StatusText(http.StatusNotFound)), "404 default body")
		var httpErr routing.HTTPError
		tc.Check(errors.As(middlewareSawErr, &httpErr) && httpErr.StatusCode() == http.StatusNotFound,
			"nested middleware observes the 404 error")
		tc.Check(rsContractIndex(trace, "close-db") >= 0, "404 request still releases resolved resources")
		tc.Check(rsContractIndex(trace, "close-work") == -1, "404 chain never constructed work")

		// --- 405: method-not-allowed writes status and Aborts, then drains ---
		trace = nil
		w405 := rsContractServe(r, "POST", "/life/7")
		tc.Check(w405.Code == http.StatusMethodNotAllowed, "405 status, got %d", w405.Code)
		tc.Check(strings.Contains(w405.Header().Get("Allow"), "GET"), "Allow header lists GET: %q", w405.Header().Get("Allow"))
		tc.Check(rsContractIndex(trace, "close-db") >= 0, "405 request still releases resolved resources")
		tc.Check(rsContractIndex(trace, "route") == -1, "405 does not run the GET route handler")
	})
}

// ---- TestScopeReentry ------------------------------------------------------

// TestScopeReentry covers factory failure retry (failures are not cached),
// missing/cycle errors, and the re-entrant shutdown order where a release
// failure's error callback constructs new resources that drain ahead of the
// remaining original stack while released keys are rejected.
func TestScopeReentry(t *testing.T) {
	taskcheck.Run(t, func(tc *taskcheck.C) {
		// --- Failed construction is not cached; retry runs the factory again ---
		var flakyAttempts, flakyCloses int
		rf := routing.New()
		rf.RegisterScoped("flaky", func(c *routing.Context) (interface{}, func() error, error) {
			flakyAttempts++
			if flakyAttempts == 1 {
				return nil, nil, errors.New("rs: flaky boom")
			}
			return "flaky-value", func() error {
				flakyCloses++
				return nil
			}, nil
		})
		rf.Get("/retry", func(c *routing.Context) error {
			v1, err1 := c.Resolve("flaky")
			tc.Check(v1 == nil, "failed resolve returns nil value")
			tc.Check(err1 != nil && strings.Contains(err1.Error(), "flaky boom"), "first factory error is returned")
			v2, err2 := c.Resolve("flaky")
			tc.Check(err2 == nil, "retry resolve succeeds after failure")
			tc.Check(v2 == "flaky-value", "retried factory value")
			return c.Write(v2)
		})
		wf := rsContractServe(rf, "GET", "/retry")
		tc.Check(wf.Code == 200 && wf.Body.String() == "flaky-value", "retry request response")
		tc.Check(flakyAttempts == 2, "failed factory invoked once more on retry (attempts=%d)", flakyAttempts)
		tc.Check(flakyCloses == 1, "successfully constructed resource released exactly once (closes=%d)", flakyCloses)

		// --- Unknown name -> ErrDependencyMissing ---
		rm := routing.New()
		rm.Get("/missing-dep", func(c *routing.Context) error {
			_, err := c.Resolve("ghost")
			tc.Check(err != nil, "resolving an unregistered name errors")
			tc.Check(errors.Is(err, routing.ErrDependencyMissing), "unknown name wraps ErrDependencyMissing: %v", err)
			return nil
		})
		wm := rsContractServe(rm, "GET", "/missing-dep")
		tc.Check(wm.Code == 200, "missing-dependency handler handles the resolve error itself")

		// --- Cycles -> ErrDependencyCycle; chain state is cleaned up ---
		var cycleTrace []string
		rc := routing.New()
		rc.RegisterScoped("a", func(c *routing.Context) (interface{}, func() error, error) {
			cycleTrace = append(cycleTrace, "factory-a")
			_, err := c.Resolve("b")
			return nil, nil, err
		})
		rc.RegisterScoped("b", func(c *routing.Context) (interface{}, func() error, error) {
			cycleTrace = append(cycleTrace, "factory-b")
			_, err := c.Resolve("a")
			return nil, nil, err
		})
		rc.RegisterScoped("self", func(c *routing.Context) (interface{}, func() error, error) {
			_, err := c.Resolve("self")
			return nil, nil, err
		})
		rc.RegisterScoped("good", func(c *routing.Context) (interface{}, func() error, error) {
			cycleTrace = append(cycleTrace, "factory-good")
			return "good-value", func() error {
				cycleTrace = append(cycleTrace, "close-good")
				return nil
			}, nil
		})
		rc.Get("/cycle", func(c *routing.Context) error {
			_, errA := c.Resolve("a")
			tc.Check(errors.Is(errA, routing.ErrDependencyCycle), "a<->b cycle wraps ErrDependencyCycle: %v", errA)
			_, errSelf := c.Resolve("self")
			tc.Check(errors.Is(errSelf, routing.ErrDependencyCycle), "self cycle wraps ErrDependencyCycle: %v", errSelf)
			v, errGood := c.Resolve("good")
			tc.Check(errGood == nil && v == "good-value", "resolution chain is reset after a cycle")
			return c.Write("cycle-done")
		})
		wc := rsContractServe(rc, "GET", "/cycle")
		tc.Check(wc.Code == 200 && wc.Body.String() == "cycle-done", "cycle request still completes")
		tc.Check(strings.Join(cycleTrace, ",") == "factory-a,factory-b,factory-good,close-good",
			"failed cycle factories are neither cached nor released; good resource closes: %s", strings.Join(cycleTrace, ","))

		// --- Re-entrant shutdown: close-work fails, callback creates audit
		//     which depends on the still-open db. Required order:
		//     close-work, handle-error, create-audit, close-audit, close-db. ---
		var ev []string
		calls := map[string]int{}
		var dbInstance *rsDB
		var auditInstance *rsAudit
		var orderCtx *routing.Context
		var callbackErr error

		ro := routing.New()
		ro.RegisterScoped("db", func(c *routing.Context) (interface{}, func() error, error) {
			calls["db"]++
			dbInstance = &rsDB{id: calls["db"]}
			ev = append(ev, "create-db")
			return dbInstance, func() error {
				ev = append(ev, "close-db")
				return nil
			}, nil
		})
		ro.RegisterScoped("work", func(c *routing.Context) (interface{}, func() error, error) {
			calls["work"]++
			dv, err := c.Resolve("db")
			if err != nil {
				return nil, nil, err
			}
			ev = append(ev, "create-work")
			w := &rsWork{db: dv.(*rsDB)}
			return w, func() error {
				ev = append(ev, "close-work")
				return rsErrWorkClose
			}, nil
		})
		ro.RegisterScoped("audit", func(c *routing.Context) (interface{}, func() error, error) {
			calls["audit"]++
			dv, err := c.Resolve("db")
			tc.Check(err == nil, "audit factory resolves the not-yet-released db")
			if err != nil {
				return nil, nil, err
			}
			ev = append(ev, "create-audit")
			auditInstance = &rsAudit{db: dv.(*rsDB)}
			return auditInstance, func() error {
				ev = append(ev, "close-audit")
				return nil
			}, nil
		})
		ro.ScopeErrorHandler = func(c *routing.Context, err error) error {
			ev = append(ev, "handle-error")
			callbackErr = err
			tc.Check(errors.Is(err, rsErrWorkClose), "callback receives the work release error: %v", err)

			// The failing resource was marked closed before its release ran.
			_, closedErr := c.Resolve("work")
			tc.Check(errors.Is(closedErr, routing.ErrDependencyClosed), "released work key is rejected inside callback: %v", closedErr)

			// Remaining original-stack resources are still alive.
			dbNow, dbErr := c.Resolve("db")
			tc.Check(dbErr == nil && dbNow == dbInstance, "db remains the live original instance in callback")

			// New resources may be constructed from the callback.
			a, aErr := c.Resolve("audit")
			tc.Check(aErr == nil && a == auditInstance, "audit is constructed during error handling")
			a2, aErr2 := c.Resolve("audit")
			tc.Check(aErr2 == nil && a2 == auditInstance, "callback-created audit is cached for the request")
			return nil
		}
		ro.Get("/order", func(c *routing.Context) error {
			orderCtx = c
			wv, err := c.Resolve("work")
			tc.Check(err == nil && wv != nil, "work resolved for the reentry scenario")
			return c.Write("order-ok")
		})
		wo := rsContractServe(ro, "GET", "/order")

		wantOrder := "create-db,create-work,close-work,handle-error,create-audit,close-audit,close-db"
		tc.Check(strings.Join(ev, ",") == wantOrder, "re-entrant shutdown order:\n got %s\nwant %s", strings.Join(ev, ","), wantOrder)
		tc.Check(calls["db"] == 1 && calls["work"] == 1 && calls["audit"] == 1,
			"every factory executes exactly once (calls=%v)", calls)
		tc.Check(errors.Is(callbackErr, rsErrWorkClose), "ScopeErrorHandler observed the release error")
		tc.Check(wo.Code == 200 && wo.Body.String() == "order-ok", "handled release error does not alter the handler response")

		// Once ServeHTTP has returned, callback-created and original names are closed.
		_, afterAudit := orderCtx.Resolve("audit")
		tc.Check(errors.Is(afterAudit, routing.ErrDependencyClosed), "callback-created audit closed after request: %v", afterAudit)
		_, afterDB := orderCtx.Resolve("db")
		tc.Check(errors.Is(afterDB, routing.ErrDependencyClosed), "db closed after request: %v", afterDB)
	})
}

// ---- TestScopeResponse -----------------------------------------------------

// TestScopeResponse tracks response commit state across the Write paths and
// verifies that committed responses are isolated from error handling, while
// uncommitted responses are rendered normally by the callback or default exit.
func TestScopeResponse(t *testing.T) {
	taskcheck.Run(t, func(tc *taskcheck.C) {
		// --- ResponseCommitted follows Write / WriteWithStatus / direct calls ---
		rt := routing.New()
		rt.Get("/track-write", func(c *routing.Context) error {
			tc.Check(!c.ResponseCommitted(), "not committed before Context.Write")
			if err := c.Write("hello"); err != nil {
				return err
			}
			tc.Check(c.ResponseCommitted(), "committed after Context.Write")
			return nil
		})
		rt.Get("/track-status", func(c *routing.Context) error {
			tc.Check(!c.ResponseCommitted(), "not committed before WriteWithStatus")
			if err := c.WriteWithStatus("created", http.StatusCreated); err != nil {
				return err
			}
			tc.Check(c.ResponseCommitted(), "committed after WriteWithStatus")
			return nil
		})
		rt.Get("/track-direct", func(c *routing.Context) error {
			tc.Check(!c.ResponseCommitted(), "not committed before direct Response.WriteHeader")
			c.Response.WriteHeader(http.StatusAccepted)
			tc.Check(c.ResponseCommitted(), "committed after direct Response.WriteHeader")
			_, err := c.Response.Write([]byte("direct"))
			tc.Check(err == nil, "direct Response.Write succeeds")
			return nil
		})
		wWrite := rsContractServe(rt, "GET", "/track-write")
		tc.Check(wWrite.Code == 200 && wWrite.Body.String() == "hello", "Write path renders body")
		wStatus := rsContractServe(rt, "GET", "/track-status")
		tc.Check(wStatus.Code == http.StatusCreated && wStatus.Body.String() == "created", "WriteWithStatus renders status and body")
		wDirect := rsContractServe(rt, "GET", "/track-direct")
		tc.Check(wDirect.Code == http.StatusAccepted && wDirect.Body.String() == "direct", "direct response calls render status and body")

		// --- Early committed response + release failure: callback runs and
		//     can resolve resources, but all its response writes are isolated ---
		var ev []string
		rr := routing.New()
		rr.RegisterScoped("db", func(c *routing.Context) (interface{}, func() error, error) {
			ev = append(ev, "create-db")
			return &rsDB{id: 1}, func() error {
				ev = append(ev, "close-db")
				return nil
			}, nil
		})
		rr.RegisterScoped("work", func(c *routing.Context) (interface{}, func() error, error) {
			if _, err := c.Resolve("db"); err != nil {
				return nil, nil, err
			}
			ev = append(ev, "create-work")
			return &rsWork{}, func() error {
				ev = append(ev, "close-work")
				return rsErrWorkClose
			}, nil
		})
		rr.ScopeErrorHandler = func(c *routing.Context, err error) error {
			ev = append(ev, "callback")
			tc.Check(errors.Is(err, rsErrWorkClose), "callback sees the release failure")
			tc.Check(c.ResponseCommitted(), "response is committed when the release error callback runs")
			dbv, dbErr := c.Resolve("db")
			tc.Check(dbErr == nil && dbv != nil, "callback may still resolve the live db")

			// Every attempt to rewrite the committed response must be dropped.
			c.Response.Header().Set("X-Evil", "1")
			c.Response.WriteHeader(http.StatusTeapot)
			_, _ = c.Response.Write([]byte("cb-direct-body"))
			_ = c.Write("cb-context-write")
			return nil
		}
		rr.Get("/early-close-fail", func(c *routing.Context) error {
			_, err := c.Resolve("work")
			tc.Check(err == nil, "work resolved before early response")
			return c.WriteWithStatus("early-body", http.StatusOK)
		})
		wEarly := rsContractServe(rr, "GET", "/early-close-fail")
		tc.Check(wEarly.Code == http.StatusOK, "early status cannot be changed by callback, got %d", wEarly.Code)
		tc.Check(wEarly.Body.String() == "early-body", "early body is not appended or overwritten, got %q", wEarly.Body.String())
		tc.Check(wEarly.Header().Get("X-Evil") == "", "callback header mutation is isolated")
		tc.Check(strings.Join(ev, ",") == "create-db,create-work,close-work,callback,close-db",
			"committed-response release failure trace: %s", strings.Join(ev, ","))

		// --- Committed response + callback returns an error: the default
		//     exit handles the returned error but cannot append to the body,
		//     and the callback is not invoked a second time ---
		callbackCalls := 0
		rcb := routing.New()
		rcb.RegisterScoped("db", func(c *routing.Context) (interface{}, func() error, error) {
			return &rsDB{id: 2}, func() error { return rsErrDBClose }, nil
		})
		rcb.ScopeErrorHandler = func(c *routing.Context, err error) error {
			callbackCalls++
			tc.Check(errors.Is(err, rsErrDBClose), "callback sees db release error")
			_, _ = c.Response.Write([]byte("callback-attempt-body"))
			return rsErrCallbackReturned
		}
		rcb.Get("/committed-callback-error", func(c *routing.Context) error {
			_, _ = c.Resolve("db")
			return c.Write("committed-body")
		})
		wCb := rsContractServe(rcb, "GET", "/committed-callback-error")
		tc.Check(callbackCalls == 1, "callback invoked exactly once; its error is handled by the default exit")
		tc.Check(wCb.Code == http.StatusOK, "committed status preserved after callback error, got %d", wCb.Code)
		tc.Check(wCb.Body.String() == "committed-body", "default error exit does not append to committed body, got %q", wCb.Body.String())
		tc.Check(!strings.Contains(wCb.Body.String(), "callback-attempt-body"), "callback body write was isolated")
		tc.Check(!strings.Contains(wCb.Body.String(), "scope callback returned failure"), "default error body was discarded")

		// --- Committed chain error: callback still runs and may resolve
		//     resources; its writes are isolated ---
		chainCallbackCalls := 0
		rch := routing.New()
		rch.ScopeErrorHandler = func(c *routing.Context, err error) error {
			chainCallbackCalls++
			var he routing.HTTPError
			tc.Check(errors.As(err, &he) && he.StatusCode() == http.StatusInternalServerError,
				"chain error (500) reaches the callback: %v", err)
			_ = c.Write("chain-callback-body")
			return nil
		}
		rch.Get("/committed-chain-error", func(c *routing.Context) error {
			_ = c.Write("partial-body")
			return routing.NewHTTPError(http.StatusInternalServerError, "chain-boom")
		})
		wCh := rsContractServe(rch, "GET", "/committed-chain-error")
		tc.Check(chainCallbackCalls == 1, "chain error callback ran once")
		tc.Check(wCh.Code == http.StatusOK && wCh.Body.String() == "partial-body",
			"committed chain-error response preserved (code=%d body=%q)", wCh.Code, wCh.Body.String())

		// --- Uncommitted chain error: the callback writes the response normally
		//     and resources it creates are released afterwards ---
		auditClosed := false
		rn := routing.New()
		rn.RegisterScoped("audit", func(c *routing.Context) (interface{}, func() error, error) {
			return &rsAudit{}, func() error {
				auditClosed = true
				return nil
			}, nil
		})
		rn.ScopeErrorHandler = func(c *routing.Context, err error) error {
			_, resolveErr := c.Resolve("audit")
			tc.Check(resolveErr == nil, "callback constructs a new audit resource")
			return c.WriteWithStatus("callback-handled", http.StatusConflict)
		}
		rn.Get("/callback-normal", func(c *routing.Context) error {
			return routing.NewHTTPError(http.StatusTeapot, "teapot")
		})
		wn := rsContractServe(rn, "GET", "/callback-normal")
		tc.Check(wn.Code == http.StatusConflict && wn.Body.String() == "callback-handled",
			"uncommitted response is written by the callback (code=%d body=%q)", wn.Code, wn.Body.String())
		tc.Check(auditClosed, "resource created by the callback is released after the request")

		// --- No callback configured: the default error format is unchanged
		//     even when scoped resources were used ---
		dbClosed := false
		rd := routing.New()
		rd.RegisterScoped("db", func(c *routing.Context) (interface{}, func() error, error) {
			return &rsDB{id: 3}, func() error {
				dbClosed = true
				return nil
			}, nil
		})
		rd.Get("/default-http-error", func(c *routing.Context) error {
			_, _ = c.Resolve("db")
			return routing.NewHTTPError(http.StatusUnprocessableEntity, "scope-invalid")
		})
		wd := rsContractServe(rd, "GET", "/default-http-error")
		tc.Check(wd.Code == http.StatusUnprocessableEntity, "default HTTP error status, got %d", wd.Code)
		tc.Check(strings.Contains(wd.Body.String(), "scope-invalid"), "default HTTP error body keeps the message: %q", wd.Body.String())
		tc.Check(dbClosed, "scoped resource is released after a default-rendered error")

		rp := routing.New()
		rp.Get("/default-plain-error", func(c *routing.Context) error {
			return errors.New("plain-failure")
		})
		wp := rsContractServe(rp, "GET", "/default-plain-error")
		tc.Check(wp.Code == http.StatusInternalServerError, "plain error defaults to 500, got %d", wp.Code)
		tc.Check(strings.Contains(wp.Body.String(), "plain-failure"), "plain error body rendered by default exit: %q", wp.Body.String())
	})
}
