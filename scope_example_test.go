// Copyright 2016 Qiang Xue. All rights reserved.
// Use of this source code is governed by a MIT-style
// license that can be found in the LICENSE file.

package routing_test

import (
	"fmt"
	"net/http/httptest"
	"strings"

	routing "github.com/go-ozzo/ozzo-routing/v2"
)

// UnitOfWork is an example request-scoped resource. It depends on a database
// connection and records audit events when it is released.
type UnitOfWork struct {
	DB      *DBConnection
	Changes []string
}

// Audit is an example request-scoped resource that depends on the unit of work.
type Audit struct {
	Work  *UnitOfWork
	Lines []string
}

// DBConnection is an example request-scoped dependency.
type DBConnection struct {
	ID int
}

// Example_requestScope demonstrates registering a connection, a unit of work,
// and an audit resource as lazily constructed per-request resources.
func Example_requestScope() {
	events := []string{}
	r := routing.New()
	_ = r.RegisterScoped("db", func(c *routing.Context) (interface{}, func() error, error) {
		conn := &DBConnection{ID: 1}
		return conn, func() error {
			events = append(events, "close-db")
			return nil
		}, nil
	})
	_ = r.RegisterScoped("work", func(c *routing.Context) (interface{}, func() error, error) {
		db, err := c.Resolve("db")
		if err != nil {
			return nil, nil, fmt.Errorf("work: %w", err)
		}
		work := &UnitOfWork{DB: db.(*DBConnection)}
		events = append(events, "create-work")
		return work, func() error {
			events = append(events, "close-work")
			return nil
		}, nil
	})
	_ = r.RegisterScoped("audit", func(c *routing.Context) (interface{}, func() error, error) {
		work, err := c.Resolve("work")
		if err != nil {
			return nil, nil, fmt.Errorf("audit: %w", err)
		}
		audit := &Audit{Work: work.(*UnitOfWork)}
		events = append(events, "create-audit")
		return audit, func() error {
			events = append(events, "close-audit")
			return nil
		}, nil
	})
	r.Get("/save", func(c *routing.Context) error {
		work, err := c.Resolve("work")
		if err != nil {
			return err
		}
		audit, err := c.Resolve("audit")
		if err != nil {
			return err
		}
		_ = work
		audit.(*Audit).Work.Changes = append(audit.(*Audit).Work.Changes, "saved")
		return c.Write("saved")
	})

	w := httptest.NewRecorder()
	r.ServeHTTP(w, httptest.NewRequest("GET", "/save", nil))
	fmt.Println(w.Body.String())
	fmt.Println(strings.Join(events, ","))
	// Output:
	// saved
	// create-work,create-audit,close-audit,close-work,close-db
}
