# 借用图程序的路径相关访问检查（Go 服务 + 原生浏览器编辑页）

内存安全课程配套实验：解释“**一个对象明明还活着，为什么某条访问也可能不合法**”。
实现一个 Go 检查服务和一个零依赖的原生浏览器指令编辑页，使用 `materials/`
定义的小型借用图语言（`own / shared / mut / read / write / end / move` +
`if / not / and / or` 只读布尔开关）。**不解析 C 或 Rust，不执行任何本机代码**，
Go 侧只用标准库，前端只用浏览器原生 API，不接在线服务、不装第三方依赖。

## 1. 启动应用

需要 Go 1.22+（开发验证用 Go 1.26）；运行 `test/checks.mjs` 还需要 Node 18+
（开发验证用 Node 26）。

在仓库根目录执行：

```bash
go run ./cmd/borrowcheck -addr 127.0.0.1:8765 -web web
# 或：npm run serve
```

看到下面这行即服务就绪：

```
BORROWCHECK_READY addr=127.0.0.1:8765 web=web
```

用浏览器打开：

```
http://127.0.0.1:8765/
```

服务同时提供 JSON API（见第 5 节）和 `web/` 静态页面。也可以先编译再运行：

```bash
go build -o borrowcheck ./cmd/borrowcheck
./borrowcheck serve -addr 127.0.0.1:8765 -web web
```

> 沙箱说明：若运行环境禁止本地端口绑定（例如 Seatbelt 下 `listen EPERM`），
> 浏览器仍需在允许 loopback 绑定的普通终端里启动服务；`test/checks.mjs` 会自动
> 尝试 HTTP，绑定失败时回退到同一个二进制的 `check/trace/replay` CLI 模式，
> 因此检查入口在受限沙箱里也能通过。需要在沙箱中开放绑定，可设置
> `sandbox.network.allowLocalBinding: true`（用户侧设置，即时生效）。

CLI 模式（供脚本/自测，输入输出均为 JSON）：

```bash
echo '{"program":["own A","shared A as r","read r","end r"]}' | go run ./cmd/borrowcheck check
```

## 2. 浏览器操作说明（课堂演示脚本）

页面左栏是 DSL 指令编辑器（带行号、语法帮助、规范化缩进），右栏依次是
**诊断卡片 → 开关取值矩阵 → 单步执行器（借用图 + 状态表）**。顶部下拉框内置
5 个示例，选择后会自动解析并运行检查。所有中文诊断、见证和借用链均由 Go 服务生成。

### 演示 A：正常共享（示例「正常共享」，对应 `materials/cases.json` 的 normal）

1. 顶部下拉选择 **正常共享**，页面自动检查。
2. 预期：摘要条显示 **违规位置 0**；结果区出现绿色
   “全部 1 个开关取值下，所有执行路径均合法”；矩阵只有 1 个绿色格子。
3. 在底部「单步看冻结与恢复」区域点 **▶ 播放** 或拖动滑块逐行查看：
   `own A` 建立资源 R1 与所有者 A；`shared A as r`、`shared A as s`
   形成两条并存的共享引用（图中 A 为紫色所有者节点，r/s 为蓝色共享节点）；
   `read r`、`read A` 均为绿色“合法”；`end r` 后状态表中 r 变灰“已结束”，
   而 `read s` 仍合法——**共享引用可以共存，结束一个不影响另一个**。

### 演示 B：重借用冻结与恢复（示例「重借用冻结与恢复」，对应 counterexample）

1. 选择 **重借用冻结与恢复**。
2. 预期出现 **1 张红色诊断卡，位置“第 4 条”**，代码徽标为
   “独占引用被子引用冻结”，正文说明 `p` 有活跃子引用 `c`、冻结期间 `write p` 被禁止。
3. 卡片中的 **最小条件见证** 显示无开关时 rank 1/1；**借用链** 渲染为
   `A(所有者,R1) → p(独占,❄冻结) → c(独占,阻断)`，p 有蓝色冻结脉冲，c 有红色阻断描边。
4. 点卡片上的 **🔁 独立重放见证**：下方绿色判定条显示独立重放器
   `internal/replay` 重新选路执行后**复现同一违规、同一违规码、同一借用链**，
   并注明它未调用分析器内部传播函数。
5. 点 **🧭 单步查看该见证**：滑块跳到步骤 4/6（`write p`），判定徽标为红色“拒绝”，
   叙述区红色展示诊断；图中 p 带 ❄冻结 徽标。
6. 用 ◀/▶ 或滑块继续：步骤 5 是 `end c`（绿色，叙述含
   “父独占引用 p 的所有子引用均已结束，p 恢复可用（冻结解除）”，图中 p 的冻结样式消失）；
   步骤 6 `write p` 恢复为绿色合法，冻结集合为空。
   这正是课程论点：**p（对象/引用）没有被销毁，但在子引用存活期间这条访问不合法。**

### 演示 C：相关分支，不能拼假冲突（示例「相关分支（同一开关关联）」，对应 recovery）

1. 选择 **相关分支（同一开关关联）**（程序含 flag `b` 和两个 `if b`）。
2. 预期 **违规位置 0**，摘要显示“2 个已检查开关取值”；矩阵有 `#0 b=0`、
   `#1 b=1` 两个绿色格子。
3. 点矩阵 `#1 b=1`：轨迹走第一个 if 的 then（`mut A as r`，r 关联 A 的资源 R1），
   第二个 if 走 then 执行 `write B`——B 的资源 R2 无借用，合法；
   步骤帧 chips 显示 `if b = true → then`。
4. 点矩阵 `#0 b=0`：r 关联 B 的资源 R2，第二个 if 走 else 执行 `write A`，合法。
5. 关键讲解：同一个开关 `b` 的两次判断在**同一条具体路径**上保持关联；
   分析器枚举全部取值、每条取值独立执行，**从不把两条互斥路径的状态合并**，
   因此不会出现“r 可能指 A 也可能指 B，于是 write B 与 r 冲突”的假警告。
   recovery 示例本身没有诊断卡；可切换到示例 **分支最小见证**（材料
   `borrow-program.json`）对照看带分支的最小见证：它给出唯一违规（第一个
   `write r`，loc=5），按 `false<true`、flagID 排序的最小见证是 **`b = false`
   （rank 0）**，借用链根节点是 **B**（见证路径走 else 分支）；卡片重放可验证
   `b=true` 也违规、而 `end s` 之后的 `write r` 合法。

### 演示 D：编辑后旧见证失效（ requirement 的硬性环节）

1. 在演示 B 的诊断卡存在时，直接在编辑器里改动任意一行（例如把第 4 行
   `write p` 改成 `write c`，或切换到别的示例再手动改字）。
2. 编辑器一旦修改，右栏顶部出现琥珀色横幅“**程序已编辑：旧见证已失效**”，
   旧诊断卡变灰并加盖“旧版本见证 · 编辑后已失效”缎带，卡片上的
   单步/重放/复制按钮禁用；单步器保留的是上次检查版本的快照。
3. 点横幅里的 **用旧见证重放当前编辑（应被服务端拒绝）**：
   页面把**当前编辑后的程序**连同旧见证的 `programHash` 发给 `/api/replay`，
   Go 端重算哈希发现不一致，返回 `stale:true`，横幅判定显示
   “✓ 服务端拒绝旧见证：……旧见证不能再作用于编辑后的新指令”。
   `test/checks.mjs` 的 counterexample 组对同一行为有自动化断言。
4. 点 **▶ 运行检查** 生成新版本的报告与见证，横幅消失，所有操作恢复。

### 演示 E：所有权转移（示例「所有权转移」）

选择 **所有权转移**：`shared A as r` 存活时 `move A as B` 得到
`MOVE_WITH_ACTIVE_BORROWS` 诊断（卡片链 A→r 阻断），且**该非法指令不改变状态**；
`end r` 后再次 `move A as B` 成功（叙述说明所有者由 A 变为 B、旧名 A 释放），
随后 `read B`、`write B` 合法。语法同时接受 `move A as B` 与 `move A to B`。

## 3. 自动化检查

材料完整性（校验 `materials/` 三个文件的 sha256）：

```bash
node task_support/check-inputs.mjs
# INPUT_MATERIALS_OK cases=3 files=3
```

任务要求的应用检查入口（内部运行 `test/checks.mjs`）：

```bash
node task_support/run-checks.mjs
# CHECK_RECEIPT:[{"name":"normal","assertions":15},...]
# APPLICATION_CHECKS_OK
```

`test/checks.mjs` 导出恰好 `normal / counterexample / recovery` 三组
`{name, async run(c)}`，使用 `c.equal` / `c.ok` 断言；每组都真实构建并调用 Go
实现（HTTP 服务或同二进制 CLI 回退），覆盖：

- normal：零诊断、7 步轨迹全部合法、`end r` 后 s 仍活跃、资源同一性；
- counterexample：唯一诊断 loc=3 / `EXCLUSIVE_FROZEN_BY_CHILD`、链 `A→p→c`、
  p 冻结与 c 阻断标记、独立重放复现、第 4 步拒绝 / `end c` 恢复叙述 / 第 6 步合法；
  以及材料 `borrow-program.json` 的 `false<true` 最小见证 `b=false`、链根 B、
  两种取值都枚举、恢复后合法、**编辑后旧哈希见证被 stale 拒绝**；
- recovery：两取值零诊断、`b=true` 时 r 关联 A 且 `write B` 合法、
  `b=false` 时 r 关联 B 且 `write A` 合法、独立重放确认不违规。

其他开发自检（可选）：

```bash
go test ./...                 # Go 单元/处理器测试（含三份材料的语义断言与 httptest 处理器测试）
node test/editor-smoke.mjs     # 浏览器 DSL 解析器对全部示例的 AST 一致性与缩进往返
node test/id-check.mjs         # app.js 引用的 DOM id 全部存在于 index.html
node test/dom-smoke.mjs        # 无浏览器依赖的 DOM 垫片：真实加载 web/app.js 并驱动
                               # 启动/切示例/单步/重放/编辑失效全流程（fetch 路由到真实 Go CLI）
```

## 4. 语言与检查语义（与 `materials/requirements.md` 一致）

- 输入文档：`{"flags": ["b", ...], "program": [指令字符串 | {"if": 条件, "then": [...], "else": [...]}]}`；
  flag 最多 8 个、简单指令与 AST 节点最多 150；条件支持 `not/and/or`、括号与标识符。
  浏览器 DSL 用缩进与 `if/else/end` 行块编辑，解析后序列化为上述材料 JSON。
- 名称空间：所有者与引用共用；同名**活跃**绑定不得覆盖；已结束引用名可重新绑定；
  `move` 目标名必须当前未绑定，源必须是所有者。
- 借用规则：多个共享引用可共存；独占根引用排斥其他根借用；从独占引用产生任意子引用时
  父引用冻结，所有活跃子引用结束后恢复；独占引用有任何子引用时其自身 read/write 禁止；
  共享引用只读（`write` 非法）且不因共享子引用冻结；`end` 引用要求无活跃子引用，
  已结束/未建立的引用不可用；所有者 read 允许共享借用、不允许活跃独占根借用；
  所有者 write 与 move 要求资源上无任何引用；有借用时不能转移所有权。
- 错误恢复：非法指令记录诊断后**不修改状态**，沿该具体路径继续。
- 路径敏感：按 flagID 字典序排序后枚举全部 `2^n` 赋值，枚举顺序即
  `false<true`、首 flag 为最高位的字典序；每个赋值独立执行一条关联路径
  （同一开关的多次 if 判断自然关联），状态绝不跨赋值合并。
- 见证：每个违规位置取第一个使其违规的枚举赋值作为**最小条件见证**
  （含完整赋值、rank、`programHash`），并附违规时刻的借用链与状态快照；
  `internal/replay` 是**独立实现**（自行解码 JSON、解析语法、先展平选中路径再顺序执行），
  `/api/replay` 与 `borrowcheck replay` 用它核对见证，不调用分析器的传播函数。
- 版本失效：检查报告携带规范化程序的 sha256 `programHash`；重放时若见证哈希与当前
  程序不一致，返回 `stale:true`，旧见证不能作用于编辑后的新指令；前端同时把旧卡片
  标记为过期并禁用其操作。

## 5. HTTP API

| 方法路径 | 请求 | 响应 |
| --- | --- | --- |
| `POST /api/check` | 材料格式 Program | `Report`（哈希、全部取值摘要 `runs`、`diagnostics` 含最小见证/链/状态） |
| `POST /api/trace` | `{program, assignment}` | `{programHash, flags, rank, trace:{assignment,steps,final}}`，单步轨迹 |
| `POST /api/replay` | `{program, loc, witness:{programHash, assignment}}` | 独立重放 `Verdict`（`stale/reproduces/code/message/chain/steps`） |
| `GET /healthz` | — | `{"ok":true,"service":"borrowcheck"}` |
| `GET /` 等 | — | `web/` 原生页面与静态资源（`app.js`、`editor.mjs`、`styles.css`、`examples.json`） |

CLI 子命令：`borrowcheck serve|check|trace|replay`（无参数默认 serve）。

## 6. 目录结构

```
cmd/borrowcheck/main.go        # 入口：serve / check / trace / replay
internal/lang/program.go       # 材料语言的 JSON AST、指令与布尔表达式解析、规范哈希
internal/analyze/analyze.go    # 全取值路径敏感分析、借用图状态机、单步轨迹、最小见证
internal/replay/replay.go      # 独立重放器（不依赖 analyze）
internal/server/server.go      # 标准库 HTTP 服务与静态资源
internal/*/*_test.go           # Go 测试（三份材料语义 + HTTP 处理器）
web/index.html                 # 页面结构
web/styles.css                 # 样式（借用图/冻结/诊断卡片/矩阵/步进器）
web/editor.mjs                 # 浏览器 DSL 解析/格式化/取值序（也被 Node 测试直接导入）
web/app.js                     # 页面控制器：检查、渲染、步进播放、重放、过期失效
web/examples.json              # 5 个课堂示例（含三份材料用例与 move/分支见证）
test/checks.mjs                # 任务要求的三组检查（run-checks.mjs 的 worker 入口）
test/editor-smoke.mjs          # DSL 解析自检
test/id-check.mjs              # DOM id 一致性自检
test/dom-smoke.mjs             # 无浏览器 DOM 垫片的 UI 流程冒烟
materials/                     # 任务给定材料（只读，哈希由 check-inputs 校验）
task_support/                  # 任务给定的材料/检查入口（未改动）
```
