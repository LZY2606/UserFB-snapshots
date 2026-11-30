测试文件须处于 tasksupport 包，导入 github.com/ossf/osv-schema/tools/osv-linter/task_support/taskcheck。每组用 taskcheck.Run(t, func(c *taskcheck.C) { c.Check(actual == wanted, "结果") }) 记录比较。
