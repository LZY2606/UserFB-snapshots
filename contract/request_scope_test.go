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

// TestScopeLifetime covers registration validation, nested dependency
// construction, per-request caching and isolation, failure retry, cycle and
// missing errors, reverse release order, and the abort/404/405 shutdown paths.
func TestScopeLifetime(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		r := routing.New()
		c.Check(r.RegisterScoped("", func(*routing.Context) (interface{}, func() error, error) {
			return nil, nil, nil
		}) != nil, "empty scoped name is rejected")

		factory := func(*routing.Context) (interface{}, func() error, error) { return 1, nil, nil }
		c.Check(r.RegisterScoped("dup", factory) == nil, "first registration succeeds")
		c.Check(r.RegisterScoped("dup", factory) != nil, "duplicate scoped name is rejected")
		c.Check(r.RegisterScoped("nil-factory", nil) != nil, "nil scoped factory is rejected")

		// Nested dependencies are built lazily and shared within one request.
		var dbBuilds, workBuilds int
		var lastWork, lastDB *int
		var dbID int
		var lifetimes []string
		life := routing.New()
		life.RegisterScoped("db", func(*routing.Context) (interface{}, func() error, error) {
			dbBuilds++
			v := new(int)
			*v = dbBuilds
			return v, func() error { lifetimes = append(lifetimes, "close-db"); return nil }, nil
		})
		life.RegisterScoped("work", func(ctx *routing.Context) (interface{}, func() error, error) {
			workBuilds++
			d, err := ctx.Resolve("db")
			if err != nil {
				return nil, nil, err
			}
			w := new(int)
			*w = *d.(*int) * 100
			lastWork, lastDB = w, d.(*int)
			return w, func() error { lifetimes = append(lifetimes, "close-work"); return nil }, nil
		})
		var firstWork *int
		life.Get("/lifetime", func(ctx *routing.Context) error {
			w1, err := ctx.Resolve("work")
			if err != nil {
				return err
			}
			w2, err := ctx.Resolve("work")
			if err != nil {
				return err
			}
			if firstWork == nil {
				firstWork = w1.(*int)
			}
			if w1.(*int) != w2.(*int) {
				return errors.New("work factory ran more than once in one request")
			}
			return ctx.Write("ok")
		})
		lifetimes = nil
		w := httptest.NewRecorder()
		life.ServeHTTP(w, httptest.NewRequest("GET", "/lifetime", nil))
		c.Check(dbBuilds == 1, "db factory executed once per request")
		c.Check(workBuilds == 1, "work factory executed once per request")
		c.Check(strings.Join(lifetimes, ",") == "close-work,close-db", "released in reverse construction order")
		dbID = *lastDB

		// A second request must not share instances or the construction cache.
		w = httptest.NewRecorder()
		life.ServeHTTP(w, httptest.NewRequest("GET", "/lifetime", nil))
		c.Check(dbBuilds == 2 && workBuilds == 2, "second request constructs fresh resources")
		c.Check(*lastDB != dbID, "second request does not reuse the first request instance")
		c.Check(*lastWork != *firstWork, "work instance is not shared across requests")
		c.Check(strings.Join(lifetimes, ",") == "close-work,close-db,close-work,close-db", "each request releases its own instance once")

		// Failed construction is not cached; a later resolve retries and succeeds.
		attempts := 0
		var retryOK bool
		retry := routing.New()
		retry.RegisterScoped("flaky", func(*routing.Context) (interface{}, func() error, error) {
			attempts++
			if attempts == 1 {
				return nil, nil, errors.New("first attempt fails")
			}
			return "stable", func() error { return nil }, nil
		})
		retry.Get("/retry", func(ctx *routing.Context) error {
			v1, err1 := ctx.Resolve("flaky")
			v2, err2 := ctx.Resolve("flaky")
			retryOK = err1 != nil && err2 == nil && v1 == nil && v2 == "stable"
			return ctx.Write("ok")
		})
		w = httptest.NewRecorder()
		retry.ServeHTTP(w, httptest.NewRequest("GET", "/retry", nil))
		c.Check(attempts == 2, "failed factory retried on the next resolve")
		c.Check(retryOK, "failed construction is not cached and retry succeeds")

		// A dependency built before a factory fails still belongs to the request.
		depBuilds, depCloses := 0, 0
		depFail := routing.New()
		depFail.RegisterScoped("db", func(*routing.Context) (interface{}, func() error, error) {
			depBuilds++
			return "db", func() error { depCloses++; return nil }, nil
		})
		depFail.RegisterScoped("bad", func(ctx *routing.Context) (interface{}, func() error, error) {
			if _, err := ctx.Resolve("db"); err != nil {
				return nil, nil, err
			}
			return nil, nil, errors.New("factory fails after dependency")
		})
		depFail.Get("/depfail", func(ctx *routing.Context) error {
			_, _ = ctx.Resolve("bad")
			return ctx.Write("ok")
		})
		w = httptest.NewRecorder()
		depFail.ServeHTTP(w, httptest.NewRequest("GET", "/depfail", nil))
		c.Check(depBuilds == 1 && depCloses == 1, "successfully built dependency is released after a failed factory")

		// Unknown names, cycles, and already released names use distinguishable errors.
		var cycleErr, missingErr error
		errs := routing.New()
		errs.RegisterScoped("a", func(ctx *routing.Context) (interface{}, func() error, error) {
			_, err := ctx.Resolve("b")
			return nil, nil, err
		})
		errs.RegisterScoped("b", func(ctx *routing.Context) (interface{}, func() error, error) {
			_, err := ctx.Resolve("a")
			return nil, nil, err
		})
		errs.Get("/errs", func(ctx *routing.Context) error {
			_, cycleErr = ctx.Resolve("a")
			_, missingErr = ctx.Resolve("unknown")
			return ctx.Write("ok")
		})
		w = httptest.NewRecorder()
		errs.ServeHTTP(w, httptest.NewRequest("GET", "/errs", nil))
		c.Check(errors.Is(cycleErr, routing.ErrDependencyCycle), "cycle resolution reports ErrDependencyCycle")
		c.Check(errors.Is(missingErr, routing.ErrDependencyMissing), "unknown name reports ErrDependencyMissing")

		// Abort, 404, and 405 all run the same release process.
		var abEvents []string
		ab := routing.New()
		ab.RegisterScoped("ab", func(*routing.Context) (interface{}, func() error, error) {
			abEvents = append(abEvents, "create")
			return "ab", func() error { abEvents = append(abEvents, "close"); return nil }, nil
		})
		ab.Use(func(ctx *routing.Context) error {
			if _, err := ctx.Resolve("ab"); err != nil {
				return err
			}
			return ctx.Next()
		})
		ab.Get("/abort", func(ctx *routing.Context) error {
			ctx.Abort()
			return ctx.WriteWithStatus("early", 202)
		})
		w = httptest.NewRecorder()
		ab.ServeHTTP(w, httptest.NewRequest("GET", "/abort", nil))
		c.Check(w.Code == 202 && w.Body.String() == "early", "aborted route still writes its own response")
		c.Check(strings.Join(abEvents, ",") == "create,close", "abort releases the request resource")

		abEvents = nil
		w = httptest.NewRecorder()
		ab.ServeHTTP(w, httptest.NewRequest("GET", "/missing", nil))
		c.Check(w.Code == 404 && strings.Join(abEvents, ",") == "create,close", "404 releases the request resource")

		abEvents = nil
		w = httptest.NewRecorder()
		ab.ServeHTTP(w, httptest.NewRequest("POST", "/abort", nil))
		c.Check(w.Code == 405 && strings.Join(abEvents, ",") == "create,close", "405 releases the request resource")

		// A plain handler error also releases the request resource.
		var handlerErrEvents []string
		herr := routing.New()
		herr.RegisterScoped("res", func(*routing.Context) (interface{}, func() error, error) {
			handlerErrEvents = append(handlerErrEvents, "create")
			return "res", func() error { handlerErrEvents = append(handlerErrEvents, "close"); return nil }, nil
		})
		herr.Get("/bad", func(ctx *routing.Context) error {
			if _, err := ctx.Resolve("res"); err != nil {
				return err
			}
			return routing.NewHTTPError(http.StatusUnprocessableEntity, "bad input")
		})
		w = httptest.NewRecorder()
		herr.ServeHTTP(w, httptest.NewRequest("GET", "/bad", nil))
		c.Check(w.Code == 422 && strings.Contains(w.Body.String(), "bad input"), "handler error uses the default response")
		c.Check(strings.Join(handlerErrEvents, ",") == "create,close", "handler error releases the request resource")
	})
}

// TestScopeReentry covers the error callback: it can resolve live resources
// during release, newly created resources are released before the remaining
// stack, released names cannot be revived, draining continues after failures,
// and callback return values drive the default error response.
func TestScopeReentry(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		var events []string
		var auditCreated, workClosedErr bool
		var reviveErr error
		r := routing.New()
		r.RegisterScoped("db", func(*routing.Context) (interface{}, func() error, error) {
			events = append(events, "create-db")
			return "db", func() error { events = append(events, "close-db"); return nil }, nil
		})
		r.RegisterScoped("work", func(ctx *routing.Context) (interface{}, func() error, error) {
			if _, err := ctx.Resolve("db"); err != nil {
				return nil, nil, err
			}
			events = append(events, "create-work")
			return "work", func() error {
				events = append(events, "close-work")
				workClosedErr = true
				return errors.New("work release failed")
			}, nil
		})
		r.RegisterScoped("audit", func(ctx *routing.Context) (interface{}, func() error, error) {
			// db has not been released yet, so this dependency must resolve.
			if _, err := ctx.Resolve("db"); err != nil {
				return nil, nil, err
			}
			auditCreated = true
			events = append(events, "create-audit")
			return "audit", func() error { events = append(events, "close-audit"); return nil }, nil
		})
		r.ScopeErrorHandler = func(ctx *routing.Context, err error) error {
			events = append(events, "handle-error")
			// work is already marked released before its release function ran.
			if _, e := ctx.Resolve("work"); e != nil {
				reviveErr = e
			}
			// A new resource may be created during error handling.
			if _, e := ctx.Resolve("audit"); e != nil {
				return e
			}
			return nil
		}
		r.Get("/run", func(ctx *routing.Context) error {
			if _, err := ctx.Resolve("work"); err != nil {
				return err
			}
			return ctx.Write("ok")
		})
		w := httptest.NewRecorder()
		r.ServeHTTP(w, httptest.NewRequest("GET", "/run", nil))

		c.Check(workClosedErr, "release function failure was produced")
		c.Check(errors.Is(reviveErr, routing.ErrDependencyClosed), "released name cannot be revived during the callback")
		c.Check(auditCreated, "callback can construct a new resource")
		c.Check(strings.Join(events, ",") == "create-db,create-work,close-work,handle-error,create-audit,close-audit,close-db",
			"callback resource is released before the remaining stack")

		// Draining continues after a failure instead of stopping at the first one.
		callbackRuns := 0
		var multi []string
		m := routing.New()
		m.RegisterScoped("one", func(*routing.Context) (interface{}, func() error, error) {
			return "one", func() error { multi = append(multi, "close-one"); return errors.New("one failed") }, nil
		})
		m.RegisterScoped("two", func(*routing.Context) (interface{}, func() error, error) {
			return "two", func() error { multi = append(multi, "close-two"); return errors.New("two failed") }, nil
		})
		m.ScopeErrorHandler = func(*routing.Context, error) error {
			callbackRuns++
			return nil
		}
		m.Get("/m", func(ctx *routing.Context) error {
			_, _ = ctx.Resolve("one")
			_, _ = ctx.Resolve("two")
			return ctx.Write("ok")
		})
		w = httptest.NewRecorder()
		m.ServeHTTP(w, httptest.NewRequest("GET", "/m", nil))
		c.Check(callbackRuns == 2, "callback invoked once for each release error")
		c.Check(strings.Join(multi, ",") == "close-two,close-one", "release stack drained despite release failures")

		// A non-nil callback result is rendered by the default handler and the
		// callback is not invoked a second time.
		called := 0
		cbErrRouter := routing.New()
		cbErrRouter.ScopeErrorHandler = func(*routing.Context, error) error {
			called++
			return routing.NewHTTPError(599, "callback error")
		}
		cbErrRouter.Get("/bad", func(*routing.Context) error {
			return routing.NewHTTPError(418, "original error")
		})
		w = httptest.NewRecorder()
		cbErrRouter.ServeHTTP(w, httptest.NewRequest("GET", "/bad", nil))
		c.Check(called == 1, "callback called exactly once for a chain error")
		c.Check(w.Code == 599 && strings.Contains(w.Body.String(), "callback error") && !strings.Contains(w.Body.String(), "original error"),
			"default handler renders the callback's returned error")

		// A resolve failure alone does not trigger the callback.
		noAuto := 0
		ignore := routing.New()
		ignore.ScopeErrorHandler = func(*routing.Context, error) error {
			noAuto++
			return nil
		}
		ignore.Get("/ignore", func(ctx *routing.Context) error {
			_, _ = ctx.Resolve("missing")
			return ctx.Write("body")
		})
		w = httptest.NewRecorder()
		ignore.ServeHTTP(w, httptest.NewRequest("GET", "/ignore", nil))
		c.Check(noAuto == 0 && w.Code == 200 && w.Body.String() == "body", "resolve failure alone does not call the callback")

		// A nil callback result means the error was handled and no body is added.
		handled := 0
		silent := routing.New()
		silent.ScopeErrorHandler = func(*routing.Context, error) error {
			handled++
			return nil
		}
		silent.Get("/handled", func(*routing.Context) error {
			return routing.NewHTTPError(500, "hidden")
		})
		w = httptest.NewRecorder()
		silent.ServeHTTP(w, httptest.NewRequest("GET", "/handled", nil))
		c.Check(handled == 1 && w.Code == 200 && !strings.Contains(w.Body.String(), "hidden"), "nil result suppresses the default error body")
	})
}

// TestScopeResponse covers ResponseCommitted tracking and the isolation of an
// already committed response while the error callback still runs and can
// resolve resources.
func TestScopeResponse(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		var states []bool
		r := routing.New()
		r.RegisterScoped("x", func(*routing.Context) (interface{}, func() error, error) {
			return "x", func() error { return nil }, nil
		})
		r.Use(func(ctx *routing.Context) error { return ctx.Next() })
		r.Get("/write", func(ctx *routing.Context) error {
			states = append(states, ctx.ResponseCommitted())
			if err := ctx.Write("hi"); err != nil {
				return err
			}
			states = append(states, ctx.ResponseCommitted())
			return nil
		})
		w := httptest.NewRecorder()
		r.ServeHTTP(w, httptest.NewRequest("GET", "/write", nil))
		c.Check(len(states) == 2 && !states[0] && states[1], "Context.Write commits the response")

		states = nil
		direct := routing.New()
		direct.RegisterScoped("x", func(*routing.Context) (interface{}, func() error, error) {
			return "x", func() error { return nil }, nil
		})
		direct.Get("/direct", func(ctx *routing.Context) error {
			states = append(states, ctx.ResponseCommitted())
			ctx.Response.WriteHeader(201)
			states = append(states, ctx.ResponseCommitted())
			return nil
		})
		w = httptest.NewRecorder()
		direct.ServeHTTP(w, httptest.NewRequest("GET", "/direct", nil))
		c.Check(len(states) == 2 && !states[0] && states[1] && w.Code == 201, "direct WriteHeader commits the response")

		states = nil
		direct2 := routing.New()
		direct2.RegisterScoped("x", func(*routing.Context) (interface{}, func() error, error) {
			return "x", func() error { return nil }, nil
		})
		direct2.Get("/direct2", func(ctx *routing.Context) error {
			states = append(states, ctx.ResponseCommitted())
			_, _ = ctx.Response.Write([]byte("d"))
			states = append(states, ctx.ResponseCommitted())
			return nil
		})
		w = httptest.NewRecorder()
		direct2.ServeHTTP(w, httptest.NewRequest("GET", "/direct2", nil))
		c.Check(len(states) == 2 && !states[0] && states[1] && w.Body.String() == "d", "direct Response.Write commits the response")

		// Once committed, the callback still runs and resolves resources, but
		// its response writes are discarded.
		cbRan := false
		preset := routing.New()
		preset.RegisterScoped("live", func(*routing.Context) (interface{}, func() error, error) {
			return "live", func() error { return nil }, nil
		})
		preset.ScopeErrorHandler = func(ctx *routing.Context, err error) error {
			cbRan = true
			if _, e := ctx.Resolve("live"); e != nil {
				return e
			}
			ctx.Response.WriteHeader(500)
			_, _ = ctx.Response.Write([]byte("overwrite"))
			_ = ctx.Write("overwrite")
			return nil
		}
		preset.Get("/early", func(ctx *routing.Context) error {
			_ = ctx.WriteWithStatus("early", 202)
			return errors.New("after commit")
		})
		w = httptest.NewRecorder()
		preset.ServeHTTP(w, httptest.NewRequest("GET", "/early", nil))
		c.Check(cbRan, "callback runs even when the response is committed")
		c.Check(w.Code == 202 && w.Body.String() == "early", "committed status and body are not overwritten")

		// When the callback returns an error, the default exit must not append
		// a body to a committed response either.
		cbErr := false
		committedErr := routing.New()
		committedErr.RegisterScoped("live", func(*routing.Context) (interface{}, func() error, error) {
			return "live", func() error { return nil }, nil
		})
		committedErr.ScopeErrorHandler = func(*routing.Context, error) error {
			cbErr = true
			return routing.NewHTTPError(503, "late failure")
		}
		committedErr.Get("/cberr", func(ctx *routing.Context) error {
			_ = ctx.WriteWithStatus("done", 201)
			return errors.New("after commit")
		})
		w = httptest.NewRecorder()
		committedErr.ServeHTTP(w, httptest.NewRequest("GET", "/cberr", nil))
		c.Check(cbErr && w.Code == 201 && w.Body.String() == "done", "default error exit cannot rewrite a committed response")

		// An uncommitted response may be written by the callback.
		friendly := routing.New()
		friendly.ScopeErrorHandler = func(ctx *routing.Context, err error) error {
			return ctx.WriteWithStatus("friendly", 200)
		}
		friendly.Get("/friendly", func(*routing.Context) error {
			return errors.New("unhandled")
		})
		w = httptest.NewRecorder()
		friendly.ServeHTTP(w, httptest.NewRequest("GET", "/friendly", nil))
		c.Check(w.Code == 200 && w.Body.String() == "friendly", "callback can write an uncommitted response")

		// With no callback, a router that only registered resources keeps the
		// original default error format.
		defaultFmt := routing.New()
		closed := 0
		defaultFmt.RegisterScoped("res", func(*routing.Context) (interface{}, func() error, error) {
			return "res", func() error { closed++; return nil }, nil
		})
		defaultFmt.Get("/teapot", func(ctx *routing.Context) error {
			_, _ = ctx.Resolve("res")
			return routing.NewHTTPError(418, "teapot")
		})
		w = httptest.NewRecorder()
		defaultFmt.ServeHTTP(w, httptest.NewRequest("GET", "/teapot", nil))
		c.Check(w.Code == 418 && strings.Contains(w.Body.String(), "teapot") && closed == 1,
			"no callback keeps the default error format while still releasing resources")

		// An early successful response whose release fails keeps the response.
		earlyFailRuns := 0
		earlyFail := routing.New()
		earlyFail.RegisterScoped("res", func(*routing.Context) (interface{}, func() error, error) {
			return "res", func() error { return errors.New("release failed") }, nil
		})
		earlyFail.ScopeErrorHandler = func(ctx *routing.Context, err error) error {
			earlyFailRuns++
			ctx.Response.WriteHeader(500)
			_, _ = ctx.Response.Write([]byte("release-error-body"))
			return nil
		}
		earlyFail.Get("/earlyfail", func(ctx *routing.Context) error {
			_, _ = ctx.Resolve("res")
			return ctx.WriteWithStatus("early-body", 202)
		})
		w = httptest.NewRecorder()
		earlyFail.ServeHTTP(w, httptest.NewRequest("GET", "/earlyfail", nil))
		c.Check(earlyFailRuns == 1, "release failure reaches the callback after an early response")
		c.Check(w.Code == 202 && w.Body.String() == "early-body", "committed early response survives a release failure")

		// Consecutive requests must not observe the previous commit state.
		var starts []bool
		consecutive := routing.New()
		consecutive.RegisterScoped("x", func(*routing.Context) (interface{}, func() error, error) {
			return "x", func() error { return nil }, nil
		})
		consecutive.Use(func(ctx *routing.Context) error {
			starts = append(starts, ctx.ResponseCommitted())
			return ctx.Next()
		})
		consecutive.Get("/commit", func(ctx *routing.Context) error {
			return ctx.Write("done")
		})
		for i := 0; i < 2; i++ {
			w = httptest.NewRecorder()
			consecutive.ServeHTTP(w, httptest.NewRequest("GET", "/commit", nil))
		}
		c.Check(len(starts) == 2 && !starts[0] && !starts[1], "commit state is cleared between requests")
	})
}
