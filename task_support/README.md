# 本地检查

`bash task_support/run.sh baseline` 运行原测试。`bash task_support/run.sh target` 联跑原测试，再运行 `task_support/feature_check.cjs`。

测试文件以 `module.exports = { cases: { … } }` 导出用例对象，必需组为 `roundtrip`、`masking`、`streaming`。每组函数接收 `check(条件, 失败时的说明)`，用它断言真实生产结果。各组在独立的 Node 进程正常返回获计数与完成标记；捕获失败也会使该组失败。可以用异步函数并等待断言结束。
