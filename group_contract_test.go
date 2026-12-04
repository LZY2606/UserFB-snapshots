package tasks

import (
	"errors"
	"sync"
	"sync/atomic"
	"testing"
	"time"

	"github.com/madflojo/tasks/task_support/taskcheck"
)

// groupTestTimeout bounds every channel/condition wait in the contract tests.
// Synchronization is channel- and state-driven; this is only a failure deadline.
const groupTestTimeout = 3 * time.Second

// groupGate is a channel barrier: Signal closes Started once when the callback
// enters; Release closes Release to let the callback finish.
type groupGate struct {
	started     chan struct{}
	release     chan struct{}
	startOnce   sync.Once
	releaseOnce sync.Once
}

func newGroupGate() *groupGate {
	return &groupGate{started: make(chan struct{}), release: make(chan struct{})}
}

func (g *groupGate) Signal() { g.startOnce.Do(func() { close(g.started) }) }

func (g *groupGate) Started() <-chan struct{} { return g.started }

func (g *groupGate) Release() { g.releaseOnce.Do(func() { close(g.release) }) }

func (g *groupGate) Wait() { <-g.release }

func (g *groupGate) WaitStarted(c *taskcheck.C, msg string) bool {
	select {
	case <-g.started:
		return true
	case <-time.After(groupTestTimeout):
		c.Check(false, msg)
		return false
	}
}

// groupRecv waits for a signal channel and records a check on timeout.
func groupRecv(c *taskcheck.C, ch <-chan struct{}, msg string) bool {
	select {
	case <-ch:
		return true
	case <-time.After(groupTestTimeout):
		c.Check(false, msg)
		return false
	}
}

// groupWaitUntil polls a scheduler-state condition (never a fixed sleep guess).
func groupWaitUntil(c *taskcheck.C, cond func() bool, msg string) bool {
	deadline := time.Now().Add(groupTestTimeout)
	for {
		if cond() {
			return true
		}
		if time.Now().After(deadline) {
			c.Check(false, msg)
			return false
		}
		time.Sleep(2 * time.Millisecond)
	}
}

func groupScheduledTask(c *taskcheck.C, schd *Scheduler, id string) *Task {
	schd.mu.RLock()
	defer schd.mu.RUnlock()
	t := schd.tasks[id]
	c.Check(t != nil, "scheduled task %q should exist", id)
	return t
}

func groupQueueIDs(schd *Scheduler) []string {
	schd.mu.RLock()
	defer schd.mu.RUnlock()
	ids := make([]string, 0, len(schd.waitQueue))
	for _, ticket := range schd.waitQueue {
		ids = append(ids, ticket.task.id)
	}
	return ids
}

func groupCheckQueue(c *taskcheck.C, schd *Scheduler, want []string, msg string) {
	got := groupQueueIDs(schd)
	c.Check(len(got) == len(want), "%s: queue length want %d got %d (queue=%v)", msg, len(want), len(got), got)
	for i, wantID := range want {
		if i < len(got) {
			c.Check(got[i] == wantID, "%s: queue[%d] want %q got %q (queue=%v)", msg, i, wantID, got[i], got)
		}
	}
}

func groupWaitingLen(schd *Scheduler) int {
	schd.mu.RLock()
	defer schd.mu.RUnlock()
	return len(schd.waiting)
}

func groupWaitingSeq(schd *Scheduler, task *Task) (uint64, bool) {
	schd.mu.RLock()
	defer schd.mu.RUnlock()
	ticket := schd.waiting[task]
	if ticket == nil {
		return 0, false
	}
	return ticket.seq, true
}

func groupInflight(schd *Scheduler, task *Task) int {
	schd.mu.RLock()
	defer schd.mu.RUnlock()
	return schd.inflight[task]
}

func groupUsed(schd *Scheduler, name string) (limit, used int, ok bool) {
	schd.mu.RLock()
	defer schd.mu.RUnlock()
	group, exists := schd.groups[name]
	if !exists {
		return 0, 0, false
	}
	return group.limit, group.used, true
}

func groupAllZero(schd *Scheduler, names ...string) bool {
	for _, name := range names {
		if _, used, ok := groupUsed(schd, name); !ok || used != 0 {
			return false
		}
	}
	return true
}

// groupDue triggers one controlled due event on a scheduled task, fixing enqueue
// order independently of the wall-clock timer.
func groupDue(schd *Scheduler, task *Task) { schd.execTask(task) }

// TestGroupAdmission covers atomic multi-group grants, head-of-line bypass with
// FIFO grant order, ungrouped tasks and real timer-triggered admission.
func TestGroupAdmission(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		// Phase 1: a due execution reserves every required group atomically.
		{
			schd := newTestScheduler(t)
			c.Check(schd.SetGroupLimit("tenant-red", 1) == nil, "declare tenant-red")
			c.Check(schd.SetGroupLimit("mail", 1) == nil, "declare mail")

			aGate := newGroupGate()
			var aRuns atomic.Int32
			c.Check(schd.AddWithID("adm-A", &Task{
				Interval: time.Hour,
				Groups:   []string{"tenant-red", "mail"},
				TaskFunc: func() error {
					aRuns.Add(1)
					aGate.Signal()
					aGate.Wait()
					return nil
				},
			}) == nil, "add multi-group task A")
			taskA := groupScheduledTask(c, schd, "adm-A")

			groupDue(schd, taskA)
			c.Check(aGate.WaitStarted(c, "multi-group A was granted and started"), "A started")
			limit, used, ok := groupUsed(schd, "tenant-red")
			c.Check(ok && limit == 1 && used == 1, "tenant-red held by A atomically (limit=%d used=%d ok=%v)", limit, used, ok)
			limit, used, ok = groupUsed(schd, "mail")
			c.Check(ok && limit == 1 && used == 1, "mail held by A atomically together with tenant-red (limit=%d used=%d)", limit, used)
			c.Check(aRuns.Load() == 1, "A ran exactly once")

			// A saturates both groups; a single-group task must wait rather than
			// receive a partial reservation through some other path.
			xRan := make(chan struct{}, 1)
			c.Check(schd.AddWithID("adm-X", &Task{
				Interval: time.Hour,
				Groups:   []string{"tenant-red"},
				TaskFunc: func() error { xRan <- struct{}{}; return nil },
			}) == nil, "add tenant-red waiter X")
			taskX := groupScheduledTask(c, schd, "adm-X")
			groupDue(schd, taskX)
			groupCheckQueue(c, schd, []string{"adm-X"}, "saturated tenant-red queues X")
			select {
			case <-xRan:
				c.Check(false, "X must not run while tenant-red is full")
			default:
				c.Check(true, "X has not run while capacity is saturated")
			}

			aGate.Release()
			groupWaitUntil(c, func() bool { return groupAllZero(schd, "tenant-red", "mail") }, "phase 1 slots released")
			groupRecv(c, xRan, "X should be granted after A releases tenant-red")
			groupWaitUntil(c, func() bool { return len(groupQueueIDs(schd)) == 0 }, "X ticket drained")
		}

		// Phase 2: blocked queue head is bypassed by a runnable later ticket, but a
		// newcomer with the head's groups cannot overtake it once capacity returns.
		{
			schd := newTestScheduler(t)
			for _, name := range []string{"mail", "export", "tenant-red", "tenant-blue"} {
				c.Check(schd.SetGroupLimit(name, 1) == nil, "declare group "+name)
			}

			holdMail := newGroupGate()
			holdExport := newGroupGate()
			c.Check(schd.AddWithID("hold-mail", &Task{
				Interval: time.Hour, Groups: []string{"mail"},
				TaskFunc: func() error { holdMail.Signal(); holdMail.Wait(); return nil },
			}) == nil, "add mail holder")
			c.Check(schd.AddWithID("hold-export", &Task{
				Interval: time.Hour, Groups: []string{"export"},
				TaskFunc: func() error { holdExport.Signal(); holdExport.Wait(); return nil },
			}) == nil, "add export holder")
			taskHoldMail := groupScheduledTask(c, schd, "hold-mail")
			taskHoldExport := groupScheduledTask(c, schd, "hold-export")
			groupDue(schd, taskHoldMail)
			groupDue(schd, taskHoldExport)
			c.Check(holdMail.WaitStarted(c, "mail holder started"), "mail holder running")
			c.Check(holdExport.WaitStarted(c, "export holder started"), "export holder running")

			aGate := newGroupGate()
			bGate := newGroupGate()
			dGate := newGroupGate()
			c.Check(schd.AddWithID("ord-A", &Task{
				Interval: time.Hour, Groups: []string{"tenant-red", "mail"},
				TaskFunc: func() error { aGate.Signal(); aGate.Wait(); return nil },
			}) == nil, "add A [tenant-red,mail]")
			c.Check(schd.AddWithID("ord-B", &Task{
				Interval: time.Hour, Groups: []string{"tenant-blue", "export"},
				TaskFunc: func() error { bGate.Signal(); bGate.Wait(); return nil },
			}) == nil, "add B [tenant-blue,export]")
			taskA := groupScheduledTask(c, schd, "ord-A")
			taskB := groupScheduledTask(c, schd, "ord-B")
			groupDue(schd, taskA)
			groupDue(schd, taskB)
			groupCheckQueue(c, schd, []string{"ord-A", "ord-B"}, "controlled enqueue order")
			seqA, okA := groupWaitingSeq(schd, taskA)
			c.Check(okA && seqA > 0, "A holds a sequence number")

			// Export capacity returns: the sweep skips blocked head A and grants B.
			holdExport.Release()
			c.Check(bGate.WaitStarted(c, "B granted by bypass sweep while A blocks on mail"), "B bypasses blocked A")
			groupCheckQueue(c, schd, []string{"ord-A"}, "A remains queue head after B bypass")
			limit, used, ok := groupUsed(schd, "export")
			c.Check(ok && limit == 1 && used == 1, "B now holds export (used=%d)", used)
			limit, used, ok = groupUsed(schd, "tenant-blue")
			c.Check(ok && used == 1, "B holds tenant-blue (used=%d)", used)
			select {
			case <-aGate.Started():
				c.Check(false, "A must still be waiting on full mail")
			default:
				c.Check(true, "A did not start while mail is full")
			}

			// A new same-condition task D enters behind A.
			c.Check(schd.AddWithID("ord-D", &Task{
				Interval: time.Hour, Groups: []string{"tenant-red", "mail"},
				TaskFunc: func() error { dGate.Signal(); dGate.Wait(); return nil },
			}) == nil, "add newcomer D same groups as A")
			taskD := groupScheduledTask(c, schd, "ord-D")
			groupDue(schd, taskD)
			groupCheckQueue(c, schd, []string{"ord-A", "ord-D"}, "D queues behind A")
			seqD, okD := groupWaitingSeq(schd, taskD)
			c.Check(okD && seqD > seqA, "D sequence %d follows A sequence %d", seqD, seqA)

			// Mail capacity returns: A (oldest runnable) is granted before D.
			holdMail.Release()
			c.Check(aGate.WaitStarted(c, "A granted first when its capacity recovered"), "A granted before newer D")
			groupCheckQueue(c, schd, []string{"ord-D"}, "D remains queued after A grant")
			select {
			case <-dGate.Started():
				c.Check(false, "D overtook A")
			default:
				c.Check(true, "D did not overtake A")
			}

			// A completes, then D is granted. Everyone releases their barriers.
			aGate.Release()
			c.Check(dGate.WaitStarted(c, "D granted after A completes"), "D eventually granted in FIFO order")
			bGate.Release()
			dGate.Release()
			groupWaitUntil(c, func() bool {
				return groupAllZero(schd, "mail", "export", "tenant-red", "tenant-blue")
			}, "phase 2 all slots released")
			groupCheckQueue(c, schd, nil, "phase 2 queue drained")
		}

		// Phase 3: a real timer-triggered grouped execution is admitted.
		{
			schd := newTestScheduler(t)
			c.Check(schd.SetGroupLimit("real-mail", 1) == nil, "declare real-mail")
			realRan := make(chan struct{}, 16)
			c.Check(schd.AddWithID("real-timer", &Task{
				Interval: 20 * time.Millisecond,
				Groups:   []string{"real-mail"},
				TaskFunc: func() error {
					select {
					case realRan <- struct{}{}:
					default:
					}
					return nil
				},
			}) == nil, "add real timer grouped task")
			groupRecv(c, realRan, "real timer triggered grouped task")
			schd.Stop()
		}

		// Phase 4: a task without groups runs even when every declared group is full.
		{
			schd := newTestScheduler(t)
			c.Check(schd.SetGroupLimit("sat", 1) == nil, "declare saturated group")
			holder := newGroupGate()
			c.Check(schd.AddWithID("sat-holder", &Task{
				Interval: time.Hour, Groups: []string{"sat"},
				TaskFunc: func() error { holder.Signal(); holder.Wait(); return nil },
			}) == nil, "add saturation holder")
			groupDue(schd, groupScheduledTask(c, schd, "sat-holder"))
			c.Check(holder.WaitStarted(c, "saturation holder started"), "holder running")

			plainRan := make(chan struct{}, 1)
			c.Check(schd.AddWithID("plain", &Task{
				Interval: time.Hour,
				TaskFunc: func() error { plainRan <- struct{}{}; return nil },
			}) == nil, "add ungrouped task")
			groupDue(schd, groupScheduledTask(c, schd, "plain"))
			groupRecv(c, plainRan, "ungrouped task runs despite saturated groups")

			holder.Release()
			groupWaitUntil(c, func() bool { return groupAllZero(schd, "sat") }, "phase 4 slots released")
		}
	})
}

// TestGroupMutation covers group/limit validation and errors.Is identity,
// atomic rejection of invalid updates, independent Groups copies across the
// configuration APIs, runtime scale-down/scale-up and waiting-ticket group edits.
func TestGroupMutation(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		// Phase M1: SetGroupLimit validation, create/update and the zero pause value.
		{
			schd := newTestScheduler(t)
			c.Check(errors.Is(schd.SetGroupLimit("", 1), ErrInvalidGroup), "empty group name is ErrInvalidGroup")
			c.Check(errors.Is(schd.SetGroupLimit("negative", -1), ErrInvalidGroup), "negative limit is ErrInvalidGroup")
			schd.mu.RLock()
			_, emptyNameCreated := schd.groups[""]
			_, negativeCreated := schd.groups["negative"]
			schd.mu.RUnlock()
			c.Check(!emptyNameCreated && !negativeCreated, "rejected SetGroupLimit creates no state")

			c.Check(schd.SetGroupLimit("g1", 0) == nil, "limit 0 creates paused group")
			limit, used, ok := groupUsed(schd, "g1")
			c.Check(ok && limit == 0 && used == 0, "paused group stored with limit 0 (got limit=%d)", limit)
			c.Check(schd.SetGroupLimit("g1", 3) == nil, "SetGroupLimit updates existing group")
			limit, _, ok = groupUsed(schd, "g1")
			c.Check(ok && limit == 3, "group limit updated to 3 (got %d)", limit)
		}

		// Phase M2: SetTaskGroups validation, sentinel identity and atomic commits.
		{
			schd := newTestScheduler(t)
			c.Check(schd.SetGroupLimit("g1", 2) == nil, "declare g1")
			c.Check(schd.AddWithID("mut-task", &Task{Interval: time.Hour, TaskFunc: func() error { return nil }}) == nil, "add mut-task")

			c.Check(errors.Is(schd.SetTaskGroups("missing-id", []string{"g1"}), ErrTaskNotFound), "unknown task is ErrTaskNotFound")
			c.Check(errors.Is(schd.SetTaskGroups("mut-task", []string{""}), ErrInvalidGroup), "empty group name is ErrInvalidGroup")
			c.Check(errors.Is(schd.SetTaskGroups("mut-task", []string{"g1", "g1"}), ErrInvalidGroup), "duplicate group is ErrInvalidGroup")
			c.Check(errors.Is(schd.SetTaskGroups("mut-task", []string{"ghost"}), ErrGroupUnknown), "undeclared group is ErrGroupUnknown")

			got, err := schd.Lookup("mut-task")
			c.Check(err == nil && len(got.Groups) == 0, "failed validation leaves task groups empty")

			c.Check(schd.SetTaskGroups("mut-task", []string{"g1"}) == nil, "valid group update succeeds")
			c.Check(errors.Is(schd.SetTaskGroups("mut-task", []string{"g1", "ghost"}), ErrGroupUnknown), "mixed valid+unknown rejected")
			got, _ = schd.Lookup("mut-task")
			c.Check(len(got.Groups) == 1 && got.Groups[0] == "g1", "rejected mixed update leaves [g1] untouched")

			c.Check(errors.Is(schd.SetTaskGroups("mut-task", []string{"g1", "g1"}), ErrInvalidGroup), "duplicate update rejected")
			got, _ = schd.Lookup("mut-task")
			c.Check(len(got.Groups) == 1 && got.Groups[0] == "g1", "rejected duplicate update leaves [g1] untouched")

			c.Check(schd.SetTaskGroups("mut-task", nil) == nil, "nil groups clears constraints")
			got, _ = schd.Lookup("mut-task")
			c.Check(len(got.Groups) == 0, "groups cleared after valid empty update")
			c.Check(schd.SetTaskGroups("mut-task", []string{}) == nil, "empty non-nil groups also clears")
		}

		// Phase M3: Groups slices are independent across Add, AddWithID, Clone,
		// Lookup and Tasks copies.
		{
			schd := newTestScheduler(t)
			c.Check(schd.SetGroupLimit("tenant", 2) == nil, "declare tenant")
			c.Check(schd.SetGroupLimit("mail", 2) == nil, "declare mail")

			source := []string{"tenant", "mail"}
			id, err := schd.Add(&Task{Interval: time.Hour, Groups: source, TaskFunc: func() error { return nil }})
			c.Check(err == nil && id != "", "Add accepts groups and generates id")
			source[0] = "caller-mutated"
			got, err := schd.Lookup(id)
			c.Check(err == nil, "Lookup after Add")
			c.Check(len(got.Groups) == 2 && got.Groups[0] == "tenant" && got.Groups[1] == "mail",
				"Add copies Groups independently of caller slice (got %v)", got.Groups)

			got.Groups[0] = "lookup-mutated"
			again, _ := schd.Lookup(id)
			c.Check(again.Groups[0] == "tenant", "Lookup returns an independent Groups slice")

			snapshot := schd.Tasks()
			c.Check(len(snapshot) == 1, "Tasks snapshot contains the task")
			snapshot[id].Groups[0] = "snapshot-mutated"
			again, _ = schd.Lookup(id)
			c.Check(again.Groups[0] == "tenant", "Tasks snapshot Groups slice is independent")

			scheduled := groupScheduledTask(c, schd, id)
			cloned := scheduled.Clone()
			c.Check(len(cloned.Groups) == 2 && cloned.Groups[1] == "mail", "Clone preserves Groups values")
			cloned.Groups[0] = "clone-mutated"
			again, _ = schd.Lookup(id)
			c.Check(again.Groups[0] == "tenant", "Clone Groups slice is independent of scheduled task")

			c.Check(schd.AddWithID("iso-id", &Task{
				Interval: time.Hour, Groups: []string{"tenant"}, TaskFunc: func() error { return nil },
			}) == nil, "AddWithID accepts groups")
			iso, err := schd.Lookup("iso-id")
			c.Check(err == nil && len(iso.Groups) == 1 && iso.Groups[0] == "tenant", "AddWithID preserves Groups copy")

			// A fresh Clone of the scheduled task is reusable as an AddWithID
			// template; mutating the template after Add cannot reach the scheduler.
			reuse := scheduled.Clone()
			c.Check(len(reuse.Groups) == 2 && reuse.Groups[0] == "tenant", "fresh Clone carries declared groups")
			c.Check(schd.AddWithID("reuse-id", reuse) == nil, "Clone output is reusable as AddWithID input")
			reuse.Groups[0] = "reuse-mutated"
			reused, err := schd.Lookup("reuse-id")
			c.Check(err == nil && len(reused.Groups) == 2 && reused.Groups[0] == "tenant" && reused.Groups[1] == "mail",
				"re-added clone keeps an independent Groups copy (got %v)", reused.Groups)
		}

		// Phase M4: lowering a limit under occupied capacity does not cancel
		// running instances and blocks new grants until occupancy drops; raising
		// the limit resumes the queue immediately.
		{
			schd := newTestScheduler(t)
			c.Check(schd.SetGroupLimit("scale-g", 2) == nil, "declare scale-g limit 2")
			h1 := newGroupGate()
			h2 := newGroupGate()
			c.Check(schd.AddWithID("scale-h1", &Task{
				Interval: time.Hour, Groups: []string{"scale-g"},
				TaskFunc: func() error { h1.Signal(); h1.Wait(); return nil },
			}) == nil, "add scale holder 1")
			c.Check(schd.AddWithID("scale-h2", &Task{
				Interval: time.Hour, Groups: []string{"scale-g"},
				TaskFunc: func() error { h2.Signal(); h2.Wait(); return nil },
			}) == nil, "add scale holder 2")
			groupDue(schd, groupScheduledTask(c, schd, "scale-h1"))
			groupDue(schd, groupScheduledTask(c, schd, "scale-h2"))
			c.Check(h1.WaitStarted(c, "holder 1 running"), "holder 1 started")
			c.Check(h2.WaitStarted(c, "holder 2 running"), "holder 2 started")
			_, used, ok := groupUsed(schd, "scale-g")
			c.Check(ok && used == 2, "two instances occupy scale-g (used=%d)", used)

			c.Check(schd.SetGroupLimit("scale-g", 1) == nil, "scale down to 1 while 2 run")
			limit, used, _ := groupUsed(schd, "scale-g")
			c.Check(limit == 1 && used == 2, "limit lowered but running occupancy untouched")

			wGate := newGroupGate()
			c.Check(schd.AddWithID("scale-w", &Task{
				Interval: time.Hour, Groups: []string{"scale-g"},
				TaskFunc: func() error { wGate.Signal(); wGate.Wait(); return nil },
			}) == nil, "add scale waiter")
			taskW := groupScheduledTask(c, schd, "scale-w")
			groupDue(schd, taskW)
			groupCheckQueue(c, schd, []string{"scale-w"}, "waiter queued when occupancy exceeds new limit")
			select {
			case <-wGate.Started():
				c.Check(false, "waiter granted despite over-new-limit occupancy")
			default:
				c.Check(true, "no new grant while occupancy is above lowered limit")
			}

			// One holder finishes: occupancy 1 still equals the new limit, so the
			// waiter (needs one more slot) remains blocked.
			h1.Release()
			groupWaitUntil(c, func() bool {
				_, used, _ := groupUsed(schd, "scale-g")
				return used == 1
			}, "one scale holder released")
			groupCheckQueue(c, schd, []string{"scale-w"}, "waiter still blocked at limit 1 with one occupant")

			// The second holder finishes; capacity now fits the waiter.
			h2.Release()
			c.Check(wGate.WaitStarted(c, "waiter granted once occupancy dropped below limit"), "scale-down pressure released")
			_, used, _ = groupUsed(schd, "scale-g")
			c.Check(used == 1, "waiter now holds the single slot (used=%d)", used)

			// Raising the limit with a running waiter is accepted and keeps state.
			c.Check(schd.SetGroupLimit("scale-g", 3) == nil, "scale up to 3")
			wGate.Release()
			groupWaitUntil(c, func() bool { return groupAllZero(schd, "scale-g") }, "scale phase slots released")
		}

		// Phase M5: SetTaskGroups rewrites a waiting ticket's groups in place and
		// keeps its original sequence; a paused (zero) group blocks and a later
		// limit raise grants the ticket.
		{
			schd := newTestScheduler(t)
			c.Check(schd.SetGroupLimit("wc-mail", 1) == nil, "declare wc-mail")
			c.Check(schd.SetGroupLimit("wc-export", 1) == nil, "declare wc-export")
			c.Check(schd.SetGroupLimit("wc-paused", 0) == nil, "declare paused group")

			mailHolder := newGroupGate()
			c.Check(schd.AddWithID("wc-mail-holder", &Task{
				Interval: time.Hour, Groups: []string{"wc-mail"},
				TaskFunc: func() error { mailHolder.Signal(); mailHolder.Wait(); return nil },
			}) == nil, "add mail holder for group edit")
			groupDue(schd, groupScheduledTask(c, schd, "wc-mail-holder"))
			c.Check(mailHolder.WaitStarted(c, "mail holder started"), "mail holder occupies wc-mail")

			wGate := newGroupGate()
			c.Check(schd.AddWithID("wc-w", &Task{
				Interval: time.Hour, Groups: []string{"wc-mail"},
				TaskFunc: func() error { wGate.Signal(); wGate.Wait(); return nil },
			}) == nil, "add waiting group-edit task")
			taskW := groupScheduledTask(c, schd, "wc-w")
			groupDue(schd, taskW)
			seqBefore, ok := groupWaitingSeq(schd, taskW)
			c.Check(ok && seqBefore > 0, "wc-w ticket queued with sequence %d", seqBefore)

			// Changing to a set that still includes the full mail group leaves the
			// ticket queued; its sequence must be unchanged.
			c.Check(schd.SetTaskGroups("wc-w", []string{"wc-mail", "wc-export"}) == nil, "edit waiting ticket groups (still blocked)")
			seqAfterEdit, ok := groupWaitingSeq(schd, taskW)
			c.Check(ok && seqAfterEdit == seqBefore, "waiting ticket keeps original sequence after group edit (before=%d after=%d)", seqBefore, seqAfterEdit)
			groupCheckQueue(c, schd, []string{"wc-w"}, "ticket still queued after blocked edit")

			// Switching to a fully available group grants the same ticket.
			c.Check(schd.SetTaskGroups("wc-w", []string{"wc-export"}) == nil, "edit waiting ticket to available group")
			c.Check(wGate.WaitStarted(c, "edited ticket granted via new groups"), "waiting ticket follows new groups")
			wGate.Release()

			// A zero-limit group pauses grants; raising it resumes the ticket.
			pGate := newGroupGate()
			c.Check(schd.AddWithID("wc-p", &Task{
				Interval: time.Hour, Groups: []string{"wc-paused"},
				TaskFunc: func() error { pGate.Signal(); pGate.Wait(); return nil },
			}) == nil, "add paused-group task")
			groupDue(schd, groupScheduledTask(c, schd, "wc-p"))
			groupCheckQueue(c, schd, []string{"wc-p"}, "zero-limit group queues ticket")
			select {
			case <-pGate.Started():
				c.Check(false, "zero-limit group must not grant")
			default:
				c.Check(true, "zero-limit group pauses granting")
			}
			c.Check(schd.SetGroupLimit("wc-paused", 1) == nil, "raise paused group limit")
			c.Check(pGate.WaitStarted(c, "limit raise grants paused ticket"), "pause/resume via SetGroupLimit")
			pGate.Release()

			mailHolder.Release()
			groupWaitUntil(c, func() bool {
				return groupAllZero(schd, "wc-mail", "wc-export", "wc-paused")
			}, "mutation phase slots released")
		}
	})
}

// TestGroupCancellation covers queue-head cancellation, atomic Stop with
// scheduler reuse, same-ID replacement isolation, slots held across the error
// callback, callbacks driving group updates, the three execution modes and
// slot release after panics.
func TestGroupCancellation(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		// Phase C1: deleting the queue head removes its ticket; the tail then runs.
		{
			schd := newTestScheduler(t)
			c.Check(schd.SetGroupLimit("cq-g", 1) == nil, "declare cq-g")
			holder := newGroupGate()
			c.Check(schd.AddWithID("cq-holder", &Task{
				Interval: time.Hour, Groups: []string{"cq-g"},
				TaskFunc: func() error { holder.Signal(); holder.Wait(); return nil },
			}) == nil, "add cq holder")
			groupDue(schd, groupScheduledTask(c, schd, "cq-holder"))
			c.Check(holder.WaitStarted(c, "cq holder started"), "holder occupies cq-g")

			var headRuns, tailRuns atomic.Int32
			tailGate := newGroupGate()
			c.Check(schd.AddWithID("cq-head", &Task{
				Interval: time.Hour, Groups: []string{"cq-g"},
				TaskFunc: func() error { headRuns.Add(1); return nil },
			}) == nil, "add queue head")
			c.Check(schd.AddWithID("cq-tail", &Task{
				Interval: time.Hour, Groups: []string{"cq-g"},
				TaskFunc: func() error { tailRuns.Add(1); tailGate.Signal(); tailGate.Wait(); return nil },
			}) == nil, "add queue tail")
			groupDue(schd, groupScheduledTask(c, schd, "cq-head"))
			groupDue(schd, groupScheduledTask(c, schd, "cq-tail"))
			groupCheckQueue(c, schd, []string{"cq-head", "cq-tail"}, "head/tail enqueued in order")

			schd.Del("cq-head")
			groupCheckQueue(c, schd, []string{"cq-tail"}, "Del removes only the head ticket")
			_, err := schd.Lookup("cq-head")
			c.Check(errors.Is(err, ErrTaskNotFound), "deleted head lookup is ErrTaskNotFound")
			c.Check(groupWaitingLen(schd) == 1, "waiting index retains only tail")

			holder.Release()
			c.Check(tailGate.WaitStarted(c, "tail granted after head cancellation and holder release"), "tail runs")
			c.Check(tailRuns.Load() == 1, "tail ran once")
			c.Check(headRuns.Load() == 0, "canceled head never executed")
			tailGate.Release()
			groupWaitUntil(c, func() bool { return groupAllZero(schd, "cq-g") }, "C1 slots released")
		}

		// Phase C2: Stop cancels every task and ticket as one operation; granted
		// instances finish and release; the scheduler stays usable.
		{
			schd := newTestScheduler(t)
			c.Check(schd.SetGroupLimit("st-g", 1) == nil, "declare st-g")
			holder := newGroupGate()
			var holderRuns atomic.Int32
			c.Check(schd.AddWithID("st-holder", &Task{
				Interval: time.Hour, Groups: []string{"st-g"},
				TaskFunc: func() error { holderRuns.Add(1); holder.Signal(); holder.Wait(); return nil },
			}) == nil, "add Stop-phase holder")
			groupDue(schd, groupScheduledTask(c, schd, "st-holder"))
			c.Check(holder.WaitStarted(c, "Stop holder started"), "holder running when Stop is called")

			var s1Runs, s2Runs, delayedRuns atomic.Int32
			c.Check(schd.AddWithID("st-s1", &Task{
				Interval: time.Hour, Groups: []string{"st-g"},
				TaskFunc: func() error { s1Runs.Add(1); return nil },
			}) == nil, "add Stop waiter 1")
			c.Check(schd.AddWithID("st-s2", &Task{
				Interval: time.Hour, Groups: []string{"st-g"},
				TaskFunc: func() error { s2Runs.Add(1); return nil },
			}) == nil, "add Stop waiter 2")
			c.Check(schd.AddWithID("st-delayed", &Task{
				Interval:   time.Hour,
				StartAfter: time.Now().Add(time.Hour),
				TaskFunc:   func() error { delayedRuns.Add(1); return nil },
			}) == nil, "add StartAfter task")
			groupDue(schd, groupScheduledTask(c, schd, "st-s1"))
			groupDue(schd, groupScheduledTask(c, schd, "st-s2"))
			groupCheckQueue(c, schd, []string{"st-s1", "st-s2"}, "two tickets queued before Stop")

			schd.Stop()
			c.Check(len(schd.Tasks()) == 0, "Stop removes all registered tasks")
			c.Check(groupQueueIDs(schd) == nil || len(groupQueueIDs(schd)) == 0, "Stop clears waiting queue")
			c.Check(groupWaitingLen(schd) == 0, "Stop clears waiting index")
			for _, id := range []string{"st-holder", "st-s1", "st-s2", "st-delayed"} {
				_, err := schd.Lookup(id)
				c.Check(errors.Is(err, ErrTaskNotFound), "Stop removed "+id)
			}

			// The granted holder is not interrupted; releasing its barrier returns
			// its slot, and the old tickets must never be granted.
			holder.Release()
			groupWaitUntil(c, func() bool { return groupAllZero(schd, "st-g") }, "granted holder releases after Stop")
			c.Check(holderRuns.Load() == 1, "granted holder completed its lap")
			c.Check(s1Runs.Load() == 0 && s2Runs.Load() == 0, "stopped tickets were never disguised as running")
			c.Check(delayedRuns.Load() == 0, "StartAfter task did not run after Stop")

			// The scheduler remains usable, including with the retained group limit.
			newPlain := make(chan struct{}, 1)
			c.Check(schd.AddWithID("st-new-plain", &Task{
				Interval: time.Hour, TaskFunc: func() error { newPlain <- struct{}{}; return nil },
			}) == nil, "register plain task after Stop")
			groupDue(schd, groupScheduledTask(c, schd, "st-new-plain"))
			groupRecv(c, newPlain, "plain task runs after Stop")

			newGrouped := make(chan struct{}, 1)
			c.Check(schd.AddWithID("st-new-group", &Task{
				Interval: time.Hour, Groups: []string{"st-g"},
				TaskFunc: func() error { newGrouped <- struct{}{}; return nil },
			}) == nil, "register grouped task after Stop")
			groupDue(schd, groupScheduledTask(c, schd, "st-new-group"))
			groupRecv(c, newGrouped, "grouped task runs after Stop with retained limits")
			groupWaitUntil(c, func() bool { return groupAllZero(schd, "st-g") }, "post-Stop grouped slot released")
		}

		// Phase C3: the error callback keeps the group slots occupied until it
		// returns, and a group update issued from inside the callback drives the
		// waiting ticket without the scheduler lock being held.
		{
			schd := newTestScheduler(t)
			c.Check(schd.SetGroupLimit("ec-g", 1) == nil, "declare ec-g")

			errCh := make(chan error, 1)
			errStarted := make(chan struct{}, 1)
			allowCallback := make(chan struct{})
			callDone := make(chan struct{}, 1)
			callErr := make(chan error, 1)
			releaseErr := make(chan struct{})
			var eRuns atomic.Int32
			c.Check(schd.AddWithID("ec-e", &Task{
				Interval: time.Hour,
				Groups:   []string{"ec-g"},
				TaskFunc: func() error {
					eRuns.Add(1)
					return errors.New("boom")
				},
				ErrFunc: func(err error) {
					errCh <- err
					errStarted <- struct{}{}
					<-allowCallback
					if gerr := schd.SetGroupLimit("ec-g", 2); gerr != nil {
						callErr <- gerr
					}
					callDone <- struct{}{}
					<-releaseErr
				},
			}) == nil, "add error-callback slot holder")
			groupDue(schd, groupScheduledTask(c, schd, "ec-e"))
			groupRecv(c, errStarted, "error callback started")
			if err := groupRecvErr(c, errCh, "error delivered to callback"); err != nil {
				c.Check(err.Error() == "boom", "error identity preserved (got %v)", err)
			}
			_, used, ok := groupUsed(schd, "ec-g")
			c.Check(ok && used == 1, "task slot still held while error callback runs (used=%d)", used)

			wGate := newGroupGate()
			c.Check(schd.AddWithID("ec-w", &Task{
				Interval: time.Hour, Groups: []string{"ec-g"},
				TaskFunc: func() error { wGate.Signal(); wGate.Wait(); return nil },
			}) == nil, "add waiter behind error callback")
			groupDue(schd, groupScheduledTask(c, schd, "ec-w"))
			groupCheckQueue(c, schd, []string{"ec-w"}, "waiter queued while error callback holds slot")

			close(allowCallback)
			groupRecv(c, callDone, "callback completed its group update call")
			select {
			case gerr := <-callErr:
				c.Check(gerr == nil, "group update from callback succeeded: %v", gerr)
			default:
				c.Check(true, "group update from callback returned no error")
			}
			c.Check(wGate.WaitStarted(c, "callback-driven limit raise granted waiter"), "waiter granted from callback update")
			_, used, _ = groupUsed(schd, "ec-g")
			c.Check(used == 2, "both error-callback instance and waiter hold slots (used=%d)", used)

			wGate.Release()
			groupWaitUntil(c, func() bool {
				_, used, _ := groupUsed(schd, "ec-g")
				return used == 1
			}, "waiter released, error callback still holds its slot")
			close(releaseErr)
			groupWaitUntil(c, func() bool { return groupAllZero(schd, "ec-g") }, "error callback return releases its slot")
			c.Check(eRuns.Load() == 1, "error task ran once")
		}

		// Phase C4a: a normal recurring task may have a running instance and one
		// waiting ticket; duplicate dues merge into the single ticket.
		{
			schd := newTestScheduler(t)
			c.Check(schd.SetGroupLimit("nm-g", 1) == nil, "declare nm-g")
			var nRuns atomic.Int32
			nFirst := make(chan struct{})
			releaseN1 := make(chan struct{})
			var firstOnce sync.Once
			c.Check(schd.AddWithID("nm-normal", &Task{
				Interval: time.Hour, Groups: []string{"nm-g"},
				TaskFunc: func() error {
					run := nRuns.Add(1)
					if run == 1 {
						firstOnce.Do(func() { close(nFirst) })
						<-releaseN1
					}
					return nil
				},
			}) == nil, "add normal recurring grouped task")
			taskN := groupScheduledTask(c, schd, "nm-normal")
			groupDue(schd, taskN)
			groupRecv(c, nFirst, "first normal run started")
			_, used, _ := groupUsed(schd, "nm-g")
			c.Check(used == 1, "first normal run holds slot")

			groupDue(schd, taskN)
			groupCheckQueue(c, schd, []string{"nm-normal"}, "second due becomes one waiting ticket")
			groupDue(schd, taskN)
			groupCheckQueue(c, schd, []string{"nm-normal"}, "third due coalesces into same ticket")
			c.Check(groupWaitingLen(schd) == 1, "exactly one waiting ticket per task")

			close(releaseN1)
			groupWaitUntil(c, func() bool { return nRuns.Load() == 2 }, "waiting ticket granted as second run")
			groupWaitUntil(c, func() bool { return len(groupQueueIDs(schd)) == 0 }, "normal phase queue empty")
			groupWaitUntil(c, func() bool { return groupAllZero(schd, "nm-g") }, "normal phase slots released")
		}

		// Phase C4b: RunSingleInstance skips later dues while running and while a
		// ticket is waiting.
		{
			schd := newTestScheduler(t)
			c.Check(schd.SetGroupLimit("si-g", 1) == nil, "declare si-g")
			c.Check(schd.SetGroupLimit("si-wait", 1) == nil, "declare si-wait")

			sGate := newGroupGate()
			var sRuns atomic.Int32
			c.Check(schd.AddWithID("si-single", &Task{
				Interval:          time.Hour,
				RunSingleInstance: true,
				Groups:            []string{"si-g"},
				TaskFunc:          func() error { sRuns.Add(1); sGate.Signal(); sGate.Wait(); return nil },
			}) == nil, "add RunSingleInstance running-phase task")
			taskS := groupScheduledTask(c, schd, "si-single")
			groupDue(schd, taskS)
			c.Check(sGate.WaitStarted(c, "single instance started"), "single run active")
			groupDue(schd, taskS)
			groupDue(schd, taskS)
			c.Check(groupWaitingLen(schd) == 0 && len(groupQueueIDs(schd)) == 0, "duplicate dues skipped while running")
			c.Check(sRuns.Load() == 1, "RunSingleInstance kept one running instance")
			sGate.Release()
			groupWaitUntil(c, func() bool { return groupAllZero(schd, "si-g") }, "single running phase released")

			holder := newGroupGate()
			c.Check(schd.AddWithID("si-holder", &Task{
				Interval: time.Hour, Groups: []string{"si-wait"},
				TaskFunc: func() error { holder.Signal(); holder.Wait(); return nil },
			}) == nil, "add si-wait holder")
			groupDue(schd, groupScheduledTask(c, schd, "si-holder"))
			c.Check(holder.WaitStarted(c, "si-wait holder started"), "holder occupies si-wait")

			swGate := newGroupGate()
			var swRuns atomic.Int32
			c.Check(schd.AddWithID("si-wait-single", &Task{
				Interval:          time.Hour,
				RunSingleInstance: true,
				Groups:            []string{"si-wait"},
				TaskFunc:          func() error { swRuns.Add(1); swGate.Signal(); swGate.Wait(); return nil },
			}) == nil, "add waiting RunSingleInstance task")
			taskSW := groupScheduledTask(c, schd, "si-wait-single")
			groupDue(schd, taskSW)
			groupCheckQueue(c, schd, []string{"si-wait-single"}, "single task ticket queued")
			groupDue(schd, taskSW)
			groupCheckQueue(c, schd, []string{"si-wait-single"}, "later due skipped/coalesced while waiting")
			c.Check(swRuns.Load() == 0, "single task not run while ticket waits")

			holder.Release()
			c.Check(swGate.WaitStarted(c, "waiting single instance granted"), "single task runs after capacity")
			c.Check(swRuns.Load() == 1, "single task ran exactly once")
			swGate.Release()
			groupWaitUntil(c, func() bool { return groupAllZero(schd, "si-wait") }, "single waiting phase released")
		}

		// Phase C4c: RunOnce self-deletes only after task and error handler finish,
		// and its group slot is held until then.
		{
			schd := newTestScheduler(t)
			c.Check(schd.SetGroupLimit("ro-g", 1) == nil, "declare ro-g")
			errStarted := make(chan struct{}, 1)
			releaseErr := make(chan struct{})
			var roRuns atomic.Int32
			c.Check(schd.AddWithID("ro-once", &Task{
				Interval: time.Hour,
				RunOnce:  true,
				Groups:   []string{"ro-g"},
				TaskFunc: func() error {
					roRuns.Add(1)
					return errors.New("ro failed")
				},
				ErrFunc: func(error) {
					errStarted <- struct{}{}
					<-releaseErr
				},
			}) == nil, "add RunOnce task with blocking error handler")
			taskO := groupScheduledTask(c, schd, "ro-once")
			groupDue(schd, taskO)
			groupRecv(c, errStarted, "RunOnce error handler started")
			_, err := schd.Lookup("ro-once")
			c.Check(err == nil, "RunOnce task remains registered while error handler runs")
			_, used, ok := groupUsed(schd, "ro-g")
			c.Check(ok && used == 1, "RunOnce slot held through error handler (used=%d)", used)

			close(releaseErr)
			groupWaitUntil(c, func() bool {
				_, lookupErr := schd.Lookup("ro-once")
				return errors.Is(lookupErr, ErrTaskNotFound)
			}, "RunOnce self-deletes after error handler completes")
			groupWaitUntil(c, func() bool { return groupAllZero(schd, "ro-g") }, "RunOnce slot released after lifecycle")
			c.Check(roRuns.Load() == 1, "RunOnce executed exactly once")
		}

		// Phase C5: replacing a same-ID task from inside the old instance does not
		// let the old RunOnce completion delete or disturb the new task, and the old
		// grant's group release only touches the old reservation.
		{
			schd := newTestScheduler(t)
			c.Check(schd.SetGroupLimit("rp-g", 1) == nil, "declare rp-g")
			const rid = "replace-group"
			replacedRan := make(chan struct{}, 1)
			replaceResult := make(chan error, 1)
			replacement := &Task{
				Interval: time.Hour,
				Groups:   []string{"rp-g"},
				TaskFunc: func() error {
					replacedRan <- struct{}{}
					return nil
				},
			}
			oldTask := &Task{
				Interval: time.Hour,
				RunOnce:  true,
				Groups:   []string{"rp-g"},
				TaskFunc: func() error {
					schd.Del(rid)
					replaceResult <- schd.AddWithID(rid, replacement)
					return nil
				},
			}
			c.Check(schd.AddWithID(rid, oldTask) == nil, "add replaceable RunOnce task")
			oldPtr := groupScheduledTask(c, schd, rid)

			groupDue(schd, oldPtr)
			if err := groupRecvErr(c, replaceResult, "replacement registered from old callback"); err != nil {
				c.Check(false, "replacement AddWithID failed: %v", err)
			}
			newPtr := groupScheduledTask(c, schd, rid)
			c.Check(newPtr != nil && newPtr != oldPtr, "same ID now maps to a new task pointer")

			groupWaitUntil(c, func() bool { return groupInflight(schd, oldPtr) == 0 }, "old instance finished and released")
			_, err := schd.Lookup(rid)
			c.Check(err == nil, "replacement survives old RunOnce auto-delete")
			c.Check(groupScheduledTask(c, schd, rid) == newPtr, "map still points at replacement")

			groupDue(schd, newPtr)
			groupRecv(c, replacedRan, "replacement task executes under group admission")
			groupWaitUntil(c, func() bool { return groupAllZero(schd, "rp-g") }, "replacement slot released")
		}

		// Phase C6: panics in the task and in the error callback are recovered by
		// the existing path and still return the group slots.
		{
			schd := newTestScheduler(t)
			c.Check(schd.SetGroupLimit("pn-task", 1) == nil, "declare pn-task")
			c.Check(schd.SetGroupLimit("pn-err", 1) == nil, "declare pn-err")

			taskPanicHandled := make(chan struct{}, 1)
			c.Check(schd.AddWithID("pn-task-panic", &Task{
				Interval: time.Hour, Groups: []string{"pn-task"},
				TaskFunc: func() error { panic("grouped task boom") },
				ErrFunc: func(err error) {
					if !errors.Is(err, ErrTaskPanic) {
						t.Errorf("expected ErrTaskPanic, got %v", err)
					}
					taskPanicHandled <- struct{}{}
				},
			}) == nil, "add panicking grouped task")
			groupDue(schd, groupScheduledTask(c, schd, "pn-task-panic"))
			groupRecv(c, taskPanicHandled, "task panic routed to error callback")
			groupWaitUntil(c, func() bool { return groupAllZero(schd, "pn-task") }, "task panic still releases slot")

			errPanicHandled := make(chan struct{}, 1)
			c.Check(schd.AddWithID("pn-err-panic", &Task{
				Interval: time.Hour, Groups: []string{"pn-err"},
				TaskFunc: func() error { return errors.New("fail") },
				ErrFunc: func(error) {
					errPanicHandled <- struct{}{}
					panic("error callback boom")
				},
			}) == nil, "add task whose error callback panics")
			groupDue(schd, groupScheduledTask(c, schd, "pn-err-panic"))
			groupRecv(c, errPanicHandled, "panicking error callback entered")
			groupWaitUntil(c, func() bool { return groupAllZero(schd, "pn-err") }, "error-callback panic still releases slot")

			// Capacity is usable again after both panic paths.
			afterPanic := make(chan struct{}, 1)
			c.Check(schd.AddWithID("pn-after", &Task{
				Interval: time.Hour, Groups: []string{"pn-task"},
				TaskFunc: func() error { afterPanic <- struct{}{}; return nil },
			}) == nil, "add task after panic releases")
			groupDue(schd, groupScheduledTask(c, schd, "pn-after"))
			groupRecv(c, afterPanic, "group capacity reusable after panics")
		}
	})
}

// groupRecvErr waits for an error channel and records a check on timeout.
func groupRecvErr(c *taskcheck.C, ch <-chan error, msg string) error {
	select {
	case err := <-ch:
		return err
	case <-time.After(groupTestTimeout):
		c.Check(false, msg)
		return nil
	}
}
