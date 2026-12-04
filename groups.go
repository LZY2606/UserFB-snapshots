package tasks

import (
	"errors"
	"fmt"
)

// Group limit sentinels. Callers can branch with errors.Is.
var (
	// ErrInvalidGroup is returned when a group name is empty, a limit is negative,
	// or a task's group list contains an empty or duplicated group name.
	ErrInvalidGroup = errors.New("invalid group")

	// ErrGroupUnknown is returned when a task references a group that has not been
	// declared with SetGroupLimit.
	ErrGroupUnknown = errors.New("unknown group")
)

// groupState is the scheduler-owned capacity bookkeeping for one declared group.
type groupState struct {
	// name is the group identifier.
	name string

	// limit is the maximum number of granted executions allowed to occupy the group
	// at the same time. A limit of zero pauses all new grants for the group.
	limit int

	// used is the number of slots currently occupied by granted instances whose
	// lifecycle (task callback plus error callback) has not completed.
	used int
}

// waitTicket is a due execution that could not be admitted because at least one of
// its groups lacked capacity. Tickets form a single FIFO queue ordered by seq.
type waitTicket struct {
	// seq is the monotonic sequence assigned when the due execution entered the
	// waiting queue. It never changes, including when SetTaskGroups rewrites the
	// task's group set while the ticket waits.
	seq uint64

	// task is the scheduled task the ticket belongs to. Its current Groups value is
	// read at admission time, so a SetTaskGroups update applies to this ticket.
	task *Task
}

// groupGrant is an admitted execution that has atomically reserved every group it
// requires. The group snapshot is fixed at grant time; later SetTaskGroups calls do
// not move an already granted instance between groups.
type groupGrant struct {
	// seq is the sequence of the ticket this grant came from, or zero for a
	// directly admitted due execution.
	seq uint64

	// task is the task being executed.
	task *Task

	// groups is the immutable group set reserved for this instance.
	groups []string
}

// validateGroupNames checks the syntactic rules for a task's group list and
// returns an independent normalized copy. An empty list is valid and means the
// task is not subject to group limits.
func validateGroupNames(groups []string) ([]string, error) {
	normalized := make([]string, 0, len(groups))
	seen := make(map[string]struct{}, len(groups))
	for _, name := range groups {
		if name == "" {
			return nil, fmt.Errorf("%w: group name must not be empty", ErrInvalidGroup)
		}
		if _, dup := seen[name]; dup {
			return nil, fmt.Errorf("%w: duplicate group name %q", ErrInvalidGroup, name)
		}
		seen[name] = struct{}{}
		normalized = append(normalized, name)
	}
	return normalized, nil
}

// SetGroupLimit creates or updates the capacity limit of a group. A limit of zero
// pauses new grants for the group; running instances are never canceled and keep
// their occupied slots until they finish. A negative limit or an empty name is
// rejected with ErrInvalidGroup and leaves existing state untouched.
//
// Raising a limit immediately drains the waiting queue; lowering it only stops
// further grants once current occupancy is at or above the new limit.
func (schd *Scheduler) SetGroupLimit(name string, limit int) error {
	if name == "" || limit < 0 {
		return fmt.Errorf("%w: name must be non-empty and limit must be non-negative", ErrInvalidGroup)
	}

	schd.mu.Lock()
	if group, ok := schd.groups[name]; ok {
		group.limit = limit
	} else {
		schd.groups[name] = &groupState{name: name, limit: limit}
	}
	granted := schd.drainWaitingLocked()
	schd.mu.Unlock()

	schd.startGrants(granted)
	return nil
}

// SetTaskGroups replaces the group set of a scheduled task. The new list must use
// non-empty, unique names and every group must have been declared with
// SetGroupLimit; otherwise ErrInvalidGroup or ErrGroupUnknown is returned and the
// task configuration is left unchanged. An empty list removes group constraints.
//
// The update applies atomically to the task's existing waiting ticket (which keeps
// its original queue sequence) and to all future due executions. Instances that
// were already granted keep the group set they reserved.
func (schd *Scheduler) SetTaskGroups(id string, groups []string) error {
	schd.mu.Lock()
	task, ok := schd.tasks[id]
	if !ok {
		schd.mu.Unlock()
		return fmt.Errorf("%w: %s", ErrTaskNotFound, id)
	}

	// Validate everything before committing so an invalid update cannot leave a
	// partial group configuration behind.
	normalized, err := validateGroupNames(groups)
	if err != nil {
		schd.mu.Unlock()
		return err
	}
	for _, name := range normalized {
		if _, declared := schd.groups[name]; !declared {
			schd.mu.Unlock()
			return fmt.Errorf("%w: %s", ErrGroupUnknown, name)
		}
	}

	// Swap the slice under the task lock as well so Clone (which copies Groups
	// under task.mu) cannot race the replacement.
	task.mu.Lock()
	task.Groups = normalized
	task.mu.Unlock()

	granted := schd.drainWaitingLocked()
	schd.mu.Unlock()

	schd.startGrants(granted)
	return nil
}

// groupsAvailableLocked reports whether one more slot can be reserved in every
// group of the set simultaneously. Caller must hold schd.mu. The check is all-or-
// nothing: no group occupancy is mutated here.
func (schd *Scheduler) groupsAvailableLocked(groups []string) bool {
	for _, name := range groups {
		group, ok := schd.groups[name]
		if !ok {
			// A task can only reference declared groups through Add/SetTaskGroups,
			// but treat an unknown group as blocked rather than granting partial
			// capacity.
			return false
		}
		if group.limit <= 0 {
			return false
		}
		if group.used+1 > group.limit {
			return false
		}
	}
	return true
}

// admitLocked reserves all required slots atomically and records the grant.
// Caller must hold schd.mu.
func (schd *Scheduler) admitLocked(ticket *waitTicket, groups []string) *groupGrant {
	grant := &groupGrant{
		seq:    ticket.seq,
		task:   ticket.task,
		groups: append([]string(nil), groups...),
	}
	for _, name := range grant.groups {
		schd.groups[name].used++
	}
	schd.inflight[grant.task]++
	return grant
}

// drainWaitingLocked grants the oldest runnable tickets repeatedly until no
// ticket in the queue can currently be admitted. Each grant picks the oldest
// ticket whose complete group set fits, so a blocked queue head is skipped while
// later runnable tickets pass; every individual grant still goes to the oldest
// runnable ticket first, preserving FIFO grant order.
//
// Returned grants are fully recorded (slots reserved, tickets removed, inflight
// counted); the caller releases schd.mu and then calls startGrants so user
// callbacks never run while the scheduler lock is held.
func (schd *Scheduler) drainWaitingLocked() []*groupGrant {
	var granted []*groupGrant

	for {
		picked := -1
		for i, ticket := range schd.waitQueue {
			if schd.groupsAvailableLocked(ticket.task.Groups) {
				picked = i
				break
			}
		}
		if picked < 0 {
			return granted
		}

		ticket := schd.waitQueue[picked]
		schd.waitQueue = append(schd.waitQueue[:picked], schd.waitQueue[picked+1:]...)
		delete(schd.waiting, ticket.task)

		grant := schd.admitLocked(ticket, ticket.task.Groups)
		granted = append(granted, grant)
	}
}

// removeTicketLocked drops a task's outstanding waiting ticket, if any.
// Caller must hold schd.mu.
func (schd *Scheduler) removeTicketLocked(task *Task) {
	ticket := schd.waiting[task]
	if ticket == nil {
		return
	}
	for i, queued := range schd.waitQueue {
		if queued == ticket {
			schd.waitQueue = append(schd.waitQueue[:i], schd.waitQueue[i+1:]...)
			break
		}
	}
	delete(schd.waiting, task)
}

// dispatchDue is the single atomic boundary for a timer due event. It decides
// whether the execution is canceled, coalesced into an existing ticket, admitted
// immediately, or enqueued as a new waiting ticket, then drains the queue. The
// returned grants are recorded and must be started after schd.mu is released.
func (schd *Scheduler) dispatchDue(task *Task) []*groupGrant {
	schd.mu.Lock()
	defer schd.mu.Unlock()

	// Cancellation/deletion and admission are decided in one critical section so
	// a due event cannot become a grant after Del/Stop removed the task.
	if task.ctx.Err() != nil {
		return nil
	}
	current, ok := schd.tasks[task.id]
	if !ok || current != task {
		return nil
	}

	if task.RunSingleInstance {
		// Skip subsequent dues while an instance is granted/running (including its
		// error callback) or while a ticket is already waiting.
		if schd.inflight[task] > 0 || schd.waiting[task] != nil {
			return nil
		}
	} else if schd.waiting[task] != nil {
		// At most one waiting ticket per task; duplicate due events merge into it.
		return nil
	}

	groups := task.Groups
	if len(groups) == 0 {
		// Ungrouped tasks keep the original direct-execution path with no capacity
		// bookkeeping, but still count as inflight so RunSingleInstance gating and
		// lifecycle accounting see the grant before its goroutine starts.
		grant := &groupGrant{task: task}
		schd.inflight[task]++
		return []*groupGrant{grant}
	}

	if schd.groupsAvailableLocked(groups) {
		ticket := &waitTicket{task: task}
		return append([]*groupGrant{schd.admitLocked(ticket, groups)}, schd.drainWaitingLocked()...)
	}

	ticket := &waitTicket{seq: schd.nextSeq + 1, task: task}
	schd.nextSeq = ticket.seq
	schd.waitQueue = append(schd.waitQueue, ticket)
	schd.waiting[task] = ticket

	return schd.drainWaitingLocked()
}

// startGrants launches admitted executions outside the scheduler lock.
func (schd *Scheduler) startGrants(grants []*groupGrant) {
	for _, grant := range grants {
		schd.startGranted(grant)
	}
}

// startGranted runs one admitted execution in its own goroutine. Group slots are
// released only after the task callback and any error callback have both
// returned (or panicked and been recovered), matching the existing lifecycle.
func (schd *Scheduler) startGranted(grant *groupGrant) {
	task := grant.task

	go func() {
		// finishGrant releases the reserved slots and wakes waiting tickets. It is
		// registered first so it runs after every other deferred cleanup.
		defer schd.finishGrant(grant)

		if task.RunOnce {
			// Self-deletion is deferred until the full lifecycle (task plus error
			// handler) completes; del ignores a task pointer that was replaced.
			defer schd.del(task.id, task)
		}

		if task.RunSingleInstance {
			// Backstop for the overlap guarantee; admission already gates on
			// inflight, so this lock is normally acquired immediately.
			if !task.running.TryLock() {
				return
			}
			defer task.running.Unlock()
		}

		err := runTask(task)
		if err != nil && (task.ErrFunc != nil || task.ErrFuncWithTaskContext != nil) {
			runTaskErrorHandler(task, err)
		}
	}()
}

// finishGrant returns a grant's reserved slots and runs the admission sweep. It
// is the only release path and is guaranteed to run via defer, including after a
// panic in the task or error callback (both are recovered inside runTask and
// runTaskErrorHandler).
func (schd *Scheduler) finishGrant(grant *groupGrant) {
	schd.mu.Lock()
	for _, name := range grant.groups {
		if group, ok := schd.groups[name]; ok {
			group.used--
			if group.used < 0 {
				group.used = 0
			}
		}
	}

	schd.inflight[grant.task]--
	if schd.inflight[grant.task] <= 0 {
		delete(schd.inflight, grant.task)
	}

	granted := schd.drainWaitingLocked()
	schd.mu.Unlock()

	schd.startGrants(granted)
}
