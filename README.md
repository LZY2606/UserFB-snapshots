# ProtoCast · 设备设置流程的离线原型编排与播放器

一个纯离线的浏览器应用，用于演示「设备设置流程」的交互原型。**它不控制任何真实设备**：
所谓设备请求只进入进程内的本地请求收集器，带唯一 ID、可单独确认，不依赖任何工作流引擎或在线服务。

- 后端：Go 标准库（`net/http`、`embed`、JSON 文件持久化），零第三方依赖。
- 前端：原生 HTML/CSS/JavaScript，构建时嵌入 Go 二进制，单文件即可分发。
- 同一套引擎同时提供 HTTP API 和 stdio JSON 控制台（后者用于在禁止监听端口的环境里驱动真实实现）。

## 1. 目录结构

```
cmd/protocast/          程序入口（HTTP 模式 / stdio 模式）
internal/model/         领域模型：原型、页面、按钮、动作、变量、事件树节点、请求记录
internal/eval/          int/bool 表达式与条件求值器（词法 + Pratt 解析）
internal/store/         本地 JSON 文档存储（原子写、互斥锁、请求 ID 唯一约束）
internal/engine/        播放语义：顺序赋值、动作前条件、不可变事件树、回退与分支、收集器
internal/webapi/        HTTP JSON API + 嵌入的前端（internal/webapi/web/）
test/checks.mjs         任务要求的三组真实实现检查（normal/counterexample/recovery）
test/fixtures/          检查用原型夹具
materials/              原始需求与公开操作样例（输入材料，勿改）
task_support/           材料完整性与检查入口脚本
```

## 2. 构建与启动

要求 Go 1.26+（仅用标准库，离线可构建）。

```bash
# 方式 A：直接运行（默认监听本机 127.0.0.1:8080，数据目录 ./data）
go run ./cmd/protocast -http 127.0.0.1:8080 -data ./data

# 方式 B：先编译出单文件二进制再运行
go build -o protocast-bin ./cmd/protocast
./protocast-bin -http 127.0.0.1:8080 -data ./data
```

启动后浏览器打开 <http://127.0.0.1:8080>。所有数据保存在 `-data` 目录的 `data.json`，删除即重置。

stdio 控制台模式（每行一个 JSON 请求，每行一个 JSON 响应）：

```bash
go run ./cmd/protocast -stdio -data ./data <<'EOF'
{"op":"ping"}
{"op":"seed"}
{"op":"start","prototype_id":"demo-device-setup"}
EOF
```

支持的 op：`ping seed prototypes save sessions start view press rewind requests confirm`。

> 沙箱环境说明：如果运行环境禁止本地端口绑定，HTTP 模式会报
> `bind: operation not permitted`。这是环境限制而非程序问题；可在本机直接运行，
> 或使用 `-stdio` 模式（`test/checks.mjs` 即通过该模式驱动真实引擎，无需端口）。

## 3. 浏览器操作说明

界面分三个标签页。

### 3.1 编排

1. 点 **载入示例向导** 得到内置「设备设置向导」原型（变量 `power/paired/retries/step`，
   页面 `welcome → poweron → connect → done`）。也可 **新建空白原型** 自行编排。
2. 左侧维护变量（只允许 `int` / `bool` 及默认值）；右侧维护页面、按钮和动作。
3. 动作只有三类，且按声明顺序执行：
   - `set`：把 int/bool 表达式赋给变量；
   - `jump`：跳转页面，可填布尔条件；条件按**该动作发生前**的变量求值，为假则跳过、
     为真则立即跳转并终止本按钮后续动作；
   - `request`：发出一条带唯一 ID 的模拟设备请求。
4. 点 **保存原型**，服务端会做结构与引用校验（未知变量、类型不符、跳转缺失页面、
   非布尔条件、非法动作类型等都会被拒绝并返回中文错误）。

### 3.2 播放 / 回退 / 分支

1. 选择原型，点 **开始新播放**；也可从「已有播放」下拉里 **打开** 历史播放。
2. 中间是当前页面与变量快照，点击页面按钮即执行一个动作步。
3. 下方 **历史树** 列出不可变事件树的每一步：
   - 点任意一步即可 **回退** 到该步，查看当时的页面与变量；回退只移动查看指针，
     **不会再次发出任何请求**。
   - 处于历史步骤时顶部出现紫色提示条；此时再点页面按钮，会从该步 **长出一条新分支**
     （新节点是旧节点的兄弟）。旧分支被完整保留但标记为「旧分支」，其后续状态
     **不可能混入** 新分支——新分支的变量只从回退点的快照复制而来。
4. 右侧显示本次播放产生的模拟请求，未确认/已确认分区展示，可就地确认。

### 3.3 本地请求收集器

- 左栏 **未确认请求** 独立显示，右栏为 **已确认请求**；未确认记录永远不会被当作已完成。
- 请求只在 `request` 动作实际触发那一刻创建一次。回退、重放、重复打开同一次播放，
  都不会重复创建；确认状态持久保留。

### 3.4 对照 materials/cases.json 的三条公开行为在界面里的演示

- normal：示例向导「开始设置」按钮先 `step=step+1`，其条件跳转 `power==true` 在动作前为假，
  故落到 `poweron`；自建两个连续 `x=x+1` 可观察顺序赋值后 `x=2` 且 `x==0` 条件为假。
- counterexample：播放中触发一条请求并确认 → 在历史树回退到起点 → 反复重新打开该播放，
  收集器里始终只有原来那一条 ID，且仍是已确认。
- recovery：走出 a→b→c 后回退到 a，改走 d；历史树里活动分支是 a,d（可继续在 d 上操作），
  b,c 灰显为旧分支，当前变量不受 b,c 影响。

## 4. 关键语义（实现约定）

1. 条件跳转的守卫表达式，针对**该跳转动作执行前**的工作变量求值。
2. 同一按钮内多个 `set` 严格按声明顺序执行，后面的表达式能看到前面赋值的结果。
3. 命中的跳转是终止性的（goto）；守卫为假的跳转被跳过，继续执行后续动作。
4. 每个事件节点保存该步的完整页面 ID 与变量快照，事件树只增不改；回退 = 移动当前指针。
5. 从历史节点继续操作必然生成新分支（新节点挂在该节点下），旧分支未来状态无法进入新状态。
6. 每条模拟请求生成加密随机唯一 ID（`req_` 前缀），存储层拒绝重复 ID；记录初始一律
   `confirmed=false`，只有显式确认才变为已确认，未确认与已确认始终分开展示。

## 5. 测试与检查

```bash
# Go 单元/端到端测试（HTTP 层用 httptest，不绑定端口）
go test ./...

# 输入材料完整性
node task_support/check-inputs.mjs

# 任务规定的检查入口：构建真实 Go 二进制，经 stdio 驱动真实引擎，
# 执行 normal / counterexample / recovery 三组共 22 条断言
node task_support/run-checks.mjs
```

`test/checks.mjs` 导出 `checks` 数组，每项为 `{ name, async run(c) }`，使用
`c.equal(actual, expected, message)` 与 `c.ok(condition, message)` 断言；三组均调用真实
实现并各自包含多条断言。通过时打印 `APPLICATION_CHECKS_OK`。

## 6. HTTP API 摘要

| 方法 | 路径 | 作用 |
| --- | --- | --- |
| GET/POST | `/api/prototypes` | 列表 / 新建或保存原型（带校验） |
| GET/PUT/DELETE | `/api/prototypes/{id}` | 读取 / 覆盖 / 删除 |
| POST | `/api/seed` | 载入内置示例原型 |
| GET/POST | `/api/sessions` | 播放列表 / 开始新播放 |
| GET | `/api/sessions/{id}` | 当前视图（页面、变量、事件树、请求） |
| POST | `/api/sessions/{id}/press` | 执行按钮 `{button_id}` |
| POST | `/api/sessions/{id}/rewind` | 回退到 `{node_id}`，不发请求 |
| GET | `/api/requests` | 收集器 `{all, pending}` |
| POST | `/api/requests/{id}/confirm` | 确认一条请求 |

所有响应统一为 `{"ok":true,"data":...}` 或 `{"ok":false,"error":"..."}`。
