# LR(1) / LALR(1) 构表与解析回放 —— 使用说明

纯 Go（标准库）本地服务 + 原生 JavaScript 页面，从零实现规范 LR(1)
项目集构造、ACTION/GOTO 构表、按 LR(0) 核合并的 LALR(1)、前瞻溯源、
冲突分类与表驱动解析。**不调用任何解析生成器，不做默认优先级消解。**

## 目录结构

```
cmd/lrserver/          HTTP 服务入口（同时提供 stdio 子命令）
internal/lr/           文法校验、FIRST/nullable、LR(1) 构造、LALR 合并、
                       冲突分类、解析引擎、JSON DTO
internal/webassets/    用 go:embed 打包的静态页面（index.html/app.js/styles.css）
test/checks.mjs        normal / counterexample / recovery 三组端到端检查
test/fixtures/         三个示例文法的 JSON
test/dom-check.mjs     前端 DOM id 与 JS 引用一致性检查
```

## 启动应用

```bash
go run ./cmd/lrserver                 # 默认监听 127.0.0.1:8765
go run ./cmd/lrserver -addr 127.0.0.1:9000
```

浏览器打开 <http://127.0.0.1:8765>。只绑定本机回环地址。

### 浏览器操作

1. 页面顶部三个按钮分别载入：
   - **反例文法**：规范 LR(1) 无冲突、LALR 合并后在 `d`/`e` 出现归约/归约冲突；
   - **歧义文法**（`E -> E + E | id`）：规范表里就有固有移进/归约冲突；
   - **ε / 间接 nullable / 左递归文法**：空输入可接受，闭包正确收敛。
2. 点 **构造两张表**，在“构造概览”对比两表状态数与冲突数。
3. “冲突分类”分三栏列出：原有移进/归约、原有归约/归约、仅 LALR 合并后出现。
   点任意一条会跳到对应表的具体格。
4. “两张分析表”里点任意格，弹窗给出：
   - 该格**全部候选动作**（不偷偷选第一个、不按优先级消冲突）；
   - 每个动作的**身份键**与**来源规范 LR(1) 状态/产生式/项目前瞻**。
5. “项目集与前瞻溯源”：
   - 规范视图显示每个 LR(1) 项目集及其合并去向；
   - LALR 视图里每个前瞻是可点的芯片（`前瞻↩来源数`），点开可追溯到
     贡献它的规范状态与具体 LR(1) 项目。
6. “逐步解析回放”：
   - 选择用规范表还是 LALR 表，点“开始/重置回放”，再反复点“单步执行”；
   - 每一步展示**状态栈、符号栈、剩余 token（含系统追加的 `$`）、实际动作**；
   - 遇到冲突格会**停机**，列出所有候选；点某个候选即按**项目集身份**
     （核指纹 + 前瞻 + 动作身份）保存选择并继续，绝不自动选第一个；
   - 保存的选择在“已保存的人工选择”里列出，标注本次回放是否命中，可删除。
7. **编辑文法后重新构造**：选择按内容指纹匹配，旧状态编号不会被误绑到
   新状态；内容已变化的项目集显示“当前文法未匹配”。

## 输入约定（JSON）

```json
{
  "terminals": ["a", "b"],
  "nonterminals": ["S"],
  "start": "S",
  "rules": [ { "id": "r1", "lhs": "S", "rhs": [] } ]
}
```

- `terminals` 与 `nonterminals` 显式声明且互斥；`start` 必须是非终结符。
- 空 `rhs` 即 ε 产生式；`$` 为系统保留的 EOF，禁止写进产生式。
- 项目身份 = (规则 ID, 点位置, 前瞻)；状态身份 = 排序后的项目集合；
  LR(0) 核去掉前瞻、只保留点不在最左的项目，并额外保留增强开始项目。
- 构造上限 2000 个状态；超限返回 `incomplete:true` 与已完成部分，
  且拒绝在不完整表上解析，不会宣称“无冲突”或“等价”。

## 冲突判定规则

一个格保留候选动作**集合**，按候选动作**两两成对**标记：

- 两个动作若曾在**同一个规范 LR(1) 状态的同一格**共存 → **原有冲突**
  （`inherent`）；
- 否则它们只在 LR(0) 核合并后才相遇 → **合并新引入**（`mergeIntroduced`）；
- 一个格可同时含两类冲突；移进目标先映射到合并状态编号再比较。

## 自动化检查

```bash
node task_support/check-inputs.mjs   # 输入材料完整性（哈希校验）
node task_support/run-checks.mjs     # normal/counterexample/recovery 三组真实断言
node test/dom-check.mjs              # 前端 DOM 一致性
go test ./...                        # Go 单元测试
```

`run-checks.mjs` 调用真实实现：设置了 `LRSERVER_URL` 时走 HTTP（和浏览器
同一接口）；否则自动 `go build` 后用二进制的 stdio 子命令
（`build` / `parse` / `health` / `asset`），它们复用与 HTTP handler
完全相同的核心函数。在禁止本地端口绑定的沙箱里也能运行。

手动使用 stdio 子命令：

```bash
go build -o bin/lrserver ./cmd/lrserver
./bin/lrserver build < test/fixtures/counterexample.grammar.json
./bin/lrserver health
./bin/lrserver asset app.js
# parse 的输入是 {grammar, tokens, whichTable, decisions}
```

## 随附的可核对结论

`test/fixtures/counterexample.grammar.json`（即 materials/grammar.json 的
6 条产生式）：

- 规范 LR(1)：**14 个项目集，0 个冲突**；
- LALR(1)：合并成 **13 个状态**，在合并状态 `L6`（来自规范 `I6`、`I9`）
  的 `d`、`e` 上各出现一个**纯合并引入的归约/归约冲突**；
- 溯源：`d` 格的 `reduce a1` 来自 `I6`、`reduce b1` 来自 `I9`，
  二者从未在同一规范状态共存，故不是文法固有歧义；
- 用规范表回放 `a c d` 可逐步接受；用 LALR 表回放会停在该冲突格，
  显式选择某个归约后才继续到接受。结论可同时从两张表和回放核对。
