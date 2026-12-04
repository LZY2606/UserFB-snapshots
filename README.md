# 手册阅读应用 · 跨节点查找侧栏

Go 提供几份本地 HTML 手册，原生 JavaScript（ES Module + 浏览器原生 API）实现查找侧栏与运行时高亮。
**不使用任何搜索库**，手册源文件中**不预置 `<mark>` 标签**——高亮全部在搜索时动态包裹真实 DOM 文本。

搜索投影严格按约定实现：

1. 用 `Intl.Segmenter({ granularity: 'grapheme' })` 对原文切字素簇（先拼接同一文本流再切分，组合符不会在 Text 节点边界被拆开）；
2. 对每个字素簇做 **NFD**；
3. 去掉 Unicode 组合标记（属性 `M`）；
4. 只把 **ASCII 大写 `A–Z`** 改为小写（非 ASCII 大写保持原样）。

匹配在投影串上从左到右取**不重叠**结果；映回原文时扩展到所有相交的**完整字素簇**（`e` + U+0301 必须一起高亮）。
行内标签不打断匹配；块边界插入一个 `\n`；`hidden` / 内联 `display:none` / 计算样式 `display:none` 子树不搜索；
不搜索 `script`、`style`、`template` 与表单控件值。结果点击滚动到真实 `Range`，复制得到原字；
高亮重绘用正文文本偏移保存/恢复用户选区；异步换文档与正文编辑通过世代守卫使旧结果失效，迟到搜索不覆盖新页。

## 目录结构

```
repo/
├── main.go                 # Go HTTP 服务：//go:embed web，/api/manuals 与静态资源
├── main_test.go            # 路由 / MIME / 手册内容 / 源文件无 mark 的测试（httptest recorder）
├── go.mod
├── package.json            # 仅测试用 devDependency：jsdom（test/checks.mjs 的真实 DOM）
├── test/
│   └── checks.mjs           # 规定的检查：checks = [normal, counterexample, recovery]
├── task_support/            # 任务自带的材料完整性与检查运行器
└── web/
    ├── index.html           # 侧栏 + 阅读区外壳
    ├── styles.css           # 样式（含 .css-hidden-note{display:none!important}）
    ├── app.js               # 浏览器入口：拉 /api/manuals 并装配 ReaderApp
    ├── reader.mjs          # ReaderApp：搜索流水线、导航、防抖、世代守卫、结果定位
    ├── search-core.mjs      # 纯逻辑：字素切分 / 投影 / 不重叠匹配 / 簇映回 / epoch
    ├── dom-search.mjs       # DOM 扫描、片段包装高亮、真实 Range、选区偏移保持
    └── manuals/
        ├── 01-quickstart.html   # 快速入门：跨 strong、重音表、动态隐藏 + CSS 隐藏演示
        ├── 02-accents.html      # 重音与投影规则、多语言对照、大小写反例
        └── 03-reference.html    # 引擎参考：管线、扫描规则、竞态与选区约定
```

## 启动应用

需要 Go 1.22+（开发环境为 Go 1.26）。在仓库根目录执行：

```bash
go run .
# 或
go build -o manual-reader . && ./manual-reader
```

然后浏览器打开 <http://127.0.0.1:8080>。

- 默认监听 `127.0.0.1:8080`，可用环境变量覆盖：`PORT=18080 HOST=127.0.0.1 go run .`
- 手册 HTML、JS、CSS 都通过 `//go:embed web` 打进二进制，也可直接访问
  <http://127.0.0.1:8080/manuals/01-quickstart.html> 查看原始手册片段。
- 清单接口：`curl http://127.0.0.1:8080/api/manuals`。

> 沙箱/受限环境若禁止绑定本地端口（`bind: operation not permitted` / EPERM），
> 请在本机终端直接运行上面的命令；这是环境的网络绑定限制，不是应用问题。

## 自动化检查

```bash
node task_support/check-inputs.mjs     # 材料完整性（sha256 校验）
node task_support/run-checks.mjs       # 规定的实现检查入口 -> APPLICATION_CHECKS_OK
go test ./...                          # Go 路由与嵌入内容测试（不监听端口，用 recorder）
```

`test/checks.mjs` 导出三组检查（与 `materials/cases.json` 一一对应），每组都驱动 `web/` 下的**真实实现**：

- **normal**：`<p>ca<strong>fé</strong></p>` + `CAFE` → 1 个结果，`Range.toString()` 为原字 `café`
  （材料样例是 `f e U+0301` 组合式），最后字素含重音；并验证跨节点包装、选区保持、
  组合符跨 Text 节点、真实手册的跨 `span/strong/em` 短语与重音表。
- **counterexample**：`<p>ab</p><p>cd</p>` + `abcd` → 0 结果（投影保留 `ab\ncd`）；
  空投影查询无零宽匹配；`aaa` 查 `aa` 只取最左不重叠结果；`display:none`/`hidden` 子树跳过。
- **recovery**：可控异步 fetch 模拟 v1 迟到、v2 当前；迟到 v1 响应与旧 epoch 搜索都被
  世代守卫拒绝；正文编辑派发 `input` 后结果失效，编辑后的新正文可重新搜索。

检查使用 jsdom 提供真实 DOM（`splitText`/`Range`/`Selection`/`compareDocumentPosition`）。
若 `node_modules` 不存在，先执行 `npm install`（仅安装 jsdom 这一个测试依赖）。

## 真实浏览器演示步骤

启动服务并打开 <http://127.0.0.1:8080> 后，按以下路线验证（推荐 Chrome/Edge/Safari 新版，
需支持 `Intl.Segmenter`）：

1. **跨 strong 节点**：在搜索框输入 `跨多个行内标签`。
   - 结果列表出现条目；其中「演示一」句子把短语拆在
     `<span class="split-part">跨多个</span><strong class="split-part">行内</strong><em class="split-part">标签</em>`
     三个节点里，正文三处同时出现同组高亮（同一 `data-rid`）。
   - 点击该结果：正文平滑滚动到该真实 Range，短语被设为当前选区；按 `Cmd+C` / `Ctrl+C`
     粘贴得到完整原短语 `跨多个行内标签`（不是投影或片段拼接的猜测值）。
   - 快捷键：`Enter` 下一个、`Shift+Enter` 上一个、`↓/↑` 切换、`Esc` 清空。

2. **忽略重音且整簇选中**：搜索 `CAFE`（或 `cafe`）。
   - 快速入门的重音表中，预组合 `café`（U+00E9）、组合式 `cafe&#769;`（`e`+U+0301）、
     `CAFÉ`、`Résumé`、`España` 等都会命中；侧栏片段里的 `<mark>` 显示原文。
   - 对组合式那一行点击结果，高亮覆盖 `e` 与组合重音（视觉上重音附着在 `e` 上一起变黄）；
     复制后粘贴保留 U+0301。可在 DevTools Console 执行
     `window.readerApp.results.map(r => r.original)` 查看每个结果的**原始字符串**。
   - 反例：搜索 `lodz` 不命中 `Łódź`（`Ł` 不参与 ASCII 小写折叠且无 NFD 分解）；
     搜索 `strasse` 不会命中 `Straße` 中的 `ß`（文档中出现的 `strasse` 字样是说明文字本身）。

3. **动态隐藏段落**：点击阅读区顶部工具栏的「隐藏演示段落」按钮。
   - 按钮文案变为「显示演示段落」，`#demo-dynamic-p` 被设置 `hidden`；
     搜索暗号词 `流萤暗号` 结果数立即变为 0（`#demo-dynamic-p` 内的 `流萤暗号` 是唯一暗号出现处）。
   - 再点「显示演示段落」，搜索 `流萤暗号` 恢复为 1 个结果。
   - 同一页还有一个通过样式表隐藏的段落 `#demo-css-hidden`
     （`.css-hidden-note { display:none !important; }`）：搜索 `深蓝回廊` 始终为 0，
     底部扫描统计里的「跳过 N 个 display:none 子树」会反映它。
   - 切换到《重音与字素投影手册》《查找引擎参考》，工具栏按钮分别控制各页的
     `潮汐重音` / `边界换行符` 演示段，行为相同。

4. **用户选区不被高亮更新清掉**：在正文里用鼠标拖选一段文字（例如重音表中的若干字符），
   保持选区，然后在侧栏搜索框输入另一个关键词（如 `resume`）。
   - 重绘高亮后，正文里原来选中的文字仍处于选中状态（按纯文本偏移保存/恢复）；
     焦点在搜索框时同样成立。

5. **异步换文档与迟到结果**：
   - 快速点击左侧三份手册导航，或点击工具栏「重新加载」；加载期间状态栏提示，
     旧结果立即清空，新文档到达后才渲染。快速来回切换时，旧文档的迟到响应不会覆盖新页
     （`docEpoch` 守卫 + `AbortController` + 防抖取消；`test/checks.mjs` 的 recovery 组自动化覆盖）。
   - 也可在 DevTools Network 面板把网络节流为 Slow 3G 后连续切换，观察只有最后一次选择的文档停留。

6. **正文编辑使旧结果失效**：点击「编辑正文」（`#article` 变为 `contenteditable`，出现蓝色描边），
   搜索一个词并得到高亮后，直接在正文里修改文字（输入法组词期间不会误触发）。
   - 每次实际编辑后结果列表与高亮立即清除，计数区提示「正文已编辑，旧结果已失效…」；
     输入新关键词会基于编辑后的 DOM 重新扫描、高亮。点击「完成编辑」退出编辑模式；
     「重新加载」可从 Go 服务拉回原始手册。

## 实现要点

- **纯逻辑/ DOM 分离**：`search-core.mjs` 不依赖 DOM，可被浏览器与 Node 测试共用；
  `dom-search.mjs` 只负责扫描、包装、Range 与选区；`reader.mjs` 负责编排与状态。
- **高亮方式**：扫描后按「同一 Text 节点内的完整字素簇片段」用 `splitText` 切分并包裹
  `<mark class="search-hit" data-rid="...">`；跨标签命中由多个同 rid 片段组成，
  `collectResultRanges()` 用首尾文本节点合成一个真实 `Range`。下一轮搜索先 `clearHighlights()`
  把文本子节点移回，源 HTML 永远不变。
- **复制原字**：结果点击把合成的真实 Range 设为 Selection，`Selection.toString()` /
  `Range.toString()` 都是未标准化原文；侧栏摘要也用原文切片加 `<mark class="snippet-hit">` 渲染。
- **选区保持**：重绘前 `captureSelectionOffsets()` 把选区边界换算成 `#article` 全文文本偏移，
  重绘后 `restoreSelectionOffsets()` 重建 Range 并 `addRange`。
- **竞态**：`createEpoch()` 生成文档世代；`loadManual` 每次 `bump()`，fetch 返回与
  `search(query, epoch)` 在触碰 DOM 前校验世代；搜索输入 120ms 防抖，换文档时取消待发计时器。
- **无外部依赖**：前端只有三个原生 ESM 模块和一个 `app.js`；Go 端仅用标准库；
  唯一 npm 依赖 jsdom 只用于 `test/checks.mjs` 的 DOM 级断言。
