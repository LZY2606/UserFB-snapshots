使用随包编译器：node task_support/build.cjs；运行现有行为：node task_support/baseline.cjs。
node task_support/run-target.cjs 会重新编译、重跑兼容基线、运行新增回归及例程。
新增 test/iterative-calculation.cjs 导出 {cases}，cases 的 rounds/ranges/edits/failure 为 async ({HyperFormula,check}) 函数。
check.cell(workbook,{sheet,col,row},expected,tolerance=0) 从真实工作表读值，数字要求有限并按绝对容差比较；错误使用 {type:'CYCLE'}。
每组至少两次 check.cell，可再用 check.equal(actual,expected)、check.throws(fn,error)。
examples/iterative-calculation.cjs 接收输出目录，调用真实工作表 API 写 iteration.json：{before:[数值,...],after:[数值,...]}，完整结束输出 EXAMPLE_DONE。
这两个文件留给功能实现一起补充；缺少它们时目标命令失败。

例程 before/after 都按 [A1,B1] 排列并保存实际读取的数值（不截短小数）。固定入口还检查公开的单轮同时更新例和 SUM 例程结果；新增算法/测试/例程尚待实现。
