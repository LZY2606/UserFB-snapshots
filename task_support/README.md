回归接口：contracts.mjs 默认导出 async ({assert, check}) => {...}。assert 是计数的 node:assert/strict，check(condition,message) 同 assert.ok。运行 node --import ./task_support/loader.mjs ./task_support/run-contracts.mjs。必须实际执行断言；缺文件、空文件、无函数、无断言或全部跳过均失败。此目录仅提供运行支架，不实现新增功能。

需要真实DOM时，可让测试函数用Node子进程运行 node task_support/browser.mjs <本地测试HTML> <成功标记>，再断言收据中的页面结果；页面标记格式为“成功标记:实际断言数”。宿主需安装Chromium或Chrome，CHROME_BIN可指定可执行文件，浏览器不随seed提供。该辅助脚本不实现题目目标。基础生产基线仍只证明baseline.mjs中实际执行的范围，不等于完整浏览器场景已通过。
