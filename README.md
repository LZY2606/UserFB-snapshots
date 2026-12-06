# 应用网络故障演练的虚拟时钟

实现语言：Go + JavaScript。输入约定及公开操作样例在 materials/；核心实现、测试与示例不使用 Python。采用语言标准库和浏览器原生API，不接在线服务或账号。平台工具链前提见 materials/requirements.md。

请提供应用启动命令、浏览器操作说明和 test/checks.mjs。该文件导出 checks 数组，包含 normal、counterexample、recovery 三组，每项为 {name, async run(c)}。c.equal(actual,expected,message) 与 c.ok(condition,message) 用于断言；每组调用真实实现并执行至少一条断言，界面操作还需有真实浏览器演示步骤。

材料完整性检查：`node task_support/check-inputs.mjs`。

实现后的检查入口：`node task_support/run-checks.mjs`。缺少实现测试或没有实际断言时此入口失败。当前材料检查只验证输入完整性，不表示应用功能已经实现。

---

# 应用网络故障演练器（实现）

离线复现"下载到一半断开、重试后又收到旧回复"的界面问题。Go 提供每个会话独立的
虚拟网络，浏览器端有一个示例下载页面和一个调度面板。**不代理真实网站，不抓取外部
数据**：所有事件、字节与时钟都在本地虚拟网络中，Go 实现只用标准库，页面只用浏览器
原生 API。

## 环境前提

- Go 1.26（只用标准库，无第三方依赖）
- Node.js 20+（仅用于 `test/checks.mjs` 检查与 `task_support` 入口）

## 启动

```sh
go run ./cmd/netsim -addr 127.0.0.1:8787
```

打开浏览器访问 `http://127.0.0.1:8787`。

- 开发时若想直接改 `web/` 而不用重新编译，可用
  `go run ./cmd/netsim -static ./web`（默认使用内嵌资源，二进制自包含）。
- 本机/沙箱若禁止监听本地端口，进程会打印 `bind: operation not permitted`。这是环境
  限制，不是应用错误；在允许本地端口绑定后重试即可（macOS Seatbelt 场景需开启
  `sandbox.network.allowLocalBinding: true`）。测试入口不依赖端口，见下。

## 浏览器操作说明（真实演示步骤）

1. 打开页面。左上"示例下载页面"显示 `空闲`，调度面板虚拟时钟为 `0 ms`。
2. 点 **载入故障示例（第 1 步）**，再点 **执行脚本**。这会把 `demo-r1` 设为当前请求，
   并安排：响应头、两个字节块、`disconnect`。
3. 连续点 **推进 10 ms**（或 **推进到下一事件**）：
   - "已收到的内容"逐块显示实际交付文本，"已确认字节"为真实 UTF-8 字节数；
   - `disconnect` 到达后状态变为 `已断开`，已收到内容与字节保持不变（不归零、不重写）。
4. 点 **载入重试示例（第 2 步）**，再点 **执行脚本**。这会把 `demo-r2` 设为新的当前
   请求，并安排一个**晚到**的 `demo-r1 complete` 事件（在 `demo-r2` 成为当前请求之后）。
5. 继续 **推进**：晚到的 `demo-r1 complete` 会被记为"已忽略（request is no longer
   current）"，页面保持 `下载中`，**不会**被标为成功；只有 `demo-r2` 自己的 `complete`
   才会把页面标为 `已完成`，且内容只来自 `demo-r2` 交付的字节。
6. 点 **暂停**：推进按钮被禁用，虚拟时钟不动；点 **刷新调度面板** 只重新读取状态，
   同样不推进时钟、不执行事件。
7. 点 **从头重放**：应用重放整个动作日志，并比较重放前后的"界面状态序列"，页面上
   显示"重放完成：N 个界面状态与重放前逐项一致"。
8. 切换"会话 ID"到任意其他值：得到一个独立虚拟网络，其时钟与队列不受原会话影响。

示例页没有百分比进度条，只渲染虚拟网络实际交付的字节。

## 语义要点

- 事件按 `(time, seq)` 排序，`time` 为非负整数虚拟毫秒。
- 事件在创建时分配 `seq`，**严格大于** 该会话此前所有 `seq`；执行中新建的同时间事件
  自然排在队列中已有事件之后。
- "推进"只执行 `time <= 目标时刻` 的已到期事件；同一时刻按 `seq`。
- `cancel` 立即撤销该请求所有剩余事件，但已交付字节和已记录内容原样保留。
- 当前请求 ID 一变化，原 ID 的 UI 完成通知立即失效；旧请求的晚到 `complete` 不能把
  重试页面标为成功（会被记录为忽略）。
- 暂停/刷新调度面板都不推进时钟，也不执行事件。
- 每个会话独立时钟与队列；对 `a` 推进不影响 `b`。
- 重放从脚本开头重放动作日志，要求得到逐项相同的界面状态序列（Go 端 `replay` 会
  校验并返回错误；页面用同一 `ui-core.js` 渲染比较结果）。

## 目录

```
cmd/netsim/      HTTP 服务与内嵌静态资源
cmd/netsimctl/   批量 CLI：供测试直接调用真实 Go 引擎（无需监听端口）
internal/engine/ 调度器、会话、页面状态、重放（唯一真相来源）
internal/runtime 会话注册表与 JSON 适配
web/             index.html, app.js, ui-core.js, style.css（离线 UI）
test/checks.mjs  normal / counterexample / recovery 三组真实检查
```

## 检查

```sh
node task_support/check-inputs.mjs    # 材料完整性
node task_support/run-checks.mjs      # 三组真实实现检查，产出 APPLICATION_CHECKS_OK
node test/browser-demo.mjs            # 页面元素 id 与 app.js 引用的静态契约检查
go test ./...                         # Go 单元与 HTTP 处理器测试
```

`test/checks.mjs` 通过 `cmd/netsimctl` 调用真实 Go 引擎（`internal/engine` 是服务器
与 CLI 共用的同一实现），并直接 import 页面使用的 `web/ui-core.js`，因此界面模型与
页面渲染使用同一份逻辑。每组至少一条断言；`run-checks.mjs` 要求三组都实际断言。
