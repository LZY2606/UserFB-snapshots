# Fingrid 实现说明

这份文档给维护者看，描述 Go 引擎的结构与关键不变量。用户向的启动与演示见根
`README.md` 和 `docs/browser-demo.md`。

## 分层

```text
cmd/sheet          浏览器入口：静态资源 + JSON API（net/http）
cmd/sheetcli       无浏览器入口：stdin JSON 命令 -> stdout JSON 状态
internal/server    HTTP 处理器，持有唯一 Session（互斥锁串行化）
internal/engine    Book（工作簿与计算） + History（撤销/重做） + Session（动作事务）
internal/workbook  内嵌本地样例 internal/workbook/sample.json
web/               原生 JS：选区、公式栏、编辑、渲染；不计算、不判断归属
test/checks.mjs    三组真实引擎检查（normal / counterexample / recovery）
bin/sheetcli.mjs   按需构建并运行 cmd/sheetcli（Node 侧无额外依赖）
```

浏览器与检查共享同一引擎：JSON API 的每个 op 都落到 `engine.Session` 的同名方法，
检查通过 `cmd/sheetcli` 调同一套代码。

## 数据模型

`Book` 中每个单元格只有两种来源：

- **持久层**（用户输入）：`kindManual`（整数文本）、`kindScalar`（标量公式文本）、
  `kindSource`（数组源格，定义在 `metas[coord]`）。撤销快照只保存这一层。
- **派生层**（每次重算产生）：`val`、`error`、数组 claim（`arrays`）、
  `kindResult` 结果格。

写入持久层有两条通道：`Session.Edit`（交互编辑，拒绝写结果格）和
`Session.Seed`（打开工作簿文件，按地址顺序写入）。后者模拟文件里已存在的值独立于
公式：如果存储的值落在稍后读到的数组矩形内，重算得到的是规定的“阻挡”状态，而不是
一个编辑错误。样例工作簿就走 `Seed`，因此 `materials/cases.json` 中“先有
`A1=SEQ(2,2,1)`、再有 `B2=9`”的 normal 场景在打开文件时只显示 `阻挡B2`，不会覆盖
`B2`。

`Recalculate()` 每次都从持久层整体重建派生层：

1. 清空派生值；结果格恢复为空；
2. 行优先声明每个源格的矩形（`claim` 检查手写值、其他源格、其他活跃数组的结果格、
   边界），失败则 `Live=false` 并记下 `Blocker`；
3. 行优先填充活跃数组（按行递增）；
4. 标量公式按 DFS 求值，`seen` 栈检测循环（整条链 `#CYCLE`，不发布部分结果）。

因此“阻挡显示 + 旧区域释放 + 删除阻挡物恢复 + 引用释放格为 0”都来自同一个全量
重算，不依赖增量路径。

## 动作事务

`Session.Edit/Move/Undo/Redo` 的统一模式：

1. `Snapshot()` 复制持久层；
2. 变更 + `Recalculate()`；
3. `VerifyOwnership()` 不变量检查（结果格必须恰好属于一个活跃矩形、源格必须有 claim、
   不允许残留 `kindResult`）；
4. 成功才 push 历史；任何失败 `Restore(before)` 并返回消息。

`VerifyOwnership` 是“连续动作不能留下幽灵占用”的兜底断言，检查脚本与单元测试在
多个步骤后都会主动调用它。

数组移动（`moveSource`）先 `PlacementFree`：构造一个“移除源格后”的克隆工作簿，在其
上检查目标矩形。克隆里旧矩形已释放，所以移动到自己释放出来的格是允许的；目标若是
手写值、其他源格或其他数组结果则整体取消，原数组不动。`applyMoveSource` 只在检查
通过后才真正改持久层。

## 公式语法

`ParseFormula` 是手写递归下降解析器，入口先判断标识符是否 `SEQ`（大小写敏感，
只在根部），否则按 `sum -> product -> unary -> primary` 解析。`primary` 中的引用
必须是 `A1..AF40` 的绝对地址，`parseRef` 拒绝越界、前导零、小数与未知名字。
`SEQ` 参数限制 `rows/cols ∈ 1..32`、`start ∈ [INT32_MIN, INT32_MAX]`，任何运算符或
括号包裹 SEQ 都会得到“SEQ 只能出现在公式根部”。

## 索引与边界

- `Coord{Row,Col}` 一基，序列化为 `{"r":..,"c":..}`，对外文本用 `A1` 写法。
- 表 40×32；SEQ 最大 32×32，留出空间让数组放在已有数组右侧/下方。
- 越界数组同样走“接受但阻挡”，源格显示自身地址并说明“数组超出表格边界”。

## 已知取舍

- 结果格上的空编辑（清除）也被拒绝：清空等于破坏数组，规则是结果格完全只读。
- 状态是单进程内存态；重启回到样例。没有数据库、没有表格框架、不联网。
- 整数为 int64；SEQ 的 32 位 start 与 32×32 规模远不会溢出。
EOF
