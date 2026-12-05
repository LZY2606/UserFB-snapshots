# 菜单主题示例：`DesignToken.setThemeParent`

这个示例直接使用新增的 `DesignToken.setThemeParent(target, provider)` API，
演示一个典型的 portal 场景：

- 主题面板 `#theme-panel` 里有一个菜单（`.menu`）和一组主题切换按钮；
- 点击“打开浮动属性编辑器”后，浮动编辑器 `#portal-editor` 在**物理 DOM** 中被
  移动到 `document.body` 下（portal，位置固定在视口右侧）；
- 但它的 DesignToken 主题继承来源被显式指定为打开它的面板：

  ```js
  DesignToken.setThemeParent(editor, panel);
  ```

- 因此面板切换字号（`--menu-size`）、派生标题字号
  （`--menu-title-size = 当前元素 base × 2`）和强调色（`--menu-accent`）时，
  编辑器及其后代立即读到新值；
- DesignToken 的属性反射仍然依据**真实 composed DOM 父链**决定是否写 CSS
  自定义属性：编辑器物理上位于 body（body 有自己的 14px/灰色主题），所以编辑器
  会把能覆盖 body 的 `--menu-size` / `--menu-title-size` / `--menu-accent`
  真实写到自己的 `style` 上；
- 编辑器内的 `#local-row` 可以设置/删除局部 `menu-size = 10` 覆盖，派生标题
  随之变为 20，删除后恢复继承值；
- “撤销面板来源”调用 `DesignToken.setThemeParent(editor, null)`，编辑器恢复
  按真实 DOM 继承 body 主题，之前为 portal 补写的内联自定义属性会被移除；
  “重新接回面板”再次设置显式来源。

页面底部的深色读数区会同时展示 `getValueFor` 的逻辑值和元素 `style` 上实际
写入的 CSS 变量，便于核对“逻辑继承”和“CSS 继承”两条链路都正确。

## 运行方式

示例消费任务自带编译器产出的 ESM（`packages/` 编译到 `.task-build/`）。

1. 先编译包（任意一个 harness 命令都会完成编译）：

   ```sh
   node task_support/run.mjs baseline
   # 或
   node task_support/run.mjs target
   ```

2. 在仓库根目录启动任意静态服务器（沙箱外、本机浏览器中运行）：

   ```sh
   python3 -m http.server 8000
   ```

3. 浏览器打开：

   ```text
   http://localhost:8000/examples/menu-theme/
   ```

`index.html` 中的 import map 把编译产物内部使用的裸说明符
`@microsoft/fast-element` 映射到 `.task-build/packages/fast-element/src/index.js`；
`menu-theme.js` 本身通过相对路径导入编译后的 DesignToken。

> 离线 Node DOM 测试（linkedom + 内置 TypeScript 编译器）在
> `task_support/portal.test.js` 中覆盖同一 API 的 inheritance / reflection /
> lifecycle 三组断言，运行 `node task_support/run.mjs target` 即可。
