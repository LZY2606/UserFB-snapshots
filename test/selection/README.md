# preserveSelection 回归与浏览器演示

## 功能入口

`morphdom(fromNode, toNode, { preserveSelection: true })`，或传对象：

```js
morphdom(editor, targetHTML, {
  getNodeKey: (node) => node.getAttribute('data-block') || node.id,
  preserveSelection: {
    anchorAffinity: 'forward', // 或 'backward'，默认 forward
    focusAffinity: 'forward'  // 或 'backward'，默认 forward
  }
});
```

实现位于 `src/selection.js`，由 `src/morphdom.js` 在差分开始前捕获快照、在全部
diff / 回调 / keyed 清理 / 根节点替换完成后基于实际返回的 DOM 恢复。默认（不传
`preserveSelection` 或传 `false`）行为与原版完全一致。

## 三层验证

1. **契约回归（规定命令，零外部依赖）**

   ```bash
   node --import ./task_support/loader.mjs ./task_support/run-contracts.mjs
   # 期望最后一行：CONTRACT_OK assertions=228（数量随用例增加）
   ```

   `task_support/contracts.mjs` 默认导出 `async ({ assert, check }) => {...}`，
   通过 `test/selection/mini-dom.mjs`（紧凑但忠实的 DOM/Selection 模型）驱动**真实的**
   `src/morphdom.js` + `src/selection.js`，当前为 31 个场景组、228 条断言，覆盖：

   - 正向折叠光标与反向 / 跨块选区的 anchor、focus 角色（含 `setBaseAndExtent` 语义）；
   - strong↔span 等内联包裹更换、文本节点拆分 / 合并后回到同一逻辑文字；
   - 插入 / 删除 / 替换的公共前后缀映射与 forward/backward 边缘吸附；
   - UTF-16 代理对中间不落点；
   - `<br>` 计一个换行、`contenteditable=false` 子树不参与且端点在其中时不恢复；
   - keyed 块同序重排、跨父移动、移入新建 keyed 容器；
   - `onBeforeElUpdated` 返回 `false` 跳过、返回同一元素 / 返回实时替换元素；
   - `childrenOnly`、根标签更换（div→section）、选区在更新根之外；
   - keyed 祖先链逐级回退、全部消失折叠到返回根开头；
   - 默认模式不主动恢复。

2. **真实浏览器契约页（Chrome / Chromium + CDP 支架）**

   ```bash
   node task_support/browser.mjs test/selection/contracts-page.html SELECTION_CONTRACTS_OK
   # Chrome 不在默认路径时：CHROME_BIN=/path/to/Chrome node task_support/browser.mjs ...
   ```

   页面 `contracts-page.html` 只加载**经典脚本**（`file://` 下无需 ES 模块放行）：
   `../../dist/morphdom.iife.js`（由 `src/` 打包，挂 `window.morphdom.default`）与
   `scenarios-browser.js`（由同一份 `scenarios.mjs` 经 `build-browser-assets.mjs`
   去掉 ESM 导出后生成，挂 `window.runSelectionScenarios`），内联脚本负责计数上报。
   页面运行 30 个共享场景组、161 条页面断言（真实 Selection/Range），成功标记为
   `SELECTION_CONTRACTS_OK:<断言数>`，收据写入 `task_support/browser-last.json`。
   已用 jsdom 按页面真实脚本链执行验证，产出 `SELECTION_CONTRACTS_OK:161`、零页面异常。
   修改 `src/` 或 `scenarios.mjs` 后重新生成浏览器资产：

   ```bash
   node test/selection/build-browser-assets.mjs
   npx esbuild src/index.js --bundle --format=iife --global-name=morphdom \
     --target=es2020 --outfile dist/morphdom.iife.js
   # ESM 包（供模块式页面/工具使用，契约命令本身直接走 src + loader，不依赖 dist）：
   npx esbuild src/index.js --bundle --format=esm --target=es2020 \
     --outfile dist/morphdom-selection.esm.js
   ```

3. **交互式浏览器演示**

   直接用浏览器打开 `examples/preserve-selection-demo.html`（经典脚本加载
   `../dist/morphdom.iife.js`，`file://` 下无需特殊标志；若改了 `src/` 请先重建
   `dist/morphdom.iife.js`）。演示提供格式换标签、拆合文本、插入删除、块重排、
   跨容器移动、回调跳过、affinity 切换与 preserve 开关，并实时显示 anchor/focus
   记录的 keyed 块与 UTF-16 偏移。

## 文件说明

- `mini-dom.mjs`：契约用最小 DOM + MiniSelection（保留 anchor/focus 方向语义）。
- `scenarios.mjs`：DOM 引擎无关的场景矩阵（ESM 源），被 `task_support/contracts.mjs`
  直接复用，也是浏览器版 `scenarios-browser.js` 的生成源。
- `build-browser-assets.mjs`：把 `scenarios.mjs` 转成经典脚本 `scenarios-browser.js`。
- `scenarios-browser.js`：**生成产物**，供 `contracts-page.html` 以经典脚本加载。
- `contracts-page.html`：真实 Chrome 回归页（经典脚本链 + 计数上报）。
