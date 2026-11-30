在 tests/task_regression.cpp 引用 task_support/check.h。
声明该头文件规定的 task_cases 和 task_case_count，测试组名为 ZeroPhase。
每条 task_case 提供独立名称和返回 0 表示成功的函数，在函数内用 TASK_CHECK 断言。
生产 API 还会由 task_support/api_probe.cpp 单独编译并调用。
