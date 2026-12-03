# Console source workspace

这里保留 Eruda v2.4.1 的 Logger、Log、模板和它们实际使用的工具源码。生产文件保持原样，不包含完整 Eruda 工具栏。运行依赖已经在 node_modules 中，无需 npm install；package-lock.json 记录固定版本和公开下载源。已用 Node.js 26.0.0 执行基线。

`node task_support/run.mjs baseline` 调用原 Logger 和 Log，验证格式化、重复日志合并、组开合、实际视口挂卸、对象引用和控制台辅助函数。`task_support/host.mjs` 导出 `createConsole()`，返回 dom、logger、element、util 和 close，供扩展测试使用。这里的 jsdom 提供真实 DOM 与事件，但不做布局；host 明确固定尺寸和 offsetParent，SCSS 不编译，不能据此判断浏览器视觉效果。Node 的 eval 全局与浏览器 window 也不完全等价。

开发完成后运行 `node task_support/run.mjs target`。它加载新增的 `test/path-watch.mjs`，依次调用 registration、rewire、alias_cycle、notifications、ownership、legacy 六个导出函数，传入 `{check(condition,message)}`；函数可异步，每组至少一次实际断言。缺文件、漏组、空函数、断言失败或提前退出均失败。源码中目前没有新增观察功能或目标测试。

新增观察应接入 Logger、Log 和现有全局辅助函数/生命周期；停止、刷新、历史展开控件属于日志本身。请在实现后补充具体操作、临时描述符变化及支持限制。

上游许可证为 MIT，见 LICENSE。node_modules 中各运行包保留自身许可；saxes 与 luna-object-viewer npm 包未附的正文按其公开固定源码补齐，其余代码未裁改。
