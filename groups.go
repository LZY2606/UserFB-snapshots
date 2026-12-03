package tasks

import (
	"errors"
	"fmt"
)

var (
	// ErrInvalidGroup is returned when a group name is empty, duplicated in a task's list, or when a negative group
	// limit is supplied.
	ErrInvalidGroup = errors.New("invalid group")

	// ErrGroupUnknown is returned when a task references a group that has not been declared with SetGroupLimit.
	ErrGroupUnknown = errors.New("group not declared")
)

// groupState tracks the declared capacity for a group and how much of it is currently granted.
type groupState struct {
	limit int
	used  int
}

// waitingTicket is an ungranted due execution. A task owns at most one ticket at any time.
type waitingTicket struct {
	seq    uint64
	task   *Task
	groups []string
}

// grantedExecution is an execution that has acquired all of its groups and is ready to run.
type grantedExecution struct {
	task   *Task
	groups []string
}

// SetGroupLimit creates or updates a group and its capacity. A limit of zero pauses grants for the group; running
// instances are not interrupted and existing usage is not reduced. Lowering a limit stops new grants until existing
// usage falls below the new limit. Raising a limit reschedules waiting executions immediately.
//
// SetGroupLimit returns ErrInvalidGroup for an empty name or a negative limit.
func (schd *Scheduler) SetGroupLimit(name string, limit int) error {
	if name == "" || limit < 0 {
		return ErrInvalidGroup
	}

	schd.mu.Lock()
	state, ok := schd.groups[name]
	if !ok {
		state = &groupState{}
		schd.groups[name] = state
	}
	state.limit = limit
	granted := schd.grantWaitingLocked()
	schd.mu.Unlock()

	schd.launchGranted(granted)
	return nil
}

// SetTaskGroups updates the groups a task must acquire before execution. It affects the task's current waiting ticket
// and all future due executions; a waiting ticket keeps its original sequence. Executions that have already been
// granted keep the group set they acquired when granted.
//
// SetTaskGroups returns ErrInvalidGroup for an empty or duplicated group name and ErrGroupUnknown when a group has not
// been declared. SetTaskGroups returns ErrTaskNotFound when the task does not exist. Invalid updates leave the task,
// its ticket and its groups unchanged.
func (schd *Scheduler) SetTaskGroups(id string, groups []string) error {
	schd.mu.Lock()
	t, ok := schd.tasks[id]
	if !ok {
		schd.mu.Unlock()
		return fmt.Errorf("%w: %s", ErrTaskNotFound, id)
	}
	if err := validateGroupConfig(groups); err != nil {
		schd.mu.Unlock()
		return err
	}
	for _, group := range groups {
		if _, ok := schd.groups[group]; !ok {
			schd.mu.Unlock()
			return fmt.Errorf("%w: %s", ErrGroupUnknown, group)
		}
	}

	t.safeOps(func() {
		t.Groups = append([]string(nil), groups...)
	})
	if t.waiting != nil {
		t.waiting.groups = append([]string(nil), groups...)
	}
	granted := schd.grantWaitingLocked()
	schd.mu.Unlock()

	schd.launchGranted(granted)
	return nil
}

// validateGroupConfig rejects empty and duplicated group names.
func validateGroupConfig(groups []string) error {
	seen := make(map[string]struct{}, len(groups))
	for _, group := range groups {
		if group == "" {
			return ErrInvalidGroup
		}
		if _, ok := seen[group]; ok {
			return ErrInvalidGroup
		}
		seen[group] = struct{}{}
	}
	return nil
}

// groupsAvailableLocked reports whether capacity can be granted for every group in the set at the same time. A
// missing declaration cannot satisfy a grant.
func (schd *Scheduler) groupsAvailableLocked(groups []string) bool {
	for _, group := range groups {
		state, ok := schd.groups[group]
		if !ok || state.used >= state.limit {
			return false
		}
	}
	return true
}

// useGroupsLocked records that a group set has been granted.
func (schd *Scheduler) useGroupsLocked(groups []string) {
	for _, group := range groups {
		if state, ok := schd.groups[group]; ok {
			state.used++
		}
	}
}

// admitLocked decides what happens to a due execution while the scheduler lock is held. It returns a granted
// execution when the task needs no capacity at all, or nil when the execution was skipped or queued as a waiting
// ticket. Queuing every group-bound execution, even when capacity is free, keeps ticket order authoritative so a new
// arrival cannot jump ahead of an older ticket for the same capacity.
func (schd *Scheduler) admitLocked(t *Task, seq uint64) *grantedExecution {
	if t.RunOnce {
		// A one-time task owns a single execution lifecycle.
		if t.active > 0 || t.waiting != nil {
			return nil
		}
	} else if t.RunSingleInstance {
		// A single-instance task is skipped while an instance is running or waiting.
		if t.active > 0 || t.waiting != nil {
			return nil
		}
	} else if t.waiting != nil {
		// One waiting ticket per task; repeated due events merge into it.
		return nil
	}

	groups := append([]string(nil), t.Groups...)
	if len(groups) == 0 {
		t.active++
		return &grantedExecution{task: t, groups: groups}
	}

	t.waiting = &waitingTicket{seq: seq, task: t, groups: groups}
	schd.waiting = append(schd.waiting, t.waiting)
	return nil
}

// grantWaitingLocked grants the oldest waiting tickets that can acquire all of their groups, in ticket order. A
// ticket that cannot run does not block older-behind tickets that can. Tickets whose task was deleted or replaced are
// discarded.
func (schd *Scheduler) grantWaitingLocked() []*grantedExecution {
	var granted []*grantedExecution
	kept := make([]*waitingTicket, 0, len(schd.waiting))
	for _, ticket := range schd.waiting {
		t := ticket.task
		if current, ok := schd.tasks[t.id]; !ok || current != t {
			continue
		}
		if !schd.groupsAvailableLocked(ticket.groups) {
			kept = append(kept, ticket)
			continue
		}
		schd.useGroupsLocked(ticket.groups)
		t.active++
		t.waiting = nil
		granted = append(granted, &grantedExecution{task: t, groups: ticket.groups})
	}
	schd.waiting = kept
	return granted
}

// launchGranted executes granted admissions outside the scheduler lock.
func (schd *Scheduler) launchGranted(executions []*grantedExecution) {
	for _, execution := range executions {
		go schd.runGranted(execution)
	}
}

// runGranted runs a task's execution lifecycle and returns its groups afterwards. RunTask recovers task and error
// handler panics, and the deferred release guarantees group ownership is returned for every completed lifecycle.
func (schd *Scheduler) runGranted(execution *grantedExecution) {
	t := execution.task
	if t.RunSingleInstance {
		t.running.Lock()
	}
	defer func() {
		schd.releaseExecution(t, execution.groups)
		if t.RunSingleInstance {
			t.running.Unlock()
		}
		if t.RunOnce {
			schd.del(t.id, t)
		}
	}()

	runTaskCycle(t)
}

// releaseExecution returns the granted capacity of a completed execution and admits any waiting tickets that have
// become runnable. Grants continue until no waiting ticket can run.
func (schd *Scheduler) releaseExecution(t *Task, groups []string) {
	schd.mu.Lock()
	for _, group := range groups {
		if state, ok := schd.groups[group]; ok && state.used > 0 {
			state.used--
		}
	}
	if t.active > 0 {
		t.active--
	}
	granted := schd.grantWaitingLocked()
	schd.mu.Unlock()

	schd.launchGranted(granted)
}
