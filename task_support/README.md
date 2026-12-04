The source tree contains the original tasks implementation and tests. The small xid dependency is vendored with its MIT license, so the commands use Go vendor mode and require no module download.

`bash task_support/run.sh baseline` runs selected original lifecycle tests and real Scheduler callbacks. The callback program reports whether the new group API is present; its presence is not a baseline failure condition. Preserve the existing callback assertions.

Add group_contract_test.go using package tasks. Define TestGroupAdmission, TestGroupMutation and TestGroupCancellation. Import testing and github.com/madflojo/tasks/task_support/taskcheck. Each group should use taskcheck.Run(t, func(c *taskcheck.C) { c.Check(condition, "description") }). Test real scheduler state transitions and callbacks. Package-local tests can use the existing execTask entry point on scheduled Task objects to control due-event order, while channel barriers control completion; also exercise real timer-triggered execution.

`bash task_support/run.sh target` requires the new file and all three completed groups with actual assertions, then runs the production baseline. Empty, skipped and early-exiting test groups are rejected. The counted checks show that tests ran, not that any particular implementation is correct.
