JSON Schema 表单组件工作区。src/core.js 是生产入口。

运行环境：Node 22 或以上。运行依赖和 CSS 转换工具已在 node_modules 中提供，无需下载。
生成样式模块：node task_support/css.cjs（使用与上游 build/CssToJson.js 相同的转换）。
现有行为检查：node --loader ./task_support/loader.mjs task_support/baseline.mjs。
后续测试入口：node task_support/target.cjs；测试文件尚未提供。
loader 仅补全上游少数无扩展名的本地模块导入，不改源码。
DOM 环境见 task_support/dom.mjs，固定 Happy DOM 不提供真实浏览器布局和原生输入法。
依赖版本、来源和许可证见 task_support/dependencies.json。
