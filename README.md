# 应用对话框队列的重入等待链 — 宿主对话框代理

Node.js 本地服务 + 浏览器原生 DOM 实现的“宿主对话框代理”。插件通过 HTTP 请求宿主显示确认框，**宿主页面用 DOM 渲染确认框，绝不调用 `window.alert/confirm/prompt` 或任何系统原生弹窗**。界面同时显示两个应用窗口、请求队列、等待关系图、服务端事件日志和确定性演示。

- 语言/工具链：Node.js ≥ 20（本机 v26）、原生 ESM，无第三方依赖；浏览器原生 API（`fetch`、`EventSource`、DOM）。
- 核心代码：`lib/engine.js`（确定性仲裁引擎）、`server.mjs`（HTTP + SSE）、`public/`（浏览器界面）、`lib/scenarios.js`（可控演示）。

## 启动

```bash
node server.mjs 4173
# 终端输出: HOST_DIALOG_BROKER_READY http://127.0.0.1:4173
```

在浏览器打开 <http://127.0.0.1:4173/>。建议开两个浏览器窗口，各自打开同一 URL 以并排查看“应用窗口 A / B”（单页内也会并排渲染两个窗口）。界面通过 SSE 实时更新，无需刷新。

> 沙箱/受限环境里若本地端口绑定被拒（`listen EPERM`），请在你的机器上直接运行上面的命令；应用本身不依赖任何在线服务。

## 浏览器演示步骤（四个必需场景 + 两个补充）

界面右侧“演示”面板每个按钮都会调用服务端脚本接口，经过**同一个引擎**运行，并在左侧窗口、队列、等待关系图中实时呈现结果，同时列出每一步的事件序号与断言结果。

1. **嵌套正常返回**（`normal`）
   点击“嵌套正常返回”。窗口 A 出现父框 `p`（带草稿），其中出现显式子框 `c`（紫色“子框 · 父 p”）。子框在父框串行等待之外立即打开。**先点父框“确认”**会被拒绝并提示“父框暂不能继续：子框 c 仍打开”，父子框与草稿均不变；再点 `c` 的“确认”→ 父框 `p` 出现“子框：c 确认 · seq 4”并把结果交回；此后点 `p` 的“确认”完成。全程可见 `p` 的草稿未丢失。
2. **跨窗环**（`cycle`）
   点击“跨窗等待环”。出现 `a`(窗口A)、`b`(窗口B) 和 `b` 的显式子框 `c`。右侧等待图依次登记 `a→b`（跨窗，琥珀色）、`b→c`；再自动尝试 `c→a`，被拒绝，红色横幅显示完整环路 **a→b→c→a**。三个对话框及 `C 子框草稿` 等输入原样保留，等待图仍只有原来 2 条边（`c→a` 未登记）。
3. **关闭窗口**（`close-window`）
   点击“关闭窗口”。窗口 A 变为“已关闭”，其拥有的 `x`、`z` 以 `window-closed` 取消；窗口 B 的 `y`（原先等待 `x`）收到可区分的 `cancelled-window-closed` 结果（`confirmed=false`，绝不当作确认），`y` 与无关的 `q` 仍打开并保留草稿。可点窗口 A 的“重新打开”继续操作。
4. **迟到点击**（`recovery`）
   点击“迟到点击”场景按钮。`r` 先收到服务端超时（seq 较早），随后到达的“确认点击”被记为迟到，事件日志出现黄色 `late` 行；`r` 只有一次 `timeout` 终态。也可在任意打开对话框底部点“竞态：超时先到 / 竞态：点击先到”现场演示两种次序的序号裁决。

补充：**子框取消交回父框**（`counterexample`，父框收到取消而非确认且保留输入）、**同窗 FIFO**（`fifo`，同窗口无关请求严格按到达顺序串行）。

手工操作：窗口底部表单可新建请求（可填超时毫秒，超时由服务端计时器触发）；对话框里可直接输入，输入会被持久化到服务端；点“帮助 / 子请求”会创建显式子请求；右侧“登记等待边”表单可手工建立 `等待者 → 目标` 边并观察环路拒绝。

## 语义与实现要点

- **同一事件序号**：所有创建、草稿、点击、超时、等待、关窗都经服务端分配单调递增序号；请求终态只提交一次，序号较小者胜出，后到事件记录为 `late`，不产生第二次完成。
- **同窗 FIFO**：无父请求的同窗口请求按到达顺序排队（`open` / `queued`）；显式声明 `parentId` 的子请求立即打开，可越过父请求的串行等待；父框的串行链要等它的子框全部结束后才继续。
- **等待边与环**：等待边以请求 ID 建立（`waitOn`）。新增边前沿目标的后继链寻找等待者，形成环则**只拒绝这一次**等待，返回完整环路（如 `a→b→c→a`），等待者对话框、状态、草稿及其余边均不动。
- **关窗**：只取消 `windowId` 归它拥有的未完成请求（`window-closed`）；正在等它们的其他窗口请求收到 `cancelled-window-closed`（`confirmed:false`），自身保持打开、草稿保留。显示器窗口可重新打开。
- **父/子结果**：显式子框立即打开（越过父框串行等待）；父框在所有显式子框关闭前**不能**以确认/取消继续（`child-still-open`，409），子框终态写入父框 `childResults`（含 `cancelled/confirmed` 与草稿），父框随后才可继续。取消子框不会被父框当作确认，也不清空任何输入。父框被超时强制结束时，其未结子框以 `parent-cancelled` 级联取消；关窗则由关窗逻辑按归属各自取消为 `window-closed`。

## 接口

| 方法 | 路径 | 说明 |
|---|---|---|
| GET | `/api/state` | 当前快照（窗口、请求、等待边、环路、事件、统计） |
| GET | `/api/stream` | SSE 状态推送（`event: state`） |
| POST | `/api/requests` | 创建请求 `{id?, windowId, parentId?, title?, message?, draft?, timeoutMs?}` |
| POST | `/api/requests/:id/draft` | 保存草稿 `{draft}`（终态后拒绝，不覆盖） |
| POST | `/api/requests/:id/click` | `{action: "confirm"|"cancel"}`；终态后为 late |
| POST | `/api/requests/:id/timeout` | 手工触发一次超时事件 |
| POST | `/api/requests/:id/race` | `{order:"timeout-first"|"click-first"}` 同时到达裁决演示 |
| POST | `/api/waits` | `{from,to}` 登记等待边；成环返回 409 与 `cycle` |
| POST | `/api/windows/:id/close`、`/open` | 关闭/重开窗口 |
| POST | `/api/scenarios/:name` | 运行 `normal/counterexample/recovery/cycle/close-window/fifo` |
| POST | `/api/reset` | 清空状态，事件序号继续单调 |

## 校验

```bash
node task_support/check-inputs.mjs   # 输入材料完整性
node task_support/run-checks.mjs     # 应用检查：normal / counterexample / recovery
node demo.mjs                        # 六个场景的控制台演示
```

`test/checks.mjs` 导出 `checks` 数组（`normal`、`counterexample`、`recovery` 三组，每项 `{name, async run(c)}`）。三组都驱动真实实现（引擎、演示脚本、HTTP/SSE 路由与 UI 视图模块），分别覆盖嵌套正常返回、子框取消/关窗反例、以及超时/迟到点击的序号裁决，并对真实 HTTP 请求做断言。检查优先使用真实本地套接字；若运行环境禁止本地端口绑定，则通过服务器同一路由处理器的进程内请求路径执行相同断言（会在断言中报告传输模式），从而在没有端口权限的沙箱中也能完整运行。

## 目录

```
server.mjs          HTTP + SSE 服务、事件序号、超时计时器、进程内请求回退
lib/engine.js       确定性引擎（请求、FIFO、嵌套、等待边/环检测、终态唯一）
lib/scenarios.js    normal / counterexample / recovery / cycle / close-window / fifo 演示
public/index.html   两个应用窗口 + 队列 + 等待关系 + 演示面板布局
public/app.js       浏览器 UI：DOM 对话框、草稿同步、操作与 SSE 渲染
public/view.js      纯视图函数（队列分组、等待边、环路横幅、终态展示）
public/styles.css   样式
test/checks.mjs     normal / counterexample / recovery 检查
demo.mjs            控制台演示
```
