# 应用通知中心：聚合、动作回执与可撤销清除

Node.js 本地服务 + 原生浏览器（无框架、无第三方运行时依赖），事件由随包脚本产生，不接在线服务或账号。

## 启动

```bash
node src/server.mjs          # 监听 http://127.0.0.1:4173（PORT 环境变量可改）
```

浏览器打开 <http://127.0.0.1:4173/>。左侧是短暂提示（toast）与持久通知列表，右侧是时间/事件控制面板与动作计数。

> 本沙箱默认禁止本地端口绑定（`EPERM`）。若 `node src/server.mjs` 报 `Cannot bind 127.0.0.1:4173 (EPERM)`，请在用户设置中允许 `sandbox.network.allowLocalBinding: true`（无需重启），或在你自己的终端里运行上面的命令。测试 `node task_support/run-checks.mjs` 不需要绑定端口。

## 浏览器演示步骤（与 `test/browser-demo.mjs` 相同）

1. 启动服务并打开页面。
2. 右侧「发射批序号」填 `0`，点「发射该事件」；再填 `1` 发射。列表出现一个 `invoice-ready / doc-invoice` 聚合组，展开后每条成员显示自己的事件 id、来源脚本、版本、到期时间（`data-event-id` 可逐条定位）。
3. 点组头「清除本组（2 条）」——两条消失、「可撤销的清除批次」横幅出现。点横幅里的撤销按钮，两条恢复。若先把「清除确认延迟(ms)」设为如 `1500`，在等待回复期间用另一发射事件加入同组，会看到新成员不被清掉。
4. 点 `e1` 对应 toast 区的「关闭提示」：toast 消失，但列表里的持久通知仍**未**出现「已读」标记。点成员上的「已读」才会变已读。
5. 将「推进毫秒」设为 `600000` 点「推进时钟」：该组移入「历史说明」，显示「已过期」，成员上的动作按钮不可点；直接调 API 也返回 `blocked: expired`。
6. 重置后只发射第 4 号事件（`e5`，`export-failed`），或使用下面的 CLI 演示「回执丢失 → 重试」。

## 从随包脚本发射事件（CLI）

```bash
node scripts/emit-events.mjs             # 打印全部规格（JSON）
node scripts/emit-events.mjs --late      # 全部标记为迟到
node scripts/emit-events.mjs 3           # 只打印第 4 条
```

把输出的 `events` 数组 POST 到 `/api/ingest`：

```bash
node scripts/emit-events.mjs 0 | node -e '
  let s="";process.stdin.on("data",d=>s+=d).on("end",async()=>{
    const body=JSON.parse(s);
    const r=await fetch("http://127.0.0.1:4173/api/ingest",{method:"POST",
      headers:{"content-type":"application/json"},body:JSON.stringify(body)});
    console.log(await r.json());
  })'
```

界面里的「发射全部/该事件」也是通过服务端 `/api/script-events` 真正执行 `scripts/emit-events.mjs` 进程取得事件再走 `/api/ingest`，不是前端伪造。

## 动作回执：丢失回复与幂等重试

`POST /api/action` 的 `actionId` 是请求标识。带 `simulateLostReply: true` 时，服务端同步提交效果与回执后返回 HTTP 502（客户端看不到确认）；用**同一** `actionId` 和版本重试，服务端返回原回执且不再次执行。

可直接用页面开发者控制台演示（先发射第 4 号事件，即 `e5`）：

```js
const s = await __notifyCenter.getState().view;
const m = s.groups.flatMap(g => g.members).find(x => x.id === 'e5');
await __notifyCenter.performAction('e5', m.version, {actionId: 'ui-a1', simulateLostReply: true});
await __notifyCenter.performAction('e5', m.version, {actionId: 'ui-a1'});
// 计数器显示 ui-a1：执行 1 / 重放 1，事件只出现一条「动作已确认」
```

## 行为规约（实现位置）

| 要求 | 实现 |
| --- | --- |
| 同文档同原因 30 秒内聚合，保留原始事件身份 | `src/domain.js` `_findAggregateGroup` / `_attach`；成员 id 各自保留 |
| 已读/清除只作用于点击时可见成员 | 前端 `public/app.js` 点击时从 `seenIdsByGroup` 冻结 `eventIds` 发送；服务端 `seenRead/clear` 只处理给定 id |
| 等待回复时新到事件不被清除 | 清除同步提交，HTTP 回复可延迟（`replyDelayMs` 演示缝），新事件 id 不在冻结列表 |
| 展开逐条查看来源 | 每组列出成员，含 `source`、`createdAt`、`expiresAt`、`version` |
| 动作前校验版本与生效期 | `Ledger._resolveAction` 同步检查 `version` 与 `expiresAt`；过期仅留历史 |
| 回执丢失重试只返回原回执 | `performAction` 以 `actionId` 查 `receipt`；`simulateLostReply` |
| 短暂提示关闭 ≠ 持久通知已读 | 事件可有 `persistent`/`toast` 两个表面；`closeToast` 只置 `toastClosed` |
| 撤销清除只恢复当时清掉且未过期者 | 清除返回签名批次 token（含唯一 batchSeq）；`restoreClear` 只匹配同批次且跳过过期 |
| 可推进时钟 + 释放迟到事件 | `/api/clock`、`/api/late/release`，控制面板按钮与迟到队列计数 |

## 测试

```bash
node task_support/check-inputs.mjs   # 输入材料完整性
node task_support/run-checks.mjs     # 真实实现检查（normal/counterexample/recovery）
```

`test/checks.mjs` 直接调用 `src/server.mjs` 的请求处理器（浏览器用的同一代码路径），并用真实 `setTimeout` 模拟「客户端已冻结点击时快照、回复尚未到达、期间新事件到达」的时序。`clear` 批次带唯一序号，撤销只匹配同一序号且未过期的成员，即使两次清除发生在同一虚拟毫秒也不会串批次。

浏览器自动化脚本 `test/browser-demo.mjs` 需要 Playwright（未列入运行时依赖）：

```bash
npm i -D playwright && npx playwright install chromium
node test/browser-demo.mjs
```

它启动真实服务、打开真实页面、按上述步骤操作并断言可见 UI 状态与动作计数。

## 实现清单

- `src/domain.js` — 纯领域逻辑：聚合、版本、已读/清除/撤销、动作幂等回执、迟到队列、虚拟时钟指针。（无 I/O、无定时器，`now` 由调用方传入）
- `src/server.mjs` — 本地 HTTP 服务（`node:http`），静态文件 + JSON API；`createApp()` 可被测试直接驱动，`startServer()` 才绑定端口。
- `scripts/event-source.mjs` — 随包事件定义（8 条：聚合内/外、toast/persistent 双表面、失败导出等）。
- `scripts/emit-events.mjs` — 随包脚本 CLI，输出事件 JSON；界面通过服务端真实执行它。
- `public/` — 原生浏览器 UI（ES modules、无框架、无构建步骤）。
- `test/checks.mjs` — normal / counterexample / recovery 三组，共 91 条断言（直接调用请求处理器）。
- `test/browser-demo.mjs` — Playwright 真实页面演示（可选依赖）。
