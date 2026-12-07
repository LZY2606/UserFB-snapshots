# LR 状态合并的冲突来源与解析回放

一个零外部依赖的本地工具，用来区分两类完全不同的问题：

1. **文法本身有歧义** —— 规范 LR(1) 表的同一个状态、同一个格里就有两个候选动作；
2. **LR 状态合并造成的冲突** —— 每个原 LR(1) 状态都无冲突，只在按 LR(0) 核合并成 LALR 状态后，两个互不相干的候选才在同一格相遇。

构表与解析全部由 Go 标准库手写，不调用任何解析生成器；页面是原生 HTML/CSS/JavaScript，无框架、无 CDN、无在线服务。

## 目录结构

```
cmd/lralr/             服务与 CLI 入口（同一份引擎代码）
internal/grammar/      JSON 文法校验、nullable / FIRST 定点计算
internal/lr/           规范 LR(1) 项目集、ACTION/GOTO、LR(0) 核合并 LALR、冲突分类
internal/parser/       表驱动逐步解析（多候选格停止，显式选择按项目集身份恢复）
internal/web/          HTTP API 与 embed 静态页面（assets/）
samples/               三组样例请求
test/checks.mjs        任务要求的 normal / counterexample / recovery 检查
task_support/          输入完整性与检查入口（随任务提供）
```

## 构建与启动

需要 Go 1.22+。

```bash
go test ./...                          # Go 单元测试（含 httptest 的 HTTP 层测试）
go run ./cmd/lralr serve               # 默认 127.0.0.1:8080，浏览器打开 http://127.0.0.1:8080/
go run ./cmd/lralr serve -addr :9090   # 自定义监听地址
```

不监听端口的 CLI（与 HTTP handler 走完全相同的代码路径，自动化检查即通过它执行）：

```bash
go run ./cmd/lralr analyze < samples/merge-conflict.grammar.json
go run ./cmd/lralr parse   < samples/merge-conflict.parse.json
go run ./cmd/lralr parse   < samples/inherent-ambiguity.parse.json
go run ./cmd/lralr parse   < samples/epsilon-empty.parse.json
```

任务检查入口：

```bash
node task_support/check-inputs.mjs   # 材料完整性
node task_support/run-checks.mjs     # normal / counterexample / recovery 三组真实断言
```

## 浏览器操作与演示步骤

1. 启动服务后打开 `http://127.0.0.1:8080/`，页面默认载入“合并产生冲突”样例并自动构表。
2. 顶部摘要可直接看到：**规范 LR(1)：无冲突（14 状态）**、**LALR(1)：2 个冲突对（13 状态）**，合并新引入 RR=2。
3. 打开 **状态与项目集** 页签，切换“规范 LR(1) 状态 / LALR 合并状态”。点 LALR 状态 6，可看到每个项目的每个前瞻都标注了 `← LR(1) 状态 x`，即合并后的前瞻能回到各原状态与产生式来源。
4. 打开 **ACTION/GOTO 表** 页签对比两张表：规范表全格单候选；LALR 表状态 6 的 `d`、`e` 格被红框标出。悬停候选可查看贡献该动作的原 LR(1) 状态。
5. 打开 **冲突清单** 页签：前两节（规范 LR(1) 的 SR、RR）为空；第三节/第四节列出两个“仅合并后出现”的归约/归约冲突，并明示两个候选没有共同的贡献状态。
6. 输入框保留 `a c d`，选 LALR 表，点 **解析（逐步）**：回放停在 `ACTION[6, d]`，两个归约候选 `r(a1)`、`r(b1)` 并排展示，系统不会自行选第一个。点其中一个候选后解析继续直到接受，被选择的一步标有“应用显式选择”。
7. 切到规范 LR(1) 表再点解析：同一输入无冲突，6 步直接接受。结论可在两张表和回放之间交叉核对。
8. 点 **载入：固有歧义文法**（`E -> E + E | id`），构表后冲突清单显示规范 LR(1) 就有 1 个“原有”移进/归约冲突，合并后仍标 canonical，不会被记成合并新引入。token 用 `id + id + id` 解析可停在该冲突格。
9. 点 **载入：ε / 左递归**，空 token 直接解析：3 步（ε 归约 → S 归约 → 接受）。重复点“构表”，项目集身份与状态数保持不变。
10. 编辑文法后点“构表”：页面按项目集内容身份重新匹配已保存的选择；找不到同身份项目集或候选的旧选择会被丢弃并提示，旧状态编号不可能误绑新状态（点“清空选择”可手动重置）。

> 本开发沙箱禁止本地端口绑定（`bind: operation not permitted`），所以会话内无法替你打开浏览器；在普通机器上执行上面的 `serve` 命令即可。`test/checks.mjs` 通过 CLI 驱动同一引擎完成等价验证，不依赖端口。

## 输入约定

```json
{
  "terminals": ["a", "b"],
  "nonterminals": ["S", "A"],
  "start": "S",
  "rules": [
    {"id": "r1", "lhs": "S", "rhs": ["a", "A"]},
    {"id": "r2", "lhs": "A", "rhs": []}
  ]
}
```

- 符号 ID 为 ASCII 字符串；terminals 与 nonterminals 显式声明且互斥；`start` 必须是非终结符。
- 空 `rhs`（或省略 `rhs`）表示 ε 产生式。
- EOF 固定为 `$`，由系统保留，不能写进产生式，也无需写进 token 序列（解析时自动附加）。
- 解析请求额外带 `tokens`、`table`（`lr1` 或 `lalr`）与可选 `resolutions`。

## 关键设计（对应 requirements.md）

- **项目身份** = （产生式 ID，点位置，前瞻）；**状态身份** = 排序后的项目集合（输出字段 `sig`）。
- **LR(0) 核** = 去掉前瞻、只保留点不在最左的项目，并额外保留增强开始项目 `$accept:0`；核身份输出为 `coreId`。
- 闭包用工作列表求不动点：ε 产生式、间接 nullable（定点迭代）、左递归都自然收敛，已在集合中的项目不会重复入列，重复构表不会复制项目集。
- **ACTION 保留候选集合**，不做任何默认优先级消解。冲突按候选对标记：
  - 两个动作的贡献 LR(1) 状态集合有交集（曾在同一原状态的同一格共存）→ `canonical`（文法固有）；
  - 贡献集合互不相交，只在 LR(0) 核合并后相遇 → `merge`（合并新引入）。
  - 移进目标先映射到合并后的 LALR 状态编号再参与比较。一个格可同时含两类冲突。
- LALR 状态的每个项目按 `(ruleId, dot)` 合并，每个前瞻附带 `origins`：该具体 LR(1) 项目出现在哪些原状态，可回溯到产生式来源。
- 状态数上限 **2000**：达到上限返回 `incomplete: true`、中文警告和已完成部分，且不提供解析回放，绝不宣称无冲突或 LR(1)/LALR 等价；正常样例远低于上限。
- 解析在多候选格**停止**并返回整格候选；`resolutions` 以 `stateIdentity`（LR(1) 用 `sig`，LALR 用 `coreId`）+ 前瞻为键，移进选择再带目标状态身份。文法编辑后只按内容身份匹配，编号变化不影响绑定，外来身份不会命中任何状态。

## HTTP API

| 方法 | 路径 | 请求体 | 返回 |
| --- | --- | --- | --- |
| POST | `/api/analyze` | 文法 JSON | 完整 LR(1)/LALR 分析（项目集、表、冲突、溯源） |
| POST | `/api/parse` | `{grammar, tokens, table, resolutions}` | 分析结果 + 逐步回放（栈/剩余 token/实际动作快照） |
| GET | `/`、`/app.js` | — | 内嵌静态页面 |

## 自带的反例文法（可从两张表与回放核对结论）

`samples/merge-conflict.grammar.json`：

```
S -> a A d | b A e | a B e | b B d
A -> c
B -> c
```

- 规范 LR(1)：14 个状态，**零冲突**；
- LALR：13 个状态，合并状态 6 的 `d`、`e` 格各出现一个归约/归约冲突（`a1` 与 `b1`），两个候选的贡献状态分别是原 LR(1) 状态 6 与 9，互不相交；
- LALR 无显式选择时解析 `a c d` 停在状态 6；选择 `a1` 后接受，选择 `b1` 则在后续空格报错——冲突是合并造成的，而不是文法在 LR(1) 意义下有歧义。
