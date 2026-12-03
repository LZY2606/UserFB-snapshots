使用 Node >=22，无需 npm install。node task_support/baseline.mjs 验证现有缓冲渲染；node app/server.mjs 提供当前报表路由。
stream.test.mjs 导出 default async function run(caseOf)。逐一 await caseOf(name, async ({equal,deepEqual,ok,notEqual,throws,rejects})=>{...})，name 为 relative_nested、frames、syntax、pull_order、prefix_error、cancel_load、concurrent、http，各组至少调用一次提供的断言函数。node task_support/verify.mjs 拒绝缺文件、空导出、漏组和空组。
当前没有 renderStream、includeStream 或 report-stream.ejs；这份基线不代表流式需求已经实现。旧report.ejs保留作缓冲示例，流视图另加，不需要安装EJS的开发工具链。
