# 打印会话的纸面确认与人工翻面恢复

实现语言：Node.js + JavaScript。输入约定及公开操作样例在 materials/；核心实现、测试与示例不使用 Python。采用语言标准库和浏览器原生API，不接在线服务或账号。平台工具链前提见 requirements.md。

请提供应用启动命令、浏览器操作说明和 test/checks.mjs。该文件导出 checks 数组，包含 normal、counterexample、recovery 三组，每项为 {name, async run(c)}。c.equal(actual,expected,message) 与 c.ok(condition,message) 用于断言；每组调用真实实现并执行至少一条断言，界面操作还需有真实浏览器演示步骤。

材料完整性检查：`node task_support/check-inputs.mjs`。

实现后的检查入口：`node task_support/run-checks.mjs`。缺少实现测试或没有实际断言时此入口失败。当前材料检查只验证输入完整性，不表示应用功能已经实现。

## 实现说明

- `src/session.js` — 打印会话状态机：正面按纸张顺序逐面发送、确认后停在待翻纸；翻纸确认后背面按纸张反序；发送与确认分开记账；断连把已发未确认面标为不确定；回执绑定会话/纸面/尝试；取消只丢未发送面。
- `src/printer.js` — 可暂停的本地打印机模拟器，维护独立的“打印机纸面计数”，支持暂停、断连、丢失回执、暂扣回执（迟到回执）。
- `src/manager.js` — 会话与打印机接线 + 持久化（`data/sessions.json`），重开页面可继续原会话。
- `src/server.js` — 标准库 HTTP 服务（静态控制台 + JSON API）。
- `public/` — 浏览器控制台。
- `test/checks.mjs` — normal / counterexample / recovery 三组检查，调用真实实现。

## 启动

```
node src/server.js        # 默认 8080 端口，PORT 环境变量可改
```

浏览器打开 `http://localhost:8080/`。

## 浏览器演示步骤

1. **正常手动双面**：输入 `s1,s2` 新建会话 → “开始（送全部正面）”→ 正面 s1、s2 逐面确认后停在“等待人工翻纸”→ 点“操作者确认已翻纸”→ 背面按 s2、s1 反序送出 → 完成。账本中“发送纸面”和“收到确认”是分开的记录。
2. **断连与裁定**：打开“丢失回执”，新建会话并开始 → 纸面已发送但确认丢失 → 点“断连”→ 该面标为“不确定（断连）”→ 点“重连”，不会自动重发也不算成功 → 在该面行内选“已打印”或“需要重印”（重印用新尝试号再送一次）。
3. **迟到/重复回执**：打开“暂扣回执”让回执滞留，制造重印后点“送出暂扣回执”，旧尝试的回执被记为“回执被忽略（旧尝试迟到）”，不推进队列；在打印机已打列表里点“重发此回执”注入重复确认，下一面不会被跳过。
4. **对照与取消**：页面中部“对照”条展示会话账本（已发送/已确认/裁定）与打印机纸面计数的差异；“取消会话”只丢弃未发送面，已确认与不确定记录留存。刷新或重开页面后从左侧列表点选即可继续原会话。

## 检查

```
node task_support/check-inputs.mjs   # 材料完整性
node task_support/run-checks.mjs     # 应用检查（test/checks.mjs）
```
