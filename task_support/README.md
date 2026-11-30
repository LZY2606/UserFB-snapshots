# 本地检查

`bash task_support/run.sh baseline` 运行原检查。`bash task_support/run.sh target` 编译 `test/native/test_ref_list_reordering.cpp` 并联跑原检查。

测试包含 `task_support/check.h`，用 `task_cases` 和 `task_case_count` 登记用例，必需组为 `ordering`、`references`、`compatibility`。每个用例返回 `int` 并正常返回 0，用 `TASK_CHECK(条件)` 检查生产结果。用例文件由随仓驱动调用，省略 `main`；一条断言失败即从当前用例返回失败。可通过随仓头文件查看数组和登记格式。

测试进程从 `test/native` 启动，`bash task_support/run.sh target` 还会联跑原 `test_nal`、`test_decode_multiref`、`test_decode_multiframe`。
