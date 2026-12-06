# 浏览器演示步骤与预期

先启动服务：

```bash
go run .
# 浏览器打开 http://127.0.0.1:8080/
```

或直接运行自动化真实浏览器演示（自动构建、启动服务、驱动本机 Chrome、截图）：

```bash
node scripts/browser-demo.mjs
# 有头模式可观看：HEADFUL=1 node scripts/browser-demo.mjs
# 对接已运行的服务：BASE_URL=http://127.0.0.1:8080 node scripts/browser-demo.mjs
```

脚本结束时打印 `BROWSER_DEMO_OK` 与逐条 `PASS/FAIL`，截图在
`$TMPDIR/manual-search-browser-demo/browser-demo-final.png`。

下面是手动演示脚本（建议按顺序）。所有术语也可以直接点手册里的芯片按钮。

## 0. 界面布局

- 左侧栏：标题、搜索框（`data-testid=search-input`）、结果计数（`result-count`）、上一个/下一个、
  手册列表（`doc-list`，三项）、结果列表（`result-list`）、可展开的“搜索投影诊断”。
- 主区：顶栏（当前手册标题、`编辑正文`、`重新载入`）、可滚动正文（`manual-scroll` > `manual-view`）、状态栏。

## 1. 材料 normal：跨 strong + 分解重音（核心用例）

1. 左侧手册列表点击《投影、字素与高亮演示》。
2. 在第 1 节卡片点击按钮 **“运行材料 normal 用例（隔离夹具 + CAFE，应恰好 1 条）”**。
   - 正文被替换为材料原样夹具 `<p>ca<strong>fe&#769;</strong></p>`，搜索框为 `CAFE`。
3. 预期：
   - 计数 **1 个结果**；正文高亮只有一处，覆盖 `café`（`f` 后面是 `e` + 组合尖重音 U+0301，
     二者与基字同属一个字素簇，高亮范围包含组合符）。
   - 结果项右侧点 **“复制原字”**，剪贴板内容是 `cafe` + U+0301（可在终端
     `pbpaste | xxd` 看到 `63 61 66 65 CC 81`），而不是投影串 `cafe`。
   - 打开“搜索投影诊断”，可见 `query="CAFE"`、`projection="cafe"`，命中簇明细
     `clusters=[c|a|f|é]`（末簇原文长度 2 个 UTF-16 码元）。
4. 等价的自动化断言在 `test/checks.mjs` 的 `normal` 组（25 条断言）。

也可以不点夹具按钮，直接在第 1 节实时行 `ca<strong>fe&#769;</strong>` 上观察同一行为。

## 2. 跨多个行内标签

1. 切到《快速上手》，点芯片 **`Ctrl+K`**。
2. 预期：结果包含原文精确为 `Ctrl+K` 的命中；高亮 Range 起点在第一个
   `<strong>Ctrl</strong>` 的文本节点、终点在第二个 `<strong>K</strong>` 的文本节点，
   中间的 `+` 普通文本节点也在范围内，视觉上是连续的一段橙色/黄色高亮。
3. 回到《投影…》册，分别点 `brown fox`（跨 `<strong>quick brown</strong>` 后的边界）、
   `Hello World`（两个相邻 `<strong>`）、`lazy dog`（跨 `<em>`）。
4. 反例对照：在第 6 节点 **“运行材料 counterexample 用例（隔离夹具 + abcd，应 0 条）”**，
   正文为 `<p>ab</p><p>cd</p>`，查询 `abcd` 必须 **0 结果**——块边界插入的换行没有被删除。

## 3. 重音忽略但原文完整

在《投影…》册搜索 `cafe`，预期至少包含两类原文：

- 预组合：`café`（U+00E9，来自第 2 节的 chip 与句子）；
- 分解：`cafe` + U+0301（来自 `cafe&#769;` 片段与第 1 节夹具）。

其他可试：`resume` → `résumé`；`naive` → `naïve`；`zurich` → `Zürich` / `ZÜRICH`；
`angstrom` → `Ångström`；`uber` → `Über`。希腊大写 `Ω` 不会被小写化（投影只处理 ASCII A-Z）。

## 4. 动态隐藏段落（display:none 不搜索）

1. 在《投影…》第 4 节确认紫色按钮文案为“隐藏‘动态提示’段落”，段落可见。
2. 点芯片 **“搜索隐藏段专属中文词…”**（查询 `玄鹤`）：可见时全册共 5 处
   （隐藏段内 4 处 + 第 5 节选区说明段 1 处）。
3. 点击紫色隐藏按钮：
   - 按钮变为“显示‘动态提示’段落”，`aria-expanded=false`；
   - `#demo-hidden-tip` 带 `hidden` 属性，计算样式 `display:none`；
   - 索引立即重建：`玄鹤` 只剩第 5 节说明段的 1 处（段内 4 处全部消失），
     `HiddenGem` 同理；高亮相应收缩。
4. 再点一次显示：结果恢复。

## 5. 选区保持与点击滚动

1. 在《投影…》第 5 节“请先用鼠标拖选‘选区保持不变’…”中，用鼠标选中“选区保持不变”。
2. 不点击正文，直接到侧栏搜索 `cafe`（或点任意芯片）。
3. 预期：原来的文本选区仍然存在（`window.getSelection().toString()` 不变、锚点节点不变）；
   这是因为高亮由 CSS Custom Highlight API 绘制，没有包裹/拆分任何正文文本节点。
4. 点击结果列表中靠后的条目（例如 `玄鹤` 的最后一条，位于第 5 节）：
   - 正文滚动容器把真实 Range 滚动到可视区（留 88px 边距）；
   - 该结果项加 `is-current`，`::highlight(manual-search-current)` 变为橙色；
   - 顶栏/状态栏显示 `第 i/n 个结果：原文 “…”`。
5. 用鼠标直接拖选正文高亮处复制，得到的也是原始字符（含组合重音）。

## 6. 异步换文档竞态（recovery）

手动复现：

1. 在《投影…》搜索 `玄鹤`（有结果）。
2. 快速依次点击侧栏《投影、字素与高亮演示》与《故障排除与异步竞态》多次。
3. 预期：无论请求返回顺序如何，顶栏标题、正文、结果列表始终属于当前手册；
   切到第三册后 `玄鹤` 为 0 结果，不会出现第二册的高亮残留。

自动化脚本 `scripts/browser-demo.mjs` 在页面内给第二册请求加放行闸门，精确构造
“v1 请求在途 → 用户切到 v2 → v1 迟到”的时序，并断言 v2 不被覆盖。
对应的无浏览器单元级检查在 `test/checks.mjs` 的 `recovery` 组（共用
`web/search-core.js` 的 `createGeneration` 守卫与真实 v1/v2 模型）。

## 7. 正文编辑后旧结果失效

1. 切到《故障排除与异步竞态》，搜索 `AlphaOld`（演示句锚点与说明/芯片共 3 处）。
2. 点顶栏 **“编辑正文”**（按钮变为“完成编辑”，正文出现蓝色编辑边框）。
3. 把演示句中 `<span id="edit-anchor">AlphaOld 旧锚点</span>` 改为 `BetaNew 新锚点`。
4. 停止输入约 0.5 秒：索引防抖重建并重跑 `AlphaOld`，计数从 3 降为 2
   （剩余的是说明 `<code>` 与芯片标签里的字样），旧 Range/高亮被替换。
5. 搜索 `BetaNew` 可命中（编辑后的锚点、原有示例 span、说明 code、芯片）。
6. 点“完成编辑”再做一次完整重建。编辑期间光标与已有选区不会被高亮刷新打断。

## 8. 诊断与调试钩子

侧栏底部“搜索投影诊断”实时输出查询投影、模型规模、每条结果的 raw 区间与字素簇明细。
控制台还可使用：

```js
window.ManualSearch.getState()
await window.ManualSearch.search('CAFE')
await window.ManualSearch.runMaterialCase('normal')
await window.ManualSearch.loadDocument('projection')
window.ManualSearch.selectResult(2)
```
