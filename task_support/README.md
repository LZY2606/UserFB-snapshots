# 本地检查

`bash task_support/run.sh baseline` 运行库原有正常路径。`bash task_support/run.sh target` 运行新测试，再联跑基线。

在 `boundary_coverage_test.go` 的 `fuzz` 包增加 `func TestBoundaryCoverage(t *testing.T)`，导入 `github.com/google/gofuzz/task_support/taskcheck`。回归用 `taskcheck.Run(t, func(c *taskcheck.C) { … })` 包住正文，用 `c.Check(条件, "失败说明")` 核对题面要求的实际生产行为。测试必须执行真实断言并正常返回，支架核对具名测试、断言和完成记录。

固定快照的旧测试 `TestFuzzer_AllowUnexportedFields` 使用种子 `1`，使非空字符串断言可重复。正常基线完整运行原有测试和断言。

## 回归登记：TestBoundaryCoverage

`boundary_coverage_test.go` 覆盖显式开启的边界覆盖模式（`Fuzzer.EnableCoverage` /
`DisableCoverage`，实现见 `coverage.go`）。该测试在固定 seed 下核对：

- 整数闭区间两端与中点、指针 nil/非 nil、集合 nil/空/恰有一项，路径用字段名、
  切片/数组元素 `*` 通配表示，map 只对值（`{}`）生效；同一通配路径重复出现仍算一个义务。
- 嵌套数组、map 值、定制生成器（按其最终放进对象的值记账）以及 JSON 往返属性。
- 预算耗尽后区分「从未到达」（如父指针为 nil 的子字段、不存在的字段）与
  「到达过但没见目标值」，且后续轮次不再改变判定、不保留每轮对象。
- 覆盖模式与 `SkipFieldsWithPattern`、`MaxDepth`、`NumElements`、定制生成器共存；
  关闭后同 seed 的随机序列与未开启时逐值一致（含 `NewFromGoFuzz` 的 `Source64`）。

