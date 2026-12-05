# 发布示例（alertify.flow）

- `publish-wizard.js` — 向导配置工厂 `createPublishConfig(state)`，UMD 模块：
  浏览器中挂到 `window.PublishWizard`，Node 中可 `require`。路由：
  `target(prompt) → name(prompt) → overwrite(confirm，仅名称已存在时) → publish(confirm) → 完成`。
  切换 `state.existing[target]`（页面上的复选框）即可在「新建名称」与「覆盖确认」分支间切换。
- `publish.html` — 浏览器演示页。先在仓库根目录执行 `node examples/build-bundle.cjs`
  生成 `../dist/alertify.js`，然后用浏览器打开本文件（或起一个静态服务器）。
- `publish-demo.cjs` — 无需浏览器的离线演示：通过 `task_support/host.cjs` 的 jsdom
  求值真实源码闭包，用真实按钮脚本化两个分支与「上一步」返回修改：

  ```bash
  node examples/publish-demo.cjs
  ```

- `build-bundle.cjs` — 按 `task_support/host.cjs` 相同的文件顺序把 `src/js/*.js`
  （含 `src/js/flow.js`）拼接为 `dist/alertify.js`。
