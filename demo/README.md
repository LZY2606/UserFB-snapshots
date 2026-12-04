# Tingle Stack 三层分栏演示

`index.html` 是一个可直接在浏览器打开的操作演示，用来核对 `tingle.modal({ stack: true })`
的整套交接行为。它只依赖仓库里的 `../src/tingle.js` 与 `../src/tingle.css`，
没有构建步骤、没有 portal、没有跨文档或异步关闭。

## 运行

直接用浏览器打开（双击或）：

```bash
open demo/index.html
```

或在仓库根目录起一个静态服务器：

```bash
python3 -m http.server 8000
# 然后访问 http://localhost:8000/demo/index.html
```

自动自检（真实布局 + 真实几何）：

```bash
open "demo/index.html?selftest=1"
```

页面左上角会出现深色自检报告，标题变为 `SELFCHECK_PASS …` 或 `SELFCHECK_FAIL …`；
也可以随时点击右上角/Hero 区的「运行浏览器自检」按钮。

> 任务自带的 jsdom 基线（`node task_support/run-target.cjs`）没有布局引擎，
> 矩形最小揭示与真实滚轮隔离无法在其中验证；本页自检在真实浏览器里会执行
> `getBoundingClientRect()` 几何断言，HUD 也会实时显示各滚动区的
> `scrollTop/scrollLeft` 与冻结标记 `❄`。

## 演示的三层结构

| 层 | 入口 | 分栏 / 滚动区 |
| --- | --- | --- |
| L1 设置编辑器 | 页头「打开设置编辑器 · L1」或 Hero 主按钮 | 「常规选项」「外观与快捷键」两列，均为 `data-tingle-scroll`，各自独立滚动 |
| L2 素材窗口 | L1 右列底部「选择素材…」 | 左侧分类列 + 右侧 28 张素材卡片网格，两个独立滚动区 |
| L3 新建素材 | L2 工具栏「新建素材…」 | 长表单，`#new-asset-scroll` 标记滚动区 |

右下角 **Stack HUD**（层级高于模态，方便在堆栈打开时操作）实时显示：

- 栈深度与栈顶层名称；
- `document.activeElement`；
- 每个滚动区的 `scrollTop/scrollLeft` 与冻结状态（`❄`）；
- 四个验证按钮：
  - **脚本聚焦背景**：对宿主搜索框调用 `focus()`，焦点守卫应立刻把焦点拉回栈顶；
  - **脚本聚焦 L1 下层**：直接聚焦 L1 常规列里的 `set-g-12`（暂停层），同样被拉回栈顶；
  - **销毁中间层 L2**：对 L2 调用 `destroy()`（强制、绕过 `beforeClose`），
    此时 L3 仍是栈顶、焦点不动、body 滚动锁不提前释放；L1 的入口按钮会惰性重建 L2；
  - **浏览器自检**：运行内置断言套件。

## 建议的人工核对清单

1. **栈顶独占输入**：三层打开后，只有 L3 响应 Escape（按一次只关一层）、
   关闭按钮与遮罩点击；L1/L2 的同名操作被忽略。
2. **反向 Tab**：在 L2/L3 里用 Tab / Shift+Tab，焦点按 DOM 顺序在本层可用控件间循环，
   跳过 `disabled`、`hidden`、`display:none`、`visibility:hidden` 及其后代；
   无控件的临时层（自检里覆盖）焦点落在窗口根。
3. **焦点记忆与矩形最小揭示**：在 L1 左列点选一个很靠下的复选框，
   再打开 L2/L3（可用 HUD「一键打开 L1 → L2 → L3」），逐层返回；
   L1 恢复时焦点回到原控件，且只在 L1 自己的滚动区内做最小位移揭示，
   页面与其他暂停层不跳动。
4. **滚动快照与滚轮隔离**：把 L1 两列、L2 两列、L3 表单分别滚到不同位置后盖住；
   HUD 中对应区域出现 `❄` 且数值冻结；在暂停层上派发/触发滚动会被恢复到快照；
   返回该层后位置按当前范围裁剪恢复。滚轮只滚动指针下的区域，到边界不链传给页面。
5. **页面锁**：打开栈前把宿主页面滚到某个位置；中途销毁/关闭下层，
   背景 `body` 仍保持锁定（`tingle-enabled` + 内联 `position/top/overflow`）；
   最后一层退出时 body 原有内联值与优先级原样恢复，页面滚回首次入栈位置，
   焦点回到入口按钮；入口失效时落到 `body`。
6. **取消关闭**：自检覆盖 `beforeClose` 返回 `false` 时栈、焦点与全部滚动快照不变；
   允许关闭后才正常出栈并触发 `onClose`。

## 与自动化契约的关系

`../task_support/contracts.mjs` 在 jsdom 中用真实组件覆盖 stack / focus / scroll /
lifecycle 四组（顶层输入、反向 Tab、非顶层删除、内容替换与同 id 快照隔离、
快照裁剪、取消关闭等）；本演示与本页自检负责 jsdom 无法提供的真实布局与滚轮行为。
