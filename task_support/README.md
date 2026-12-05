# 本地检查

`bash task_support/run.sh baseline` 运行原检查。`bash task_support/run.sh target` 编译 `tests/regression.cpp` 并联跑原检查。

测试包含 `task_support/check.h`，用 `task_cases` 和 `task_case_count` 登记用例，必需组为 `coverage_read`、`coverage_write`、`compatibility`。每个用例返回 `int` 并正常返回 0，用 `TASK_CHECK(条件)` 检查生产结果。用例文件由随仓驱动调用，省略 `main`；一条断言失败即从当前用例返回失败。可通过随仓头文件查看数组和登记格式。

编译后的真实翻译器由环境变量 `TASK_HLSLPARSER` 给出。测试以 C++ 调用它，检查退出状态及真实 GLSL/MSL 文本，shader 输入和输出使用测试自己的临时路径。
