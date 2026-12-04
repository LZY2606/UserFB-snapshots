# 应用通知中心的聚合与动作回执

Node.js 本地服务 + 原生浏览器实现的桌面应用通知中心（不做聊天/工单）。
事件由随包脚本 `scripts/emit-events.mjs` 投递；服务端与浏览器端均只使用 Node/浏览器标准能力，无第三方依赖、无在线服务。

## 目录结构

```
src/clock.mjs        可推进的虚拟时钟（聚合窗口、TTL 的唯一时间来源）
src/store.mjs        核心规则：聚合、两阶段已读/清除、撤销、版本/有效期校验、幂等回执
src/server.mjs       本地 HTTP/SSE 服务（薄封装，规则全部在 store 中）
public/              原生浏览器界面（HTML/CSS/JS，仅用 fetch / EventSource / crypto.randomUUID）
scripts/emit-events.mjs  随包事件脚本（demo/burst/action/held/late 场景）
test/checks.mjs      normal / counterexample / recovery 三组行为检查（64 条断言）
test/http-smoke.mjs  HTTP 层冒烟测试（不绑定端口，mock req/res 驱动完整路由）
```

## 启动命令

```bash
npm start                 # 等价于 node src/server.mjs，监听 http://127.0.0.1:8123
# 另一个终端投递事件：
node scripts/emit-events.mjs --scenario demo
node scripts/emit-events.mjs --scenario burst
```

> 端口可用 `PORT=8124 npm start` 修改，脚本端用 `--port 8124` 或 `PORT` 环境变量跟随。
>
> 注意：本工作区的命令沙箱禁止本地端口绑定（`listen EPERM`），所以 `npm start` 需要在
> 未加该沙箱限制的本机终端运行；沙箱内用 `node task_support/run-checks.mjs` 与
> `node test/http-smoke.mjs` 验证同一份真实实现（HTTP 测试不绑定端口）。

## 检查入口

```bash
node task_support/check-inputs.mjs   # 材料完整性（sha256 校验）
node task_support/run-checks.mjs     # normal/counterexample/recovery 三组，输出 APPLICATION_CHECKS_OK
node test/http-smoke.mjs             # HTTP 路由、回复丢失重试、静态资源冒烟
```

## 关键设计与需求对应

| 需求 | 实现位置与方式 |
| --- | --- |
| 短暂提示 + 可稍后处理的操作通知 | 事件带 `channels: toast/persistent`；toast 区与持久通知区独立渲染，操作通知带 `actionId/actionLabel` |
| 同文档同原因 30 秒聚合、原始身份保留 | `store._groupVisible()`：以同 key 首条事件为起点开 30 秒窗口，超窗另开聚合；每条事件的原始 `id` 始终作为成员保留，展开可逐条看来源 |
| 已读/清除只作用于点击时已看见的成员 | 两阶段操作：`/api/ops/begin` 时把成员 id 列表冻结进 opToken；`complete` 只处理冻结列表。等待期间新到的事件不在列表内，不会被连带处理 |
| 动作前校验版本和有效期 | `executeAction` 先比 `expectedVersion`（不符返回 `VERSION_MISMATCH`），再比虚拟时钟与 `createdAt+ttl`（过期返回 `EXPIRED`）；过期事件仍保留在聚合视图中作为历史说明，仅按钮禁用、动作拒绝 |
| 回复丢失、同请求重试只回原回执 | 动作按 `requestId` 存回执，重试命中即回原回执（`duplicate: true`），执行计数不增；已读/清除的 opToken 完成后重试同样只回原结果。界面勾选“回复丢失”会由服务端掐断连接模拟 |
| 关 toast ≠ 持久通知已读 | `/api/toast/dismiss` 只写 `toastDismissedAt`，从不触碰 `readAt` |
| 撤销清除仅恢复当时清掉且未过期的成员 | 每次清除保存批次快照（含清除前状态）；`/api/undo` 逐条检查当前时钟下是否过期，过期跳过并计数，未过期恢复原已读/清除状态 |
| 可推进时钟、释放迟到事件的控制面板 | 右栏面板：+10/+30/+60 秒与自定义推进；`hold: true` 的事件先进按住队列，可全部/单条释放，释放保留原始 `createdAt` 与身份 |
| 用界面状态与动作计数证明行为 | 面板常驻 12 项计数器（接收、按住、释放、已读、清除、撤销恢复/跳过、toast 关闭、动作执行、幂等重复、版本拦截、过期拦截），SSE 实时刷新 |

## 浏览器演示步骤（真实界面操作）

启动服务并打开 `http://127.0.0.1:8123` 后，按 `docs/DEMO.md` 的脚本逐步操作，
每一步都给出界面上应看到的状态与计数器变化，覆盖 normal / counterexample / recovery 三组行为。

也可以只用界面右栏的“随包脚本快捷投递”按钮完成全部演示，无需命令行。
