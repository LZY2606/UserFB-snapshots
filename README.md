# LR 状态合并实验室（规范 LR(1) → LALR 冲突溯源与解析回放）

一个 Go 本地服务 + 原生 JS 页面的教学/调试工具，用来分清两件事：

- **文法本身有歧义**：规范 LR(1) 的 ACTION 表同一格就存在多个候选（LR(1) 原有移进/归约、归约/归约冲突）；
- **LR 状态合并造成冲突**：把 LR(1) 状态按 LR(0) 核合并成 LALR 后，交错的前瞻被并到同一格，才出现的新动作对。

构表、冲突分类、解析全部由 **Go 标准库**实现（不调用任何解析生成器、不依赖第三方 Go 包、前端无框架无构建）。页面用原生 JS 展示项目集、ACTION/GOTO 表、合并溯源和逐步解析。

## 启动

需要 Go 1.21+（开发环境为 Go 1.26）。在仓库根目录：

```bash
go run .
# 看到：LR(1) → LALR 合并冲突实验室已启动：http://127.0.0.1:8787
```

浏览器打开 <http://127.0.0.1:8787>。

端口/地址可选：

```bash
PORT=8800 go run .                 # 用环境变量改端口
go run . -addr 127.0.0.1:8800      # 或用 -addr
go build -o lrlab . && ./lrlab     # 先编译再运行
```

> 若在受限沙箱里启动报 `bind: operation not permitted`（EPERM），说明该环境禁止本地端口绑定；可在设置中允许 `sandbox.network.allowLocalBinding: true` 后重启，或在你自己的终端直接运行上面的命令。本仓库的自动化检查 `test/checks.mjs` 在检测到不能绑定端口时，会自动改用同一 Go 二进制的 `stdio` JSON 传输调用完全相同的服务代码，因此 `node task_support/run-checks.mjs` 在禁端口沙箱里也能验证。

## 输入格式

页面左上角可选择内置示例，也可直接编辑文法 JSON。两种输入都支持：

1. **显式声明格式**（`materials/grammar.json` 同款，页面编辑器默认）：

```json
{
  "terminals": ["a", "b", "c", "d", "e"],
  "nonterminals": ["S", "A", "B"],
  "start": "S",
  "rules": [
    {"id": "s1", "lhs": "S", "rhs": ["a", "A", "d"]},
    {"id": "a1", "lhs": "A", "rhs": ["c"]},
    {"id": "b1", "lhs": "B", "rhs": ["c"]}
  ]
}
```

2. **字符串规则格式**（`materials/cases.json` 同款，API 与检查直接接受）：

```json
{ "rules": ["S->a A d", "A->c", "B->c"], "tokens": ["a", "c", "d"] }
```

约定（与 `materials/requirements.md` 一致）：

- 符号 ID 为 ASCII 字符串；`terminals` 与 `nonterminals` 显式声明且互斥；`start` 必须是非终结符；未显式声明时按产生式自动推断分类。
- 空 `rhs`（`[]`）表示 ε 产生式；字符串 DSL 中单独的 `epsilon`/`ε` 也表示空右部。
- EOF（内部标记 `$`）由系统独立保留，不能写进产生式或 token 序列。
- token 序列是 JSON 字符串数组，如 `["a","c","d"]`；输入框也容错接受逗号/空白分隔。
- 构表上限 **2000 个 LR(1) 状态**；超额时返回 `status:"incomplete"` 与已完成部分，页面显示红色警告，且不会宣称无冲突或两表等价。正常样例远低于上限。

## 页面操作说明（真实浏览器演示步骤）

页面首次加载会自动选择内置示例 **① 合并陷阱** 并构建。建议按下面的脚本核对结论：

### 演示 A：LR(1) 无冲突，LALR 合并出归约/归约（核心反例）

1. 选择示例 **① 合并陷阱：LR(1) 无冲突 → LALR 新增归约/归约**（即 `materials/grammar.json`），token 为 `["a","c","d"]`，点击「构建 LR(1) 与 LALR 表」（选择示例会自动构建）。
2. 看顶部摘要：**规范 LR(1) 状态 14、LALR 状态 13；LR(1) 原有移进/归约 0、原有归约/归约 0；合并新增冲突对 2**。
3. 在「冲突总览」页：
   - ①、② 两个清单显示「无冲突」；
   - ③ 清单有两张卡：`L6 · 终端 d` 与 `L6 · 终端 e`，都是 `归约/归约 · 合并新增`，双方候选为 `A→c(a1)` 与 `B→c(b1)`；卡片上还列出贡献原格，例如 d 格来自 `I6×d=[归约 A→c]` 与 `I9×d=[归约 B→c]`，各自只有一个动作。
4. 切到「规范 LR(1) 项目集 / 表」：在状态列表点 `I6`、`I9`（也可从 LALR 合并状态里的 `I6/I9` 溯源按钮跳转），可看到两个状态核相同 `{A→c·, B→c·}` 但前瞻交错：`I6` 中 `A→c·{d}`、`B→c·{e}`；`I9` 中 `A→c·{e}`、`B→c·{d}`。ACTION 表里 d、e 列的相关格都只有单个归约。
5. 切到「LALR 合并溯源 / 表」：
   - 合并映射图中 `L6` 标注 `LR1: I6 + I9`、`核相同 → 合并`；
   - `L6` 项目里每个合并前瞻都带溯源，如 `d ← I6 · a1@1`（A→c）与 `d ← I9 · b1@1`（B→c）；
   - ACTION 表 `L6 × d`、`L6 × e` 格高亮为归约/归约 + 合并新增；点该格，下方检查器列出全部候选、动作对标记（`merge-new`）以及每个贡献原 LR(1) 格的动作映射与「该对是否共存」。
6. 切到「逐步解析回放」，表选 **LALR**，点「开始解析」，再点「下一步」（或「自动步进」）：
   - 读到 `a c` 后进入合并状态 `L6`，前瞻 `d` 时**停在冲突格**，出现两张候选卡（`reduce|a1`、`reduce|b1`），没有任何默认选中/默认优先级；
   - 选 `A→c`（对应 `a A d`）→「应用所选候选并执行」，随后 `d` 移进、`S→aAd` 归约、接受，回放记录完整；
   - 重置后对同一输入改选 `B→c`：归约后上下文要求 `e`，在 `L5 × d` 空格报错（页面展示栈、剩余 token、实际动作与错误原因），证明错误候选不会被系统悄悄纠正；
   - 把解析表切到 **规范 LR(1)** 再解析 `["a","c","d"]`：全程单候选，一路接受。
7. 换 token 可核对交叉配对：`["a","c","e"]` 正确选 `B→c`；`["b","c","d"]` 正确选 `B→c`；`["b","c","e"]` 正确选 `A→c`。

**结论可从两张表和回放互相核对**：LR(1) 两张（分散的）单候选格 vs LALR 合并后的双候选格；LR(1) 回放无暂停接受 vs LALR 回放停格需人工选择、错选则后续报错。

### 演示 B：文法本身的原有冲突（不能算到合并头上）

选择示例 **② 文法本身歧义：E→E+E**（或检查用例 `counterexample` 的字符串规则 `E->E + E` / `E->id`），token `["id","+","id","+","id"]`：

- 「冲突总览」① 清单出现 LR(1) 原有移进/归约冲突（状态键含 `r0#1…|r0#3…` 的格，终端 `+`，候选 `移进` 与 `归约 E→E+E`）；
- ③ 合并新增清单为空；LALR 表中同一动作对标记为「原有对」，来源分解显示某个贡献原格同时含两个动作（`hasPair=是`）；
- 回放选 LR(1) 表，在 `E+E` 状态 × `+` 停格，候选为移进与归约；显式选归约（左结合）后接受。

另有示例 **⑥ 悬垂 else** 展示经典 if-then-else 原有 SR 冲突。

### 演示 C：ε、间接 nullable、左递归收敛

- 示例 **③ ε 与间接 nullable、左递归收敛**（材料 `recovery`）：`S->A`、`A->a A | ε`，token 留空 `[]`。`I0` 中可见完整 ε 项目 `A → · ε` 前瞻 `$`；空输入逐步回放包含一次 `popCount=0` 的 `A→ε` 归约并接受；重复构建状态身份序列完全一致（按项目集签名去重，不会无限生成）。
- 示例 **④ 间接 nullable 链**：`S→AB`、`A→a|ε`、`B→C`、`C→ε|c`，B 经 C 间接 nullable；空串与 `["a","c"]` 都接受。
- 示例 **⑤ 无冲突左递归** `E→E+id | id`：两张表均无冲突，`["id","+","id","+","id"]` 可完整回放并观察左结合归约。

### 编辑文法后按项目集身份恢复选择

- 页面把每个冲突格的选择以 **cellKey（状态身份键 + 终端）→ action.key** 存入浏览器 `localStorage`（键名 `lrlab.choices.v1`）。状态身份：LR(1) 为排序后的完整项目集合（产生式 ID + 点位置 + 前瞻）；LALR 核为「点不在最左的项目 + 增强开始项目」。
- 每次重新构建后，页面按身份键找回仍存在的状态/格：若旧选择的候选在新格中仍存在，冲突候选卡会预选中并标注「按项目集身份恢复的选择」，但仍需你点击「应用」才执行——**不会自动选第一个**。
- 数字状态号（`I6`/`L6` 之类）只作展示，绝不用于存储或绑定。检查 `normal` 组专门验证：给陷阱文法追加一条可达的 `S->z` 后，合并格数字编号位移（L6→L7）而同一 cellKey 仍能对应；把 `A->c` 实质改成 `A->c x` 后旧 cellKey 不再匹配，不会误绑新状态。
- 「逐步解析」页底部可清除已记忆的选择。

## HTTP / JSON API

服务同时提供静态页面与 JSON API（请求/响应均为 JSON，`Content-Type: application/json`）：

| 方法 | 路径 | 说明 |
| --- | --- | --- |
| GET | `/`、`/app.js`、`/styles.css` | 内嵌的原生 JS 页面资源（`go:embed web`） |
| GET | `/api/examples` | 内置示例文法与推荐 token |
| POST | `/api/analyze` | 构表；body 为 `{"grammar": <GrammarInput>, "tokens": [...]}`，也接受扁平的 `{rules:[...], tokens:[...]}`（材料 cases 形状）；返回 `{ok, analysis}` |
| POST | `/api/parse/start` | 建立解析会话；body 同 analyze 并带 `mode:"lr1"|"lalr"`（默认 lalr）；返回 `{ok, session}` |
| POST | `/api/parse/step` | 单步；body `{"sessionId","choiceKey":""}`；冲突暂停时把候选 action.key 作为 `choiceKey` 传回；返回最新 `session` 快照 |

`analysis` 主要字段：

- `grammar`：归一化后的符号表与产生式（含 `display`）。
- `lr1` / `lalr`（`TableView`）：`states[]`（`id/label/key/coreKey/items[]/kernel[]/transitions[]`，LALR 另有 `sourceLr1States` 与每个合并前瞻的 `provenance`）、`action`（`状态号字符串 → 终端 → Action[]`，候选集合不去优先级）、`goto`、`columns`、`conflicts[]`（**按候选动作对**标记）、`shiftReduceConflicts[]`、`reduceReduceConflicts[]`、`mergeOnlyConflicts[]`、`mergeGroups[]`、`stateCount`、`complete`。
- 冲突对字段：`kind`（`shift-reduce`/`reduce-reduce`）、`classification`（`original`/`merge-new`）、`actionA/actionB`（含稳定 `key`）、LALR 对的 `sources[]`（每个贡献 LR(1) 状态的原格动作、映射到合并身份后的键、`hasPair`）。
- `status:"incomplete"` + `truncated:true` + `notice` 表示触及 2000 状态上限。

冲突判定规则（与 `materials/requirements.md` 一致）：LALR 格候选先把移进目标映射到合并后状态再去重/比较；一对动作若曾在某个贡献原 LR(1) 状态的同一终端格共存，标记 `original`，否则标记 `merge-new`；一个格可同时含两类对。

## 自动化检查

```bash
node task_support/check-inputs.mjs   # 材料完整性与 sha256 校验
node task_support/run-checks.mjs      # 运行 test/checks.mjs 的三组真实实现检查
go test ./...                         # Go 引擎 + HTTP 层测试
```

`test/checks.mjs` 导出 `checks = [normal, counterexample, recovery]`（名称与 `task_support/run-checks.mjs` 的约定一致），每组用 `c.equal`/`c.ok` 对**真实 Go 实现**断言（该脚本会先 `go build` 出临时二进制，优先以 HTTP 启动服务并校验页面资源；不能绑定端口时回退到同一二进制的 stdio JSON 传输）。当前实测结果：

```
CHECK_RECEIPT:[{"name":"normal","assertions":49},
               {"name":"counterexample","assertions":13},
               {"name":"recovery","assertions":15}]
APPLICATION_CHECKS_OK
```

Go 侧另有 `engine/engine_test.go`（陷阱文法 14/13 态与新增 RR、反例原有 SR、ε/nullable/左递归、冲突选择的正确/错误路径、2000 上限、身份键跨编号位移）和 `server_test.go`（路由、embed 静态资源、HTTP 信封与选择回放）。

## 目录结构

```
go.mod / main.go        入口：HTTP 服务、路由、embed 静态资源、stdio 子命令
server.go               Service：analyze / parseStart / parseStep 与 HTTP 处理器
examples.go             内置示例（含内嵌 materials/grammar.json、cases.json 的预期）
stdio.go                行分隔 JSON-RPC（检查脚本的无端口传输）
engine/grammar.go       输入归一化、DSL 解析、符号校验、nullable 不动点、FIRST
engine/build.go         规范 LR(1) 项目集、ACTION/GOTO、LR(0) 核合并 LALR、动作对冲突分类与溯源
engine/parse.go         解析会话：单步、栈/剩余 token 快照、冲突暂停与显式选择
engine/engine_test.go   引擎测试
server_test.go          HTTP/embed 层测试
web/index.html          页面结构（中文）
web/styles.css          样式
web/app.js              原生 JS：渲染、交互、身份键选择记忆、解析回放
test/checks.mjs         任务要求的三组真实实现检查
materials/              任务给定输入样例与契约（未修改）
task_support/           任务给定检查运行器（未修改）
```

## 设计要点

- **确定性**：LR(1) 状态用「排序项目签名（产生式 ID + 点 + 排序前瞻）」注册去重，BFS 按符号名排序，状态编号稳定可复现；重复构建结果一致。
- **不偷偷消冲突**：ACTION 每格保留全部候选；服务端解析在多候选格暂停，必须由请求显式传 `choiceKey`；页面不预选「第一个」，记忆的选择也只是预选中、需点击应用。
- **可溯源**：LALR 每个合并前瞻都带 `{lr1State, prodId, dot}` 来源；LR(1) 闭包内的前瞻传播带 `FIRST(后缀 + 前瞻)` 推导记录；冲突对带每个贡献原格的动作与共存标记。
- **身份优先于编号**：前端持久化与跨编辑恢复全部使用身份键；数字 id 仅用于同一次响应内的表内引用和展示。
