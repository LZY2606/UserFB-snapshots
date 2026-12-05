Node 20+，无需 npm install。loader 仅解析上游无扩展名 ESM 和版本 JSON，不改写生产逻辑。
baseline: node --no-warnings --experimental-loader ./task_support/loader.mjs task_support/baseline.mjs
target: node task_support/run-target.mjs
新增 tests/constraint-group.test.mjs 默认导出至少 6 个 {name, async run(check)} 对象；每例实际调用 check(actual, expected) 至少 3 次，check 使用 node:assert/strict.deepStrictEqual。用 DOM 辅助文件创建真实节点和固定几何，可额外使用原生断言。浏览器示例需要另建。
