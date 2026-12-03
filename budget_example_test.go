package httpsnoop_test

import (
	"fmt"
	"io"
	"net/http"
	"net/http/httptest"
	"sync"

	"github.com/felixge/httpsnoop"
)

// ExampleBudget_sharedDownloadBudget shows two concurrent httptest responses
// sharing one byte-refilling Budget. The budget is installed as an optional
// layer around the recorder; CaptureMetrics (and ordinary httpsnoop Hooks)
// keep working unchanged around it.
//
// The example uses a generously sized budget so no real waiting occurs;
// deterministic clock injection and controlled writers are covered by the
// package's test suite (see budget_test.go).
func ExampleBudget_sharedDownloadBudget() {
	// 1 MiB/s aggregate refill across every response, 64 KiB burst capacity.
	budget := httpsnoop.NewBudget(1<<20, 64<<10)

	serve := func(body string) *httptest.ResponseRecorder {
		rec := httptest.NewRecorder()
		req := httptest.NewRequest(http.MethodGet, "/download", nil)

		// Optional budget wrapper: enforces the shared budget on Write,
		// WriteString and ReaderFrom and preserves the writer's interfaces.
		budgeted := budget.Wrap(rec, req)

		// Existing metrics instrumentation composes with the budget layer.
		metrics := httpsnoop.CaptureMetrics(
			http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
				_, _ = io.WriteString(w, body)
			}),
			budgeted,
			req,
		)
		if metrics.Written != int64(len(body)) {
			fmt.Printf("unexpected metrics: written=%d\n", metrics.Written)
		}
		return rec
	}

	var (
		recA *httptest.ResponseRecorder
		recB *httptest.ResponseRecorder
		wg   sync.WaitGroup
	)
	wg.Add(2)
	go func() {
		defer wg.Done()
		recA = serve("response-A-payload")
	}()
	go func() {
		defer wg.Done()
		recB = serve("response-B-payload")
	}()
	wg.Wait()

	// Print after both goroutines joined so the output order is deterministic.
	fmt.Printf("A: %s\n", recA.Body.String())
	fmt.Printf("B: %s\n", recB.Body.String())
	// Output:
	// A: response-A-payload
	// B: response-B-payload
}
