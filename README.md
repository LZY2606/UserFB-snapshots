# 桌面菜单镜像：增量更新与稳定动作绑定 · 双面模拟器

一个全本地运行的双面模拟器：

- **面 A · 文档界面**（网页左栏）：持有两个文档 `d1 草稿.md` / `d2 笔记.md` 的状态、动作注册表和菜单模型版本链，是菜单结构与点击裁决的**权威方**。
- **面 B · 原生菜单镜像**（网页右栏）：用浏览器 DOM 模拟原生菜单栏/下拉菜单，维护已提交结构树、版本号和「打开期间冻结」的菜单会话，按**稳定动作 ID** 绑定点击。
- **中间 · Go 桥接服务**（`main.go` + `internal/bridge`）：只做传输与脚本化闸门，不解释菜单语义。`down` 车道传文档→菜单的快照/增量/可用状态包，`up` 车道传菜单→文档的点击/快照请求；每条车道都可 `pass/hold`，队列里的包可以**按任意顺序释放、单独丢弃（模拟断包）、清空**，并通过 SSE 与事件日志记录真实转发顺序。

浏览器与 Node 检查共用同一套同构核心模块（`web/core/*.mjs`，无 DOM 依赖）；`test/checks.mjs` 会真实 `go build` 并启动 Go 服务，用 loopback HTTP 驱动整条链路。

## 1. 启动

前置：Go 1.22+（开发环境为 go1.26，仅用标准库，无第三方依赖）；Node 18+（开发环境为 Node 26，检查用到全局 `fetch`）；任意现代浏览器（ES Module + EventSource）。

```bash
# 在本仓库根目录
go run .
# 看到以下行即就绪：
# MENUBRIDGE_LISTENING http://127.0.0.1:8787
```

浏览器打开 **http://127.0.0.1:8787** ，应看到三栏：左侧文档界面、右侧原生菜单镜像、底部 Go 桥接控制台。顶栏右侧圆点为绿色表示 SSE 已连到 Go。

自定义端口 / 编译运行：

```bash
go run . -addr 127.0.0.1:9000
go build -o menubridge . && ./menubridge            # 默认 127.0.0.1:8787
```

> 若在受限沙箱里启动时报 `bind: operation not permitted`（EPERM），是沙箱禁止监听本地端口；可在设置中允许 `sandbox.network.allowLocalBinding`（即时生效），或直接在普通终端运行上面的命令。`node task_support/run-checks.mjs` 也需要 loopback 绑定权限来启动真实 Go 服务。

## 2. 自动化检查

```bash
node task_support/check-inputs.mjs    # 材料完整性（materials/ 哈希校验）
node task_support/run-checks.mjs      # 正式检查入口：构建并启动 Go，运行三组检查
go test ./...                         # Go 桥接队列/HTTP/SSE 单元测试（不监听端口）
```

`test/checks.mjs` 导出 `checks` 数组，恰好三组，与 `materials/cases.json` 一一对应，共 90+ 条断言：

| 组 | 材料输入 | 覆盖的真实实现 |
|---|---|---|
| `normal` | `current=5, delta_base=3, delta_next=4` → 不应用、请求快照 | `MenuMirror` 基准版本闸门、快照恢复；真实 Go 队列 hold/丢弃/乱序释放与转发顺序；单选组原子不变量（合法批次恰好一个勾选、双勾批次整包拒绝）；Go 嵌入静态资源与 `.mjs` MIME |
| `counterexample` | 打开 `[a,b]`，新顺序 `[b,a]`，点原下标 0 → 仍指向 `a` | `MenuMirror` 冻结会话、`resolveByArrayIndex` 反例对照、`clickRow` 稳定 ID 绑定；点击经真实 Go `up` 车道；`Workspace` 裁决只调用 `a` |
| `recovery` | `source=d1, active=d2, click=old:d1/save` → 拒绝、不保存 d2 | 真实 Go `up` 队列延迟释放旧点击；切文档后 `STALE_DOCUMENT`/`STALE_BINDING_EPOCH`；打开期间删除动作 → `ACTION_NOT_FOUND`；可用状态实时下发 + 过期点击 → `ACTION_DISABLED` |

## 3. 界面操作说明

- **文档栏**：顶部 `草稿.md(d1)` / `笔记.md(d2)` 切换活动文档（切换即令 `bindingEpoch+1` 并发布新文档完整快照）；中间是只读正文与实时状态芯片（dirty、换行、缩放、主题、撤销/选区/剪贴板、保存次数）；按钮区发布各类菜单事件；底部是文档侧点击裁决日志。
- **菜单镜像栏**：顶部是仿原生菜单栏（文件/编辑/视图/格式），点击打开下拉；每行显示标签、勾选符（`●/○` 单选、`✓` 勾选）、快捷键和灰色的稳定动作 ID（`#file.save` 等）。上下文条显示当前绑定文档、epoch、已提交结构版本；打开菜单时出现橙色「🔒 冻结于 vN」徽章。下方**绑定对照表**逐行给出「冻结行权威 ID」与「当前提交树同位置（下标法会取到的 ID）」，顺序变化时红色标出 `✗ 会误绑`。底部是菜单侧结构决策日志。
- **桥接控制台**：`down`/`up` 两条车道卡片，各有 `暂停 Hold / 直通 Pass / 按序全部释放 / 清空队列`；排队项逐条带 `释放`、`丢弃` 按钮与包摘要（kind、doc、base→next、actionId、id）；「最近处理」显示 released/dropped 状态；下方事件流按真实转发顺序滚动。右上「错误对照：按下标绑定」是**故意的错误实现开关**，用于复现反例；默认关闭（正确的稳定 ID 绑定）。
- 所有跨面流量都经过 Go：在页面里点菜单，点击会 `POST /api/ingest/up`，经 Go 广播（SSE）回到本页的文档侧裁决；文档侧发布的结构包走 `POST /api/ingest/down`。

## 4. 规定场景的浏览器演示流程

建议每个流程开始前：点控制台「重置桥接队列」，然后**刷新浏览器页面**（刷新会重建两侧状态并由 d1 重新发布 v1 快照）。

### 流程 A：模拟断包 + 重排 + 漏包恢复（对应 `normal`）

1. 刷新页面，确认右栏菜单栏出现「文件/编辑/视图/格式」，菜单上下文为 `d1 / epoch=1 / 提交结构版本 v1`。
2. 控制台 `down` 车道点 **暂停 Hold**（徽章变橙 `hold · 人为拦截`）。
3. 在左栏依次点：
   - **重排：交换前两个菜单项** → 生成 Δv2（`base=1 next=2`，交换 `file.new`/`file.open`）；
   - **原子批量改组单选组** → 生成 Δv3（`base=2 next=3`，zoom 组新增 `view.zoom.150` 并接管勾选）；
   - **打开期间删除动作「另存为」** → 生成 Δv4（`base=3 next=4`，删除 `file.saveas`）。
   三个包都挂在 `down` 队列里，摘要可见 `base=… next=…`。
4. 在队列中对 **Δv3** 点 **丢弃**（模拟断包）；对 **Δv4** 点 **释放**（乱序：它的 base=3，而菜单当前只有 v1）。
5. 右栏菜单日志出现红色 `[BASE_MISMATCH]`：`基准版本不符：包 base=3 / next=4，当前树 version=1……不应用 ops，请求完整快照`；同时菜单侧自动把快照请求发往 `up`（pass），文档侧应答的 **v4 完整快照**进入 `down` 队列（hold 下排队）。
6. 对仍在队列里的 **Δv2** 点 **释放**：镜像以 `base=1===version=1` 原子应用，推进到 v2（日志 `DELTA_APPLIED v1 -> v2`）。
7. 对排队的 **snapshot v4** 项点 **释放**（或把 `down` 切回 Pass 后点「按序全部释放」）：日志变绿 `[SNAPSHOT_APPLIED] 完整快照已应用 v4`；菜单栏/打开「文件」可见新顺序且「另存为」消失，打开「视图」可见 zoom 组恰有一个 `●`（150%）。事件流里转发顺序严格是 `snap v1 → Δv2 → Δv4 → snap v4`，Δv3 从未出现。

要点：**漏包（base>当前版本）与旧包/乱序（base<当前版本）走同一条规则——`base !== version` 整包拒绝并请求快照，绝不把 ops 硬套到当前树。**

### 流程 B：重排后点击仍指向原动作（对应 `counterexample`）

1. 刷新页面（回到 v1 顺序：文件菜单下 `新建… #file.new` 在第 0 行）。
2. 打开右栏 **文件** 菜单；下方绑定对照表第 0 行：冻结 ID `file.new`，当前树同位置 `file.new 一致`。
3. **保持菜单打开**，在左栏点 **重排：交换前两个菜单项**（down 为 Pass 即可）。右栏日志显示 `DELTA_APPLIED v1 -> v2`，但打开的下拉**仍是旧顺序**，第一行还是 `新建… #file.new`；对照表第 0 行变红：冻结 `file.new` vs 当前树同位置 `file.open ✗ 会误绑`。
4. 直接点下拉第一行 **新建…**（正确模式，错误对照开关保持关闭）。菜单关闭；右栏日志 `[CLICK_BOUND] 点击绑定稳定动作 file.new（rowIndex=0 仅诊断）`；左栏文档日志绿色 `[OK] 文档 d1 执行动作 file.new（新建…）`。**下标 0 没有被用来查树。**
5. 现在勾选控制台的 **错误对照：按下标绑定**，重复第 2–3 步（重新打开文件菜单→保持打开→再点一次左栏重排，使冻结顺序与提交顺序再次错位），然后点第一行「新建…」。右栏日志出现红色 `[BUGGY_INDEX_BIND]`：渲染位置 0 的稳定 ID 是 `file.new`，按下标查当前树得到 `file.open`，点击误携 `file.open`；左栏裁决的是 `file.open`。这正是材料里 `opened=[a,b]、new_order=[b,a]、click_index=0` 会误调 `b` 的反例。取消勾选即恢复正确绑定。

### 流程 C：切换活动文档后，旧菜单迟到点击被拒（对应 `recovery`）

1. 刷新页面；在控制台 `up` 车道点 **暂停 Hold**。
2. 确认左栏活动文档是 `草稿.md (d1)`（状态芯片显示「有未保存修改 · 保存可用」）。打开右栏 **文件** 菜单，点 **保存**（`#file.save`）。菜单关闭，页面 toast 提示点击已在 `up` 队列排队；`up` 队列出现 `click · d1 · action=file.save`。
3. 在左栏点 **笔记.md (d2)** 标签切换活动文档：epoch 变为 2，左栏发布 d2 的 v1 快照（down pass）；右栏上下文变为 `绑定文档 d2 / bindingEpoch=2 / v1`，旧 d1 菜单会话被作废（若菜单还开着会被自动关闭）。
4. 在 `up` 队列对那个 `d1/file.save` 点击点 **释放**。事件流新增 `up → click · d1 · action=file.save@frozen-v1`；左栏文档日志红色 `[STALE_DOCUMENT] 迟到点击来自文档 d1，当前活动文档是 d2；旧菜单点击不得作用到新文档`；`笔记.md` 的状态芯片仍是「已保存 0 次」、dirty=false——**d2 的保存处理器没有执行**。
5. （可选）把 `up` 切回 Pass，在 d2 下正常点一次保存：d2 初始 dirty=false，保存行是置灰的；可先用左栏「标记文档为已修改」恢复可用，再点保存，日志 `[OK] 文档 d2 执行动作 file.save`，保存次数变 1。

### 流程 D：菜单打开期间删除动作

1. 刷新页面；打开 **文件** 菜单，确认能看到 `另存为… #file.saveas`。
2. **菜单保持打开**，点左栏 **打开期间删除动作「另存为」**：文档侧同时注销该动作并发布删除 Δ（down Pass）。右栏日志 `DELTA_APPLIED`，提交树已无 `file.saveas`，但**打开的冻结下拉里「另存为…」依然存在**（对照表/下拉仍渲染冻结副本）。
3. 点击冻结菜单里的 **另存为…**：点击携带稳定 ID `file.saveas` 经 Go 回到文档侧；左栏日志红色 `[ACTION_NOT_FOUND] 文档 d1 当前没有动作 file.saveas（可能在菜单打开期间被删除）`。
4. 关闭菜单后再打开「文件」：该行已从结构中消失——冻结只保护打开中的视图，关闭后以提交树为准。

### 流程 E：打开期间可用状态实时变化 + 过期点击被再次拒绝

1. 刷新页面，打开 **文件** 菜单，「保存」为可用样式。
2. 点左栏 **保存 → 置为不可用**：文档状态转为干净并发出 `availability` 补丁；右栏打开中的「保存」行**立即置灰**（无需关闭/重开菜单），上下文出现 `可用状态实时刷新`，日志 `[AVAILABILITY_UPDATED]`；结构版本号不变。
3. 直接点置灰行：菜单侧本地拦截 `[MENU_LOCAL_BLOCK]`。若要模拟「点击发出时可用、释放时已禁用」的过期点击：先在 `up` Hold 下点一次保存入队，再执行第 2 步置灰，然后到 `up` 队列释放该点击——文档按**当前状态**复核，返回红色 `[ACTION_DISABLED]`，保存次数保持 0。
4. 点左栏 **保存 → 恢复可用**，补丁实时点亮该行；新的点击正常执行，`已保存 N 次` 递增。

### 流程 F：单选组批量改组不出现两个勾选

- 点左栏 **原子批量改组单选组**（Δ 一批含「新增 150% + 四个勾选更新」）。核心 reducer 先在私有草稿上应用全部 op，再校验每个 radio 组恰好一个 `checked`，通过后才整体替换提交树：右栏「视图」菜单的 zoom 组（放大/适应窗口/缩小/150%）在任何已发布版本都恰有一个 `●`，勾选一次性从「适应窗口」移到「150%」，没有中间双勾帧。
- 若批次最终会让同组出现两个勾选（检查里的 `doubleCheckBatch`），整包被 `RADIO_INVARIANT_VIOLATION` 拒绝、树与勾选原样不变并请求快照；文档发布端用同一个 reducer，也会在发出前抛错。

## 5. 协议与不变量（实现索引）

- 信封工厂与错误码：`web/core/protocol.mjs`。
- 条目规范化、原子 `applyOps`、`checkRadioInvariant`、`menuRows`、下标对照：`web/core/menu-tree.mjs`。
- 菜单镜像状态机（版本闸门、冻结会话、可用状态透传、点击构造）：`web/core/menu-mirror.mjs`。
- 文档/工作区权威裁决（四道校验 + epoch 作用域）：`web/core/document.mjs`；演示数据与场景构造：`web/core/seed.mjs`；发布端版本链：`web/core/menu-source.mjs`。
- Go 中继与闸门 API：`internal/bridge/bridge.go`（路由见 `Routes()`），入口/嵌入静态资源：`main.go`。
- HTTP 接口：
  - `POST /api/ingest/down|up`：投递信封（pass 即转发，hold 入队）。
  - `POST /api/chaos/lane/{lane}/mode`（`{"mode":"pass|hold"}`）、`.../release-all`、`.../release/{id}`、`.../drop/{id}`、`.../clear`、`POST /api/chaos/reset`。
  - `GET /api/chaos/state`：两车道队列/历史 + 事件环；`GET /api/events/log?since=N`：转发/控制事件；`GET /api/events`：SSE 实时流；`GET /api/health`。
- 关键不变量：
  1. `delta.base === mirror.version` 且 `docId/bindingEpoch` 一致才应用；否则整包拒绝 + `snapshot-request`。
  2. 点击只携带渲染行的稳定 `actionId`（+ 诊断用 `rowIndex`）；文档按 ID 查动作注册表。
  3. 菜单打开期间渲染 `openSession.items` 深拷贝；结构包推进提交树但不改冻结副本；`availability` 按 ID 同时更新两者。
  4. 每个已发布结构版本中，每个 radio 组恰好一个勾选；批次原子提交或整包拒绝。
  5. 点击裁决顺序：活动文档 ID → `bindingEpoch` → 动作存在 → 当前 `enabled` 谓词；任一不过即拒绝且不产生状态变更。

## 6. 目录

```
.
├── main.go                      # Go 入口：嵌入 web/、监听、信号关闭、MIME
├── go.mod
├── internal/bridge/
│   ├── bridge.go                # 语义无关的中继、车道闸门、SSE、事件环、HTTP API
│   └── bridge_test.go           # 队列乱序/丢包、HTTP 往返、SSE（httptest，不占端口）
├── web/
│   ├── index.html               # 双面 + 控制台布局
│   ├── styles.css
│   ├── app.mjs                  # 浏览器装配：两个 actor + 桥接控制台
│   └── core/
│       ├── protocol.mjs         # 信封/工厂/拒绝码
│       ├── menu-tree.mjs        # 规范化、原子 reducer、单选不变量、行模型
│       ├── menu-mirror.mjs     # 菜单侧状态机（版本闸门/冻结/点击绑定）
│       ├── menu-source.mjs      # 文档侧版本链发布器
│       ├── document.mjs         # Document/Workspace 权威裁决
│       └── seed.mjs             # d1/d2 演示数据与场景包构造
├── test/checks.mjs              # normal / counterexample / recovery 三组检查
├── materials/                   # 任务输入约定（cases.json、requirements.md）
└── task_support/                # 材料校验与检查运行器（题目提供）
```
