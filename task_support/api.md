index.js 的原导出函数新增 createSession(expr, {maxRepetitions:25,maxEvidence:32})。会话有 snapshot()、step(positiveInteger)，返回 {done:boolean,safe:boolean|null,evidence:Array}；未完成 safe 为 null。证据包含 kind（depth 或 repetitions）、path 和 ancestorPath，完成 safe 当且仅当无超限，重复祖先深度超过1属于风险。非法 step 抛 RangeError。
固定探针位于 fixed_probe.mjs。
无法解析的语法在 createSession 时抛 SyntaxError，以区别于 step 参数的 RangeError。
