# 应用网络故障演练器

离线复现“下载到一半断开、重试后又收到旧回复”的界面问题。

- **Go** 进程为每个浏览器会话提供一条独立的虚拟网络：每个会话有自己的虚拟毫秒时钟、`(time, seq)` 事件队列、请求与已交付字节。
- **浏览器** 页面同时展示“示例下载页”和“调度面板”。所有字节、状态与时钟都来自 Go 会话；页面本身不模拟传输。
- 不代理真实网站、不访问任何外部数据，只用 Go/Node 标准库与浏览器原生 API。

## 启动

```sh
go run .
# faultlab: serving on http://127.0.0.1:8080 (open this URL, no external network is used)
```

打开提示的地址即可。若需换端口：`go run . -addr 127.0.0.1:8090`。
Go 首次构建会使用模块缓存；完全离线时可通过环境变量把 `GOCACHE`/`GOPATH` 指向可写目录。

> 本环境沙箱禁止本地端口绑定，服务在此沙箱内无法 `listen`；请在你自己的终端里运行上面的命令。若你的 Claude 设置允许本地绑定（`sandbox.network.allowLocalBinding: true`），也可直接在会话内启动。

## 浏览器操作说明

页面左栏是示例下载页（状态 `idle / loading / failed / cancelled / completed`），右栏是调度面板。

1. 点 **开始下载**：会话把脚本中 `start` 计划事件按虚拟毫秒排入队列。默认下载会先交付 `hello `、`wor`，在 40 ms 断开；60 ms 还有一条不归 `r1` 所有的晚到完成。
2. 点 **推进到下一到期事件**：只执行当前最近的到期事件（同一时间按 `seq`）；然后观察：
   - “实际已确认字节”随每个字节块增长，`<pre>` 中显示**真实收到的内容**（没有伪进度条）；
   - “响应头”显示脚本给定的事件头。
3. 在下载中途点 **取消请求**：该请求剩余事件立即撤销（`owned=false` 的旧回复除外），已交付字节与页面内容保留，状态变为 `cancelled`。
4. 点 **重试**：新建请求 ID（默认 `r2`）成为“当前请求”。原请求 ID 的 UI 完成通知立即失效。
5. 点 **前进 10 ms** / 输入目标后点 **执行**：继续推进虚拟时钟。内置脚本里 `r1` 在 60 ms 有一条 `owned=false` 的晚到完成；它到达时 `r2` 仍在下载，回执区会记录一条“晚到完成被忽略”，页面**不会**因它变成成功。`r2` 自己的完成事件才把页面标为 `completed`。
6. 点 **从头重放**：会话按脚本开头重置并重放已记录的用户动作，面板显示“重放 N 步，与原序列完全一致”，界面状态序列逐项相同。
7. 点 **暂停时钟**：推进按钮禁用/请求被拒；刷新页面（或等待轮询）只读取状态，不推进时钟、不交付字节。恢复后可从原时钟继续。
8. 点 **注入旧请求晚到完成**：在任意时刻为已取消/已失败的请求补一条不归它所有（`owned=false`）的完成事件，用于手工复现旧回复。
9. 右栏底部脚本编辑器：编辑脚本 JSON 后点 **应用脚本** 会新建独立会话；`owned=false` 的 `complete` 用于“取消不撤销的旧回复”。

两个浏览器标签页各自创建会话，时钟与队列互不影响。

### 脚本格式（虚拟毫秒）

```json
{
  "start": {
    "requestId": "r1",
    "events": [
      {"time": 10, "action": "headers", "headers": {"Content-Type": "text/plain"}},
      {"time": 20, "action": "chunk", "data": "hello "},
      {"time": 40, "action": "abort", "reason": "connection reset by peer"},
      {"time": 60, "action": "complete", "owned": false}
    ]
  },
  "retry": {
    "requestId": "r2",
    "events": [
      {"time": 10, "action": "chunk", "data": "retry "},
      {"time": 30, "action": "complete"}
    ]
  }
}
```

- `action`：`headers` | `chunk` | `abort` | `complete`。
- `time`：非负整数虚拟毫秒，相对该请求开始时刻。
- `seq`：由引擎按到达顺序分配，严格单调递增；同一时间按 `(time, seq)` 执行。事件执行中新建的同时间事件获得更大 `seq`，因此排在已队列事件之后。
- `owned`（默认 `true`）：`false` 表示该事件不属于请求，取消请求时**不**撤销它——用于模拟“旧请求晚到的完成”。

## 校验

```sh
node task_support/check-inputs.mjs   # 材料完整性
node task_support/run-checks.mjs     # 真实实现检查（normal / counterexample / recovery）
go test ./...                        # Go 单元与 HTTP 集成测试
```

`test/checks.mjs` 通过 `cmd/harness`（同一 `internal/sim` 包的标准输入/输出 JSON 适配器）驱动真实 Go 引擎，不 mock 调度器、不访问网络。三组均调用真实实现并执行断言：

- **normal**：同时间按 `seq` 执行、运行时新建事件排在已队列事件之后、只执行已到期事件；真实下载只在到期时交付字节。
- **counterexample**：取消保留已交付字节、旧请求晚到完成不把重试页标成功、只有重试自身的完成才标成功。
- **recovery**：两个会话时钟互不影响；从头重放得到同一状态序列；暂停/刷新调度面板不推进时钟。

界面另需真实浏览器演示步骤，见 `docs/browser-demo.md`。本环境沙箱不允许本地端口绑定，也拒绝 Chrome 启动（profile/socket 目录被拒），因此浏览器步骤未在此沙箱内自动执行；请在你自己的终端按文档验证。
