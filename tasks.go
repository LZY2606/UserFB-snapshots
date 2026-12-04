/*
Package tasks is an easy to use in-process scheduler for recurring tasks in Go. Tasks is focused on high frequency
tasks that run quick, and often. The goal of Tasks is to support concurrent running tasks at scale without scheduler
induced jitter.

Tasks is focused on accuracy of task execution. To do this each task is called within it's own goroutine.
This ensures that long execution of a single invocation does not throw the schedule as a whole off track.

As usage of this scheduler scales, it is expected to have a larger number of sleeping goroutines. As it is
designed to leverage Go's ability to optimize goroutine CPU scheduling.

For simplicity this task scheduler uses the time.Duration type to specify intervals. This allows for a simple
interface and flexible control over when tasks are executed.

Below is an example of starting the scheduler and registering a new task that runs every 30 seconds.

	// Start the Scheduler
	scheduler := tasks.New()
	defer scheduler.Stop()

	// Add a task
	id, err := scheduler.Add(&tasks.Task{
		Interval: time.Duration(30 * time.Second),
		TaskFunc: func() error {
			// Put your logic here
			return nil
		},
	})
	if err != nil {
		// Do Stuff
	}

Sometimes schedules need to started at a later time. This package provides the ability to start a task only after
a certain time. The below example shows this in practice.

	// Add a recurring task for every 30 days, starting 30 days from now
	id, err := scheduler.Add(&tasks.Task{
		Interval: time.Duration(30 * (24 * time.Hour)),
		StartAfter: time.Now().Add(30 * (24 * time.Hour)),
		TaskFunc: func() error {
			// Put your logic here
			return nil
		},
	})
	if err != nil {
		// Do Stuff
	}

It is also common for applications to run a task only once. The below example shows scheduling a task to run only once after
waiting for 60 seconds.

	// Add a one time only task for 60 seconds from now
	id, err := scheduler.Add(&tasks.Task{
		Interval: time.Duration(60 * time.Second),
		RunOnce:  true,
		TaskFunc: func() error {
			// Put your logic here
			return nil
		},
	})
	if err != nil {
		// Do Stuff
	}

One powerful feature of Tasks is that it allows users to specify custom error handling. This is done by allowing users to
define a function that is called when a task returns an error. The below example shows scheduling a task that logs when an
error occurs.

	// Add a task with custom error handling
	id, err := scheduler.Add(&tasks.Task{
		Interval: time.Duration(30 * time.Second),
		TaskFunc: func() error {
			// Put your logic here
			return nil
		},
		ErrFunc: func(e error) {
			log.Printf("An error occurred when executing task %s - %s", id, e)
		},
	})
	if err != nil {
		// Do Stuff
	}

Tasks also supports single-instance execution for tasks that should never overlap.

	// Add a single-instance task
	id, err := scheduler.Add(&tasks.Task{
		Interval:          time.Duration(30 * time.Second),
		RunSingleInstance: true,
		TaskFunc: func() error {
			// Put your logic here
			return nil
		},
	})
	if err != nil {
		// Do Stuff
	}

When you need access to a user-defined context or the task ID during execution, use the context-aware callbacks.

	// Add a task with context-aware callbacks
	id, err := scheduler.Add(&tasks.Task{
		Interval: time.Duration(30 * time.Second),
		TaskContext: tasks.TaskContext{
			Context: context.Background(),
		},
		FuncWithTaskContext: func(taskCtx tasks.TaskContext) error {
			log.Printf("running task %s", taskCtx.ID())
			return nil
		},
		ErrFuncWithTaskContext: func(taskCtx tasks.TaskContext, err error) {
			log.Printf("task %s failed: %s", taskCtx.ID(), err)
		},
	})
	if err != nil {
		// Do Stuff
	}

Group limits let a task be constrained by several capacity dimensions at once, for
example a tenant quota and a work-type quota. Declare each group with
Scheduler.SetGroupLimit and list the required groups on Task.Groups. A due execution
is admitted only when every group has capacity, reserving all slots atomically;
otherwise it waits as a sequenced ticket and the scheduler grants the oldest
runnable tickets as capacity changes.

	// Limit tenant acme to 4 concurrent jobs and the mail pool to 2 deliveries.
	if err := scheduler.SetGroupLimit("tenant-acme", 4); err != nil {
		// Do Stuff
	}
	if err := scheduler.SetGroupLimit("mail", 2); err != nil {
		// Do Stuff
	}
	err = scheduler.AddWithID("acme-notify", &tasks.Task{
		Interval: time.Duration(10 * time.Second),
		Groups:   []string{"tenant-acme", "mail"},
		TaskFunc: func() error {
			// Put your logic here
			return nil
		},
	})
	if err != nil {
		// Do Stuff
	}

If you need a deterministic identifier, tasks can also be added with a custom ID.

	err = scheduler.AddWithID("nightly-report", &tasks.Task{
		Interval: time.Duration(1 * time.Hour),
		TaskFunc: func() error {
			// Put your logic here
			return nil
		},
	})
	if err != nil {
		// Do Stuff
	}
*/
package tasks

import (
	"context"
	"errors"
	"fmt"
	"sync"
	"time"

	"github.com/rs/xid"
)

// Task contains the scheduled task details and control mechanisms. This struct is used during the creation of tasks.
// It allows users to control how and when tasks are executed.
type Task struct {
	// TaskContext allows for user-defined context that is passed to task functions.
	TaskContext TaskContext

	// Interval is the frequency that the task executes. Defining this at 30 seconds, will result in a task that
	// runs every 30 seconds.
	//
	// The below are common examples to get started with.
	//
	//  // Every 30 seconds
	//  time.Duration(30 * time.Second)
	//  // Every 5 minutes
	//  time.Duration(5 * time.Minute)
	//  // Every 12 hours
	//  time.Duration(12 * time.Hour)
	//  // Every 30 days
	//  time.Duration(30 * (24 * time.Hour))
	//
	Interval time.Duration

	// RunOnce is used to set this task as a single execution task. By default, tasks will continue executing at
	// the interval specified until deleted. With RunOnce enabled the task self deletes after the first execution
	// lifecycle completes. When an error handler is configured, that handler is part of the execution lifecycle.
	RunOnce bool

	// RunSingleInstance is used to set a task as a single instance task. By default, tasks will continue executing at
	// the interval specified until deleted. With RunSingleInstance enabled a subsequent task execution will be skipped
	// if the previous task execution is still running.
	//
	// This is useful for tasks that may take longer than the interval to execute. This will prevent multiple instances
	// of the same task from running concurrently.
	RunSingleInstance bool

	// Groups lists the capacity groups this task's executions must hold simultaneously. Every group name must have
	// been declared with Scheduler.SetGroupLimit before the task is added or its groups are updated. A due execution
	// is admitted only when a slot is available in every listed group at once; otherwise it waits as a ticket in
	// FIFO order until capacity is released or a limit is raised.
	//
	// An empty (or nil) list means the task is not constrained by any group limit and keeps the default direct
	// execution behavior. The slice is copied when the task is scheduled and when configuration copies are produced,
	// so mutating the task definition after Add does not affect the scheduler.
	Groups []string

	// StartAfter is used to specify when the task's interval schedule starts. When set to a future time, the task waits
	// until StartAfter before starting its recurring interval timer.
	StartAfter time.Time

	// TaskFunc is the user defined function to execute as part of this task.
	// Panics with non-nil recovered values are surfaced as ErrTaskPanic.
	//
	// Either TaskFunc or FuncWithTaskContext must be defined. If both are defined, FuncWithTaskContext will be used.
	TaskFunc func() error

	// ErrFunc allows users to define a function that is called when tasks return an error. If ErrFunc and
	// ErrFuncWithTaskContext are nil, errors from tasks will be ignored. Panics are recovered and ignored.
	//
	// Either ErrFunc or ErrFuncWithTaskContext must be defined. If both are defined, ErrFuncWithTaskContext will be used.
	ErrFunc func(error)

	// FuncWithTaskContext is a user defined function to execute as part of this task. This function is used in
	// place of TaskFunc with the difference in that it will pass the user defined context from the Task configurations.
	// Panics with non-nil recovered values are surfaced as ErrTaskPanic.
	//
	// Either TaskFunc or FuncWithTaskContext must be defined. If both are defined, FuncWithTaskContext will be used.
	FuncWithTaskContext func(TaskContext) error

	// ErrFuncWithTaskContext allows users to define a function that is called when tasks return an error.
	// If ErrFunc and ErrFuncWithTaskContext are nil, errors from tasks will be ignored. This function is used in place
	// of ErrFunc with the difference in that it will pass the user defined context from the Task configurations.
	// Panics are recovered and ignored.
	//
	// Either ErrFunc or ErrFuncWithTaskContext must be defined. If both are defined, ErrFuncWithTaskContext will be used.
	ErrFuncWithTaskContext func(TaskContext, error)

	// mu protects scheduler-owned runtime state.
	mu sync.RWMutex

	// id is the Unique ID created for each task. This ID is generated by the Add() function.
	id string

	// running is used for RunSingleInstance tasks to track whether a previous invocation is still running.
	running sync.Mutex

	// timer is the internal task timer. This is stored here to provide control via main scheduler functions.
	timer *time.Timer

	// ctx is the internal context used to control task cancelation.
	ctx context.Context

	// cancel is used to cancel tasks gracefully. This will not interrupt a task function that has already been
	// triggered.
	cancel context.CancelFunc
}

// TaskContext stores the user-defined context passed to task callbacks.
type TaskContext struct {
	// Context is a user-defined context.
	Context context.Context

	// id is the Unique ID created for each task. This ID is generated by the Add() function.
	id string
}

// safeOps safely change task's data
func (t *Task) safeOps(f func()) {
	t.mu.Lock()
	defer t.mu.Unlock()

	f()
}

// Scheduler stores the internal task list and provides an interface for task management.
type Scheduler struct {
	mu sync.RWMutex

	// tasks is the internal task list used to store tasks that are currently scheduled.
	tasks map[string]*Task

	// Group scheduling state: declared group limits/occupancy, the FIFO waiting
	// ticket queue, per-task ticket coalescing and per-task inflight grants.
	// All fields are guarded by mu (the same lock that guards tasks) so admission,
	// cancellation and group updates are decided in one atomic critical section.
	groups    map[string]*groupState
	waitQueue []*waitTicket
	waiting   map[*Task]*waitTicket
	inflight  map[*Task]int
	nextSeq   uint64
}

var (
	// ErrNilTask is returned when a nil task is provided to Add or AddWithID.
	ErrNilTask = errors.New("task cannot be nil")

	// ErrIDInUse is returned when a Task ID is specified but already used.
	ErrIDInUse = errors.New("ID already used")

	// ErrInvalidID is returned when AddWithID is called with an empty ID.
	ErrInvalidID = errors.New("task ID cannot be empty")

	// ErrMissingTaskFunc is returned when a task has no executable callback.
	ErrMissingTaskFunc = errors.New("either TaskFunc or FuncWithTaskContext must be provided")

	// ErrInvalidInterval is returned when a task interval is not greater than zero.
	ErrInvalidInterval = errors.New("task interval must be greater than zero")

	// ErrTaskNotFound is returned when a task ID does not exist in the scheduler.
	ErrTaskNotFound = errors.New("task not found")

	// ErrTaskPanic is returned when a user-supplied task callback panics.
	ErrTaskPanic = errors.New("task panicked")
)

// New will create a new scheduler instance that allows users to create and manage tasks.
func New() *Scheduler {
	s := &Scheduler{
		tasks:    make(map[string]*Task),
		groups:   make(map[string]*groupState),
		waiting:  make(map[*Task]*waitTicket),
		inflight: make(map[*Task]int),
	}
	return s
}

// Add will add a task to the task list and schedule it. Once added, tasks will wait the defined time interval and then
// execute. This means a task with a 15 second interval will be triggered 15 seconds after Add is complete. Not before
// or after (excluding typical machine time jitter).
//
//	// Add a task
//	id, err := scheduler.Add(&tasks.Task{
//		Interval: time.Duration(30 * time.Second),
//		TaskFunc: func() error {
//			// Put your logic here
//			return nil
//		},
//		ErrFunc: func(err error) {
//			// Put custom error handling here
//		},
//	})
//	if err != nil {
//		// Do stuff
//	}
func (schd *Scheduler) Add(t *Task) (string, error) {
	for {
		id := xid.New().String()
		err := schd.AddWithID(id, t)
		if errors.Is(err, ErrIDInUse) {
			continue
		}
		if err != nil {
			return "", err
		}
		return id, nil
	}
}

// AddWithID will add a task with an ID to the task list and schedule it. It will return ErrInvalidID if the ID is empty
// or ErrIDInUse if the ID is in-use. Once added, tasks will wait the defined time interval and then execute. This means
// a task with a 15 second interval will be triggered 15 seconds after Add is complete. Not before or after (excluding
// typical machine time jitter).
//
//	// Add a task
//	err := scheduler.AddWithID("nightly-report", &tasks.Task{
//		Interval: time.Duration(30 * time.Second),
//		TaskFunc: func() error {
//			// Put your logic here
//			return nil
//		},
//		ErrFunc: func(err error) {
//			// Put custom error handling here
//		},
//	})
//	if err != nil {
//		// Do stuff
//	}
func (schd *Scheduler) AddWithID(id string, t *Task) error {
	if t == nil {
		return ErrNilTask
	}

	// Check if TaskFunc is nil before doing anything
	if t.TaskFunc == nil && t.FuncWithTaskContext == nil {
		return ErrMissingTaskFunc
	}

	// Ensure Interval is positive to avoid immediate firing and tight rescheduling.
	if t.Interval <= time.Duration(0) {
		return ErrInvalidInterval
	}

	if id == "" {
		return ErrInvalidID
	}

	// Validate group syntax before taking the scheduler lock; the caller's slice
	// is never mutated, cloneForScheduling makes an independent copy.
	if _, err := validateGroupNames(t.Groups); err != nil {
		return err
	}

	// Check id is not in use, then add to task list and start background task
	schd.mu.Lock()
	defer schd.mu.Unlock()
	if _, ok := schd.tasks[id]; ok {
		return ErrIDInUse
	}

	for _, name := range t.Groups {
		if _, ok := schd.groups[name]; !ok {
			return fmt.Errorf("%w: %s", ErrGroupUnknown, name)
		}
	}

	task := t.cloneForScheduling(id)

	// Add task to schedule
	schd.tasks[task.id] = task
	schd.scheduleTask(task)

	return nil
}

// Del will unschedule the specified task and remove it from the task list. Deletion stops delayed or future
// invocations of a task, including any execution still waiting for group capacity, but does not interrupt a task
// function that has already started or its error callback; granted instances keep their group slots until the full
// lifecycle completes.
func (schd *Scheduler) Del(name string) {
	schd.del(name, nil)
}

func (schd *Scheduler) del(name string, expected *Task) {
	schd.mu.Lock()
	t, ok := schd.tasks[name]
	if !ok || (expected != nil && t != expected) {
		schd.mu.Unlock()
		return
	}
	delete(schd.tasks, name)

	// Remove every ungranted execution of this task from the waiting queue as part
	// of the same atomic decision that removes the task. Already granted instances
	// are untouched and release their slots through finishGrant.
	schd.removeTicketLocked(t)
	granted := schd.drainWaitingLocked()
	schd.mu.Unlock()

	schd.startGrants(granted)

	// Stop the task timer and cancel its context. This does not interrupt a
	// callback already running.
	if t.cancel != nil {
		t.cancel()
	}

	t.mu.Lock()
	defer t.mu.Unlock()

	if t.timer != nil {
		t.timer.Stop()
	}
}

// Lookup will find the specified task from the internal task list using the task ID provided. It returns
// ErrTaskNotFound when no task exists for the ID.
//
// The returned task is a copy of the scheduled task configuration. Scheduler-owned runtime state is intentionally
// excluded from the returned task.
func (schd *Scheduler) Lookup(name string) (*Task, error) {
	schd.mu.RLock()
	defer schd.mu.RUnlock()
	t, ok := schd.tasks[name]
	if ok {
		return t.Clone(), nil
	}
	return t, fmt.Errorf("%w: %s", ErrTaskNotFound, name)
}

// Tasks is used to return a copy of the internal tasks map.
//
// Each task in the returned map is a copy of the scheduled task configuration. Scheduler-owned runtime state is
// intentionally excluded from the returned tasks.
func (schd *Scheduler) Tasks() map[string]*Task {
	schd.mu.RLock()
	defer schd.mu.RUnlock()
	m := make(map[string]*Task)
	for k, v := range schd.tasks {
		m[k] = v.Clone()
	}
	return m
}

// Stop is used to unschedule and delete all tasks owned by the scheduler instance. Stop prevents delayed or future
// invocations, including every execution waiting for group capacity, but does not interrupt task functions that have
// already started; granted instances continue to completion and return their group slots. Group limit configuration
// is retained and the scheduler can register new tasks after Stop returns.
//
// All registered tasks and waiting tickets are canceled in a single atomic scheduler decision; Stop never deletes
// tasks one by one while other old tickets can be granted in between.
func (schd *Scheduler) Stop() {
	schd.mu.Lock()
	tasks := make([]*Task, 0, len(schd.tasks))
	for id, t := range schd.tasks {
		tasks = append(tasks, t)
		delete(schd.tasks, id)
	}
	// Cancel the whole waiting queue and ticket index together with the task map.
	schd.waitQueue = nil
	schd.waiting = make(map[*Task]*waitTicket)
	schd.mu.Unlock()

	for _, t := range tasks {
		if t.cancel != nil {
			t.cancel()
		}

		t.mu.Lock()
		if t.timer != nil {
			t.timer.Stop()
		}
		t.mu.Unlock()
	}
}

// scheduleTask creates the underlying scheduled task. If StartAfter is set, this routine will wait until the
// time specified.
func (schd *Scheduler) scheduleTask(t *Task) {
	delay := time.Until(t.StartAfter)
	if delay <= 0 {
		schd.armIntervalTimer(t)
		return
	}

	t.safeOps(func() {
		if t.ctx.Err() != nil {
			return
		}
		// Publish the delay timer before its callback can replace it with the interval timer.
		t.timer = time.AfterFunc(delay, func() { schd.armIntervalTimer(t) })
	})
}

// armIntervalTimer starts the task's recurring interval timer, unless the task has already been canceled.
func (schd *Scheduler) armIntervalTimer(t *Task) {
	t.safeOps(func() {
		if t.ctx.Err() != nil {
			return
		}
		t.timer = time.AfterFunc(t.Interval, func() { schd.execTask(t) })
	})
}

// execTask is the underlying scheduler, it is used to trigger and execute tasks.
// A due event goes through group admission first: ungrouped tasks and tasks whose
// groups all have capacity are granted immediately; otherwise the event becomes a
// sequenced waiting ticket. The cancel-or-admit decision is atomic under schd.mu.
func (schd *Scheduler) execTask(t *Task) {
	// A timer callback can already be running when Del cancels the task; do not start work after cancelation.
	if t.ctx.Err() != nil {
		return
	}

	grants := schd.dispatchDue(t)
	schd.startGrants(grants)

	// Reschedule task for next execution
	if !t.RunOnce {
		t.safeOps(func() {
			if t.ctx.Err() != nil || t.timer == nil {
				return
			}
			t.timer.Reset(t.Interval)
		})
	}
}

func runTask(t *Task) (err error) {
	defer func() {
		if r := recover(); r != nil {
			err = fmt.Errorf("%w: %v", ErrTaskPanic, r)
		}
	}()

	if t.FuncWithTaskContext != nil {
		return t.FuncWithTaskContext(t.TaskContext)
	}

	return t.TaskFunc()
}

func runTaskErrorHandler(t *Task, err error) {
	defer func() {
		_ = recover()
	}()

	if t.ErrFuncWithTaskContext != nil {
		t.ErrFuncWithTaskContext(t.TaskContext, err)
		return
	}

	if t.ErrFunc != nil {
		t.ErrFunc(err)
	}
}

// ID will return the task ID. This is the same as the ID generated by the scheduler when adding a task.
// If the task was added with AddWithID, this will be the same as the ID provided.
func (ctx TaskContext) ID() string {
	return ctx.id
}

// Clone will create a copy of the existing task definition. Scheduler-owned runtime state is intentionally excluded so
// the returned task can be treated as a reusable configuration template. The Groups slice is deep-copied so mutating
// the clone's group list cannot affect the scheduled task or another clone.
func (t *Task) Clone() *Task {
	task := &Task{}
	t.safeOps(func() {
		task.TaskFunc = t.TaskFunc
		task.FuncWithTaskContext = t.FuncWithTaskContext
		task.ErrFunc = t.ErrFunc
		task.ErrFuncWithTaskContext = t.ErrFuncWithTaskContext
		task.Interval = t.Interval
		task.StartAfter = t.StartAfter
		task.RunOnce = t.RunOnce
		task.RunSingleInstance = t.RunSingleInstance
		task.Groups = append([]string(nil), t.Groups...)
		task.TaskContext = t.TaskContext
		task.TaskContext.id = ""
	})
	return task
}

func (t *Task) cloneForScheduling(id string) *Task {
	task := t.Clone()
	task.ctx, task.cancel = context.WithCancel(context.Background())
	task.TaskContext.id = id
	task.id = id
	return task
}
