# 借用图实验室 —— 路径相关的借用访问检查（Go 服务 + 原生浏览器编辑页）

内存安全课程演示：**一个对象明明还活着，为什么某次访问仍然不合法**。
本项目用材料 `materials/` 定义的小型借用图语言（own / shared / mut / 重借用 /
read / write / end / move，以及只读布尔开关上的 if-not-and-or 分支）做
**全开关取值的路径敏感检查**，对每个违规位置给出
**false&lt;true、flagID 排序下最小的可独立重放条件见证**和**借用链**，
并在浏览器里单步演示独占引用的**冻结与恢复**。

- 检查服务：Go 标准库（`net/http` + `encoding/json` + `go:embed`），无第三方依赖。
- 编辑页：原生 HTML/CSS/ES Modules，无框架、无构建步骤、不接在线服务/账号。
- 不解析 C 或 Rust，不执行任何本机代码；只解释本课程定义的小型语言。
- 材料完整性：`node task_support/check-inputs.mjs`。
- 应用检查入口：`node task_support/run-checks.mjs`（运行 `test/checks.mjs` 的
  `normal` / `counterexample` / `recovery` 三组真实断言，共 77 条；normal 组还会
  运行 `go test ./...` 与 `node test/dom-smoke.mjs` 浏览器 DOM 冒烟）。
- Go 单元/处理器测试：`go test ./...`。
- 浏览器模块 DOM 冒烟（无依赖的手写 DOM 垫片，驱动真实 `web/app.mjs` 渲染与交互）：
  `node test/dom-smoke.mjs`。

## 目录

```
cmd/borrowcheck/main.go        入口：serve / check / trace / replay / version
internal/lang/                 材料语法解析、条件表达式、位置编号、规范指纹
internal/analyze/              全开关枚举 + 借用图状态传播 + 诊断/见证/借用链/轨迹
internal/replay/               独立 Go 重放器（自有状态机，不调用分析器传播函数）
internal/server/               HTTP API + 嵌入静态资源 + handler 测试
web/                            原生浏览器页面
  index.html / styles.css
  app.mjs                       编辑器、诊断卡片、借用链图、单步调试器、见证库
  editor-core.mjs               纯编辑模型、课程示例、校验、见证失效判定
  replay.mjs                    浏览器端独立重放器（自有解析/解释器，测试共用）
  canonical.mjs                 与 Go 一致的规范文本 + SHA-256 指纹契约
test/checks.mjs                 必需的 checks 数组（normal/counterexample/recovery）
test/dom-smoke.mjs              无依赖 DOM 垫片冒烟，驱动真实 web/app.mjs 界面流程
materials/                      任务给定的语言材料与三个公开用例（未改动）
bin/borrowcheck                 已构建的 macOS arm64 二进制（缺失时 checks 会自动 go build）
```

## 启动应用

需要 Go 1.24+（开发环境为 Go 1.26）。在仓库根目录：

```bash
# 方式 A：直接运行已构建二进制（当前工作区为 darwin/arm64）
./bin/borrowcheck serve

# 方式 B：从源码运行
go run ./cmd/borrowcheck serve --addr 127.0.0.1:8787
```

看到 `READY http://127.0.0.1:8787/` 后，用浏览器打开：

```
http://127.0.0.1:8787/
```

服务同时提供编辑页和 JSON API，静态资源通过 `go:embed` 打进二进制，
因此从任意目录启动都可以（建议仍在仓库根目录，便于读取 `materials/`）。

> 沙箱提示：本仓库的自动化检查环境禁止绑定/连接本地端口（`listen ... operation not
> permitted` / EPERM），因此 `test/checks.mjs` 通过 **CLI 子进程（stdin/stdout JSON）**
> 调用同一个 Go 引擎，HTTP 层由 `go test` 的 `httptest` 处理器测试覆盖。
> 你在自己的终端运行 `serve` 不受此限制；若在 Claude Code 沙箱内运行，可由用户在设置中
> 允许 `sandbox.network.allowLocalBinding: true`（改设置后立即生效），或在沙箱外终端启动。

### 命令行（与 HTTP 同一引擎，便于脚本与重放）

```bash
# 全开关分析：stdin 为 {"doc": <材料文档>}
./bin/borrowcheck check < materials/borrow-program.json | head

# 单条取值的单步轨迹：{"doc": ..., "assignment": {"b": false}}
./bin/borrowcheck trace <<'JSON'
{"doc": <文档>, "assignment": {"b": false}}
JSON

# 独立重放见证（指纹不匹配返回 STALE_WITNESS，退出码 1）
./bin/borrowcheck replay <<'JSON'
{"doc": <文档>, "witness": {"assignment": {"b": false}, "programHash": "...", "locPath": "program[4]", "code": "FROZEN_BY_CHILD"}}
JSON
```

## 浏览器操作说明（真实演示步骤）

1. 启动服务并打开 `http://127.0.0.1:8787/`。顶栏绿点表示 Go 服务已连接，
   右侧显示当前程序的 SHA-256 指纹前缀。
2. 左栏「课程示例」依次点击三个例子（页面初始载入的是**重借用冻结**）：
   - **正常共享（normal）**：`own A` → 两个共享引用 `r`、`s` 共存 → `read r`、
     `read A` 合法 → `end r` 后 `read s` 仍合法。右栏「诊断与见证」显示绿色
     「全部 1 条开关路径均合法」。
   - **重借用冻结（counterexample）**：`mut A as p` → `mut p as c`。
     第 4 条 `write p` 出现红色诊断 `FROZEN_BY_CHILD`；卡片给出最小见证
     （无开关，唯一路径）、借用链 `A(owner) → p(mut, 冻结) → c(mut, 活跃子引用)`。
     点「▶ 单步看冻结/恢复」：用「下一步」或底部时间线逐步观察——
     执行 `mut p as c` 时图中 `p` 出现橙色 ❄冻结脉冲与
     `p: mut→frozen` 事件；`write p` 步骤变红且状态不变；
     执行 `end c` 时出现 `✓p恢复`（`frozen→mut`）；最后的 `write p` 变绿合法。
     也可点「⚡ 跳到违规」直接定位。
   - **相关分支（recovery）**：同一开关 `b` 的两次 `if` 保持关联。
     「开关路径」页列出 `#0 b=false` 与 `#1 b=true` 两条路径，均判定合法；
     点任一路径进入单步，可看到 `b=false` 时第一分支绑定 `r = mut B`、
     第二分支走 else 的 `write A`；`b=true` 时 `r = mut A`、随后 `write B`。
     分析器从不把 `r 可能指 A 或 B` 的集合与对侧分支的访问拼成假冲突。
   - 第四个按钮「材料示例 · 开关借用」对应 `materials/borrow-program.json`：
     违规在顶层第 5 条 `write r`，最小见证为 `!b`（枚举序首个触发赋值
     `b=false`），该见证的借用链根是 **B**（else 分支）；切换路径可看 `b=true`
     时根为 A 的同构链。
3. **编辑与见证失效**：直接修改任一指令文本、条件、flag，或增删行/分支；
   停顿约 0.35 秒自动重新检查。在诊断卡片点「📌 保存见证」，到「已存见证」页：
   - 未编辑时卡片为绿色「与当前程序一致」，可单步或用浏览器独立重放器核对；
   - 任意编辑后，已存见证立即变红并显示 `⛔ 旧见证已失效`（旧指纹 ≠ 当前指纹），
     重放/单步按钮禁用；服务端 `/api/replay` 对旧指纹返回 `409 STALE_WITNESS`。
4. **独立重放核对**：每张诊断卡片的「🔍 独立重放核对」调用
   `web/replay.mjs`（浏览器内独立解释器，自带条件解析与图状态，不经过 Go
   分析器），复现同一位置同一违规码，并用独立枚举确认最小见证一致。
5. 「复制 JSON / 导出 / 导入」可在材料格式 JSON 与页面之间往返；
   导入 `materials/*.json` 即可复现材料用例。语法速查折叠区列出全部指令与规则。

## HTTP API

| 方法 | 路径 | 请求体 | 响应 |
| --- | --- | --- | --- |
| GET | `/api/health` | — | `{ok:true,service:"borrowcheck",...}` |
| POST | `/api/analyze` | `{"doc": <材料文档>}` | `Analysis`：`programHash,flags,valuations,diagnostics[],paths[],summary` |
| POST | `/api/trace` | `{"doc":..., "assignment":{"b":false}}` | `Trace`：有序 `steps[]`（含每步状态快照、冻结/恢复 transitions） |
| POST | `/api/replay` | `{"doc":..., "witness":{assignment,programHash,locPath,code}}` | 独立重放 `Result`；指纹不符 → `409 {error:{code:"STALE_WITNESS"}}` |
| GET | `/`、`*.mjs`、`*.css` | — | 嵌入的原生编辑页与模块 |

文档结构即材料格式：

```json
{
  "flags": ["b"],
  "program": [
    "own A",
    { "if": "b and not c", "then": ["mut A as r"], "else": ["mut B as r"] }
  ]
}
```

条件文法：`or := and ("or" and)*`，`and := not ("and" not)*`，
`not := "not" not | primary`，`primary := "(" or ")" | 标识符 | true | false`。
上限 8 个 flag、150 条指令；仅顺序与 if（内含 not/and/or），无循环/函数。

## 语义规则（与 `materials/requirements.md` 一致）

- `own A` 建立独立资源与同名所有者；所有者与引用共用一个名称空间，
  同名活跃绑定不得覆盖；`end` 后的引用名可重新绑定；`move A as B` 的目标名必须当前未绑定。
- `shared`/`mut` 的源可以是所有者或引用。
- 所有者 `read`：允许共享借用，不允许活跃独占**根**借用；
  所有者 `write` 与 `move`：要求该资源无任何借用。
- 多个共享引用可共存；独占根借用排斥其他根借用（所有者上已有任意根借用时，
  不能再建立独占根；已有独占根时不能再建立共享根）。
- 共享引用只读；共享父引用不因共享子引用冻结；不能从共享引用派生独占引用。
- 从独占引用产生任意子引用时，父引用暂时 **frozen**，其自身 read/write 一律禁止；
  所有活跃子引用结束后恢复；`end` 父引用要求无活跃子引用；已结束/未建立的绑定不可用。
- 非法指令记录诊断后**不改变状态**，沿当前路径继续。
- `if` 不建立词法作用域：选中分支建立的绑定在 if 之后仍可用。
- 分析枚举全部 flag 取值（顺序：flag ID 字典序，每个 flag `false` 先于 `true`），
  每个取值独立执行一条具体路径；不同路径状态绝不合并。
  每个 `(位置, 违规码)` 取枚举序中首个触发赋值作为最小见证，
  见证带 `programHash`，并由独立重放器（Go `internal/replay` 与浏览器
  `web/replay.mjs` 两份独立实现）核对。

## 测试与检查

```bash
node task_support/check-inputs.mjs     # 材料 sha256 完整性
node task_support/run-checks.mjs       # 运行 test/checks.mjs 三组真实断言（含 go test 与 DOM 冒烟）
node test/dom-smoke.mjs                # 单独运行浏览器 app.mjs 的 DOM 流程冒烟
go test ./...                          # Go 引擎、语义金例、双实现一致性、HTTP handler
go vet ./...
```

`test/checks.mjs` 的三个分组名严格为 `normal` / `counterexample` / `recovery`
（由 `task_support/run-checks.mjs` 校验）。每组都通过 `bin/borrowcheck` CLI
调用真实 Go 实现并执行多条 `c.equal` / `c.ok` 断言；此外还：

- 用 `web/canonical.mjs` 核对 JS 与 Go 的程序指纹逐字节一致；
- 用 `web/replay.mjs` 独立复现每个见证，并用独立枚举验证最小性；
- 验证编辑后旧见证得到 `STALE_WITNESS` 且不再触发同一违规；
- 在允许绑定的环境里对真实 HTTP 服务做 `/api/health`、`/api/analyze` 与静态页冒烟，
  沙箱禁止网络时优雅降级为计数断言（HTTP 层由 `go test` 的 recorder 测试覆盖）。

## 技术说明

- 无任何第三方运行时依赖；前端只用浏览器原生 API（Fetch、Web Crypto SHA-256、
  ES Modules、DOM）。
- 指纹契约：Go `lang.CanonicalText` 与 `web/canonical.mjs` 实现同一规范文本
  （版本头 `borrow-doc-v1`、排序后的 `FLAGS:`、按树缩进的规范指令行），
  两侧 SHA-256 已在检查中对全部材料文档比对一致。
- 不执行、不解析任何 C/Rust 代码；不访问网络服务。
