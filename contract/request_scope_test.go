package contract_test

import (
	"errors"
	"net/http"
	"net/http/httptest"
	"testing"

	routing "github.com/go-ozzo/ozzo-routing/v2"
	"github.com/go-ozzo/ozzo-routing/v2/task_support/taskcheck"
)

// resource is a trivial identifiable resource used for identity comparisons.
type resource struct {
	name string
}

// sentinel errors used to drive and recognise factory and release failures.
var (
	errFlakyBuild = errors.New("flaky build failure")
	errWorkClose  = errors.New("work close failed")
	errDBClose    = errors.New("db close failed")
	errHandler    = errors.New("handler boom")
)

// simpleFactory builds a named resource, resolving its dependencies first, and
// appends create/close events to the trace. The optional releaseErr is returned
// by the release function.
func simpleFactory(trace *[]string, name string, releaseErr error, deps ...string) routing.ScopeFactory {
	add := func(event string) {
		if trace != nil {
			*trace = append(*trace, event)
		}
	}
	return func(c *routing.Context) (interface{}, func() error, error) {
		for _, dep := range deps {
			if _, err := c.Resolve(dep); err != nil {
				return nil, nil, err
			}
		}
		add("create-" + name)
		res := &resource{name: name}
		return res, func() error {
			add("close-" + name)
			return releaseErr
		}, nil
	}
}

// flakyFactory fails its first failCount constructions and succeeds afterwards.
func flakyFactory(trace *[]string, name string, failCount int) (routing.ScopeFactory, *int) {
	attempts := 0
	return func(c *routing.Context) (interface{}, func() error, error) {
		attempts++
		*trace = append(*trace, "attempt-"+name)
		if attempts <= failCount {
			return nil, nil, errFlakyBuild
		}
		*trace = append(*trace, "create-"+name)
		res := &resource{name: name}
		return res, func() error {
			*trace = append(*trace, "close-"+name)
			return nil
		}, nil
	}, &attempts
}

func mustRegister(c *taskcheck.C, r *routing.Router, name string, factory routing.ScopeFactory) {
	if err := r.RegisterScoped(name, factory); err != nil {
		c.Check(false, "RegisterScoped(%q) returned error: %v", name, err)
	}
}

func equalStrings(a, b []string) bool {
	if len(a) != len(b) {
		return false
	}
	for i := range a {
		if a[i] != b[i] {
			return false
		}
	}
	return true
}

func doRequest(r *routing.Router, method, target string) *httptest.ResponseRecorder {
	w := httptest.NewRecorder()
	r.ServeHTTP(w, httptest.NewRequest(method, target, nil))
	return w
}

// TestScopeLifetime covers registration validation, nested lazy construction,
// per-request caching and isolation, reverse-order release, failed-build retry
// and dependency cycle detection.
func TestScopeLifetime(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		// Registration-time validation.
		regRouter := routing.New()
		c.Check(regRouter.RegisterScoped("", simpleFactory(nil, "x", nil)) != nil, "empty name returns an error")
		c.Check(regRouter.RegisterScoped("x", nil) != nil, "nil factory is rejected")
		mustRegister(c, regRouter, "x", simpleFactory(nil, "x", nil))
		c.Check(regRouter.RegisterScoped("x", simpleFactory(nil, "x", nil)) != nil, "duplicate name is rejected")

		// Nested dependencies, single construction, reverse-order release.
		var trace []string
		r := routing.New()
		mustRegister(c, r, "db", simpleFactory(&trace, "db", nil))
		mustRegister(c, r, "uow", simpleFactory(&trace, "uow", nil, "db"))

		var dbInMiddleware, uowInHandler, uowAfterNext interface{}
		r.Use(func(ctx *routing.Context) error {
			v, err := ctx.Resolve("uow")
			c.Check(err == nil, "middleware resolves uow")
			uowBefore := v
			if err := ctx.Next(); err != nil {
				return err
			}
			// The resource must still be alive after the inner handlers return.
			again, err := ctx.Resolve("uow")
			c.Check(err == nil, "uow still resolvable after Next")
			c.Check(again == uowBefore, "uow instance is shared after Next")
			uowAfterNext = again
			return nil
		})
		r.Get("/work", func(ctx *routing.Context) error {
			uow, err := ctx.Resolve("uow")
			c.Check(err == nil, "handler resolves uow")
			db, err := ctx.Resolve("db")
			c.Check(err == nil, "handler resolves db")
			uowInHandler = uow
			dbInMiddleware = db
			return ctx.Write("ok")
		})

		w := doRequest(r, http.MethodGet, "/work")
		c.Check(w.Code == http.StatusOK, "nested dependency request succeeds")
		c.Check(equalStrings(trace, []string{"create-db", "create-uow", "close-uow", "close-db"}),
			"nested resources constructed lazily and released in reverse order, got %v", trace)
		c.Check(uowInHandler == uowAfterNext, "same uow instance used throughout the request")
		c.Check(dbInMiddleware != nil, "db instance captured")

		// A second request builds independent instances and leaves no cache behind.
		trace = nil
		var secondDB interface{}
		r.Get("/work2", func(ctx *routing.Context) error {
			db, err := ctx.Resolve("db")
			c.Check(err == nil, "second request resolves a fresh db")
			secondDB = db
			_, err = ctx.Resolve("uow")
			c.Check(err == nil, "second request resolves a fresh uow")
			return ctx.Write("ok2")
		})
		w = doRequest(r, http.MethodGet, "/work2")
		c.Check(w.Code == http.StatusOK, "second request succeeds")
		c.Check(secondDB != dbInMiddleware, "requests do not share resource instances")
		c.Check(equalStrings(trace, []string{"create-db", "create-uow", "close-uow", "close-db"}),
			"pooled context starts with an empty scope cache, got %v", trace)

		// Failed construction is not cached; a dependency built before the failure
		// still belongs to the request and is released at its end.
		trace = nil
		fr := routing.New()
		mustRegister(c, fr, "db2", simpleFactory(&trace, "db2", nil))
		failUOW := func(ctx *routing.Context) (interface{}, func() error, error) {
			if _, err := ctx.Resolve("db2"); err != nil {
				return nil, nil, err
			}
			trace = append(trace, "fail-uow")
			return nil, nil, errors.New("uow refused to build")
		}
		mustRegister(c, fr, "uow2", failUOW)
		fr.Get("/fail", func(ctx *routing.Context) error {
			_, err := ctx.Resolve("uow2")
			c.Check(err != nil, "failing factory reports its error")
			_, err = ctx.Resolve("uow2")
			c.Check(err != nil, "failed construction is not cached and retries")
			db, err := ctx.Resolve("db2")
			c.Check(err == nil && db != nil, "dependency built before the failure stays in the scope")
			return ctx.Write("done")
		})
		w = doRequest(fr, http.MethodGet, "/fail")
		c.Check(w.Code == http.StatusOK, "request with a failing optional resource still succeeds")
		c.Check(equalStrings(trace, []string{"create-db2", "fail-uow", "fail-uow", "close-db2"}),
			"failed name is retried and its successful dependency is released once, got %v", trace)

		// Transient factory failure followed by success: attempts are not cached,
		// the eventual success is cached for the rest of the request.
		trace = nil
		br := routing.New()
		factory, attempts := flakyFactory(&trace, "flaky", 2)
		mustRegister(c, br, "flaky", factory)
		br.Get("/retry", func(ctx *routing.Context) error {
			_, err := ctx.Resolve("flaky")
			c.Check(errors.Is(err, errFlakyBuild), "first flaky attempt fails with the factory error")
			_, err = ctx.Resolve("flaky")
			c.Check(errors.Is(err, errFlakyBuild), "second flaky attempt fails again")
			first, err := ctx.Resolve("flaky")
			c.Check(err == nil && first != nil, "third flaky attempt succeeds")
			second, err := ctx.Resolve("flaky")
			c.Check(err == nil && second == first, "successful construction is cached in the request")
			c.Check(*attempts == 3, "factory ran three times, got %d", *attempts)
			return ctx.Write("retry-ok")
		})
		w = doRequest(br, http.MethodGet, "/retry")
		c.Check(w.Code == http.StatusOK, "retry request succeeds")
		c.Check(equalStrings(trace, []string{"attempt-flaky", "attempt-flaky", "attempt-flaky", "create-flaky", "close-flaky"}),
			"only the successful resource is released, got %v", trace)

		// Unknown name and cyclic resolution chains.
		mr := routing.New()
		mustRegister(c, mr, "a", simpleFactory(nil, "a", nil, "b"))
		mustRegister(c, mr, "b", simpleFactory(nil, "b", nil, "a"))
		mustRegister(c, mr, "self", simpleFactory(nil, "self", nil, "self"))
		mr.Get("/missing", func(ctx *routing.Context) error {
			_, err := ctx.Resolve("nope")
			c.Check(errors.Is(err, routing.ErrDependencyMissing), "unknown name returns ErrDependencyMissing")
			_, err = ctx.Resolve("a")
			c.Check(errors.Is(err, routing.ErrDependencyCycle), "a->b->a returns ErrDependencyCycle")
			_, err = ctx.Resolve("self")
			c.Check(errors.Is(err, routing.ErrDependencyCycle), "self dependency returns ErrDependencyCycle")
			return ctx.Write("missing-ok")
		})
		w = doRequest(mr, http.MethodGet, "/missing")
		c.Check(w.Code == http.StatusOK, "cycle and missing errors do not poison the request")
	})
}

// TestScopeReentry covers resource creation and resolution from the scope error
// handler during shutdown, including the mandated close/handle/create ordering,
// rejection of released names and continued draining after release failures.
func TestScopeReentry(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		// work depends on db; work's release fails. The callback creates audit,
		// which depends on the still-alive db.
		var trace []string
		r := routing.New()
		mustRegister(c, r, "db", simpleFactory(&trace, "db", nil))
		mustRegister(c, r, "work", simpleFactory(&trace, "work", errWorkClose, "db"))

		var liveDB interface{}
		r.Get("/uow", func(ctx *routing.Context) error {
			work, err := ctx.Resolve("work")
			c.Check(err == nil && work != nil, "handler resolves work")
			liveDB, _ = ctx.Resolve("db")
			return ctx.Write("uow-ok")
		})

		var handledErrors []error
		r.ScopeErrorHandler = func(ctx *routing.Context, err error) error {
			trace = append(trace, "handle-error")
			handledErrors = append(handledErrors, err)

			// The already-closed work name cannot be resurrected.
			_, closedErr := ctx.Resolve("work")
			c.Check(errors.Is(closedErr, routing.ErrDependencyClosed), "released work returns ErrDependencyClosed")

			// The still-alive db returns its original instance.
			db, err := ctx.Resolve("db")
			c.Check(err == nil, "db remains resolvable while the callback runs")
			c.Check(db == liveDB, "callback receives the same db instance")

			// A brand-new resource depending on db is created here.
			audit, err := ctx.Resolve("audit")
			c.Check(err == nil && audit != nil, "callback creates a new audit resource")
			return nil
		}
		mustRegister(c, r, "audit", simpleFactory(&trace, "audit", nil, "db"))

		w := doRequest(r, http.MethodGet, "/uow")
		c.Check(w.Code == http.StatusOK, "request itself succeeds before shutdown")
		expected := []string{
			"create-db", "create-work",
			"close-work", "handle-error", "create-audit", "close-audit", "close-db",
		}
		c.Check(equalStrings(trace, expected), "shutdown ordering is close-work, handle-error, create-audit, close-audit, close-db, got %v", trace)
		c.Check(len(handledErrors) == 1 && errors.Is(handledErrors[0], errWorkClose), "release error is delivered to the callback once")

		// Drain must not stop after the first failure: make db fail to close too.
		trace = nil
		handledErrors = nil
		r2 := routing.New()
		mustRegister(c, r2, "db", simpleFactory(&trace, "db", errDBClose))
		mustRegister(c, r2, "work", simpleFactory(&trace, "work", errWorkClose, "db"))
		mustRegister(c, r2, "audit", simpleFactory(&trace, "audit", nil, "db"))
		r2.Get("/uow", func(ctx *routing.Context) error {
			_, err := ctx.Resolve("work")
			c.Check(err == nil, "second router handler resolves work")
			return ctx.Write("uow-ok")
		})
		r2.ScopeErrorHandler = func(ctx *routing.Context, err error) error {
			trace = append(trace, "handle-error")
			handledErrors = append(handledErrors, err)
			_, _ = ctx.Resolve("audit") // created on the first invocation, cached on the second
			return nil
		}
		w = doRequest(r2, http.MethodGet, "/uow")
		c.Check(w.Code == http.StatusOK, "second request succeeds")
		c.Check(len(handledErrors) == 2, "both release errors are handled, got %d", len(handledErrors))
		c.Check(errors.Is(handledErrors[0], errWorkClose) && errors.Is(handledErrors[1], errDBClose),
			"release errors arrive in production order")
		expected = []string{
			"create-db", "create-work",
			"close-work", "handle-error", "create-audit", "close-audit",
			"close-db", "handle-error",
		}
		c.Check(equalStrings(trace, expected), "drain continues past a failing release, got %v", trace)

		// A Resolve failure only returns the error; it does not invoke the callback.
		trace = nil
		var callbackCalls int
		r3 := routing.New()
		r3.ScopeErrorHandler = func(ctx *routing.Context, err error) error {
			callbackCalls++
			return nil
		}
		r3.Get("/resolve-missing", func(ctx *routing.Context) error {
			_, err := ctx.Resolve("ghost")
			c.Check(errors.Is(err, routing.ErrDependencyMissing), "missing resolve returns ErrDependencyMissing")
			c.Check(callbackCalls == 0, "Resolve failure does not trigger the error callback")
			return errHandler // returning the error is what reaches the callback
		})
		w = doRequest(r3, http.MethodGet, "/resolve-missing")
		c.Check(callbackCalls == 1, "only the returned handler error reaches the callback, got %d", callbackCalls)
		c.Check(w.Code == http.StatusOK, "callback returning nil handled the error without a default response")

		// Resources created by the callback are themselves released even when the
		// handler chain failed before constructing anything.
		trace = nil
		r4 := routing.New()
		mustRegister(c, r4, "late", simpleFactory(&trace, "late", nil))
		r4.Get("/boom", func(ctx *routing.Context) error {
			return errHandler
		})
		r4.ScopeErrorHandler = func(ctx *routing.Context, err error) error {
			trace = append(trace, "handle-error")
			_, resolveErr := ctx.Resolve("late")
			c.Check(resolveErr == nil, "callback can construct resources after a handler failure")
			return nil
		}
		w = doRequest(r4, http.MethodGet, "/boom")
		c.Check(w.Code == http.StatusOK, "nil callback result means the error was handled")
		c.Check(equalStrings(trace, []string{"handle-error", "create-late", "close-late"}),
			"callback-created resource is released at shutdown, got %v", trace)
	})
}

// TestScopeResponse covers Abort, 404/405 shutdown behavior, response
// commitment tracking and isolation, and state reset across consecutive
// requests on the same router.
func TestScopeResponse(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		var trace []string

		// Abort still releases every resource constructed before it.
		ar := routing.New()
		mustRegister(c, ar, "db", simpleFactory(&trace, "db", nil))
		skipped := false
		ar.Get("/abort",
			func(ctx *routing.Context) error {
				_, err := ctx.Resolve("db")
				c.Check(err == nil, "abort handler resolves db")
				ctx.Abort()
				return ctx.WriteWithStatus("early", http.StatusAccepted)
			},
			func(ctx *routing.Context) error {
				skipped = true
				return nil
			},
		)
		trace = nil
		w := doRequest(ar, http.MethodGet, "/abort")
		c.Check(w.Code == http.StatusAccepted && w.Body.String() == "early", "Abort preserves the early response")
		c.Check(!skipped, "handlers after Abort do not run")
		c.Check(equalStrings(trace, []string{"create-db", "close-db"}), "Abort still runs the full shutdown, got %v", trace)

		// 404: the not-found error goes through the callback and resources built by
		// global middleware are still released.
		nr := routing.New()
		mustRegister(c, nr, "db", simpleFactory(&trace, "db", nil))
		nr.Use(func(ctx *routing.Context) error {
			_, err := ctx.Resolve("db")
			c.Check(err == nil, "middleware resolves db before routing")
			return ctx.Next()
		})
		nr.ScopeErrorHandler = func(ctx *routing.Context, err error) error {
			trace = append(trace, "handle-404")
			return err // pass through to the default error response
		}
		trace = nil
		w = doRequest(nr, http.MethodGet, "/no-such-route")
		c.Check(w.Code == http.StatusNotFound, "unknown route yields 404")
		c.Check(equalStrings(trace, []string{"create-db", "handle-404", "close-db"}),
			"404 path still releases middleware resources, got %v", trace)

		// 405: the status and Allow header are committed before shutdown; a failing
		// release must not be able to append or alter anything.
		mr := routing.New()
		mustRegister(c, mr, "db", simpleFactory(&trace, "db", errDBClose))
		mr.Use(func(ctx *routing.Context) error {
			_, err := ctx.Resolve("db")
			c.Check(err == nil, "405 middleware resolves db")
			return ctx.Next()
		})
		var committedInCallback bool
		mr.ScopeErrorHandler = func(ctx *routing.Context, err error) error {
			committedInCallback = ctx.ResponseCommitted()
			ctx.Response.Header().Set("X-Err", "leak")
			_ = ctx.Write("should-be-discarded")
			return nil
		}
		mr.Get("/only", func(ctx *routing.Context) error { return ctx.Write("get") })
		trace = nil
		w = doRequest(mr, http.MethodPost, "/only")
		c.Check(w.Code == http.StatusMethodNotAllowed, "method mismatch yields 405")
		c.Check(w.Header().Get("Allow") != "", "Allow header is set on 405")
		c.Check(w.Body.String() == "", "committed 405 body cannot be extended by error handling")
		c.Check(w.Header().Get("X-Err") == "", "error handling cannot mutate committed headers")
		c.Check(committedInCallback, "callback observes the committed response")
		c.Check(len(trace) == 2 && trace[0] == "create-db" && trace[1] == "close-db", "405 path still releases db, got %v", trace)

		// Early successful response followed by a failing release: the callback runs
		// and can use resources still alive, but all of its writes are isolated and
		// discarded.
		er := routing.New()
		mustRegister(c, er, "db", simpleFactory(&trace, "db", nil))
		mustRegister(c, er, "work", simpleFactory(&trace, "work", errWorkClose, "db"))
		er.Get("/early-fail", func(ctx *routing.Context) error {
			_, err := ctx.Resolve("work")
			c.Check(err == nil, "early-fail handler resolves work")
			return ctx.WriteWithStatus("final-body", http.StatusOK)
		})
		var callbackSawResource, callbackSawClosed bool
		er.ScopeErrorHandler = func(ctx *routing.Context, err error) error {
			c.Check(errors.Is(err, errWorkClose), "callback receives the release error")
			// db outlives work and is still on the stack while the callback runs.
			db, resolveErr := ctx.Resolve("db")
			callbackSawResource = resolveErr == nil && db != nil
			// work was marked closed before its release function ran.
			_, closedErr := ctx.Resolve("work")
			callbackSawClosed = errors.Is(closedErr, routing.ErrDependencyClosed)
			_ = ctx.WriteWithStatus("overwrite", http.StatusInternalServerError) // discarded
			return errors.New("callback failure also discarded")
		}
		trace = nil
		w = doRequest(er, http.MethodGet, "/early-fail")
		c.Check(w.Code == http.StatusOK && w.Body.String() == "final-body",
			"committed status and body survive error handling, got code=%d body=%q", w.Code, w.Body.String())
		c.Check(callbackSawResource, "callback can still resolve living resources after commit")
		c.Check(callbackSawClosed, "the resource whose release failed is already closed")

		// A direct Response.Write is tracked as a terminal response.
		dr := routing.New()
		mustRegister(c, dr, "db", simpleFactory(&trace, "db", errDBClose))
		dr.Get("/direct", func(ctx *routing.Context) error {
			_, err := ctx.Resolve("db")
			c.Check(err == nil, "direct handler resolves db")
			_, err = ctx.Response.Write([]byte("direct"))
			c.Check(err == nil, "direct response write succeeds")
			c.Check(ctx.ResponseCommitted(), "direct Response.Write marks the response committed")
			return nil
		})
		dr.ScopeErrorHandler = func(ctx *routing.Context, err error) error {
			_ = ctx.Write("nope")
			return nil
		}
		trace = nil
		w = doRequest(dr, http.MethodGet, "/direct")
		c.Check(w.Body.String() == "direct", "direct write body is not modified during shutdown, got %q", w.Body.String())

		// Before commit, the callback may render the response normally.
		cr := routing.New()
		cr.Get("/handled", func(ctx *routing.Context) error {
			return errHandler
		})
		cr.ScopeErrorHandler = func(ctx *routing.Context, err error) error {
			c.Check(!ctx.ResponseCommitted(), "response is uncommitted when the callback starts")
			return ctx.WriteWithStatus("handled", http.StatusTeapot)
		}
		w = doRequest(cr, http.MethodGet, "/handled")
		c.Check(w.Code == http.StatusTeapot && w.Body.String() == "handled", "callback renders a custom response before commit")

		// A callback that returns an error gets the default error response exactly
		// once, without the callback being re-entered.
		rr := routing.New()
		var callbackCount int
		rr.Get("/rejected", func(ctx *routing.Context) error { return errHandler })
		rr.ScopeErrorHandler = func(ctx *routing.Context, err error) error {
			callbackCount++
			return routing.NewHTTPError(http.StatusUnprocessableEntity, "rejected")
		}
		w = doRequest(rr, http.MethodGet, "/rejected")
		c.Check(w.Code == http.StatusUnprocessableEntity, "callback error uses the default error status")
		c.Check(w.Body.String() == "rejected\n", "default error body is rendered")
		c.Check(callbackCount == 1, "callback is not invoked for its own error")

		// Without a callback or resources, the original default error format stands.
		pr := routing.New()
		pr.Get("/plain", func(ctx *routing.Context) error { return errHandler })
		w = doRequest(pr, http.MethodGet, "/plain")
		c.Check(w.Code == http.StatusInternalServerError && w.Body.String() == errHandler.Error()+"\n",
			"router without callback keeps the default error format")

		// Consecutive requests reset commitment and scope state on the pooled context.
		sr := routing.New()
		var entryCommitted []bool
		mustRegister(c, sr, "db", simpleFactory(&trace, "db", nil))
		sr.Use(func(ctx *routing.Context) error {
			entryCommitted = append(entryCommitted, ctx.ResponseCommitted())
			return ctx.Next()
		})
		sr.Get("/first", func(ctx *routing.Context) error {
			_, err := ctx.Resolve("db")
			c.Check(err == nil, "first request resolves db")
			return ctx.Write("first")
		})
		sr.Get("/second", func(ctx *routing.Context) error {
			// The previous request's db must not be visible.
			db, err := ctx.Resolve("db")
			c.Check(err == nil && db != nil, "second request gets its own db")
			return errHandler // uncommitted error: default response must still be writable
		})
		trace = nil
		w1 := doRequest(sr, http.MethodGet, "/first")
		w2 := doRequest(sr, http.MethodGet, "/second")
		c.Check(w1.Code == http.StatusOK && w1.Body.String() == "first", "first consecutive request is intact")
		c.Check(w2.Code == http.StatusInternalServerError && w2.Body.String() == errHandler.Error()+"\n",
			"second consecutive request writes a fresh error response")
		c.Check(len(entryCommitted) == 2 && !entryCommitted[0] && !entryCommitted[1],
			"commitment state is reset between pooled requests")
		c.Check(equalStrings(trace, []string{"create-db", "close-db", "create-db", "close-db"}),
			"scope cache and release marks are reset between pooled requests, got %v", trace)
	})
}
