# 本地检查

`bash task_support/run.sh baseline` 运行库原有正常路径。`bash task_support/run.sh target` 编译生产库、运行新用例，再联跑基线。

在 `tests/nesting_contract.c` 包含 `task_support/check.h`，登记 `task_cases` 和 `task_case_count`，必需组为 `parsing`、`printing`、`bounds`。各组可以登记多个用例，每个用例返回 int，至少用一次 `TASK_CHECK(条件)` 核对题面规定的真实生产结果，完成后返回 0。共享驱动负责提供 main。编译成功、用例缺失、只启动未正常返回以及吞掉失败都不能算组完成。若用例运行生产线程，先汇总各线程观测，再在用例线程断言。

测试体通过 CJSON_NESTING_LIMIT 读取当前限值。支架分别以 6 和 11 编译真实库及同一测试文件，各组在两套构建都必须有效执行。
