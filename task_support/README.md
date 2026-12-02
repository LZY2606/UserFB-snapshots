# 本地检查

`bash task_support/run.sh baseline` 运行库原有正常路径。`bash task_support/run.sh target` 运行新测试，再联跑基线。

在 `boundary_coverage_test.go` 的 `fuzz` 包增加 `func TestBoundaryCoverage(t *testing.T)`，导入 `github.com/google/gofuzz/task_support/taskcheck`。回归用 `taskcheck.Run(t, func(c *taskcheck.C) { … })` 包住正文，用 `c.Check(条件, "失败说明")` 核对题面要求的实际生产行为。测试必须执行真实断言并正常返回，支架核对具名测试、断言和完成记录。

固定快照的旧测试 `TestFuzzer_AllowUnexportedFields` 使用种子 `1`，使非空字符串断言可重复。正常基线完整运行原有测试和断言。
