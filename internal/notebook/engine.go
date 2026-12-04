package notebook

import (
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"fmt"
	"os"
	"path/filepath"
	"sort"
	"strings"
	"sync"
	"time"

	"notebook/internal/expr"
)

// Engine is the notebook state machine. It has no timers: delayed replies are
// released explicitly through Release(bucket), which makes tests deterministic.
type Engine struct {
	mu          sync.Mutex
	revision    int64
	order       []string
	cells       map[string]*Cell
	runs        map[string]*Run
	runOrder    []string
	tasks       map[string]*Task
	taskOrder   []string
	invalid     map[string]string
	reservedIDs []string
	nextID      int
	nextRun     int
}

// NewEngine returns an empty notebook.
func NewEngine() *Engine {
	return &Engine{
		cells:   map[string]*Cell{},
		runs:    map[string]*Run{},
		tasks:   map[string]*Task{},
		invalid: map[string]string{},
	}
}

func (e *Engine) touch() { e.revision++ }

func (e *Engine) cell(id string) *Cell { return e.cells[id] }

// isLive reports whether a request for cell id is currently waiting for a
// reply that can still change the current output.
func (e *Engine) isLive(id string) bool {
	for _, rid := range e.runOrder {
		r := e.runs[rid]
		if r != nil && r.Target == id && r.Active && !r.Obsolete && !r.Cancelled {
			return true
		}
	}
	return false
}

func validID(id string) bool {
	if id == "" || !(id[0] >= 'a' && id[0] <= 'z' || id[0] >= 'A' && id[0] <= 'Z') {
		return false
	}
	for i := 1; i < len(id); i++ {
		c := id[i]
		if !(c >= 'a' && c <= 'z' || c >= 'A' && c <= 'Z' || c >= '0' && c <= '9' || c == '_') {
			return false
		}
	}
	return true
}

// AddCell creates a cell. If id is empty a stable sequential ID is chosen.
func (e *Engine) AddCell(id, name, expression, delay string) (*Cell, error) {
	e.mu.Lock()
	defer e.mu.Unlock()
	if id == "" {
		for {
			e.nextID++
			id = fmt.Sprintf("c%d", e.nextID)
			if _, exists := e.cells[id]; !exists {
				break
			}
		}
	}
	if !validID(id) {
		return nil, fmt.Errorf("invalid cell id %q", id)
	}
	if _, exists := e.cells[id]; exists {
		return nil, fmt.Errorf("cell %q already exists", id)
	}
	// Disallow IDs reserved for cells that were removed, so a reference to a
	// deleted cell can never silently bind to a newly created one.
	for _, rid := range e.reservedIDs {
		if rid == id {
			return nil, fmt.Errorf("cell id %q was used before and cannot be reused", id)
		}
	}
	if name == "" {
		name = id
	}
	if delay == "" {
		delay = "0"
	}
	if err := validateDelay(delay); err != nil {
		return nil, err
	}
	c := &Cell{ID: id, Name: name, Expr: expression, Version: 1, Delay: delay}
	e.cells[id] = c
	e.order = append(e.order, id)
	e.touch()
	return c, nil
}

func validateDelay(d string) error {
	switch d {
	case "0", "250", "800":
		return nil
	}
	return fmt.Errorf("delay bucket must be one of 0, 250, 800 (got %q)", d)
}

// SetName changes only the display label; it does not affect parsing, versions
// or outputs.
func (e *Engine) SetName(id, name string) error {
	e.mu.Lock()
	defer e.mu.Unlock()
	c, ok := e.cells[id]
	if !ok {
		return fmt.Errorf("no cell %q", id)
	}
	if name == "" {
		return fmt.Errorf("name must not be empty")
	}
	c.Name = name
	e.touch()
	return nil
}

// SetDelay changes a cell's reply bucket. It affects subsequently created
// tasks, not already queued ones.
func (e *Engine) SetDelay(id, delay string) error {
	e.mu.Lock()
	defer e.mu.Unlock()
	c, ok := e.cells[id]
	if !ok {
		return fmt.Errorf("no cell %q", id)
	}
	if err := validateDelay(delay); err != nil {
		return err
	}
	c.Delay = delay
	e.touch()
	return nil
}

// SetExpr changes an expression and invalidates everything derived from the old
// version. Active runs whose snapshot contains the old version become obsolete;
// their queued tasks are deliberately left alive so a late success is recorded
// only in history.
func (e *Engine) SetExpr(id, expression string) error {
	e.mu.Lock()
	defer e.mu.Unlock()
	c, ok := e.cells[id]
	if !ok {
		return fmt.Errorf("no cell %q", id)
	}
	if c.Expr == expression {
		return nil
	}
	// A self-reference (a = a+1) is detected when run, not when stored, so the
	// editor stays responsive; the run reports the cycle before executing.
	old := c.Version
	c.Expr = expression
	c.Version++
	e.invalid[id] = "expression changed"
	e.invalidateDependents(id)
	// Any request bound to the old dependency versions is obsolete now. This
	// includes requests for the edited cell itself: their results must go to
	// history only, never the current output.
	for _, rid := range e.runOrder {
		r := e.runs[rid]
		if r == nil || !r.Active || r.Obsolete {
			continue
		}
		if r.Snapshot[id] == old {
			r.Obsolete = true
			e.invalid[r.Target] = "upstream expression changed"
		}
	}
	// Snapshot covers the whole closure, so this loop also obsoletes requests
	// for downstream cells (a request for b snapshots a@old). A delivered task
	// is additionally guarded by currentKey, which catches outputs computed
	// against a closure that has since changed.
	// A finished output for the changed cell or its dependents is now stale;
	// status derivation compares the output key with the current closure, the
	// marker covers cells whose request was superseded before any reply.
	e.invalid[id] = "expression changed"
	e.touch()
	return nil
}

func (e *Engine) invalidateDependents(id string) {
	// Dependents' outputs become stale through version comparison; the marker
	// makes the reason visible and covers no-output running cells.
	seen := map[string]bool{}
	var walk func(string)
	walk = func(cur string) {
		for cid, c := range e.cells {
			if seen[cid] || cid == id {
				continue
			}
			p, err := expr.Parse(c.Expr)
			if err != nil {
				continue
			}
			for _, ref := range p.Refs {
				if ref == cur {
					seen[cid] = true
					e.invalid[cid] = "upstream changed"
					walk(cid)
					break
				}
			}
		}
	}
	walk(id)
}

// RemoveCell removes a cell. Existing runs keep their snapshot but refs to the
// cell will fail on new runs.
func (e *Engine) RemoveCell(id string) error {
	e.mu.Lock()
	defer e.mu.Unlock()
	if _, ok := e.cells[id]; !ok {
		return fmt.Errorf("no cell %q", id)
	}
	delete(e.cells, id)
	delete(e.invalid, id)
	e.reservedIDs = append(e.reservedIDs, id)
	kept := e.order[:0]
	for _, x := range e.order {
		if x != id {
			kept = append(kept, x)
		}
	}
	e.order = kept
	e.touch()
	return nil
}

// Move reorders cells. Order is presentation only: IDs and dependency meaning
// are untouched.
func (e *Engine) Move(id string, index int) error {
	e.mu.Lock()
	defer e.mu.Unlock()
	if index < 0 {
		index = 0
	}
	from := -1
	for i, x := range e.order {
		if x == id {
			from = i
			break
		}
	}
	if from < 0 {
		return fmt.Errorf("no cell %q", id)
	}
	if index > len(e.order)-1 {
		index = len(e.order) - 1
	}
	if index == from {
		return nil
	}
	next := make([]string, 0, len(e.order))
	for i, x := range e.order {
		if i != from {
			next = append(next, x)
		}
	}
	next = append(next, "")
	if index > len(next)-1 {
		index = len(next) - 1
	}
	copy(next[index+1:], next[index:])
	next[index] = id
	e.order = next
	e.touch()
	return nil
}

// closureResult is the pre-execution analysis of a cell.
type closureResult struct {
	order      []string // dependencies first, target last
	depKeysFor map[string][]string
	versions   map[string]int64
	cycle      []string
}

func (e *Engine) closure(target string) (*closureResult, error) {
	if _, ok := e.cells[target]; !ok {
		return nil, &RunError{Kind: "notfound", CellID: target, Message: "no cell " + target}
	}
	res := &closureResult{depKeysFor: map[string][]string{}, versions: map[string]int64{}}
	state := map[string]int{} // 0 unvisited, 1 visiting, 2 done
	var stack []string
	var visit func(id string) error
	visit = func(id string) error {
		c, ok := e.cells[id]
		if !ok {
			return &RunError{Kind: "missing", CellID: id, Message: "expression references missing cell " + id}
		}
		switch state[id] {
		case 1:
			// Build the cycle path from the stack.
			start := 0
			for i, x := range stack {
				if x == id {
					start = i
					break
				}
			}
			cyc := append([]string{}, stack[start:]...)
			cyc = append(cyc, id)
			return &RunError{Kind: "cycle", CellID: id, Cycle: cyc, Message: "cycle: " + strings.Join(cyc, " -> ")}
		case 2:
			return nil
		}
		p, err := expr.Parse(c.Expr)
		if err != nil {
			return &RunError{Kind: "parse", CellID: id, Message: fmt.Sprintf("cell %s: %v", id, err)}
		}
		state[id] = 1
		stack = append(stack, id)
		for _, ref := range p.Refs {
			if err := visit(ref); err != nil {
				return err
			}
		}
		stack = stack[:len(stack)-1]
		state[id] = 2
		res.order = append(res.order, id)
		res.depKeysFor[id] = p.Refs
		res.versions[id] = c.Version
		return nil
	}
	if err := visit(target); err != nil {
		return nil, err
	}
	return res, nil
}

func (e *Engine) keyFor(cellID string, exprText string, version int64, versions map[string]int64) string {
	// Key covers the cell's own version/expression and every version in its
	// dependency closure. Two requests share a task only when all of these match.
	parts := []string{cellID, fmt.Sprintf("%d", version), exprText}
	ids := make([]string, 0, len(versions))
	for id := range versions {
		if id == cellID {
			continue
		}
		ids = append(ids, id)
	}
	sort.Strings(ids)
	for _, id := range ids {
		parts = append(parts, fmt.Sprintf("%s=%d", id, versions[id]))
	}
	sum := sha256.Sum256([]byte(strings.Join(parts, "\x00")))
	return hex.EncodeToString(sum[:])[:16]
}

func (e *Engine) closureFor(id string, snap map[string]int64) ([]string, map[string]int64, error) {
	if _, ok := e.cells[id]; !ok {
		return nil, nil, fmt.Errorf("no cell %q", id)
	}
	seen := map[string]bool{}
	var order []string
	var visit func(x string) error
	visit = func(x string) error {
		if seen[x] {
			return nil
		}
		c, ok := e.cells[x]
		if !ok {
			return fmt.Errorf("missing cell %s", x)
		}
		p, err := expr.Parse(c.Expr)
		if err != nil {
			return err
		}
		seen[x] = true
		for _, ref := range p.Refs {
			if err := visit(ref); err != nil {
				return err
			}
		}
		order = append(order, x)
		return nil
	}
	if err := visit(id); err != nil {
		return nil, nil, err
	}
	ver := map[string]int64{}
	for _, x := range order {
		if v, ok := snap[x]; ok {
			ver[x] = v
		} else {
			ver[x] = e.cells[x].Version
		}
	}
	return order, ver, nil
}

func (e *Engine) currentKey(id string) string {
	c, ok := e.cells[id]
	if !ok {
		return ""
	}
	_, ver, err := e.closureFor(id, map[string]int64{})
	if err != nil {
		return ""
	}
	// ver holds versions in force now for the whole closure; keyFor includes
	// the cell's own version and expression separately.
	return e.keyFor(id, c.Expr, c.Version, ver)
}

// Run analyses the dependency closure, rejects cycles before creating anything,
// then creates/reuses shared tasks and binds the request to a version snapshot.
func (e *Engine) Run(target string) (*RunResult, *RunError) {
	e.mu.Lock()
	defer e.mu.Unlock()
	cl, err := e.closure(target)
	if err != nil {
		re, ok := err.(*RunError)
		if !ok {
			re = &RunError{Kind: "error", CellID: target, Message: err.Error()}
		}
		return nil, re
	}
	e.nextRun++
	runID := fmt.Sprintf("r%d", e.nextRun)
	snap := map[string]int64{}
	for _, id := range cl.order {
		snap[id] = e.cells[id].Version
	}
	keys := map[string]string{}
	for _, id := range cl.order {
		// key versions are restricted to this cell's own closure, all taken
		// from the frozen snapshot.
		c := e.cells[id]
		_, cv, err := e.closureFor(id, snap)
		if err != nil {
			return nil, &RunError{Kind: "error", CellID: target, Message: err.Error()}
		}
		keys[id] = e.keyFor(id, c.Expr, snap[id], cv)
	}
	r := &Run{
		ID: runID, Target: target, TargetVersion: snap[target],
		Snapshot: snap, Closure: append([]string{}, cl.order...),
		TaskKeys: keys, Active: true, CreatedAt: time.Now(),
	}
	e.runs[runID] = r
	e.runOrder = append(e.runOrder, runID)

	for _, id := range cl.order {
		key := keys[id]
		t, exists := e.tasks[key]
		if exists && t.State == "cancelled" {
			// A stopped computation is not silently revived; create a fresh
			// record under the same deterministic key and drop the old order
			// entry so the UI does not list it twice.
			t = nil
			exists = false
			e.dropTaskOrder(key)
		}
		if !exists {
			c := e.cells[id]
			depKeys := map[string]string{}
			for _, dep := range cl.depKeysFor[id] {
				depKeys[dep] = keys[dep]
			}
			dv := map[string]int64{}
			_, cv, _ := e.closureFor(id, snap)
			for k, v := range cv {
				dv[k] = v
			}
			t = &Task{Key: key, CellID: id, Version: snap[id], Expr: c.Expr,
				Bucket: c.Delay, State: "waiting", Users: map[string]bool{},
				DepKeys: depKeys, DepVersions: dv}
			e.tasks[key] = t
			e.taskOrder = append(e.taskOrder, key)
		}
		t.Users[runID] = true
	}
	e.refreshReady()
	e.touch()
	e.finalizeDeliveredRuns()
	return &RunResult{RunID: runID, Target: target, Closure: r.Closure, Snapshot: snap, Status: e.stateLocked()}, nil
}

func (e *Engine) dropTaskOrder(key string) {
	kept := e.taskOrder[:0]
	for _, k := range e.taskOrder {
		if k != key {
			kept = append(kept, k)
		}
	}
	e.taskOrder = kept
}

func (e *Engine) refreshReady() {
	for _, key := range e.taskOrder {
		t := e.tasks[key]
		if t == nil || t.State != "waiting" {
			continue
		}
		ready := true
		for _, dk := range t.DepKeys {
			d := e.tasks[dk]
			if d == nil || d.State != "delivered" {
				ready = false
				break
			}
		}
		if ready {
			t.State = "ready"
		}
	}
}

// finalizeDeliveredRuns marks requests inactive once none of their tasks can
// still produce a reply. A superseded (obsolete) request follows the same rule:
// its replies go to history only, but it stops being "in flight" when they
// have all arrived or were cancelled.
func (e *Engine) finalizeDeliveredRuns() {
	for _, rid := range e.runOrder {
		r := e.runs[rid]
		if r == nil || !r.Active || r.Cancelled {
			continue
		}
		done := true
		for _, k := range r.TaskKeys {
			t := e.tasks[k]
			if t == nil {
				continue
			}
			if t.State != "delivered" && t.State != "cancelled" {
				done = false
				break
			}
		}
		if !done {
			continue
		}
		r.Active = false
		if r.Obsolete {
			r.Outcome = "superseded"
		} else {
			r.Outcome = "success"
			if t := e.tasks[r.TaskKeys[r.Target]]; t != nil && t.Error != "" {
				r.Outcome = "failed"
			}
			// Outputs were applied per task; a final safety refresh ensures the
			// target reflects the delivered task.
			e.applyTaskOutput(e.tasks[r.TaskKeys[r.Target]])
		}
	}
}

func (e *Engine) applyTaskOutput(t *Task) {
	if t == nil || t.State != "delivered" {
		return
	}
	c := e.cells[t.CellID]
	if c == nil {
		return
	}
	if e.currentKey(t.CellID) != t.Key {
		// Old/obsolete result: history only, never the current output.
		return
	}
	// The task's output may already have been consumed by a *different* run
	// whose request is now obsolete (for example, an upstream edit that did
	// not change this cell's own closure). In that case the output is not a
	// result of any live request and must not be presented as the current one.
	live := false
	for _, rid := range e.runOrder {
		r := e.runs[rid]
		if r == nil || !r.Active || r.Obsolete || r.Cancelled {
			continue
		}
		if k, ok := r.TaskKeys[t.CellID]; ok && k == t.Key {
			live = true
			break
		}
	}
	if !live {
		return
	}
	status := StatusLatest
	if t.Error != "" {
		status = StatusFailed
	}
	val := t.Value
	c.Output = &Output{Status: status, Value: val, Error: t.Error,
		Version: t.Version, DepVersions: t.DepVersions, Key: t.Key}
	delete(e.invalid, t.CellID)
}

func (e *Engine) appendHistory(t *Task, status, runID, note string) {
	c := e.cells[t.CellID]
	if c == nil {
		return
	}
	val := t.Value
	entry := HistoryEntry{RunID: runID, Runs: note, Status: status, Value: val, Error: t.Error,
		Version: t.Version, DepVersions: t.DepVersions, At: time.Now(), Note: note}
	c.History = append(c.History, entry)
	if len(c.History) > 64 {
		c.History = c.History[len(c.History)-64:]
	}
}

// Release delivers every ready reply in a delay bucket, cascading within that
// bucket. Tasks in other buckets remain held. It returns the released task keys.
func (e *Engine) Release(bucket string) (*ReleaseResult, error) {
	e.mu.Lock()
	defer e.mu.Unlock()
	if err := validateDelay(bucket); err != nil {
		return nil, err
	}
	var released []string
	progress := true
	for progress {
		progress = false
		e.refreshReady()
		for _, key := range e.taskOrder {
			t := e.tasks[key]
			if t == nil || t.State != "ready" || t.Bucket != bucket {
				continue
			}
			e.deliver(t)
			released = append(released, key)
			progress = true
		}
	}
	e.finalizeDeliveredRuns()
	e.touch()
	return &ReleaseResult{Bucket: bucket, Released: released, State: e.stateLocked()}, nil
}

func (e *Engine) deliver(t *Task) {
	c := e.cells[t.CellID]
	if c == nil {
		t.State = "cancelled"
		return
	}
	if t.State != "ready" {
		return
	}
	p, err := expr.Parse(t.Expr)
	if err != nil {
		t.Error = err.Error()
	} else {
		value, evalErr := p.Eval(func(id string) (int64, error) {
			dk, ok := t.DepKeys[id]
			if !ok {
				return 0, fmt.Errorf("missing dependency %s", id)
			}
			d := e.tasks[dk]
			if d == nil || d.State != "delivered" {
				return 0, fmt.Errorf("dependency %s not delivered", id)
			}
			if d.Error != "" {
				return 0, fmt.Errorf("dependency %s failed", id)
			}
			if d.Value == nil {
				return 0, fmt.Errorf("dependency %s has no value", id)
			}
			return *d.Value, nil
		})
		if evalErr != nil {
			t.Error = evalErr.Error()
		} else {
			v := value
			t.Value = &v
		}
	}
	t.State = "delivered"
	users := make([]string, 0, len(t.Users))
	for u := range t.Users {
		if r := e.runs[u]; r != nil && !r.Cancelled {
			users = append(users, u)
		}
	}
	sort.Strings(users)
	runID, note := "", ""
	if len(users) > 0 {
		runID = users[0]
		note = strings.Join(users, ",")
	}
	status := "success"
	if t.Error != "" {
		status = "failed"
	}
	e.appendHistory(t, status, runID, note)
	e.applyTaskOutput(t)
}

// Cancel cancels the newest active request for a cell. Shared dependency tasks
// survive while other runs still list them as users; a task whose last user
// disappears is cancelled (stopped) rather than left releasable.
func (e *Engine) Cancel(target string) (*CancelResult, error) {
	e.mu.Lock()
	defer e.mu.Unlock()
	var chosen *Run
	for _, rid := range e.runOrder {
		r := e.runs[rid]
		// A superseded (obsolete) request is still in flight: its replies will
		// only reach history, but cancelling it must still be possible.
		if r != nil && r.Target == target && r.Active && !r.Cancelled {
			chosen = r
		}
	}
	if chosen == nil {
		res := &CancelResult{Message: fmt.Sprintf("no active request for %s", target), State: e.stateLocked()}
		e.touch()
		return res, nil
	}
	chosen.Active = false
	chosen.Cancelled = true
	chosen.Outcome = "cancelled"
	stop := 0
	for _, key := range chosen.TaskKeys {
		t := e.tasks[key]
		if t == nil {
			continue
		}
		delete(t.Users, chosen.ID)
		if len(t.Users) == 0 && t.State != "delivered" {
			t.State = "cancelled"
			stop++
			// A cancelled computation gets a cancelled history entry so the
			// attempt is visible after reopening.
			e.appendHistory(t, "cancelled", chosen.ID, "run "+chosen.ID+" cancelled")
		}
	}
	// Cancellation leaves any previously delivered output untouched. If the
	// cell had no output, the UI falls back to idle rather than showing a fake
	// "running" state.
	e.finalizeDeliveredRuns()
	e.touch()
	return &CancelResult{RunID: chosen.ID, Cancelled: true,
		Message: fmt.Sprintf("cancelled %s; stopped %d unshared task(s)", chosen.ID, stop),
		State:   e.stateLocked()}, nil
}

// RemoveRun removes a finished request from the live list. It does not touch
// history or outputs. Live or obsolete-but-pending requests cannot be removed;
// cancel them instead so shared tasks release correctly.
func (e *Engine) RemoveRun(runID string) (*CancelResult, error) {
	e.mu.Lock()
	defer e.mu.Unlock()
	r := e.runs[runID]
	if r == nil {
		return &CancelResult{Message: "no request " + runID, State: e.stateLocked()}, nil
	}
	if r.Active && !r.Cancelled {
		return &CancelResult{Message: "request is still pending; cancel it instead", State: e.stateLocked()}, nil
	}
	delete(e.runs, runID)
	kept := e.runOrder[:0]
	for _, id := range e.runOrder {
		if id != runID {
			kept = append(kept, id)
		}
	}
	e.runOrder = kept
	e.touch()
	return &CancelResult{Message: "removed " + runID + " from the request list", State: e.stateLocked()}, nil
}

// stateLocked builds the API state. Caller holds mu.
func (e *Engine) stateLocked() StateView {
	st := StateView{Revision: e.revision, Order: append([]string{}, e.order...),
		Cells: []CellView{}, Runs: []RunView{}, Tasks: []TaskView{}, Buckets: []BucketView{}}
	// Dependencies in presentation order, then any cells not in order.
	ids := append([]string{}, e.order...)
	seen := map[string]bool{}
	for _, id := range ids {
		seen[id] = true
	}
	extra := make([]string, 0)
	for id := range e.cells {
		if !seen[id] {
			extra = append(extra, id)
		}
	}
	sort.Strings(extra)
	ids = append(ids, extra...)
	for _, id := range ids {
		c := e.cells[id]
		if c == nil {
			continue
		}
		status := e.statusFor(c)
		var out *Output
		if c.Output != nil {
			cp := *c.Output
			cp.Status = status
			out = &cp
		}
		var hist []HistoryEntry
		if len(c.History) > 0 {
			hist = append([]HistoryEntry{}, c.History...)
		}
		st.Cells = append(st.Cells, CellView{ID: c.ID, Name: c.Name, Expr: c.Expr,
			Delay: c.Delay, Version: c.Version, Status: status, Output: out, History: hist})
	}
	for _, rid := range e.runOrder {
		r := e.runs[rid]
		if r == nil {
			continue
		}
		// Live (active), superseded-but-pending (obsolete) and cancelled
		// requests stay listed so the user can see what is in flight and can
		// cancel or remove it. Fully finished non-obsolete requests drop off
		// the live list; their results are in history.
		if !r.Active && !r.Obsolete && !r.Cancelled {
			continue
		}
		st.Runs = append(st.Runs, RunView{ID: r.ID, Target: r.Target,
			TargetVersion: r.TargetVersion, Snapshot: r.Snapshot,
			Closure: r.Closure, Active: r.Active, Obsolete: r.Obsolete,
			Cancelled: r.Cancelled, Outcome: r.Outcome})
	}
	buckets := map[string]*BucketView{"0": {Bucket: "0"}, "250": {Bucket: "250"}, "800": {Bucket: "800"}}
	for _, key := range e.taskOrder {
		t := e.tasks[key]
		if t == nil {
			continue
		}
		users := []string{}
		for u := range t.Users {
			users = append(users, u)
		}
		sort.Strings(users)
		st.Tasks = append(st.Tasks, TaskView{Key: t.Key, CellID: t.CellID,
			Version: t.Version, Bucket: t.Bucket, State: t.State, UserRuns: users,
			Value: t.Value, Error: t.Error, DepVersions: t.DepVersions,
			DepKeys: t.DepKeys})
		if b := buckets[t.Bucket]; b != nil {
			switch t.State {
			case "ready":
				b.Ready++
				b.Tasks = append(b.Tasks, t.Key)
			case "waiting":
				b.Waiting++
				b.Tasks = append(b.Tasks, t.Key)
			}
		}
	}
	for _, d := range []string{"0", "250", "800"} {
		st.Buckets = append(st.Buckets, *buckets[d])
	}
	return st
}

func (e *Engine) statusFor(c *Cell) string {
	// A live request for this cell dominates, whatever its previous output.
	if e.isLive(c.ID) {
		return StatusRunning
	}
	if c.Output != nil {
		if e.currentKey(c.ID) != c.Output.Key {
			// The output was produced by a task with a different cell or
			// dependency version, so it is no longer current.
			return StatusStale
		}
		valid := c.Output.Version == c.Version
		if valid {
			// Compare the closure versions recorded with the output against the
			// versions in force now.
			_, curVer, err := e.closureFor(c.ID, map[string]int64{})
			if err != nil {
				valid = false
			} else {
				for id, v := range curVer {
					if id == c.ID {
						continue
					}
					if got, ok := c.Output.DepVersions[id]; !ok || got != v {
						valid = false
						break
					}
				}
			}
		}
		if !valid {
			return StatusStale
		}
		if c.Output.Error != "" {
			return StatusFailed
		}
		return StatusLatest
	}
	if _, ok := e.invalid[c.ID]; ok {
		return StatusStale
	}
	return StatusIdle
}

// State returns a snapshot for the API.
func (e *Engine) State() StateView {
	e.mu.Lock()
	defer e.mu.Unlock()
	e.refreshReady()
	return e.stateLocked()
}

// Cell returns a single cell view, if present.
func (e *Engine) Cell(id string) (CellView, bool) {
	e.mu.Lock()
	defer e.mu.Unlock()
	c, ok := e.cells[id]
	if !ok {
		return CellView{}, false
	}
	st := e.stateLocked()
	for _, cv := range st.Cells {
		if cv.ID == id {
			return cv, true
		}
	}
	_ = c
	return CellView{}, false
}

// --- persistence ---

type persisted struct {
	Schema   int             `json:"schema"`
	Order    []string        `json:"order"`
	Cells    []persistedCell `json:"cells"`
	Reserved []string        `json:"reservedIds,omitempty"`
	Runs     []RunView       `json:"runs,omitempty"` // informational; not restored
}

type persistedCell struct {
	ID      string         `json:"id"`
	Name    string         `json:"name"`
	Expr    string         `json:"expr"`
	Delay   string         `json:"delay"`
	Version int64          `json:"version"`
	Output  *Output        `json:"output,omitempty"`
	History []HistoryEntry `json:"history,omitempty"`
}

// Save writes expressions, labels, delays and history. Running tasks and live
// requests are not saved: they have no execution context after reopening.
func (e *Engine) Save(path string) error {
	e.mu.Lock()
	defer e.mu.Unlock()
	doc := persisted{Schema: 1, Order: append([]string{}, e.order...),
		Reserved: append([]string{}, e.reservedIDs...)}
	for _, id := range e.order {
		c := e.cells[id]
		if c == nil {
			continue
		}
		doc.Cells = append(doc.Cells, persistedCell{ID: c.ID, Name: c.Name,
			Expr: c.Expr, Delay: c.Delay, Version: c.Version, Output: c.Output,
			History: append([]HistoryEntry{}, c.History...)})
	}
	b, err := json.MarshalIndent(doc, "", "  ")
	if err != nil {
		return err
	}
	if dir := filepath.Dir(path); dir != "." {
		if err := os.MkdirAll(dir, 0o755); err != nil {
			return err
		}
	}
	tmp := path + ".tmp"
	if err := os.WriteFile(tmp, b, 0o644); err != nil {
		return err
	}
	return os.Rename(tmp, path)
}

// Load replaces the notebook with the saved document. Any prior live runs and
// tasks are discarded, so a reloaded notebook never pretends to be running.
func (e *Engine) Load(path string) error {
	b, err := os.ReadFile(path)
	if err != nil {
		return err
	}
	var doc persisted
	if err := json.Unmarshal(b, &doc); err != nil {
		return err
	}
	if doc.Schema != 1 {
		return fmt.Errorf("unsupported notebook schema %d", doc.Schema)
	}
	e.mu.Lock()
	defer e.mu.Unlock()
	e.cells = map[string]*Cell{}
	e.runs = map[string]*Run{}
	e.tasks = map[string]*Task{}
	e.invalid = map[string]string{}
	e.reservedIDs = append([]string{}, doc.Reserved...)
	e.runOrder = nil
	e.order = nil
	e.nextRun = 0
	for _, pc := range doc.Cells {
		if !validID(pc.ID) {
			return fmt.Errorf("invalid cell id %q in saved notebook", pc.ID)
		}
		delay := pc.Delay
		if err := validateDelay(delay); err != nil {
			delay = "0"
		}
		c := &Cell{ID: pc.ID, Name: pc.Name, Expr: pc.Expr, Delay: delay,
			Version: pc.Version, Output: pc.Output,
			History: append([]HistoryEntry{}, pc.History...)}
		if c.Version < 1 {
			c.Version = 1
		}
		if c.Name == "" {
			c.Name = c.ID
		}
		e.cells[c.ID] = c
	}
	// Preserve saved order; append any missing IDs deterministically.
	seen := map[string]bool{}
	for _, id := range doc.Order {
		if c := e.cells[id]; c != nil && !seen[id] {
			e.order = append(e.order, id)
			seen[id] = true
		}
	}
	for _, pc := range doc.Cells {
		if !seen[pc.ID] {
			e.order = append(e.order, pc.ID)
			seen[pc.ID] = true
		}
	}
	for _, c := range e.cells {
		if len(c.ID) > 1 && c.ID[0] == 'c' {
			var n int
			if _, err := fmt.Sscanf(c.ID, "c%d", &n); err == nil && n > e.nextID {
				e.nextID = n
			}
		}
	}
	e.touch()
	return nil
}

// Reset clears everything (used by tests and the New Notebook UI action).
func (e *Engine) Reset() {
	e.mu.Lock()
	defer e.mu.Unlock()
	e.cells = map[string]*Cell{}
	e.runs = map[string]*Run{}
	e.tasks = map[string]*Task{}
	e.invalid = map[string]string{}
	e.reservedIDs = nil
	e.order = nil
	e.runOrder = nil
	e.nextID = 0
	e.nextRun = 0
	e.touch()
}

// ErrNotFound reports a missing cell for HTTP handlers.
func ErrNotFound(id string) error { return fmt.Errorf("no cell %q", id) }
