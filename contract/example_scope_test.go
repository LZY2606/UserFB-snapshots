// Copyright 2026 Qiang Xue. All rights reserved.
// Use of this source code is governed by a MIT-style
// license that can be found in the LICENSE file.

package contract_test

import (
	"fmt"
	"net/http/httptest"
	"strings"

	routing "github.com/go-ozzo/ozzo-routing/v2"
)

// ExampleRouter_RegisterScoped demonstrates registering a database connection,
// a unit-of-work and an audit log as request-scoped lazy resources. When the
// unit-of-work release fails, the ScopeErrorHandler creates the audit resource
// (which still shares the open database) and the release order guarantees the
// callback-created audit is closed before the database.
func ExampleRouter_RegisterScoped() {
	var events []string

	type dbConn struct{ name string }
	type unitOfWork struct{ db *dbConn }
	type auditLog struct{ db *dbConn }

	r := routing.New()

	// The connection is the base dependency: every resource resolves it lazily.
	r.RegisterScoped("db", func(*routing.Context) (interface{}, func() error, error) {
		events = append(events, "create-db")
		db := &dbConn{name: "postgres"}
		return db, func() error {
			events = append(events, "close-db")
			return nil
		}, nil
	})

	// The unit of work depends on the connection and fails while releasing,
	// simulating a failed rollback/commit cleanup.
	r.RegisterScoped("uow", func(c *routing.Context) (interface{}, func() error, error) {
		v, err := c.Resolve("db")
		if err != nil {
			return nil, nil, err
		}
		events = append(events, "create-uow")
		uow := &unitOfWork{db: v.(*dbConn)}
		return uow, func() error {
			events = append(events, "close-uow")
			return fmt.Errorf("uow release failed")
		}, nil
	})

	// The audit log is normally only needed when an error is being handled; it
	// depends on the same still-open connection.
	r.RegisterScoped("audit", func(c *routing.Context) (interface{}, func() error, error) {
		v, err := c.Resolve("db")
		if err != nil {
			return nil, nil, err
		}
		events = append(events, "create-audit")
		return &auditLog{db: v.(*dbConn)}, func() error {
			events = append(events, "close-audit")
			return nil
		}, nil
	})

	r.ScopeErrorHandler = func(c *routing.Context, err error) error {
		events = append(events, "handle-error")
		// The db has not been released yet (reverse order reaches it last), so
		// the newly constructed audit reuses the original connection instance.
		if _, rerr := c.Resolve("audit"); rerr != nil {
			return rerr
		}
		return nil // the error was handled
	}

	r.Get("/orders", func(c *routing.Context) error {
		u, err := c.Resolve("uow")
		if err != nil {
			return err
		}
		_ = u.(*unitOfWork)
		return c.Write("orders ready")
	})

	w := httptest.NewRecorder()
	r.ServeHTTP(w, httptest.NewRequest("GET", "/orders", nil))

	fmt.Printf("status=%d body=%s\n", w.Code, w.Body.String())
	fmt.Println(strings.Join(events, "\n"))
	// Output:
	// status=200 body=orders ready
	// create-db
	// create-uow
	// close-uow
	// handle-error
	// create-audit
	// close-audit
	// close-db
}
