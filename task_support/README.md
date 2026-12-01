# 本地检查

`bash task_support/run.sh baseline` 运行原检查。`bash task_support/run.sh target` 编译 `task_support/feature_check.cpp` 并联跑原检查。

测试包含 `task_support/check.h`，用 `task_cases` 和 `task_case_count` 登记用例，必需组为 `candidates`、`anchors`、`resampling`。每个用例返回 `int` 并正常返回 0，用 `TASK_CHECK(条件)` 检查生产结果。用例文件由随仓驱动调用，省略 `main`；一条断言失败即从当前用例返回失败。可通过随仓头文件查看数组和登记格式。

当前 `feature_check.cpp` 登记的是 `Analysis/OfflineAudioAligner.h` 的离线对齐回归：`candidates` 组核对每窗至多三个候选、绝对延迟上限、置信度门限、候选最小间距以及重复鼓点窗同时保留 0 与 10 两个节拍；`anchors` 组核对连续三窗延迟 0、{0,10}、10 在漂移限 1 下只接上前两窗、单个空窗补线性中点推算锚点、长空白断开、以及已知漂移时间映射；`resampling` 组核对参考长度输出、无效位与零样本、四点 Catmull–Rom 重构精度、越界四点取样置无效，以及分块送数与一次性结果一致且极性只报告。
