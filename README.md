# 浏览器存储检查器的清除计划重验

原生 IndexedDB 存储检查器：Node.js 只提供本地静态页面，所有数据库读取与删除都在浏览器内
用原生 IndexedDB API 完成。核心“预览 → 重验 → 单事务删除”引擎（`src/`）同时被浏览器页面
和 Node 测试复用，Node 侧通过标准实现 `fake-indexeddb` 注入同一接口，业务代码零分叉。

## 目录结构

- `src/hash.mjs`：值的 SHA-256 摘要（权威校验）与同步指纹（事务内最后一道校验）、键编码。
- `src/keys.mjs`：符合 IndexedDB 规范的键序比较与键条件匹配（all / 精确键 / 范围）。
- `src/plan.mjs`：核心引擎——`buildPlan` 预览、`verifyPlan` 重验、`executePlan` 单事务删除、
  `confirmPlan` 一体化确认，以及带阻塞来源回调与可取消等待的 `deleteDatabase` / `openWithUpgrade`。
- `server.mjs`：只读静态服务器（GET/HEAD），非只读方法一律 405，无任何删除浏览器数据的接口。
- `web/`：检查器主页 `index.html` + `app.js`，第二个写入标签 `writer.html` + `writer.js`，样式 `styles.css`。
- `test/checks.mjs`：`normal` / `counterexample` / `recovery` 三组检查（任务要求的入口）。
- `test/server.test.mjs`：后端只读性、静态服务、目录穿越防护（无端口单测）。
- `docs/REPLAY.md`：多标签竞态、阻塞、事务失败的可重放步骤。

## 启动与浏览器操作

```bash
npm install        # 仅安装 Node 测试用的 fake-indexeddb，浏览器运行不需要它
npm start          # http://127.0.0.1:8080/web/index.html （PORT 可换端口）
```

1. 打开检查器页面，点“初始化 / 重置演示库”，得到同源演示库 `offline-demo`（仓 sessions/logs，种子键 a、c）。
2. 选库、对象仓与键条件（全部 / 精确键 / 范围），点“生成清除预览”——快照数据库版本、精确键集合与每个值的摘要。
3. 点“打开第二个写入标签”，在其中持有连接并写入新键或修改 a，制造多标签变化。
4. 回到检查器直接“确认清除”：先重验版本与值摘要，通过才在**同一个读写事务**内删除；
   版本升级、值变化、键缺失都会停下要求重新预览；计划外的新增键保持原样，绝不重跑条件扩大删除。
5. “请求升级版本 / 删除整个数据库”在另一标签持有连接时会显示阻塞来源并可取消等待，不会假报已清除。

完整可重放步骤（含控制台故障注入复现事务回滚）见 `docs/REPLAY.md`。

## 测试

```bash
node task_support/check-inputs.mjs   # 材料完整性
npm test                             # node task_support/run-checks.mjs，三组真实检查
```

检查覆盖：normal（计划外新增键保留、范围条件、阻塞取消、后端只读）、
counterexample（值变化 / 版本升级 / 键缺失均拒绝且不删数据）、
recovery（单事务故障注入回滚、重验后竞态写入拦截、无半删结果）。

## 设计要点对照需求

- 预览记录版本与精确键集合；确认只核对计划键的摘要，**不重新执行键条件**，故新增键永不被扩大删除。
- 删除在单对象仓的单个 readwrite 事务内完成，失败/主动 abort 整体回滚。
- 重验后到事务前的竞态由事务内同步指纹兜底，不一致即中止事务。
- 升级/删库被其它标签阻塞时通过 `onblocked` + 标签心跳显示来源，等待可取消，取消明确报错而非成功。
- 前端不向后端发删除请求：服务器无写接口，删除全部发生在浏览器同源页面内。
