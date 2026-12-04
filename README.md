# 多标签共享章节索引：SharedWorker 租约生命周期演示

离线教材应用的生命周期演示：多个浏览器标签通过 **SharedWorker** 共享同一份后台章节索引计算；
每个页面持有**独立租约**，模拟冻结/恢复/关端口时按租约边界清理，绝不依赖一次 `unload` 通知。
全部使用原生 JS + Node.js 标准库，零第三方依赖，计算材料是随包短文本（`public/data/chapters.json`），不接任何远端数据。

## 目录结构

```
server.mjs                  零依赖本地资源服务（只监听 127.0.0.1，只发随包文件）
src/lifecycle.mjs           核心状态机：内容哈希、租约、取消/可重启标记、runId 守卫、分块计算
src/page-controller.mjs     页面侧代次守卫 PageState（浏览器与 Node 测试共用）
public/index.html           演示界面
public/page.js              页面控制器：端口代次、租约心跳、按钮动作
public/shared-worker.js     SharedWorker：共享 TaskRegistry、端口路由、心跳兜底回收
public/data/chapters.json   随包短文本章节（唯一计算材料）
test/checks.mjs             normal / counterexample / recovery 三组检查（55 条断言）
test/server-routes.mjs      服务路由级检查（不绑定端口）
task_support/               题目提供的材料完整性与检查入口
```

## 启动

```bash
node server.mjs
# 可选端口：PORT=8080 node server.mjs
```

打开 `http://127.0.0.1:5173/`。建议再开一个标签访问 `http://127.0.0.1:5173/?tab=2`
（查询串只用于人工区分，两个标签共享同一个 SharedWorker 与同一份任务表）。

> 注意：SharedWorker 要求同源页面，本服务仅绑定本地回环；文件以 `no-store` 提供，保证演示期间读到的始终是当前代码。

## 浏览器演示步骤（真实操作）

1. **共享同内容任务**：两个标签都选「第一章」→「订阅」。Worker 快照区只出现一个任务，
   租约列为 `[lease-xxxx, lease-yyyy]`；同内容文本哈希相同，只建一个任务、一个 `runId`。
2. **逐步释放工作结果**：任一标签点「单步释放工作结果」，每点一次只放出一个自然段的词频块，
   两个标签的页面视图都收到同代次的 `progress` 回复。
3. **一个标签冻结不影响另一个（normal）**：标签 A 点「模拟冻结」——
   页面先把未确认请求写入挂起快照，再向 Worker 释放自己的租约并停心跳；
   Worker 快照中任务仍是 `running`、租约只剩 B。在标签 B 继续单步直到 `done`，B 正常收到结果，A 不再收到消息。
4. **最后一个租约才取消并留可重启标记（counterexample）**：只留一个标签订阅「第二章」，单步一次后点「模拟冻结」。
   任务变为 `cancelled` 且带「可重启标记✓」，广播出现 `task-cancelled`。
   点「底层迟到完成消息（runId 守卫）」：Worker 拒绝该消息（原因 `cancelled` 或 `stale-run`），取消状态不会复活。
5. **恢复建立新端口代次（recovery）**：点「恢复」——页面代次严格递增（1→2）并建立新 MessagePort；
   若任务已被其他标签做完，恢复者按**内容哈希**直接命中缓存（视图显示「哈希缓存复用」），不重启计算；
   若任务处于取消态，则消费可重启标记、分配新 `runId` 重新运行。
6. **旧端口迟到消息不得更新页面**：恢复后点「旧端口重放迟到完成消息」，
   Worker 把合成消息投到代次 1 的旧端口；页面代次守卫比对当前代次 2，将其记入丢弃清单（红色日志），页面视图不变。
7. **不靠 unload 的清理**：点「关闭端口（不发 unload）」模拟标签崩溃——没有任何清理通知发出；
   等约 5 秒（或点「立即心跳清扫」），Worker 凭租约心跳超时兜底执行挂起回收，事件日志出现 `heartbeat-reap`。

## 生命周期规则与实现位置

| 要求 | 实现 |
| --- | --- |
| 同内容共享、独立租约订阅 | `TaskRegistry.subscribe`（`src/lifecycle.mjs`），按 FNV-1a 内容哈希归并任务，`task.leases` 独立计数 |
| 挂起前记录未确认请求并释放租约 | `TaskRegistry.suspend` 先快照 `unacked` 再逐任务 `release` |
| 最后一个租约释放才取消，留可重启标记 | `TaskRegistry.release`：`leases.size===0 && running` 才置 `cancelled/restartable` |
| 恢复建立新端口代次，仅新代次可更新页面 | `PageState` 代次守卫 + SharedWorker 按代次路由定向消息 |
| 旧端口迟到完成消息不得复活取消状态 | 页面层丢弃旧代次消息；Worker 层 `applyWorkerCompletion` 用 `runId` 与取消状态双重拒绝 |
| 挂起期间结果已由他页产生则按哈希复用 | 恢复重新订阅时任务为 `done` → 直接回 `fromCache` 结果，不新建 run |
| 逐步释放工作结果 | 「单步释放」按钮 → `TaskRegistry.step`，每次只计算一个自然段并向各租约投递 |
| 不依赖 unload | 页面冻结/关端口都不保证通知；Worker 以 2s 心跳、5s 超时 + 周期清扫兜底回收 |

## 检查

```bash
node task_support/check-inputs.mjs   # 材料完整性（题目自带）
node task_support/run-checks.mjs     # normal/counterexample/recovery 三组真实断言
node test/server-routes.mjs          # 本地服务路由与目录穿越防护
```

`test/checks.mjs` 导出 `checks` 数组，每组形如 `{ name, async run(c) }`，
用 `c.equal` / `c.ok` 断言；其中 `PortRouter` 在 Node 内镜像 SharedWorker 的端口代次路由，
驱动的是与浏览器完全相同的 `src/lifecycle.mjs` 与 `src/page-controller.mjs`。
