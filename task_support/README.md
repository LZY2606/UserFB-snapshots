# 本地检查

`bash task_support/run.sh baseline` 运行原测试，`bash task_support/run.sh target` 需要新增 `scte35/component_projection_test.go` 并联跑原测试。

在 `scte35` 包实现 `func TestComponentProjection(t *testing.T)`，导入 `github.com/Comcast/gots/v3/task_support/taskcheck`。在该函数内使用 `taskcheck.Run(t, func(c *taskcheck.C) { … })`，通过 `c.Check(条件, "失败时的说明")` 记录题面指定的实际内容断言。测试体应各自执行断言并正常返回。脚本以库中已有 runner 的规则核对真实 Go 测试结果、断言和完成记录。
