# 浏览器存储检查器：测试会话清除计划的冻结与重验

原生浏览器 IndexedDB 存储检查器，Node.js 标准库提供本地静态页面（零运行时依赖）。
它只管理本应用自有的同源演示库 `storage-inspector-demo`；清除采用
「**生成预览时冻结数据库版本 + 精确键集合 + 值摘要 → 确认时重读比对 →
同一对象仓单个事务精确删除**」协议，确保只清掉计划内的测试会话数据，
不误删第二个标签在预览之后新增的记录。

实现语言：Node.js + JavaScript（ESM）。采用语言标准库和浏览器原生 API，
不接在线服务或账号，前端不通过请求后端删除任何浏览器数据。

## 启动

```bash
npm start            # node server.js，默认 http://127.0.0.1:8765
# 可选：PORT=8800 HOST=127.0.0.1 npm start
```

- 检查器页面：<http://127.0.0.1:8765/>
- 第二个写入标签：<http://127.0.0.1:8765/writer.html>（检查器页也有按钮直接打开）
- 可重放步骤手册：<http://127.0.0.1:8765/REPLAY.md>（仓库根 `REPLAY.md`）
- 健康检查：<http://127.0.0.1:8765/healthz>

首次打开检查器会自动播种固定演示数据（`kv.a=a:v1`、`kv.b=b:v1`，
`events` 下 `session:s1:e1..e3`、`session:s2:e1..e2`，库版本 v2）；
也可随时点「初始化 / 重置演示数据」。

## 浏览器操作（主流程）

1. 检查器步骤 0：点「初始化 / 重置演示数据」；点「打开第二个写入标签」。
2. 步骤 1–3：选择库 `storage-inspector-demo`、对象仓（如 `events` 或 `kv`）、
   键条件（全部键 / 前缀 `session:s1:` / 测试会话 / 精确键 / 键范围）。
3. 点「生成清除预览」：页面记录当时数据库版本、精确键集合与每个值的
   SHA-256 摘要，并展示计划号。
4. 在写入标签制造变化：新增 `session:s1:late`（同前缀）、修改 `kv.a` 为 `a:v2`、
   删除键、持有连接阻塞、升级版本或删除数据库。
5. 回检查器点「确认」：
   - 版本或任一计划键摘要不符（含键消失）→ 停下并列出差异，要求重新预览，**不删除**；
   - 全部一致 → 在**同一个 readwrite 事务**内只删除计划中的精确键；
     预览后新增、不在计划中的键（即使匹配条件）保持原样；
   - 启用「故障注入」并选择失败键，可复现事务 abort 的原子回滚（a、b 均保留）。
6. 步骤 5 的「升级演示库版本 / 删除整个演示数据库」会在另一标签持有连接时
   显示 `blocked` 与心跳登记推断的阻塞来源，支持「取消等待」；取消绝不报告已清除，
   请求迟到完成只进后台日志。

多标签竞态与事务失败的逐击键、预期现象和 DevTools 核对脚本见 **[`REPLAY.md`](./REPLAY.md)**。
真实 Chrome 端到端回放：`npm run replay:chrome`（零依赖 CDP 脚本
`scripts/replay-cdp.mjs`，需要 Node ≥ 22 与本机 Chrome；受限沙箱禁止端口绑定时
请按 REPLAY.md 手工步骤操作）。

## 自动化检查

材料完整性检查：

```bash
node task_support/check-inputs.mjs   # INPUT_MATERIALS_OK
```

实现后的检查入口（执行 `test/checks.mjs` 导出的 `checks` 数组，
包含 `normal`、`counterexample`、`recovery` 三组，每组调用
`public/core.js` 的真实计划/重验/单事务删除实现并包含实际断言）：

```bash
npm run check                        # node task_support/run-checks.mjs
# 期望末尾输出 APPLICATION_CHECKS_OK
```

三组检查与 `materials/cases.json` 的抽象用例一一对应：

- `normal`：计划仅 `[a]`，预览后新增 `b`（以及同前缀的 `session:s1:late`），
  确认后只删计划键，新键保留；
- `counterexample`：`a:v1 → a:v2` 摘要不符即停止、`a` 不删；另覆盖版本升级与键消失；
- `recovery`：删除 `[a,b]` 时在 `b` 处注入事务中止，同仓事务回滚，`a、b` 均保留，
  关闭注入后同一计划可重试成功。

## 目录

```
server.js              Node 零依赖静态服务器（无任何数据删除 API；非 GET 方法 405）
public/
  index.html           检查器页面
  writer.html          第二个写入标签页面
  core.js              同构核心：摘要/条件/计划冻结/重验/单事务删除（浏览器与 Node 共用）
  peer.js              同源标签心跳登记与阻塞来源推断
  demo.js              演示库迁移与种子
  inspector.js / writer.js / ui.js / styles.css
test/checks.mjs        三组规定检查
test/fake-idb.mjs      事务语义保真的内存 IndexedDB 垫片
scripts/replay-cdp.mjs 真实 Chrome 多标签回放
REPLAY.md              可重放步骤手册
materials/             任务输入材料（只读，哈希校验）
task_support/          材料与检查运行器
```
