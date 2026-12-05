# linkify-element 跨内联节点模式 · 演示页

`index.html` 是一个零依赖的静态演示页，可直接用浏览器打开（`file://` 亦可）：

```
open demo/index.html
```

页面用同一份 `<template id="sample-template">` 富文本在两种模式间切换：

1. **模式一：逐文本节点（原有行为）** — `linkifyElement(host, opts, document)`，
   每个 Text 节点独立 tokenize。被 `<strong>` 拆开的网址不会拼接，
   例如 `https://exa<strong>mple</strong>.org` 中的 `https://exa` 会被当作片段链接。
2. **模式二：跨内联节点（新增）** — `linkifyElementCross(host, opts, document)`
   （或 `linkifyElement(host, { mode: 'cross-inline' }, document)`），
   先拼接普通内联节点的文本再识别 token，返回带 `undo()` 的句柄。

页面还演示了：

- `<strong>` / `<em>` 等原元素对象在链接化后保持同一引用，`addEventListener`
  注册的点击监听继续生效（点击高亮的 strong 可看到计数）；
- 局部文本拆分：链接只覆盖范围，前后普通文字不会被包进 `<a>`；
- 边界中断：块级元素、`<br>`、已有 `<a>`、`<code>`、`contenteditable="false"`、
  `ignoreTags` / `ignoreClasses`；
- **撤销**按钮调用句柄的 `undo()`，只移除本次创建的锚点并恢复原始节点次序与文本节点；
- “刷新 DOM 快照”以转义文本展示 `#sample-host` 的真实 HTML 结构。

## 打包文件

`vendor/linkify-element.bundle.js` 由仓库源码打包（演示页通过经典 `<script>`
引入全局 `window.LinkifyElement`，因此 file:// 双击即可运行，无需起服务）。
源码更新后重新构建：

```sh
npx esbuild packages/linkify-element/src/linkify-element.mjs \
  --bundle --format=iife --global-name=LinkifyElement \
  --alias:linkifyjs=./packages/linkifyjs/src/linkify.mjs \
  --outfile=demo/vendor/linkify-element.bundle.js
```

也可以用任意静态服务器打开（例如 `python3 -m http.server` 后访问
`/demo/index.html`）。

## 契约测试

```sh
node --import ./task_support/loader.mjs ./task_support/run-contracts.mjs
```

该命令用 linkedom 这个真实 DOM 实现执行
`task_support/browser-contracts/suite.mjs`（190+ 断言，覆盖元素对象身份、
监听器、拼接边界、局部文本与撤销后的结构，并保留原有逐节点模式用例）。

同一套 suite 也可在本机 Chromium/Chrome 中运行（需 Chrome，可用 `CHROME_BIN`
指定）：

```sh
node task_support/browser.mjs task_support/browser-contracts/contracts.html CONTRACTS_BROWSER_OK
```
