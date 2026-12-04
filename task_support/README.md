# Running the table checks

From the source root, run `bash task_support/run.sh baseline` for the existing
single-cell production behavior, or `bash task_support/run.sh target` after
adding the span feature and its tests. Go 1.25 or newer is required. Dependencies
are vendored; the runner disables network module downloads.

Create `span_layout_test.go` in the source root. Use package `tview_test` and
import the production package and assertion helper by their module paths:

```go
package tview_test

import (
    "testing"
    "github.com/rivo/tview"
    "github.com/rivo/tview/task_support/taskcheck"
)

func TestSpanGeometry(t *testing.T) {
    taskcheck.Run(t, func(c *taskcheck.C) {
        table := tview.NewTable().SetCellSimple(0, 0, "plain")
        c.Check(table.GetCell(0, 0).Text == "plain", "existing cell text")
        // Add the actual span geometry, screen, color and hit assertions here.
    })
}
```

This example only demonstrates registration and an existing ordinary-cell
assertion. It does not cover the span feature. Also define `TestSpanInteraction`
and `TestSpanProjection`, each with its own `taskcheck.Run` and actual
`c.Check(condition, message, args...)` calls for the corresponding behavior.
The helper reports assertion failures through testing.T and records the number
of checks and normal completion. Additional standard testing assertions are
allowed, but they do not replace the counted `c.Check` calls.

All three named tests must run, return normally, and execute checks. Missing or
empty files, no checks, skipped tests or subtests, failing assertions, and early
process exit fail the runner. A plain testing.T-only test does not produce the
required completion record. The runner also executes the existing baseline.
Use tcell.SimulationScreen and the production Table drawing and input handlers
for the required screen and interaction cases.
