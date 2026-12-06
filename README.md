# 手册阅读应用 · 跨节点查找侧栏

一个本地手册阅读应用：**Go 标准库**提供 3 份本地 HTML 手册与应用外壳，**原生 JavaScript（ESM，无搜索库）**实现搜索、字素级投影映射与高亮。搜索结果可以跨越 `<strong>` 等多个行内标签；忽略重音后仍选中并复制**完整原文字素簇**（如 `e` + 组合重音 `U+0301` 一起高亮）。

## 启动

需要 Go 1.23+（开发机验证用 Go 1.26）与现代浏览器（Chrome/Edge 105+、Safari 17.2+、Firefox 140+，支持 CSS Custom Highlight API）。

```bash
go run .
# 打开 http://127.0.0.1:8080/
```

可选：`ADDR=127.0.0.1:9090 go run .`，或 `go build -o manual-search . && ./manual-search`。

服务端使用 `//go:embed` 内嵌 `web/` 与 `manuals/`，不依赖外部文件路径；路由：

| 路径 | 内容 |
| --- | --- |
| `/` | 应用外壳 `web/index.html` |
| `/static/app.js`、`search-core.js`、`dom-walker.js`、`styles.css` | 前端资源 |
| `/api/manuals` | 手册清单 JSON |
| `/manuals/01-quickstart.html` 等 | 三份完整本地 HTML 手册 |
| `/healthz` | 健康检查 |

## 浏览器操作说明（演示路径）

打开页面后默认加载《快速上手》。左侧栏：搜索框、结果计数与上一个/下一个、手册列表、结果列表（每条带“复制原字”）、投影诊断。

建议按 `docs/DEMO.md` 的步骤逐条演示，三个必答场景在《投影、字素与高亮演示》册：

1. **跨 strong 节点**：在《快速上手》点芯片 `Ctrl+K`（或直接输入），命中范围从 `<strong>Ctrl</strong>` 跨文本 “+” 到 `<strong>K</strong>`；《投影…》册的 `brown fox`、`Hello World` 同理。
2. **重音与完整字素**：切到《投影、字素与高亮演示》，点“运行材料 normal 用例”按钮（等价于材料 `cases.json` 的 `<p>ca<strong>fe&#769;</strong></p>` + 查询 `CAFE`）：恰好 1 条结果，高亮覆盖 `c a f e + U+0301` 四个完整字素簇；“复制原字”得到分解原文 `cafe◌́`。直接在全册搜 `cafe` 可同时命中预组合 `café`（U+00E9）与分解 `cafe&#769;`。
3. **动态隐藏段落**：在同一册点紫色“隐藏‘动态提示’段落”按钮，`#demo-hidden-tip` 加 `hidden`（`display:none`）后索引重建，段内专属词 `玄鹤`/`HiddenGem` 的结果消失；再点显示后恢复。
4. **选区保持**：在《投影…》第 5 节先用鼠标拖选“选区保持不变”，再在侧栏搜索，选区不被清除（高亮走 CSS Custom Highlight，不改动正文 DOM）。
5. **点击滚动与原文复制**：点击任意结果，正文滚动到真实 `Range`，橙色为当前项；“复制原字”复制 `Range.toString()`（保留重音/组合符/大小写）。
6. **异步竞态**：快速切换手册，或运行 `node scripts/browser-demo.mjs` 观看自动化复现：迟到的旧文档响应/旧搜索不会绘制到新页；右上角“编辑正文”可直接改文，停顿后索引重建、旧结果失效。

零依赖真实浏览器 E2E 脚本（自动构建并启动 Go 服务、拉起系统 Chrome、跑完上述场景并截图）：

```bash
node scripts/browser-demo.mjs                 # headless Chrome
HEADFUL=1 node scripts/browser-demo.mjs       # 显示浏览器窗口
BASE_URL=http://127.0.0.1:8080 node scripts/browser-demo.mjs   # 对接已运行的服务
```

> 沙箱提示：在受限评测沙箱中本地 TCP 端口绑定与 Chrome 进程启动可能被 Seatbelt 拒绝（表现为 `bind: operation not permitted`、Chrome `ProcessSingleton` 退出码 21）。在你自己的终端或开放 `sandbox.network.allowLocalBinding` 的环境中运行上述命令即可；应用本身不依赖任何特殊权限。

## 检查与测试

```bash
node task_support/check-inputs.mjs   # 材料完整性（sha256）
node task_support/run-checks.mjs     # 运行 test/checks.mjs 的 normal/counterexample/recovery 三组检查
go test ./...                         # Go 路由/内嵌资源/演示标记测试
node --check web/app.js               # 前端语法（package.json 已声明 ESM）
```

`test/checks.mjs` 导出任务要求的 `checks` 数组（`normal` / `counterexample` / `recovery` 三组，每组都真实调用 `web/search-core.js` 与 `web/dom-walker.js` 并包含多条断言）。它零第三方依赖，Node 直接运行。

## 实现要点

- **投影（`web/search-core.js`）**：`Intl.Segmenter({granularity:'grapheme'})` 切字素簇 → 每簇 `NFD` → 去 Unicode 属性 `\p{M}` 结合标记 → 仅 `A-Z` 转小写（不做 locale 折叠，希腊大写 `Ω` 不变）。查询走同一投影；投影为空返回空结果，无零宽匹配/死循环。
- **文本流与映射（`web/dom-walker.js` + `search-core.js`）**：Tree 式遍历受控手册主体；行内标签不产生分隔，相邻文本节点先拼接再分簇，组合符不会在 text 节点边界被拆开；块级元素开合与 `<br>` 插入 `\n`（所以 `<p>ab</p><p>cd</p>` 投影含换行，`abcd` 不命中）；`getComputedStyle(...).display === 'none'` 子树整体剪枝（覆盖 `hidden`/内联/样式表隐藏）；跳过 `script/style/template/noscript` 与表单控件。每个投影码元记录回原文的 `{文本节点, 偏移}`，命中映回时覆盖首末完整字素簇，构造真实 `Range`。
- **匹配**：投影串上 `indexOf` 从左到右贪心、步长为查询投影长度，取不重叠结果。
- **高亮**：`CSS.highlights` + `new Highlight(...ranges)` 与 `::highlight(manual-search-hits/current)` 绘制，**不向正文插入 mark、不拆分文本节点**，因此正文 DOM 与用户选区不受更新影响。侧栏结果摘要里的 `<mark>` 只存在于结果列表 UI。
- **并发失效**：文档代际 `createGeneration()`（每次换文档 +1，迟到响应渲染前校验 token）+ 搜索代际与模型身份双重校验；换文档中止旧 `AbortController`；正文 `contentEditable` 输入防抖重建索引并重跑查询。任何导航点击都开启新代际，避免“点回已显示文档”时在途旧请求穿透。
- **可测试钩子**：浏览器控制台可用 `window.ManualSearch`（`getState()`、`search(q)`、`loadDocument(id)`、`runMaterialCase(name)`、`loadHTMLFixture(html)`、`selectResult(i)`）。

## 目录

```
main.go / main_test.go     Go HTTP 服务（embed）与路由测试
web/                       外壳、样式、搜索核心、DOM 遍历、控制器
manuals/                   3 份本地 HTML 手册 + index.json 清单
test/checks.mjs            任务要求的三组真实实现检查
scripts/browser-demo.mjs   零依赖 CDP 真实浏览器演示
docs/DEMO.md               详细浏览器操作与预期
materials/ task_support/   任务材料与检查入口（未改动）
```
