# MenuSim · 桌面菜单状态双面同步模拟器

一个本地运行的**双面模拟器**，验证“网页文档界面把菜单状态同步到原生菜单”这条链路在
丢包、乱序、打开期间删除、切换文档等故障下的正确性：

- **浏览器标签 A — 文档界面**（[`web/document.html`](web/document.html)）：权威菜单模型，
  持有每个文档的版本化菜单树（稳定动作 ID、标签、父项、顺序、勾选组、可用状态），
  生成带基准版本的增量包，并对所有点击按文档**当前状态**做最终复验。
- **浏览器标签 B — 原生菜单**（[`web/menu.html`](web/menu.html)）：macOS 风格菜单，
  运行同步状态机 [`web/assets/menu-sync.js`](web/assets/menu-sync.js)：基准缺口→请求快照、
  按稳定 ID 绑定动作、打开期间冻结结构、可用状态实时更新、单选组原子提交。
- **Go 服务 — 中间中继**（[`main.go`](main.go) + [`internal/`](internal/)）：标准库实现的
  HTTP + SSE 服务与[可控乱序释放队列](internal/relay/queue.go)，支持挂起 / 逐包放行 /
  丢弃（断包）/ 按序·逆序·随机乱序放行；另附故障控制台
  [`web/control.html`](web/control.html)、一键剧本与点击注入器。

全部使用语言标准库与浏览器原生 API（ES Modules / EventSource / fetch），
**无第三方依赖、不接在线服务、数据不出本机**。

## 启动

需要 Go 1.23+（开发环境为 Go 1.26）；运行检查需要 Node 18+（开发环境 Node 26）。

```bash
go run .
# 或 make run / make build && ./bin/menusim
```

启动后打开：

| 页面 | 地址 |
| --- | --- |
| 导航入口 | http://127.0.0.1:8787/ |
| 文档界面 | http://127.0.0.1:8787/document.html |
| 原生菜单 | http://127.0.0.1:8787/menu.html |
| 故障控制台 | http://127.0.0.1:8787/control.html |

建议三个标签都打开；控制台顶部 presence 圆点变绿即三侧 SSE 就绪。
详细手动操作流程（断包、重排、打开期间删除、切文档迟到点击、单选原子性）见
[`docs/flows.md`](docs/flows.md)。控制台的五个“运行剧本”按钮可一键自动复现并断言。

> 若在禁止绑定本地端口的沙箱中运行 `go run .` 会得到 `listen tcp ... operation not
> permitted`；在普通终端运行即可，或在沙箱设置中允许 `network.localBinding`。
> 本仓库的 `go test` 与 `node test/scenario-sim.mjs` 不需要端口绑定。

## 任务检查入口（契约）

```bash
node task_support/check-inputs.mjs   # materials 输入完整性
node task_support/run-checks.mjs     # 规定检查：test/checks.mjs 的三组真实实现断言
```

[`test/checks.mjs`](test/checks.mjs) 导出 `checks` 数组，恰好包含
`normal` / `counterexample` / `recovery` 三组（与 [`materials/cases.json`](materials/cases.json)
一一对应），每组通过 `c.equal` / `c.ok` 调用浏览器页面实际使用的同一份实现：

- **normal**（`current=5, delta_base=3, delta_next=4`）：基准不匹配的增量**不应用**、
  发出 `snapshot-request`；快照恢复后链式 delta 正常；含 60 轮随机乱序/合法改组属性测试。
- **counterexample**（`opened_items=[a,b], new_order=[b,a], click_original_index=0`）：
  点击原始第 0 行仍绑定稳定 ID `a` 而不是重排后下标 0 的 `b`；并验证打开冻结与
  可用性实时覆盖。
- **recovery**（`source_document=d1, active_document=d2, click="old:d1/save"`）：
  `validateClickState` 与真实 DocumentModel 双重验证旧点击 `doc_mismatch` 被拒、
  d2 保存计数为 0；覆盖 `session_stale` / `action_removed` / `action_disabled`
  与事务 ops 回归。

最近一次本地运行结果：`APPLICATION_CHECKS_OK`（381 + 25 + 45 条断言）。

## 关键规则如何落地

| 要求 | 实现位置 | 机制 |
| --- | --- | --- |
| 结构包带基准版本，漏包/乱序不硬套、请求快照 | [`web/assets/menu-sync.js`](web/assets/menu-sync.js) `applyDelta`；Go 孪生 [`internal/sync/consumer.go`](internal/sync/consumer.go) | `baseVersion !== appliedVersion` → 拒绝应用 + 合并发送 `snapshot-request`；快照整体替换并清等待态 |
| 动作绑定不按下标 | `menu-sync.js` `clickAction`、[`web/menu.js`](web/menu.js) 事件委托 `data-action-id`；Go `Consumer.Click` | 渲染行携带稳定 ID，点击只在当前渲染树的 `Map<id,Item>` 中查找；检查用反例锁定 |
| 打开时冻结结构直到关闭 | `menu-sync.js` `open/close/renderRows` | 打开时深拷贝冻结树；渲染优先冻结副本，对账树继续推进；关闭后回到最新树 |
| 可用状态实时变化 | `applyAvailability` + `Overrides` 覆盖层 | availability 补丁不推进结构版本，对冻结/最新渲染都即时生效 |
| 过期点击被文档当前状态再次拒绝 | [`web/assets/document-model.js`](web/assets/document-model.js) `validateClickState/handleClick`；[`internal/docgate/gate.go`](internal/docgate/gate.go) | 依次校验 docId→会话 openId→ID 存在→enabled，返回稳定 reason 码 |
| 单选组任何已发布版本恰好一个勾选；批量改组无两个勾选瞬间 | `validateTree` + `transact` 草稿校验 + 单一提交点；消费者同样先建草稿校验再原子提交 | 一个事务的两个勾选位在同一 delta 的 ops 中；JS 单线程 + 提交点交换 Map，渲染无中间态；Go/JS 测试与剧本含朴素逐条对照 |
| 切文档后旧菜单迟到点击不作用新文档 | 文档切换清空 `menuSession` 并发新文档快照；菜单收到异文档快照自动关旧会话；点击帧带 docId/openId | 文档闸门 `doc_mismatch` 优先于一切；`session_stale` 兜底；剧本断言计数 |
| 可人为乱序释放增量包 | [`internal/relay/queue.go`](internal/relay/queue.go) + [`internal/server/server.go`](internal/server/server.go) REST/ SSE；[`web/control.js`](web/control.js) | auto/hold 开关、逐包 release/drop、release-all(arrival/reverse/shuffle)、队列 SSE 实时刷新 |

## 目录结构

```
main.go                     Go 入口：embed web/、TCP/Unix 监听、优雅退出
go.mod                      仅标准库依赖
internal/
  protocol/frame.go         线协议类型与路由元数据
  relay/hub.go              SSE 订阅 fan-out + presence
  relay/queue.go            可控乱序/丢包队列（核心故障注入）
  server/server.go          HTTP 路由、SSE、/api/frame、队列 REST、会话重置
  sync/consumer.go          菜单侧状态机的 Go 参考实现（与 menu-sync.js 同语义）
  docgate/gate.go           文档侧点击复验闸门的 Go 参考实现
  *_test.go / scenario_test.go  队列、HTTP-SSE 接线、状态机、四流程场景测试
web/
  index.html                导航入口
  document.html / menu.html / control.html
  assets/
    menu-sync.js            菜单同步状态机（浏览器 + Node 检查/e2e 共用，无 DOM）
    document-model.js       文档权威模型、版本事务、点击闸门（同上）
    actors.js               核心与帧传输的装配层（页面与 Node 演员共用）
    commands.js             control-cmd 分发与帧构造
    scenarios.js            五个剧本的步骤与断言（控制台与 Node 自动化共用）
    api.js                  浏览器 SSE/fetch/REST
    document.js/menu.js/control.js  三个页面的 DOM 接线与渲染
    styles.css              原生菜单质感 + 控制台样式
test/
  checks.mjs                任务契约检查（normal/counterexample/recovery）
  scenario-sim.mjs          进程内五剧本模拟（无需端口）
  e2e.mjs                   真实 Go 服务 + HTTP/SSE 全栈剧本
task_support/               任务提供的材料校验与检查入口（勿改）
materials/                  任务输入材料 cases.json / requirements.md / manifest.json
docs/flows.md               手动演示流程详档
Makefile / package.json     常用命令
```

## 其他验证命令

```bash
make checks     # node task_support/run-checks.mjs（规定入口）
make sim        # 5/5 剧本进程内通过
make e2e        # 构建真实 Go 服务并跑全栈剧本（需要本地端口绑定）
make test       # go test ./...（队列/接线/参考状态机/场景）
make jscheck    # 全部 JS 语法检查
make all        # 输入校验 + JS 语法 + 规定检查 + Go 测试 + 剧本模拟
```

`test/e2e.mjs` 也支持连接已运行的服务：`MENUSIM_URL=http://127.0.0.1:8787 node test/e2e.mjs`。

## 设计备注

- Go 中继把帧 payload 当不透明 JSON 原样转发，只解析路由/队列元数据；业务规则的
  真实实现位于浏览器两侧的 ES 模块，并被 `test/checks.mjs`、`test/scenario-sim.mjs`、
  `test/e2e.mjs` 直接复用；Go 侧 `internal/sync` 与 `internal/docgate` 是同语义参考
  模型，由 `go test` 钉住协议规则。
- 队列只对文档→菜单的 `delta/snapshot` 生效；`availability`、点击、会话事件、
  控制台命令均即时路由，保证“可用状态实时变化”和点击链路不被故障队列阻塞。
- 每次会话重置（控制台按钮或 `POST /api/session/reset`）清空队列与帧环，并向三个
  SSE 角色广播 `reset`，页面与 Node 演员各自回到初始种子状态。
