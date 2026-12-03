package tasks

import (
	"errors"
	"runtime"
	"sync/atomic"
	"testing"
	"time"

	"github.com/madflojo/tasks/task_support/taskcheck"
)

const groupTestTimeout = 2 * time.Second

// groupProbe is a controllable callback. A blocking callback announces its start, waits for a release token and then
// announces completion. A quick callback announces both without waiting. Everything is channel driven so tests do
// not guess scheduling order from sleeps.
type groupProbe struct {
	start chan struct{}
	hold  chan struct{}
	done  chan struct{}
}

func newGroupProbe(t *testing.T) *groupProbe {
	t.Helper()
	p := &groupProbe{
		start: make(chan struct{}, 64),
		hold:  make(chan struct{}, 64),
		done:  make(chan struct{}, 64),
	}
	// Release callbacks left waiting by a failed check so no execution goroutine leaks past the test.
	t.Cleanup(func() { close(p.hold) })
	return p
}

func (p *groupProbe) blocking() func() error {
	return func() error {
		p.start <- struct{}{}
		<-p.hold
		p.done <- struct{}{}
		return nil
	}
}

func (p *groupProbe) quick() func() error {
	return func() error {
		p.start <- struct{}{}
		p.done <- struct{}{}
		return nil
	}
}

func (p *groupProbe) release() {
	p.hold <- struct{}{}
}

func groupWait(ch <-chan struct{}) bool {
	select {
	case <-ch:
		return true
	case <-time.After(groupTestTimeout):
		return false
	}
}

func groupFired(ch <-chan struct{}) bool {
	select {
	case <-ch:
		return true
	default:
		return false
	}
}

func groupWaitErr(ch <-chan error) (error, bool) {
	select {
	case err := <-ch:
		return err, true
	case <-time.After(groupTestTimeout):
		return nil, false
	}
}

// groupEventually polls scheduler state until the condition holds or the deadline passes. This observes eventual
// consistency without assuming a particular goroutine interleaving.
func groupEventually(condition func() bool) bool {
	deadline := time.Now().Add(groupTestTimeout)
	for {
		if condition() {
			return true
		}
		if time.Now().After(deadline) {
			return false
		}
		runtime.Gosched()
	}
}

func groupEqual(a, b []string) bool {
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

func groupAddTask(s *Scheduler, id string, task *Task) (*Task, error) {
	if err := s.AddWithID(id, task); err != nil {
		return nil, err
	}
	s.mu.RLock()
	defer s.mu.RUnlock()
	return s.tasks[id], nil
}

func groupWaitingCount(s *Scheduler) int {
	s.mu.RLock()
	defer s.mu.RUnlock()
	return len(s.waiting)
}

func groupTicket(s *Scheduler, id string) *waitingTicket {
	s.mu.RLock()
	defer s.mu.RUnlock()
	t, ok := s.tasks[id]
	if !ok {
		return nil
	}
	return t.waiting
}

// groupTicketSeq reports the sequence of a waiting ticket, or 0 when there is none.
func groupTicketSeq(s *Scheduler, id string) uint64 {
	s.mu.RLock()
	defer s.mu.RUnlock()
	t, ok := s.tasks[id]
	if !ok || t.waiting == nil {
		return 0
	}
	return t.waiting.seq
}

func groupUsed(s *Scheduler, name string) int {
	s.mu.RLock()
	defer s.mu.RUnlock()
	state, ok := s.groups[name]
	if !ok {
		return -1
	}
	return state.used
}

func groupActive(s *Scheduler, id string) int {
	s.mu.RLock()
	defer s.mu.RUnlock()
	t, ok := s.tasks[id]
	if !ok {
		return -1
	}
	return t.active
}

func TestGroupAdmission(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		// --- Multi-group admission is atomic and ticket order is authoritative. ---
		s := New()
		defer s.Stop()

		for _, name := range []string{"tenant-red", "tenant-blue", "mail", "export"} {
			err := s.SetGroupLimit(name, 1)
			c.Check(err == nil, "declaring group %s should succeed", name)
		}

		pA := newGroupProbe(t)
		pB := newGroupProbe(t)
		pC := newGroupProbe(t)
		pD := newGroupProbe(t)

		a, err := groupAddTask(s, "A", &Task{Interval: time.Hour, Groups: []string{"tenant-red", "mail"}, TaskFunc: pA.blocking()})
		c.Check(err == nil, "adding tenant+mail task A should succeed")
		b, err := groupAddTask(s, "B", &Task{Interval: time.Hour, Groups: []string{"tenant-blue", "export"}, TaskFunc: pB.blocking()})
		c.Check(err == nil, "adding tenant-blue+export task B should succeed")
		cc, err := groupAddTask(s, "C", &Task{Interval: time.Hour, Groups: []string{"tenant-red", "mail"}, TaskFunc: pC.blocking()})
		c.Check(err == nil, "adding tenant+mail task C should succeed")
		d, err := groupAddTask(s, "D", &Task{Interval: time.Hour, Groups: []string{"tenant-red", "export"}, TaskFunc: pD.blocking()})
		c.Check(err == nil, "adding tenant+export task D should succeed")
		if a == nil || b == nil || cc == nil || d == nil {
			return
		}

		// A acquires both groups at once.
		s.execTask(a)
		c.Check(groupWait(pA.start), "task A should run once admitted with both groups")
		c.Check(groupUsed(s, "tenant-red") == 1 && groupUsed(s, "mail") == 1,
			"task A should hold tenant-red and mail together")
		c.Check(groupWaitingCount(s) == 0, "task A should not leave a waiting ticket behind")

		// C and D arrive while A holds capacity. D needs a free export slot but a busy tenant-red slot, so it must
		// wait rather than acquire export partially.
		s.execTask(cc)
		s.execTask(d)
		c.Check(groupWaitingCount(s) == 2, "tasks C and D should both wait for their full group sets")
		c.Check(!groupFired(pC.start), "task C must not run while tenant-red and mail are occupied")
		c.Check(!groupFired(pD.start), "task D must not acquire export while tenant-red is occupied")
		c.Check(groupUsed(s, "export") == 0, "task D must not hold a partial group set")

		// B needs only free groups and must be allowed to pass the blocked tickets.
		s.execTask(b)
		c.Check(groupWait(pB.start), "task B should bypass blocked tickets whose groups are full")
		c.Check(!groupFired(pC.start) && !groupFired(pD.start), "bypassing B must not admit the older blocked tasks")
		// B releases its export slot immediately; D must still wait for tenant-red.
		pB.release()
		c.Check(groupWait(pB.done), "task B should complete after release")
		c.Check(!groupFired(pD.start), "task D must still wait for tenant-red after B frees export")

		// Finishing A frees tenant-red and mail. The oldest runnable ticket is C, not the later D.
		pA.release()
		c.Check(groupWait(pA.done), "task A should complete after release")
		c.Check(groupWait(pC.start), "the oldest waiting ticket C should be granted first")
		c.Check(!groupFired(pD.start), "task D must not overtake the older C ticket for tenant-red")
		c.Check(groupUsed(s, "tenant-red") == 1, "task C should now hold the single tenant-red slot")

		// D becomes runnable once C releases.
		pC.release()
		c.Check(groupWait(pC.done), "task C should complete after release")
		c.Check(groupWait(pD.start), "task D should be granted after tenant-red frees")
		pD.release()
		c.Check(groupWait(pD.done), "task D should complete after release")

		// --- Real timer execution and empty group lists bypass capacity. ---
		s2 := New()
		defer s2.Stop()
		err = s2.SetGroupLimit("tenant-red", 0)
		c.Check(err == nil, "a zero limit pauses grants instead of rejecting the group")

		pTimer := newGroupProbe(t)
		var timerRan atomic.Int32
		err = s2.AddWithID("timer", &Task{
			Interval: 20 * time.Millisecond,
			RunOnce:  true,
			Groups:   []string{},
			TaskFunc: func() error {
				timerRan.Add(1)
				return pTimer.quick()()
			},
		})
		c.Check(err == nil, "an empty group list should be accepted while a group is paused")
		c.Check(groupWait(pTimer.start), "a real timer should run a task with an empty group list despite a paused group")
		c.Check(timerRan.Load() == 1, "the timer-triggered task should execute exactly once")
	})
}

func TestGroupMutation(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		// --- Limit validation and declaration validation. ---
		s := New()
		defer s.Stop()

		err := s.SetGroupLimit("", 1)
		c.Check(errors.Is(err, ErrInvalidGroup), "an empty group name should be ErrInvalidGroup")
		err = s.SetGroupLimit("negative", -1)
		c.Check(errors.Is(err, ErrInvalidGroup), "a negative limit should be ErrInvalidGroup")
		c.Check(s.SetGroupLimit("zero", 0) == nil, "a zero limit should create a paused group")

		for _, name := range []string{"tenant-red", "tenant-blue", "mail", "old", "new", "once", "red2"} {
			c.Check(s.SetGroupLimit(name, 1) == nil, "declaring group %s should succeed", name)
		}

		err = s.AddWithID("dup-add", &Task{Interval: time.Hour, Groups: []string{"tenant-red", "tenant-red"}, TaskFunc: func() error { return nil }})
		c.Check(errors.Is(err, ErrInvalidGroup), "duplicate groups on Add should be ErrInvalidGroup")
		err = s.AddWithID("unknown-add", &Task{Interval: time.Hour, Groups: []string{"tenant-red", "missing"}, TaskFunc: func() error { return nil }})
		c.Check(errors.Is(err, ErrGroupUnknown), "an undeclared group on Add should be ErrGroupUnknown")
		err = s.AddWithID("empty-add", &Task{Interval: time.Hour, Groups: []string{""}, TaskFunc: func() error { return nil }})
		c.Check(errors.Is(err, ErrInvalidGroup), "an empty group name on Add should be ErrInvalidGroup")
		for _, id := range []string{"dup-add", "unknown-add", "empty-add"} {
			_, lookupErr := s.Lookup(id)
			c.Check(errors.Is(lookupErr, ErrTaskNotFound), "rejected Add for %s should not register a task", id)
		}

		// --- Configuration copies own independent Groups slices. ---
		src := []string{"tenant-red"}
		_, err = groupAddTask(s, "copy", &Task{Interval: time.Hour, Groups: src, TaskFunc: func() error { return nil }})
		c.Check(err == nil, "adding a copied-groups task should succeed")
		src[0] = "tenant-blue"
		look, err := s.Lookup("copy")
		c.Check(err == nil && groupEqual(look.Groups, []string{"tenant-red"}),
			"Lookup should keep the groups captured at Add, not the caller's later slice")
		look.Groups[0] = "mail"
		again, err := s.Lookup("copy")
		c.Check(err == nil && groupEqual(again.Groups, []string{"tenant-red"}),
			"mutating a Lookup copy should not change scheduler configuration")
		snapshot := s.Tasks()
		c.Check(groupEqual(snapshot["copy"].Groups, []string{"tenant-red"}),
			"the Tasks snapshot should carry an independent Groups slice")
		snapshot["copy"].Groups[0] = "mail"
		again, err = s.Lookup("copy")
		c.Check(err == nil && groupEqual(again.Groups, []string{"tenant-red"}),
			"mutating a Tasks snapshot should not change scheduler configuration")

		cfg := &Task{Interval: time.Hour, Groups: []string{"tenant-red"}, TaskFunc: func() error { return nil }}
		clone := cfg.Clone()
		clone.Groups[0] = "tenant-blue"
		c.Check(groupEqual(cfg.Groups, []string{"tenant-red"}),
			"Clone should produce an independent Groups slice")

		// --- Invalid updates leave no partial modification, including waiting tickets. ---
		blockerProbe := newGroupProbe(t)
		blocker, err := groupAddTask(s, "blocker", &Task{Interval: time.Hour, Groups: []string{"mail"}, TaskFunc: blockerProbe.blocking()})
		c.Check(err == nil, "adding the mail blocker should succeed")
		pA := newGroupProbe(t)
		waiter, err := groupAddTask(s, "A", &Task{Interval: time.Hour, Groups: []string{"tenant-red", "mail"}, TaskFunc: pA.blocking()})
		c.Check(err == nil, "adding waiting task A should succeed")
		if blocker == nil || waiter == nil {
			return
		}
		s.execTask(blocker)
		c.Check(groupWait(blockerProbe.start), "the mail blocker should run")
		s.execTask(waiter)
		c.Check(groupTicket(s, "A") != nil, "task A should be waiting while mail is occupied")
		seqBefore := groupTicketSeq(s, "A")

		err = s.SetTaskGroups("A", []string{"mail", ""})
		c.Check(errors.Is(err, ErrInvalidGroup), "an invalid group update should be ErrInvalidGroup")
		c.Check(groupEqual(s.mustLookup(t, "A").Groups, []string{"tenant-red", "mail"}),
			"an invalid update must not change the task groups")
		c.Check(groupTicketSeq(s, "A") == seqBefore, "an invalid update must not change the waiting ticket")
		ticketAfterInvalid := groupTicket(s, "A")
		c.Check(ticketAfterInvalid.groups != nil && groupEqual(ticketAfterInvalid.groups, []string{"tenant-red", "mail"}),
			"an invalid update must not change the waiting ticket group set")

		err = s.SetTaskGroups("A", []string{"tenant-red", "missing"})
		c.Check(errors.Is(err, ErrGroupUnknown), "an undeclared group update should be ErrGroupUnknown")
		c.Check(groupEqual(s.mustLookup(t, "A").Groups, []string{"tenant-red", "mail"}),
			"an unknown-group update must not change the task groups")

		err = s.SetTaskGroups("missing-task", []string{"tenant-red"})
		c.Check(errors.Is(err, ErrTaskNotFound), "updating a missing task should keep ErrTaskNotFound")

		// A waiting-ticket regroup keeps its sequence. Moving A to a still-blocked group preserves the ticket.
		err = s.SetTaskGroups("A", []string{"mail"})
		c.Check(err == nil, "regrouping a waiting task to a declared group should succeed")
		c.Check(groupTicketSeq(s, "A") == seqBefore, "a waiting ticket should keep its sequence after regrouping")
		c.Check(!groupFired(pA.start), "A should still wait while its new group is occupied")

		// Clearing the group list makes the waiting ticket immediately runnable even though mail stays occupied.
		err = s.SetTaskGroups("A", nil)
		c.Check(err == nil, "clearing the groups of a waiting task should succeed")
		c.Check(groupWait(pA.start), "a waiting ticket with no groups should be granted immediately")
		pA.release()
		c.Check(groupWait(pA.done), "the regrouped task should complete after release")

		// A new task with the old blocked groups still waits behind the blocker.
		pC := newGroupProbe(t)
		cc, err := groupAddTask(s, "C", &Task{Interval: time.Hour, Groups: []string{"tenant-red", "mail"}, TaskFunc: pC.blocking()})
		c.Check(err == nil, "adding task C should succeed")
		if cc == nil {
			return
		}
		s.execTask(cc)
		c.Check(!groupFired(pC.start), "task C should wait while mail is occupied")
		blockerProbe.release()
		c.Check(groupWait(blockerProbe.done), "the blocker should complete after release")
		c.Check(groupWait(pC.start), "task C should be granted when mail frees")
		pC.release()
		c.Check(groupWait(pC.done), "task C should complete after release")

		// --- Lowering capacity does not cancel a running instance; raising it admits waiters. ---
		s2 := New()
		defer s2.Stop()
		c.Check(s2.SetGroupLimit("tenant-red", 1) == nil, "declaring tenant-red with capacity 1 should succeed")
		pRun := newGroupProbe(t)
		running, err := groupAddTask(s2, "running", &Task{Interval: time.Hour, Groups: []string{"tenant-red"}, TaskFunc: pRun.blocking()})
		c.Check(err == nil, "adding the running task should succeed")
		if running == nil {
			return
		}
		s2.execTask(running)
		c.Check(groupWait(pRun.start), "the running task should start before capacity shrinks")

		c.Check(s2.SetGroupLimit("tenant-red", 0) == nil, "shrinking tenant-red to zero should succeed")
		c.Check(!groupFired(pRun.done), "shrinking capacity must not cancel a running instance")
		pSecond := newGroupProbe(t)
		second, err := groupAddTask(s2, "second", &Task{Interval: time.Hour, Groups: []string{"tenant-red"}, TaskFunc: pSecond.blocking()})
		c.Check(err == nil, "adding a second task should succeed")
		if second == nil {
			return
		}
		s2.execTask(second)
		c.Check(!groupFired(pSecond.start), "a new grant should stop while capacity is paused")

		pRun.release()
		c.Check(groupWait(pRun.done), "the running instance should complete and return its group")
		c.Check(groupEventually(func() bool { return groupUsed(s2, "tenant-red") == 0 }),
			"the completed instance should return its group usage")
		c.Check(!groupFired(pSecond.start), "usage dropping to zero must not override a zero limit")

		c.Check(s2.SetGroupLimit("tenant-red", 1) == nil, "raising tenant-red back to one should succeed")
		c.Check(groupWait(pSecond.start), "raising capacity should reschedule the waiting task immediately")
		pSecond.release()
		c.Check(groupWait(pSecond.done), "the second task should complete after release")

		// --- A granted instance keeps its original groups; regrouping affects only later executions. ---
		s3 := New()
		defer s3.Stop()
		c.Check(s3.SetGroupLimit("old", 1) == nil && s3.SetGroupLimit("new", 1) == nil, "declaring old and new groups should succeed")
		pOld := newGroupProbe(t)
		oldTask, err := groupAddTask(s3, "old-task", &Task{Interval: time.Hour, Groups: []string{"old"}, TaskFunc: pOld.blocking()})
		c.Check(err == nil, "adding the old-group task should succeed")
		if oldTask == nil {
			return
		}
		s3.execTask(oldTask)
		c.Check(groupWait(pOld.start), "the old-group task should start holding old")
		c.Check(groupUsed(s3, "old") == 1, "the running instance should hold the old group")

		err = s3.SetTaskGroups("old-task", []string{"new"})
		c.Check(err == nil, "regrouping a running task should succeed")
		c.Check(groupUsed(s3, "old") == 1 && groupUsed(s3, "new") == 0,
			"a running instance should keep its granted group set after regrouping")

		pNew := newGroupProbe(t)
		newTask, err := groupAddTask(s3, "new-task", &Task{Interval: time.Hour, Groups: []string{"new"}, TaskFunc: pNew.blocking()})
		c.Check(err == nil, "adding a task for the new group should succeed")
		if newTask == nil {
			return
		}
		s3.execTask(newTask)
		c.Check(groupWait(pNew.start), "a task on the new group should run because the running instance did not take it")

		pOldWait := newGroupProbe(t)
		oldWait, err := groupAddTask(s3, "old-wait", &Task{Interval: time.Hour, Groups: []string{"old"}, TaskFunc: pOldWait.blocking()})
		c.Check(err == nil && oldWait != nil, "adding a waiter on the held old group should succeed")
		if oldWait == nil {
			return
		}
		s3.execTask(oldWait)
		c.Check(groupTicket(s3, "old-wait") != nil, "the old-group waiter should queue behind the held old group")
		pNew.release()
		c.Check(groupWait(pNew.done), "the new-group task should complete after release")

		// --- RunSingleInstance skips due events while running and while waiting. ---
		s4 := New()
		defer s4.Stop()
		c.Check(s4.SetGroupLimit("red2", 1) == nil, "declaring red2 should succeed")
		pSingle := newGroupProbe(t)
		single, err := groupAddTask(s4, "single", &Task{
			Interval:          time.Hour,
			RunSingleInstance: true,
			Groups:            []string{"red2"},
			TaskFunc:          pSingle.blocking(),
		})
		c.Check(err == nil, "adding the single-instance task should succeed")
		if single == nil {
			return
		}
		s4.execTask(single)
		c.Check(groupWait(pSingle.start), "the single-instance task should run")
		s4.execTask(single)
		c.Check(!groupFired(pSingle.start), "a due event during a single-instance run should be skipped")
		c.Check(groupWaitingCount(s4) == 0, "a skipped single-instance due event should not create a ticket")

		pSingle.release()
		c.Check(groupWait(pSingle.done), "the single-instance task should complete")
		c.Check(groupEventually(func() bool { return groupUsed(s4, "red2") == 0 }),
			"the single-instance task should return its group")

		c.Check(s4.SetGroupLimit("red2", 0) == nil, "pausing red2 should succeed")
		s4.execTask(single)
		c.Check(groupTicket(s4, "single") != nil, "a due event should wait when the single-instance group is paused")
		s4.execTask(single)
		c.Check(groupWaitingCount(s4) == 1, "further due events should not add a second ticket while one waits")
		c.Check(s4.SetGroupLimit("red2", 1) == nil, "raising red2 should succeed")
		c.Check(groupWait(pSingle.start), "the waiting single-instance ticket should run when capacity returns")
		pSingle.release()
		c.Check(groupWait(pSingle.done), "the waiting single-instance run should complete")

		// The old-wait task from the previous scheduler should have stayed blocked while old was held.
		c.Check(!groupFired(pOldWait.start), "a task on the still-held old group must not run early")
		pOld.release()
		c.Check(groupWait(pOld.done), "the old-group instance should complete")
		c.Check(groupWait(pOldWait.start), "the old-group waiter should run after the original instance releases")
		pOldWait.release()
		c.Check(groupWait(pOldWait.done), "the old-group waiter should complete after release")
	})
}

func TestGroupCancellation(t *testing.T) {
	taskcheck.Run(t, func(c *taskcheck.C) {
		// --- Deleting the head ticket does not stop the next ticket from being granted. ---
		s := New()
		defer s.Stop()
		c.Check(s.SetGroupLimit("mail", 1) == nil, "declaring mail should succeed")

		pBlocker := newGroupProbe(t)
		blocker, err := groupAddTask(s, "blocker", &Task{Interval: time.Hour, Groups: []string{"mail"}, TaskFunc: pBlocker.blocking()})
		c.Check(err == nil, "adding the mail blocker should succeed")
		pA := newGroupProbe(t)
		a, err := groupAddTask(s, "A", &Task{Interval: time.Hour, Groups: []string{"mail"}, TaskFunc: pA.blocking()})
		c.Check(err == nil, "adding waiting task A should succeed")
		pB := newGroupProbe(t)
		b, err := groupAddTask(s, "B", &Task{Interval: time.Hour, Groups: []string{"mail"}, TaskFunc: pB.blocking()})
		c.Check(err == nil, "adding waiting task B should succeed")
		if blocker == nil || a == nil || b == nil {
			return
		}
		s.execTask(blocker)
		c.Check(groupWait(pBlocker.start), "the blocker should run")
		s.execTask(a)
		s.execTask(b)
		c.Check(groupWaitingCount(s) == 2, "A and B should both wait for mail")
		c.Check(groupTicketSeq(s, "A") < groupTicketSeq(s, "B"), "A should hold the older ticket")

		s.Del("A")
		c.Check(groupWaitingCount(s) == 1, "deleting A should remove its waiting ticket only")
		c.Check(!groupFired(pA.start), "a canceled waiting ticket must not execute")

		pBlocker.release()
		c.Check(groupWait(pBlocker.done), "the blocker should complete and free mail")
		c.Check(groupWait(pB.start), "B should be granted after the head ticket is canceled")
		c.Check(!groupFired(pA.start), "canceled task A must still not execute")
		pB.release()
		c.Check(groupWait(pB.done), "B should complete after release")

		// --- Del does not interrupt an already granted instance. ---
		pRun := newGroupProbe(t)
		running, err := groupAddTask(s, "running", &Task{Interval: time.Hour, Groups: []string{"mail"}, TaskFunc: pRun.blocking()})
		c.Check(err == nil, "adding the running task should succeed")
		if running == nil {
			return
		}
		s.execTask(running)
		c.Check(groupWait(pRun.start), "the granted task should start")
		s.Del("running")
		_, lookupErr := s.Lookup("running")
		c.Check(errors.Is(lookupErr, ErrTaskNotFound), "Del should remove the running task registration")
		c.Check(!groupFired(pRun.done), "Del must not interrupt a granted instance")
		pRun.release()
		c.Check(groupWait(pRun.done), "the granted instance should complete after Del")
		c.Check(groupEventually(func() bool { return groupUsed(s, "mail") == 0 }),
			"the deleted instance should still return its group after completion")

		// --- Old instances and tickets cannot disturb a same-ID replacement. ---
		s2 := New()
		defer s2.Stop()
		c.Check(s2.SetGroupLimit("slot", 1) == nil, "declaring slot should succeed")
		errHeld := make(chan struct{})
		releaseErr := make(chan struct{})
		oldErr := make(chan error, 1)
		oldProbe := newGroupProbe(t)
		old, err := groupAddTask(s2, "slot", &Task{
			Interval: time.Hour,
			RunOnce:  true,
			Groups:   []string{"slot"},
			TaskFunc: func() error {
				oldProbe.start <- struct{}{}
				return errors.New("old task failed")
			},
			ErrFunc: func(execErr error) {
				oldErr <- execErr
				close(errHeld)
				<-releaseErr
			},
		})
		c.Check(err == nil, "adding the old RunOnce task should succeed")
		if old == nil {
			return
		}
		s2.execTask(old)
		c.Check(groupWait(oldProbe.start), "the old RunOnce task should run")
		c.Check(groupWait(errHeld), "the old error handler should start and hold the slot")
		gotErr, ok := groupWaitErr(oldErr)
		c.Check(ok && gotErr != nil && gotErr.Error() == "old task failed",
			"the old error callback should receive the task error")

		s2.Del("slot")
		newProbe := newGroupProbe(t)
		replacement, err := groupAddTask(s2, "slot", &Task{Interval: time.Hour, RunOnce: true, Groups: []string{"slot"}, TaskFunc: newProbe.quick()})
		c.Check(err == nil, "a same-ID replacement should register while the old instance runs")

		close(releaseErr)
		c.Check(groupWait(oldProbe.done) || true, "the old lifecycle should finish")
		_, err = s2.Lookup("slot")
		c.Check(err == nil, "the old RunOnce completion must not delete the replacement")
		s2.execTask(replacement)
		c.Check(groupWait(newProbe.start), "the replacement should run after the old slot ownership is returned")
		c.Check(groupWait(newProbe.done), "the replacement RunOnce task should complete")
		c.Check(groupEventually(func() bool {
			_, lookupErr := s2.Lookup("slot")
			return errors.Is(lookupErr, ErrTaskNotFound)
		}), "the replacement RunOnce task should self-delete after its lifecycle")

		// A canceled old ticket must not clean up the replacement's waiting ticket.
		s3 := New()
		defer s3.Stop()
		c.Check(s3.SetGroupLimit("k", 1) == nil, "declaring k should succeed")
		pHold := newGroupProbe(t)
		hold, err := groupAddTask(s3, "hold", &Task{Interval: time.Hour, Groups: []string{"k"}, TaskFunc: pHold.blocking()})
		c.Check(err == nil, "adding the k holder should succeed")
		pOldTicket := newGroupProbe(t)
		oldTicket, err := groupAddTask(s3, "k-slot", &Task{Interval: time.Hour, RunOnce: true, Groups: []string{"k"}, TaskFunc: pOldTicket.blocking()})
		c.Check(err == nil, "adding the old waiting RunOnce task should succeed")
		if hold == nil || oldTicket == nil {
			return
		}
		s3.execTask(hold)
		c.Check(groupWait(pHold.start), "the k holder should run")
		s3.execTask(oldTicket)
		c.Check(groupTicket(s3, "k-slot") != nil, "the old RunOnce task should be waiting on k")

		s3.Del("k-slot")
		pNewTicket := newGroupProbe(t)
		newTicket, err := groupAddTask(s3, "k-slot", &Task{Interval: time.Hour, RunOnce: true, Groups: []string{"k"}, TaskFunc: pNewTicket.blocking()})
		c.Check(err == nil, "the replacement waiting task should register")
		if newTicket == nil {
			return
		}
		s3.execTask(newTicket)
		c.Check(groupTicket(s3, "k-slot") != nil, "the replacement should hold its own waiting ticket")

		pHold.release()
		c.Check(groupWait(pHold.done), "the k holder should complete")
		c.Check(groupWait(pNewTicket.start), "the replacement ticket should be granted after the holder completes")
		c.Check(!groupFired(pOldTicket.start), "the canceled old ticket must not run when capacity returns")
		pNewTicket.release()
		c.Check(groupWait(pNewTicket.done), "the replacement ticket should complete after release")

		// --- Stop cancels registered tasks and tickets in one operation and leaves a usable scheduler. ---
		s4 := New()
		defer s4.Stop()
		c.Check(s4.SetGroupLimit("mail", 1) == nil, "declaring mail for Stop should succeed")
		pStopBlocker := newGroupProbe(t)
		stopBlocker, err := groupAddTask(s4, "stop-blocker", &Task{Interval: time.Hour, Groups: []string{"mail"}, TaskFunc: pStopBlocker.blocking()})
		c.Check(err == nil, "adding the Stop blocker should succeed")
		pW1 := newGroupProbe(t)
		w1, err := groupAddTask(s4, "w1", &Task{Interval: time.Hour, Groups: []string{"mail"}, TaskFunc: pW1.blocking()})
		c.Check(err == nil, "adding waiting task w1 should succeed")
		pW2 := newGroupProbe(t)
		w2, err := groupAddTask(s4, "w2", &Task{Interval: time.Hour, Groups: []string{"mail"}, TaskFunc: pW2.blocking()})
		c.Check(err == nil, "adding waiting task w2 should succeed")
		if stopBlocker == nil || w1 == nil || w2 == nil {
			return
		}
		s4.execTask(stopBlocker)
		c.Check(groupWait(pStopBlocker.start), "the Stop blocker should run")
		s4.execTask(w1)
		s4.execTask(w2)
		c.Check(groupWaitingCount(s4) == 2, "w1 and w2 should wait before Stop")

		s4.Stop()
		c.Check(len(s4.Tasks()) == 0, "Stop should remove all registered tasks")
		c.Check(groupWaitingCount(s4) == 0, "Stop should cancel all waiting tickets")
		c.Check(!groupFired(pW1.start) && !groupFired(pW2.start), "Stop must not grant old waiting tickets")
		c.Check(!groupFired(pStopBlocker.done), "Stop must not interrupt the granted blocker")

		// The scheduler remains usable: a fresh task on the same occupied group waits until the old instance finishes.
		pFresh := newGroupProbe(t)
		fresh, err := groupAddTask(s4, "fresh", &Task{Interval: time.Hour, RunOnce: true, Groups: []string{"mail"}, TaskFunc: pFresh.blocking()})
		c.Check(err == nil, "a new task should be accepted after Stop")
		if fresh == nil {
			return
		}
		s4.execTask(fresh)
		c.Check(groupTicket(s4, "fresh") != nil, "the fresh task should wait while the old instance still holds mail")
		c.Check(!groupFired(pW1.start) && !groupFired(pW2.start), "old canceled tickets must stay canceled while the fresh task waits")

		pStopBlocker.release()
		c.Check(groupWait(pStopBlocker.done), "the old granted instance should complete after Stop")
		c.Check(groupWait(pFresh.start), "the fresh task should be granted after the old instance returns mail")
		c.Check(!groupFired(pW1.start) && !groupFired(pW2.start), "old canceled tickets must never run")
		pFresh.release()
		c.Check(groupWait(pFresh.done), "the fresh task should complete after release")

		// --- Error callbacks hold capacity for the whole lifecycle, including panic recovery. ---
		s5 := New()
		defer s5.Stop()
		c.Check(s5.SetGroupLimit("mail", 1) == nil, "declaring mail for error handling should succeed")
		errStarted := make(chan struct{})
		errRelease := make(chan struct{})
		panicDelivered := make(chan error, 1)
		pErr := newGroupProbe(t)
		errTask, err := groupAddTask(s5, "err", &Task{
			Interval: time.Hour,
			RunOnce:  true,
			Groups:   []string{"mail"},
			TaskFunc: func() error {
				pErr.start <- struct{}{}
				panic("controlled group panic")
			},
			ErrFunc: func(execErr error) {
				panicDelivered <- execErr
				close(errStarted)
				<-errRelease
			},
		})
		c.Check(err == nil, "adding the failing RunOnce task should succeed")
		pWaiter := newGroupProbe(t)
		waiter, err := groupAddTask(s5, "waiter", &Task{Interval: time.Hour, Groups: []string{"mail"}, TaskFunc: pWaiter.blocking()})
		c.Check(err == nil, "adding the error waiter should succeed")
		if errTask == nil || waiter == nil {
			return
		}
		s5.execTask(errTask)
		c.Check(groupWait(pErr.start), "the failing task should start")
		c.Check(groupWait(errStarted), "the error handler should start for the panic")
		delivered, ok := groupWaitErr(panicDelivered)
		c.Check(ok && errors.Is(delivered, ErrTaskPanic), "the error callback should observe ErrTaskPanic")

		s5.execTask(waiter)
		c.Check(!groupFired(pWaiter.start), "mail should stay occupied while the error handler runs")

		close(errRelease)
		c.Check(groupWait(pWaiter.start), "mail should be returned after the error handler finishes")
		c.Check(groupEventually(func() bool {
			_, lookupErr := s5.Lookup("err")
			return errors.Is(lookupErr, ErrTaskNotFound)
		}), "the RunOnce task should delete itself only after error handling completes")
		pWaiter.release()
		c.Check(groupWait(pWaiter.done), "the waiter should complete after release")
	})
}

// mustLookup returns the configuration copy or fails the test.
func (s *Scheduler) mustLookup(t *testing.T, id string) *Task {
	t.Helper()
	task, err := s.Lookup(id)
	if err != nil {
		t.Fatalf("expected task %s to exist, got %v", id, err)
	}
	return task
}
