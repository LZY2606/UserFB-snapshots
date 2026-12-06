# 浏览器演示流程（断包 / 重排 / 打开期间删除 / 切文档 / 单选原子性）

所有流程都在本机运行。启动服务：

```bash
go run .            # 默认 http://127.0.0.1:8787
# 或 make run
```

然后在浏览器打开三个标签（建议各一个窗口并排）：

| 角色 | 地址 | 作用 |
| --- | --- | --- |
| 文档界面 | http://127.0.0.1:8787/document.html | 权威菜单状态、结构/可用变更、点击最终复验 |
| 原生菜单 | http://127.0.0.1:8787/menu.html | macOS 风格菜单，同步状态机与拒绝提示 |
| 故障控制台 | http://127.0.0.1:8787/control.html | 队列控制、一键剧本、点击注入、帧镜像 |

> 三个页面都连上后，控制台顶部三个 presence 圆点应全部变绿。控制台的
> “运行剧本”按钮会用真实页面协议跑下面的流程并自动断言；本文件描述的是
> **手动逐步操作**版本，便于观察每一步。

协议约定（代码见 `web/assets/menu-sync.js`、`web/assets/document-model.js`，
Go 参考实现见 `internal/sync`、`internal/docgate`）：

- 结构包：`snapshot{docId,version,items[]}` 与 `delta{docId,version,baseVersion,ops[]}`。
- 可用状态：`availability{docId,updates[{id,enabled}]}`，不带结构版本。
- 点击：`click{docId,openId,actionId,renderVersion}`；结论：`click-result{ok,reason,...}`。
- 拒绝原因码：`doc_mismatch` / `session_stale` / `action_removed` / `action_disabled`。

---

## 流程一：模拟断包（漏包）→ 请求完整快照 → 恢复

**目的**：结构包必须带基准版本；漏掉中间包时，消费者不能把后续增量硬套到当前树。

1. 打开三个页面，等菜单页 HUD 显示 `文档 doc-a · v1`、单选徽章 `view.mode 1/1 ✓`。
2. 在控制台把 **“结构包自动放行”** 开关关掉。队列摘要变为“待放行 0”，此后所有
   delta/snapshot 都会挂在队列里（availability 仍直通）。
3. 切到**文档界面**，在“菜单结构操作”里：
   - 动作选 `view.zoom-in`，点 **下移**（产生 v2，zoom-in/zoom-out 换序，`base=1`）；
   - 动作选 `view.sidebar`，点 **勾选切换**（产生 v3，`base=2`）。
4. 回到控制台队列表，应看到 `q002 delta doc-a v2 ← v1 · 2 ops`、
   `q003 delta doc-a v3 ← v2 · 1 ops` 两行 **待放行**。
5. 点击 `q002` 行的 **丢弃**（人为断包，v2 永不投递）。
6. 点击 `q003` 行的 **放行**（只放 v3）。
7. 观察**菜单页**日志，依次出现：
   - `⚠ 基准缺口：包 v3 base=v2，当前 v1（base v2 != current v1）→ 不硬套`
   - `已请求完整快照（have v1：…）`
   - HUD 版本仍为 `v1`（v3 没有被应用）。
8. 控制台队列出现文档响应的 `snapshot doc-a v3 · N items`（它也在手动队列里）。
   点击该行 **放行**。
9. 菜单页出现 `应用完整快照 v3`，HUD 变为 `v3`；菜单结构与文档当前状态一致
   （侧边栏勾选、缩放项顺序都是最新）。
10. 在控制台重新打开 **“结构包自动放行”**（会按序冲刷残留 pending）。

**自动等价**：控制台剧本 `① 模拟断包`（4 条断言）；无端口版 `node test/scenario-sim.mjs`
中 `loss` 同样通过。

---

## 流程二：增量重排（乱序释放）

**目的**：任意释放顺序下，基准不匹配的包一律拒绝；迟到的合法链环仍可补链；
最终由快照收敛。

1. 控制台点 **↺ 重置全部会话**（三页回到初始 v1；自动放行恢复开启）。
2. 关闭 **自动放行**。
3. 在文档界面连续制造三个版本：
   - `view.zoom-in` **下移** → v2（base 1）；
   - `view.sidebar` **勾选切换** → v3（base 2）；
   - 动作选 `view.zoom-reset`，标签输入 `实际大小（100%）`，点 **重命名** → v4（base 3）。
4. 队列里 `q002=v2、q003=v3、q004=v4` 全部 pending。
5. **乱序第 1 个**：放行 `q003`（v3 先到）。菜单日志报 `gap-detected v3 have=1 base=2`
   并发出快照请求；菜单版本保持 v1。
6. **乱序第 2 个**：放行 `q002`（迟到的链环 v2，base=1 匹配）。菜单出现
   `应用增量 v2（base v1，2 ops）`，HUD 到 `v2`。
7. **乱序第 3 个**：放行 `q004`（v4 的 base=3 ≠ 当前 v2）。菜单再次报缺口
   `gap-detected v4 have=2`，不硬套。
8. 点 **按序放行 pending**（或“随机乱序放行”）把积压的快照包放出；菜单应用
   `snapshot v4`，HUD 到 `v4`，重命名/勾选/顺序全部正确。
9. 打开自动放行。控制台转录或菜单日志里，以 delta 形式应用过的只有 `v2`；
   v3/v4 都没有被硬套。

**自动等价**：剧本 `② 增量重排`（5 条断言，含“delta-applied 版本序列恰为 [2]”）。

---

## 流程三：菜单打开期间删除动作（核心冻结 + 过期点击复验）

**目的**：菜单打开时结构冻结直到关闭；但被删动作的冻结行仍可点击，点击按稳定 ID
携带上下文，文档用当前状态再次拒绝。

1. 重置会话，保持自动放行开启。
2. 切到**原生菜单**标签，点击菜单栏 **文件** 标题，弹出菜单；HUD 出现
   `菜单状态 已冻结 · …`、黄色横幅 `🔒 菜单打开期间结构已冻结于 v1`，
   日志出现 `菜单打开 … 结构冻结于 v1`。
3. 不要关菜单。切到**文档界面**（菜单标签留在后台/另一窗口），动作选
   `file.close`（“关闭文档”），点 **删除动作**。文档发布 `delta v2`（remove file.close）。
4. 回到**原生菜单**标签观察：
   - 日志出现 `应用增量 v2（base v1，1 ops）`，HUD 已应用版本变为 `v2`
     （对账树前进）；
   - 但弹出的“文件”菜单里 **“关闭文档 ⌘W” 仍然显示**（冻结渲染副本，
     `renderedIds` 仍含 `file.close`）。
5. 实时可用验证（可选并行观察）：在文档界面把 `edit.redo` 设为不可用/可用，
   菜单“编辑”菜单（可鼠标移到“编辑”标题切换弹窗，同一会话）里重做项灰显状态
   实时变化——**可用性不受冻结限制**。
6. 在仍打开的“文件”菜单中点击 **“关闭文档”** 这一行（它在冻结树里，行上的
   `data-action-id="file.close"`）。
7. 菜单右下角弹出红色 Toast：`⛔ 文档拒绝过期点击 · file.close`，
   正文 `动作 file.close 已不存在于文档当前菜单…`，角标 `reason=action_removed`；
   菜单日志记录 `click-result file.close: ok=false reason=action_removed`。
   菜单按原生行为在点击后关闭，冻结解除。
8. 再次打开“文件”菜单：`file.close` 已消失（关闭后渲染最新树 v2）。
9. 文档界面右侧计数里“关闭”仍为 **0**——被拒绝的点击没有副作用。

> 控制台一键剧本 `③ 打开期间删除动作` 用协议帧复现第 2–7 步（自动捕获真实
> `openId`、断言冻结渲染仍含该项、`click-result.reason==='action_removed'`、
> 计数为 0、关闭后该项消失），共 6 条断言。

---

## 流程四：切换活动文档后，旧菜单迟到点击不得作用到新文档

1. 重置会话。在菜单页打开 doc-a 的 **文件** 菜单（捕获会话 `openIdA`）。
2. 在文档界面点击标签 **随手记.txt（doc-b）** 切换活动文档；文档发布 doc-b
   的 `snapshot v1`。
3. 菜单页收到 doc-b 快照且发现文档流变化：自动关闭旧菜单并发 `menu-close`
   （日志 `菜单关闭 …`），HUD 文档变为 `doc-b · v1`。
4. 在控制台“点击注入器”选择 `docId=doc-a`、`openId` 填第 1 步的 `openIdA`
   （也可直接点快捷按钮 **“旧文档 d1/save 式迟到点击”** 后把 docId 改成
   `doc-a`、action 填 `file.save`），点 **发送点击**。
5. 菜单/控制台镜像出现 `click-result`：`ok=false reason=doc_mismatch`，
   消息说明活动文档是 doc-b。文档界面 doc-b 的“保存”计数仍为 **0**。
6. 在菜单页（当前已是 doc-b）打开 **文件**，点击 **保存**（新会话 `openIdB`）：
   绿色 Toast `✅ 文档接受动作 · file.save`；文档界面 doc-b 保存计数变为 **1**。
7. 再用注入器发送 `docId=doc-b`、`openId=openIdA`、`actionId=file.save`：
   得到 `reason=session_stale`，doc-b 保存计数仍为 1。

一键剧本 `④ 切文档后迟到点击` 自动完成全部断言（8 条）。

材料 `materials/cases.json` 的抽象用例 `recovery: {source_document:d1, active_document:d2, click:"old:d1/save"}`
在 `test/checks.mjs` 的 `recovery` 组中用同一个纯判定函数
`validateClickState` 在 d1/d2 抽象状态上复现，并在真实 doc-a/doc-b 模型上
端到端验证。

---

## 流程五：单选组批量改组的原子性（无“两个勾选”瞬间）

1. 重置会话。菜单页 HUD 单选徽章显示 `view.mode 1/1 ✓`（编辑模式勾选）。
2. 文档界面“单选组批量改组”区选择组 `view.mode`、选项 `view.mode.preview`，
   点 **切换勾选项（单事务）**。
3. 控制台帧镜像可见一个 `delta v2 ← v1 · 2 ops`：两个 upsert 分别把
   `view.mode.preview.checked=true` 与 `view.mode.edit.checked=false` 放在**同一批**。
4. 菜单页（若菜单关闭，HUD 状态同样更新）徽章变为
   `view.mode 1/1 ✓` 且勾选 `view.mode.preview`；日志只有一条
   `应用增量 v2 … 2 ops`，从未出现 `invariant-violation`。
5. `test/checks.mjs` 的 `normal` 组包含 60 轮随机合法/乱序序列属性测试：
   每个已提交版本都断言每个单选组恰好一个勾选；剧本 `⑤` 还会打印朴素逐条
   应用的对照轨迹——朴素实现会在两条 op 之间短暂出现两个勾选，而真实实现
   在草稿上校验整批、通过后一次性提交，渲染层观察不到中间态。

---

## 自动化验证一览

```bash
node task_support/run-checks.mjs   # 任务规定入口：normal/counterexample/recovery 三组
node test/scenario-sim.mjs         # 5 剧本进程内全跑（真实 JS 核心 + actors）
node test/e2e.mjs                  # 构建并启动真实 Go 服务，HTTP+SSE 全栈跑 5 剧本
go test ./...                      # Go 中继队列 / HTTP-SSE 接线 / 参考状态机 / 闸门
make all                           # 输入校验 + JS 语法 + 规定检查 + Go 测试 + 剧本模拟
```

预期最后一行分别为 `APPLICATION_CHECKS_OK`、`scenario-sim: 5/5 剧本通过`、
`e2e: 5/5 剧本通过`、`ok menusim/...`。
