日期范围组件工作区。生产入口是 js/Datepicker.js 与 js/DateRangePicker.js，样式源在 sass/。

运行环境：Node 22 或以上。运行依赖已在 node_modules 中提供，无需下载。

现有行为检查：TZ=America/New_York node task_support/baseline.mjs。
后续测试入口：node task_support/target.cjs；测试文件尚未提供。
DOM 环境见 task_support/dom.mjs，使用固定 happy-dom；它不提供浏览器布局和原生输入法。
具体依赖版本、来源、许可证和省略的纯类型依赖见 task_support/dependencies.json。
