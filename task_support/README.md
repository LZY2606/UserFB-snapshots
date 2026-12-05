回归接口：contracts.mjs 默认导出 async ({assert, check}) => {...}。assert 是计数的 node:assert/strict，check(condition,message) 同 assert.ok。运行 node --import ./task_support/loader.mjs ./task_support/run-contracts.mjs。必须实际执行断言；缺文件、空文件、无函数、无断言或全部跳过均失败。此目录仅提供运行支架，不实现新增功能。

contracts.mjs 既用无需真实手机的事件序列驱动 lib/bodyScrollLock.esm.js（假 DOM 内注入 touchstart/touchmove/touchend），也静态校验 demo/touch-demo.html，并在宿主存在 Chromium 时通过 browser.mjs 执行该演示页。演示页上的标记格式为“TOUCH_DEMO_OK:实际断言数”；Chromium 无法启动（例如宿主沙箱拒绝其 profile socket）时浏览器步骤会明确记录为跳过，页面级断言失败仍会使测试失败。

需要真实DOM时，可让测试函数用Node子进程运行 node task_support/browser.mjs <本地测试HTML> <成功标记>，再断言收据中的页面结果；宿主需安装Chromium或Chrome，CHROME_BIN可指定可执行文件，浏览器不随seed提供。该辅助脚本不实现题目目标。基础生产基线仍只证明baseline.mjs中实际执行的范围，不等于完整浏览器场景已通过。

修改 src/bodyScrollLock.js 后，用 node task_support/build-lib.mjs 重新生成 lib/ 的 ESM/UMD 构建。
