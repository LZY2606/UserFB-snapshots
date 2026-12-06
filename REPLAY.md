# 可重放步骤：多标签竞态、摘要重验、事务失败与阻塞取消

本手册配套「原生 IndexedDB 存储检查器」。所有步骤都在本机浏览器、同源演示库
`storage-inspector-demo` 上完成；Node 服务器（`server.js`）只提供静态页面，
**没有任何删除浏览器数据的接口**，前端代码中也没有 `fetch` / `XHR` / `sendBeacon`
调用（可用 `grep -R "fetch(" public/` 核对）。

- 检查器页面：<http://127.0.0.1:8765/>
- 写入标签页：<http://127.0.0.1:8765/writer.html>
- 三组真实实现断言：`npm run check`（入口 `node task_support/run-checks.mjs`）
- 真实 Chrome 自动化回放：`npm run replay:chrome`（见文末）

---

## 0. 启动与初始数据

```bash
# 在仓库根目录
npm start            # 等价于 node server.js，默认 127.0.0.1:8765
# 自定义端口：PORT=8800 npm start
```

打开检查器页面。首次打开若同源下不存在演示库，页面会**自动播种**；也可以随时点击
检查器的「**初始化 / 重置演示数据**」（或写入标签页的同名按钮）重置为固定种子。

种子数据（与 `materials/cases.json` 的抽象键对应）：

| 对象仓 | 键 | 值 |
| --- | --- | --- |
| `kv` | `a` | 字符串 `a:v1` |
| `kv` | `b` | 字符串 `b:v1` |
| `events` | `session:s1:e1` / `e2` / `e3` | `{sessionId:'s1', seq:1..3, ...}` |
| `events` | `session:s2:e1` / `e2` | `{sessionId:'s2', ...}` |
| `sessions` | `session:s1` / `session:s2` | 会话文档 |

初始库版本为 **v2**（v1 建 `events/sessions/kv`，v2 增加 `audit` 仓与
`events.by_session` 索引；升级由真实 `indexedDB.open(name, version)` 驱动）。

> 建议使用 Chrome/Edge 最新版（`indexedDB.databases()` 可用）。Firefox/Safari 下
> 库列表会退化为内置演示库，清除主流程不受影响。

### 协议不变量（每个场景都在验证这些）

1. 生成预览时冻结：**数据库版本 + 精确键集合 + 每个值的 SHA-256 摘要**（计划号 `plan-*`）。
2. 点「确认」时新开连接重新读取，逐键比对摘要与版本；任一不符 → 停止，不删除。
3. 删除执行器只遍历计划里的冻结键，**绝不重新执行键条件**；预览后新增、不在计划中的键
   （即使同样匹配条件）原样保留。
4. 所有删除在**同一个 `readwrite` 事务**内排队；事务 abort/error 时 IndexedDB 原子回滚。
5. `blocked` 时展示由同源标签心跳登记推断的阻塞来源；「取消等待」只取消界面等待，
   不报告成功；请求迟到的完成只进入日志。

---

## 场景 N（normal）：只删计划键，预览后新增的同条件键存活

对应 `materials/cases.json` 的 `normal`（`planned_keys=["a"]`, `later_added="b"`,
`condition="all"`），并加强为前缀条件竞态。

1. 打开检查器（标签 A），确认步骤 1 库选 `storage-inspector-demo ★演示库`、
   步骤 2 对象仓选 **`events`**。
2. 步骤 3 条件类型选「**键前缀（如 session:s1:）**」，前缀保持 `session:s1:`。
3. 点击「**生成清除预览（冻结计划）**」。
   - 预期：计划卡片显示 `预览时版本 v2`、键数 **3**，表格含
     `session:s1:e1`、`session:s1:e2`、`session:s1:e3` 及各自摘要。
4. 点击检查器顶部「**打开第二个写入标签**」（或手动开 `/writer.html`，标签 B）。
5. 在标签 B 点击「**＋ 新增 S1 迟到键 `session:s1:late`**」。
   - 该键的键名**同样匹配** `session:s1:` 前缀，但它是预览之后才写入的，不在计划中。
   - 标签 B 日志出现 `写入 events / session:s1:late`；检查器右侧「同源标签与连接」
     出现写入标签。
6. 回到检查器，点击「**确认：重新读取比对并删除冻结键**」（不要重新生成预览）。
   - 预期结果面板状态为绿色 `committed`：
     - 「已删除冻结键 `session:s1:e1/e2/e3`」；
     - 「计划外键保持原样」列表包含 **`session:s1:late`**、`session:s2:e1`、`session:s2:e2`**；
     - 日志含 `单事务提交成功`。
7. （可选）在 DevTools Console 核对最终键集合：

```js
await new Promise((res) => {
  const r = indexedDB.open('storage-inspector-demo');
  r.onsuccess = () => {
    const tx = r.result.transaction('events', 'readonly');
    const q = tx.objectStore('events').getAllKeys();
    q.onsuccess = () => console.log(q.result); // ["session:s1:late","session:s2:e1","session:s2:e2"]
    q.onsuccess = () => res(q.result);
  };
});
```

**判定**：三个计划键消失；`session:s1:late`（同条件新键）与 S2 键全部保留。
Node 侧等价断言在 `test/checks.mjs` 的 `normal` 组（14 条断言，含前缀加强用例）。

---

## 场景 C（counterexample）：待删值变化 → 停下要求重新预览，a 不删

对应 `counterexample`（`planned_hash="a:v1"`, `current_hash="a:v2"`）。

1. 检查器步骤 2 对象仓改选 **`kv`**；步骤 3 条件类型选「**精确键列表**」，
   输入框填 `a`。
2. 点击「生成清除预览」。
   - 预期：计划 1 个键 `a`，值预览 `a:v1`，摘要等于 `SHA-256(规范化("a:v1"))`。
3. 到写入标签 B，点击「**修改 `kv.a`：`a:v1 → a:v2`**」。
4. 回检查器点击「确认」。
   - 预期：结果面板变为黄色 `stale`，标题「校验未通过，已停止 —— 没有删除任何键」，
     原因列出：
     `键 a 的值已变化：a:v1 → a:v2；摘要 … → …`；
   - 计划状态徽标变为「计划已失效 · 需重新预览」，主确认按钮禁用；
   - 日志含 `重验拦截 … 摘要不符/缺失键 1 个；未执行删除`。
5. DevTools 核对 `kv.a` 仍是字符串 `a:v2`（未被删除）。
6. 点击面板内「**基于当前数据重新生成预览**」（或卡片上的「重新生成预览」）：
   - 新计划记录的是 `a:v2` 的新摘要；再次点「确认」→ 绿色 `committed`，`kv.a` 被删。

**判定**：第一次确认零删除；重新预览后才按新计划清除。Node 侧 `counterexample` 组
（16 条断言）还覆盖了**版本升级拦截**与**计划键消失（missing）**两个分支。

---

## 场景 C2：数据库升级使版本变化 → 旧预览作废（含真实 blocked）

1. 检查器选仓 `kv`、条件「全部键」，生成预览（记录 `v2` 与 `a,b`）。
2. 在写入标签 B 的「3. 持有连接」区勾选「**持有演示库连接**」，策略保持
   「保持阻塞，显示放行按钮（推荐用于阻塞回放）」，等待状态显示 `持有中：… v2`。
3. 回检查器步骤 5 点击「**升级演示库版本**」。
   - 检查器发起 `indexedDB.open(..., v3)`。因为写入标签持有连接且不自动关闭，
     请求进入 `blocked`，检查器出现橙色阻塞面板：
     - 操作说明 `升级数据库 storage-inspector-demo 到 v3 —— blocked`；
     - 「阻塞来源」列出**写入标签**（`role-writer`、标签号 `#xxxxxxxx`、
       连接用途 `writer-hold`、版本 v2、仓列表、心跳年龄）；
     - 面板底部注明来源是心跳登记推断。
4. 点击「**取消等待（不声称已清除）**」：
   - 面板变为「已取消等待」，日志记录取消；界面不出现任何成功/已清除结论。
5. 到写入标签 B：它会收到 `versionchange` 并显示黄色横幅
   「检查器标签正在请求升级到 v3，本标签持有的连接正在阻塞它」，
   点击横幅中的「**关闭连接并放行**」（或取消勾选持有开关）。
6. 回检查器日志：被取消的后台升级请求随后完成，出现
   `注意：你此前已取消等待，但该后台升级请求最终成功（后台事件记录…）`；
   库列表刷新为 v3；若检查器仍持有旧预览连接，它会先收到 `versionchange`
   （默认策略自动关闭放行）并把旧计划标记为失效；写入标签也会广播 `upgrade-done`。

**判定**：升级在版本不一致时不会被旧计划用于删除；阻塞来源可见、等待可取消、
取消不假报成功。

> 想观察「检查器是阻塞方」的对称情形：把检查器步骤 5 的策略切到
> 「保持阻塞，显示放行按钮（演练）」，在检查器生成预览后，到写入标签点
> 「升级演示库版本」；写入标签的阻塞面板会列出检查器标签及其
> `inspector-preview` 连接，同样可取消、可放行。

---

## 场景 R（recovery）：单事务失败 → a、b 全部回滚保留

对应 `recovery`（`delete_keys=["a","b"]`, `fail_on="b"`）。

1. 先在写入标签点「**初始化 / 重置演示数据**」，确保 `kv` 为 `a:v1`、`b:v1`。
2. 检查器选库 `storage-inspector-demo`、仓 `kv`、条件「精确键列表」，
   输入 `a,b`，点「生成清除预览」。
   - 预期计划键数 **2**，顺序 `a`、`b`。
3. 勾选计划卡片下方的「**故障注入**」，在「在哪个计划键处注入失败」下拉中
   选择第 2 项 **`2. b`**（默认就是最后一个键）。
4. 点击「**确认：重新读取比对并删除冻结键**」。
   - 重验通过后，执行器在同一事务内排队 `delete(a)`、`delete(b)`，
     到达 `b` 时调用 `tx.abort()`；结果面板变为红色 `failed`：
     - `错误：AbortError …（本次为故障注入触发的 abort…）`；
     - 回滚后核验：「全部 2 个计划键仍在，且值摘要与预览完全一致 ✓」；
     - 逐键列出 `保留 a 摘要一致 ✓`、`保留 b 摘要一致 ✓`。
   - 日志含 `故障注入：在键 b 处调用 tx.abort()` 与
     `事务回滚：… 计划键仍全部保留（2/2）`。
5. DevTools 核对：

```js
const db = await new Promise(r => { const q = indexedDB.open('storage-inspector-demo');
  q.onsuccess = () => r(q.result); });
const tx = db.transaction('kv', 'readonly');
const all = await new Promise(r => { const q = tx.objectStore('kv').getAll(); q.onsuccess = () => r(q.result); });
const keys = await new Promise(r => { const q = tx.objectStore('kv').getAllKeys(); q.onsuccess = () => r(q.result); });
console.log(keys, all); // ["a","b"] ["a:v1","b:v1"]
```

6. 取消「故障注入」勾选，点击失败面板里的「**重新校验并清除（重试同一冻结计划）**」
   （或卡片上的 `#btn-retry-delete`）：
   - 会再次重读比对（回滚后摘要仍一致，闸门通过），同一事务删除 `a,b`；
   - 面板转绿色 `committed`，`kv` 仓为空。

**判定**：故障注入模拟事务提交前中止，证明 IndexedDB 事务原子性——
排队过的 `a` 删除随 `b` 的中止一起回滚，无半删；关闭注入后同一冻结计划可安全重试。
Node 侧 `recovery` 组（11 条断言）用带 journal/回滚语义的内存 IDB 垫片执行
**同一份** `deletePlanInTransaction` 实现验证该行为。

---

## 场景 E：删除整个数据库被阻塞 → 来源、取消、放行后的后台事实

1. 确保写入标签 B 已勾选「持有演示库连接」且策略为「保持阻塞」（若上一场景已放行，
   重新勾选一次）。
2. 检查器步骤 5 点击红色「**删除整个演示数据库**」。
   - 出现阻塞面板，操作说明为 `删除数据库 storage-inspector-demo —— blocked`；
   - 来源区列出写入标签的 `writer-hold` 连接（每秒刷新心跳年龄）。
3. 点「**取消等待**」→ 面板显示「已取消等待」；检查器**不会**弹出「数据库已删除」，
   结果区也不会出现清除成功。
4. 在写入标签横幅点「关闭连接并放行」（或取消持有勾选）。
5. 检查器日志随后记录后台 `deleteDatabase` 成功与那条「你此前已取消等待，
   但该后台删除请求最终成功…」的诚实提示；右侧库列表刷新后演示库标记为
   「尚未创建，请先初始化」。
6. 重新点任一页面的「初始化 / 重置演示数据」即可恢复环境。

---

## 自动化回放（真实 Chrome，零依赖 CDP 脚本）

```bash
npm run replay:chrome
# 或指定浏览器/端口
CHROME_PATH="/Applications/Google Chrome.app/Contents/MacOS/Google Chrome" \
  REPLAY_PORT=8791 CDP_PORT=9222 npm run replay:chrome
# 已自行启动 npm start 时：
BASE_URL=http://127.0.0.1:8765 npm run replay:chrome
```

`scripts/replay-cdp.mjs` 使用 Node 内置 WebSocket 直连 Chrome DevTools Protocol，
自动完成场景 0/N/C/R/B/U：真实点击、真实多标签（两个 CDP target）、
直接用页面内 IndexedDB 读取做最终断言，并通过 `Network` 域核对
**所有页面请求均为同源静态 GET**（无任何 POST/DELETE、无 `/api/delete` 之类请求、
两页无未捕获异常）。成功结束打印 `REPLAY_CHROME_OK`，任一断言失败退出码为 1。

> 环境限制：该脚本需要 Node ≥ 22（内置 `WebSocket`）与本机 Chrome/Chromium，
> 且需要允许回环端口绑定。若运行在禁止 `listen` 的受限沙箱中会报
> `listen EPERM`（服务器/CDP 端口都无法绑定）——请在普通终端运行，
> 或在沙箱设置中允许 `sandbox.network.allowLocalBinding`；此时请使用上面的手工步骤。

### 自动化核心断言（不需要浏览器）

```bash
npm run check          # = node task_support/run-checks.mjs
npm run check:inputs   # 材料完整性（manifest 哈希校验）
```

`test/checks.mjs` 导出 `checks` 数组，固定三组：

| 组 | 对应 cases.json | 调用的真实实现 | 关键断言 |
| --- | --- | --- | --- |
| `normal` | normal | `createPlan` / `revalidatePlan` / `deletePlanInTransaction` | 计划仅 `[a]`；新增 `b` 后只删 `a`；前缀同条件新键 `session:s1:late` 存活 |
| `counterexample` | counterexample | 同上 + `digestValue` | `a:v1→a:v2` 重验失败且不删；版本 1→2 拦截；键 missing 拦截 |
| `recovery` | recovery | `deletePlanInTransaction`（`injectAbortAtKeyId=b`） | 事务 abort 后 `[a,b]` 与原值全保留；关闭注入重试成功 |

`test/fake-idb.mjs` 实现了与真实 IDB 一致的事务 journal/原子提交/回滚与游标语义，
因此检查执行的是 `public/core.js` 中浏览器实际使用的同一套计划与删除代码，
而非另写的简化逻辑。

---

## 文件清单

```
server.js                 Node 零依赖静态服务器（仅 GET/HEAD 静态资源 + /healthz；其余方法 405）
package.json              启动与检查脚本
public/
  index.html              检查器页面（步骤 0–5 + 日志 + 标签/连接面板）
  writer.html             第二个写入标签（播种/制造变化/持有连接/升级删库）
  styles.css              样式
  core.js                 同构核心：规范化 SHA-256 摘要、条件匹配、计划冻结、重验、单事务删除
  peer.js                 同源标签心跳登记（localStorage）+ BroadcastChannel + 阻塞来源推断
  demo.js                 演示库 v1/v2 迁移、固定种子、计数
  ui.js                   DOM/日志/toast/busy 工具
  inspector.js            检查器状态机与全部交互
  writer.js               写入标签交互与阻塞 UI
test/
  checks.mjs              三组规定检查（normal/counterexample/recovery）
  fake-idb.mjs            事务语义保真的内存 IDB 垫片
scripts/
  replay-cdp.mjs          真实 Chrome 多标签端到端回放
REPLAY.md                 本手册
```

## 安全边界自查

- 服务器路由只有静态文件、`/healthz` 与白名单文档；`POST/PUT/DELETE` 一律 405，
  响应文案明确说明后端无删除接口；含目录穿越防护与安全响应头（CSP `script-src 'self'`）。
- 浏览器端唯一的数据写入口是原生 `IndexedDB` 事务；清除范围由内存中冻结的
  `plan.items` 决定，计划不持久化、不被条件重新求值。
- 阻塞来源是**协作式登记推断**（页面文案明确说明 IDB `blocked` 不携带阻塞者身份），
  不伪造浏览器原生信息；取消等待不产生任何「已清除」结论。
