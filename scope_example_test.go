// Copyright 2026 Qiang Xue. All rights reserved.
// Use of this source code is governed by a MIT-style
// license that can be found in the LICENSE file.

package routing_test

import (
	"errors"
	"fmt"
	"net/http/httptest"
	"strings"

	routing "github.com/go-ozzo/ozzo-routing/v2"
)

// rsExampleWorkCloseErr is the simulated unit-of-work release failure.
var rsExampleWorkCloseErr = errors.New("work release failed")

// ExampleRouter_RegisterScoped shows how to register request-scoped resources
// with dependencies: a database connection, a unit of work built on the
// connection, and an audit logger that also uses the connection.
//
// Resources are constructed lazily on first Resolve and released in reverse
// construction order when the outermost ServeHTTP returns. When the unit of
// work fails to release, the ScopeErrorHandler runs and creates an audit
// resource; that new resource is released before the still-remaining database
// connection.
func ExampleRouter_RegisterScoped() {
	var events []string

	r := routing.New()

	r.RegisterScoped("db", func(c *routing.Context) (interface{}, func() error, error) {
		events = append(events, "create-db")
		db := struct{}{} // a real application would open a sql.DB / connection here
		return db, func() error {
			events = append(events, "close-db")
			return nil
		}, nil
	})

	r.RegisterScoped("work", func(c *routing.Context) (interface{}, func() error, error) {
		db, err := c.Resolve("db")
		if err != nil {
			return nil, nil, err
		}
		events = append(events, "create-work")
		work := &unitOfWork{db: db} // commit/rollback boundary for this request
		return work, func() error {
			events = append(events, "close-work")
			return work.Close()
		}, nil
	})

	r.RegisterScoped("audit", func(c *routing.Context) (interface{}, func() error, error) {
		db, err := c.Resolve("db")
		if err != nil {
			return nil, nil, err
		}
		events = append(events, "create-audit")
		audit := &auditLogger{db: db}
		return audit, func() error {
			events = append(events, "close-audit")
			return audit.Close()
		}, nil
	})

	r.ScopeErrorHandler = func(c *routing.Context, err error) error {
		events = append(events, "handle-error:"+err.Error())
		// The failing work is already marked closed; db is still alive.
		if _, resolveErr := c.Resolve("audit"); resolveErr != nil {
			return resolveErr
		}
		return nil
	}

	r.Get("/orders", func(c *routing.Context) error {
		work, err := c.Resolve("work")
		if err != nil {
			return err
		}
		_ = work.(*unitOfWork).Save("order-1")
		return c.Write("ok")
	})

	req := httptest.NewRequest("GET", "/orders", nil)
	w := httptest.NewRecorder()
	r.ServeHTTP(w, req)

	fmt.Println(strings.Join(events, "\n"))
	// Output:
	// create-db
	// create-work
	// close-work
	// handle-error:work release failed
	// create-audit
	// close-audit
	// close-db
}

// unitOfWork is an example request-scoped unit of work. Its Close reports the
// simulated release failure so the error-handling reentry path is exercised.
type unitOfWork struct {
	db interface{}
}

func (u *unitOfWork) Save(string) error { return nil }

func (u *unitOfWork) Close() error { return rsExampleWorkCloseErr }

// auditLogger is an example request-scoped audit resource.
type auditLogger struct {
	db interface{}
}

func (a *auditLogger) Close() error { return nil }
