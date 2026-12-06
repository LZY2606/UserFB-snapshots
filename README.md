# 宿主对话框代理 · 应用对话框队列的重入等待链

Node.js 本地服务 + 原生浏览器 DOM 实现的宿主对话框代理。所有确认框均绘制在
浏览器页面中，**不调用系统原生弹窗**（没有 `alert/confirm/prompt`，也没有任何
桌面窗口 API）。

## 启动

```bash
node server.mjs                 # 默认 http://127.0.0.1:8123/
PORT=9000 node server.mjs       # 自定义端口
```

浏览器打开终端输出的地址（默认 <http://127.0.0.1:8123/>）。页面顶部有
“服务端事件序号”，左侧/主体是 **应用窗口 A / 应用窗口 B**，右侧是**等待关系图**、
**服务端事件流**与**手动检查**面板。

> 若在受限沙箱中启动报 `EPERM listen`，说明该环境禁止本地端口绑定；请在允许
> 本地端口的普通终端中运行，或在宿主设置里允许本地绑定（Claude Code 中可设
> `sandbox.network.allowLocalBinding: true`）。应用代码本身不依赖任何在线服务。

检查入口：

```bash
node task_support/check-inputs.mjs   # 材料完整性
node task_support/run-checks.mjs     # 真实实现断言（normal / counterexample / recovery）
```

`test/checks.mjs` 通过实现内部同一条 HTTP 处理路径（`createApi().handle`）驱动
真实状态机，并断言界面源码确实包含两个窗口、走服务器 API、无原生弹窗。

## 操作说明（真实浏览器步骤）

### 通用操作

- **新建请求**：每个窗口的“新建请求”按钮。上方下拉框可为空（同窗独立请求，按
  FIFO 排队），也可选择一个已打开请求作为**显式父请求**（子框嵌套）。
- **输入**：每个确认框内有输入框；输入内容保存在本地草稿，失焦/回车或执行任何
  点击按钮前会先作为 `input` 事件提交到服务端。即使之后环路被拒、超时或被取消，
  草稿都保留在对话框里。
- **确认 / 取消**：只有当前可操作的框可点。排队中、等待依赖、有打开子框的父框
  都会禁用确认/取消，点击也会被服务端记录为忽略。
- **帮助（开子框）**：为当前请求创建显式子对话框（`parent` 指向它）。
- **模拟超时**：直接向服务端发送 `timeout` 事件。
- **登记等待**：选择另一请求，登记 `当前→目标` 的等待边。若目标经由既有等待链
  回到当前，会拒绝这次等待并在右侧显示**完整环路**。
- **关闭窗口**：只取消归该窗口所有的请求；关闭后可用“打开窗口”恢复该窗口壳。
- **迟到点击**：已结束的请求仍显示“迟到确认/取消点击”按钮，点击会进入事件流并
  标记 `ignored`，不产生第二次完成。

### 演示一：嵌套正常返回（`nested`）

1. 点“嵌套正常返回”载入（会先重置状态）。
2. 点“下一步”逐步或“回放剩余”连续执行：
   - 窗口 A 收到父请求 `p`，输入 `prod-1`；
   - `p` 内点“帮助”生成显式子框 `h`，`h` 嵌套显示在 `p` 卡片内部；
   - 在 `h` 中输入并发起确认；
   - 观察 `p` 卡片出现“上次子框交回：h → confirmed”，父框仍在、输入 `prod-1` 未丢；
   - 再点父框“确认”，`p` 以保留的草稿值完成。
3. 右侧事件流可看到 `child-return`、`settle` 等记录及序号。

### 演示二：跨窗等待成环（`cycle`）

1. 点“跨窗等待成环”。
2. 逐步执行：`a→b`、`b→c` 登记成功；第三步 `c→a` 被拒绝。
3. 右侧“等待关系”仍只显示 `a→b`、`b→c`，并出现红色报告
   `拒绝新增等待 c→a` 与完整路径 `a→b→c→a`。
4. 检查 `c` 的对话框：仍为打开状态，输入框内容（如 `keep-this-draft`）原样保留；
   `a`、`b` 也未结束。

### 演示三：关闭窗口取消（`close`）

1. 点“关闭窗口取消”。
2. 窗口 A 的父框 `p`（输入 `preserved-draft`）与子框 `pc`（输入 `child-draft`）打开；
   窗口 B 的 `q` 输入 `q-draft` 后登记等待 `q→p`；B 的无关请求 `r` 排队。
3. 点窗口 A 标题栏的“关闭窗口”。
4. 观察：`p`、`pc` 变为 `cancelled / window-closed`；`q` 变为
   `cancelled / dependency-cancelled`（不是 `confirmed`）；`r` 不受影响并接替成为
   窗口 B 的处理中请求；右侧不再有 `q→p` 等待边。

### 演示四：超时与迟到点击（`late`）

1. 点“超时与迟到点击”。
2. 请求 `r` 输入 `typed-before-timeout` 后，先触发超时（`#seq` 较小），`r` 终态为
   `timedout`。
3. 随后的确认/取消点击到达时服务端序号更大，事件流标记 `ignored`；`r` 的完成次数
   始终为 1，草稿保留且没有 committed value。

## 语义与不变量

- **唯一 ID / 所属窗口 / 可选父请求**：`request-create` 携带 `requestId`、`window`、
  `parent`。
- **同窗 FIFO**：窗口 `queue` 中只有队首为 `active`，队首结束后下一请求自动激活。
- **显式嵌套**：仅带 `parent` 的子请求可越过父请求的串行位置；子框结束时，结果
  以 `lastChildResult` 交回父框，父框保留原草稿并继续。
- **等待边与环路**：等待边以请求 ID 建立（`from → to`）。新增边前沿既有 `waitOn`
  链从目标回溯到请求者；若回到请求者则**只拒绝这次等待**，原请求、对话框和草稿
  均不变，并返回/显示完整环路。
- **窗口关闭**：只取消 `window === 关闭窗口` 的请求。等待该请求的其他窗口请求收到
  `status=cancelled, reason=dependency-cancelled`，与用户取消（`user-cancel`）和
  超时（`timeout`）可区分，绝不当作确认。
- **至多完成一次**：所有终止事件（确认、取消、超时、窗口关闭、依赖取消）都经
  `_settle` 唯一入口，并记录 `completed` 与 `resultSeq`；已结束请求的任何后续事件
  记入 `ignored`。
- **同一序号仲裁**：服务端为每个事件分配单调 `seq`。`POST /api/feed` 按调用方给出
  的 `order` 排序后**由服务端重新盖章序号**，因此“超时与点击同时到达”的结果由服务端
  序号唯一决定，可复现。

## HTTP API

| 方法 | 路径 | 说明 |
| --- | --- | --- |
| GET | `/api/health` | 健康检查与当前序号 |
| GET | `/api/state` | 完整快照（窗口、请求、边、事件流） |
| POST | `/api/event` | `{event:{type,...}}`，类型见下 |
| POST | `/api/feed` | `{events:[...]}`，按 `order` 排序后由服务端盖章执行 |
| POST | `/api/reset` | 重置全部状态 |
| GET | `/api/demos` | 演示目录 |
| POST | `/api/demo` | `{name}` 返回可控演示步骤与终态 |

事件类型：`window-open`、`window-close`、`request-create`、`input`、`click`
（`kind: confirm|cancel`）、`timeout`、`wait`（`from`、`to`）。客户端提交的 `seq`
会被忽略，序号只由服务端分配。

## 文件

```
server.mjs            HTTP 服务 + 静态资源
src/engine.mjs        对话框状态机（队列、嵌套、等待边、单序号仲裁）
src/app.mjs           与传输无关的 API 处理器（服务端与测试共用）
src/demos.mjs         四个可控演示及脚本化终态
public/               index.html / styles.css / ui.js（浏览器原生 DOM）
test/checks.mjs       normal / counterexample / recovery 三组真实断言
```
