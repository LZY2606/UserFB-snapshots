// Example: request-scoped connection, unit of work and audit resources.
//
// Run it with:
//
//	go run ./example/scope
package main

import (
	"fmt"
	"net/http"
	"net/http/httptest"
	"strings"

	"github.com/go-ozzo/ozzo-routing/v2"
)

// dbConn stands in for a database connection checked out per request.
type dbConn struct {
	id     int
	closed bool
}

// unitOfWork stands in for a transactional unit of work.
type unitOfWork struct {
	db   *dbConn
	id   int
	done bool
}

// auditLog records request events and shares the request's connection.
type auditLog struct {
	db      *dbConn
	id      int
	entries []string
	flushed bool
}

func main() {
	r := routing.New()

	var dbSeq, uowSeq, auditSeq int
	var trace []string
	add := func(event string) { trace = append(trace, event) }

	// The connection is the outermost resource: constructed first, released last.
	mustRegister(r, "db", func(c *routing.Context) (interface{}, func() error, error) {
		dbSeq++
		conn := &dbConn{id: dbSeq}
		add(fmt.Sprintf("create-db#%d", conn.id))
		return conn, func() error {
			conn.closed = true
			add(fmt.Sprintf("close-db#%d", conn.id))
			return nil
		}, nil
	})

	// The audit log depends on the connection and is released before it.
	mustRegister(r, "audit", func(c *routing.Context) (interface{}, func() error, error) {
		v, err := c.Resolve("db")
		if err != nil {
			return nil, nil, err
		}
		auditSeq++
		audit := &auditLog{db: v.(*dbConn), id: auditSeq}
		add(fmt.Sprintf("create-audit#%d", audit.id))
		return audit, func() error {
			audit.flushed = true
			add(fmt.Sprintf("flush-audit#%d", audit.id))
			return nil
		}, nil
	})

	// The unit of work depends on both the connection and the audit log.
	mustRegister(r, "uow", func(c *routing.Context) (interface{}, func() error, error) {
		conn, err := c.Resolve("db")
		if err != nil {
			return nil, nil, err
		}
		logger, err := c.Resolve("audit")
		if err != nil {
			return nil, nil, err
		}
		uowSeq++
		uow := &unitOfWork{db: conn.(*dbConn), id: uowSeq}
		logger.(*auditLog).entries = append(logger.(*auditLog).entries, "uow-started")
		add(fmt.Sprintf("create-uow#%d", uow.id))
		return uow, func() error {
			uow.done = true
			add(fmt.Sprintf("close-uow#%d", uow.id))
			return nil
		}, nil
	})

	// Middleware resolves the unit of work before the handler and reuses it after
	// Next(): resources stay alive until the outermost ServeHTTP returns.
	r.Use(func(c *routing.Context) error {
		v, err := c.Resolve("uow")
		if err != nil {
			return err
		}
		before := v.(*unitOfWork)
		if err := c.Next(); err != nil {
			return err
		}
		// The same instance is still available after the inner handlers return.
		after, err := c.Resolve("uow")
		if err != nil || after.(*unitOfWork) != before {
			return fmt.Errorf("unit of work not shared within the request")
		}
		add("middleware-reused-uow")
		return nil
	})

	r.Post("/orders", func(c *routing.Context) error {
		v, err := c.Resolve("uow")
		if err != nil {
			return err
		}
		logger, err := c.Resolve("audit")
		if err != nil {
			return err
		}
		uow := v.(*unitOfWork)
		logger.(*auditLog).entries = append(logger.(*auditLog).entries, "order-created")
		return c.WriteWithStatus(fmt.Sprintf("order saved by uow#%d on db#%d", uow.id, uow.db.id), http.StatusCreated)
	})

	// Two consecutive requests get independent resource instances.
	for i := 0; i < 2; i++ {
		w := httptest.NewRecorder()
		r.ServeHTTP(w, httptest.NewRequest(http.MethodPost, "/orders", strings.NewReader("")))
		fmt.Printf("request %d: status=%d body=%q\n", i+1, w.Code, w.Body.String())
	}

	fmt.Println("events:")
	for _, event := range trace {
		fmt.Println("  " + event)
	}
}

func mustRegister(r *routing.Router, name string, factory routing.ScopeFactory) {
	if err := r.RegisterScoped(name, factory); err != nil {
		panic(err)
	}
}
