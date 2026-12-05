# DOM 事件传播调试器（组件库教学版）

给组件库作者的教学工具：用一个**应用自有、可暂停的分发器**，在捕获 → 目标 → 冒泡三个阶段
逐步查看监听器；可搭建普通节点与 **open / closed Shadow Root**；完整实现路径与监听器快照冻结、
Shadow 边界与 target 重定向、`stopPropagation` / `stopImmediatePropagation` 的语义差异，
以及**不重复执行副作用的录制回放**。

- 前端：原生 HTML + CSS + ES Module（`web/`，无框架、无构建、无外部依赖）。
- 本地会话服务：Go 标准库（`main.go` / `store.go`），内嵌并托管 `web/`，提供会话 / 工作区 /
  录制轨迹的 JSON API 与 JSON 文件持久化。
- 事件**只由 `web/engine.js` 的教学分发器产生**：页面不调用真实 `Element#dispatchEvent`，
  也不拦截浏览器内建事件循环；界面上的节点是分发器自己的模型树。

> 这是明确简化的教学分发器：一次事件开始时冻结路径与监听器清单，不逐条复刻浏览器对
> 分发中动态增删监听器的全部原生细节。封闭根内部观察者能见本根内部路径，外部观察者
> 只见宿主及外部祖先。

## 1. 启动

需要 Go 1.22+（开发验证使用 Go 1.26）。在仓库根目录：

```bash
go run .
# 看到：DOM 事件传播调试器已启动: http://127.0.0.1:8090
```

浏览器打开 <http://127.0.0.1:8090>。

可选环境变量：

```bash
ADDR=:9000 go run .          # 自定义监听地址（优先级最高）
PORT=9000 go run .           # 或只改端口（绑定 127.0.0.1）
DATA_DIR=/tmp/ded-data go run .   # 会话 JSON 存储目录，默认 ./data
```

也可以先构建再运行：`go build -o dom-event-debugger . && ./dom-event-debugger`
（`web/` 通过 `go:embed` 打进二进制，从任意目录启动均可）。

页面顶栏右侧的状态胶囊显示 Go 服务连接状态；服务未启动时页面仍可纯前端使用，
只是轨迹不会上传。页面加载后会自动创建/复用一个本地会话（id 记在 `localStorage`），
每次分发完成会自动上传录制。

## 2. 浏览器操作说明（真实浏览器演示步骤）

所有关键控件都带 `data-testid`，可人工点击也可用 Playwright/Puppeteer 驱动。
页面加载后也可在控制台使用自动化钩子 `window.__DOM_DEBUGGER__`
（`loadScenario / startRun / stepOnce / runToEnd / startReplay / getRun / snapshot` 等）。

### 通用单步流程

1. （可选）点 **「载入教学示例」**（`[data-testid="btn-load-demo"]`）得到含普通节点、
   closed 与 open 两个 shadow root 的完整树；或用左侧构建器自行添加节点、选中宿主后
   挂载 open/closed Shadow Root、在节点编辑器里注册监听器（名称、捕获/冒泡、行为）。
2. 在「③ 事件分发控制台」选择事件类型、勾选/取消 `composed`、选择分发目标
   （`[data-testid="event-type"]`、`[data-testid="event-composed"]`、`[data-testid="target-select"]`）。
3. 点 **「▶ 开始分发」**（`btn-start`）：分发器立即冻结路径与本次监听器集合，
   检查器先展示冻结计划（阶段块与每个节点的监听器清单）。
4. 每点一次 **「⏭ 下一步（一个监听器）」**（`btn-step`）执行一个监听器；
   也可 **「▶ 自动播放」**（`btn-auto`，再点暂停）或按 `→` 键单步。
5. 右侧「④ 单步检查器」随步显示：阶段徽标、当前监听器/节点、
   **当前观察者可见路径**（`[data-testid="path-view"]`）、观察者视角的
   `event.target`（`[data-testid="visible-target"]`）、副作用与停止状态；
   「步骤时间线」（`step-list`）可点击任意历史步骤回看（只渲染记录）。
   切换 **「完整内部路径」**（`view-full` / `full-path-view`）可对照调试器内部全路径。
6. 底部「⑤ 监听器副作用记录」（`effect-log`）实时滚动；
   `[data-testid="live-exec-count"]` 是本页监听器真实执行次数（只增于实时运行）。

### 契约案例 A：stopPropagation（对应 `materials/cases.json` 的 normal）

1. 点场景按钮 **「案例① stopPropagation」**（`[data-testid="scenario-stop-prop"]`）。
2. 点「开始分发」，然后连续「下一步」（或「自动播放」）。
3. 观察：目标节点上的 `a` 先执行并调用 `stopPropagation()`；
   同节点注册的 `b` **仍然执行**（计数器 `bCalls=1`）；
   `#box`、`#page` 上的后续监听器在时间线中显示为 `skip`，原因为
   `stopPropagation`，检查器状态芯片 `propagationStopped=true`。

### 契约案例 B：stopImmediatePropagation（counterexample）

1. 点 **「案例② stopImmediate」**（`scenario-stop-immediate`）。
2. 开始并步进到底。
3. 观察：`a` 调用 `stopImmediatePropagation()` 后，**同节点的 `b` 也被跳过**
   （`b` 的计数器不增加），祖先节点监听器同样跳过；状态芯片
   `immediateStopped=true`。与案例 A 的差异在时间线里一目了然。

### 契约案例 C：封闭根 + composed=true + 外部观察者（recovery）

1. 点 **「案例④ 封闭根·组合·外部视角」**（`scenario-closed-composed`）。
   树为 `page > panel > closed-host[closed shadow] > shadow-wrap > secret-btn`，
   事件 `teach-click`、`composed=true`，目标是封闭根内的
   `秘密内部按钮 #secret-btn`。
2. 开始后逐步进：内部步骤（如 `secret-目标记录`、`wrap-冒泡`、`closed-root-冒泡`）
   的观察者路径显示真实内部目标与完整内部链。
3. 走到宿主外部监听器 `host-捕获（外部观察者）` / `host-冒泡（外部观察者）` 时：
   - `[data-testid="visible-target"]` 显示 target 重定向为
     **`封闭宿主 #closed-host`**（带“已跨 Shadow 边界重定向”）；
   - `[data-testid="path-view"]` 中出现红色 **「🔒 封闭 Shadow Root 边界」** 遮罩芯片，
     只报告隐藏节点数与宿主，**不出现 `secret-btn` 的标签或 id**；
   - 切到「完整内部路径」才能看到调试器视角的内部节点（教学对照）。
4. 对照：点 **「案例③ 封闭根·不组合」**（`scenario-closed-noncomposed`，
   `composed=false`）：传播在 shadow root 边界截断，宿主与外部节点根本不在计划中，
   `closed-root-冒泡` 仍执行，宿主监听器不执行。
5. 再用 **「案例⑤ 开放根对照」**（`scenario-open-composed`）：open 边界芯片可展开
   内部引用，但外部 target 同样重定向为宿主。

### 路径/清单冻结与暂停中变异

- 手动：开始分发并走一两个步骤后，在左侧大纲对目标节点点 🗑 删除、或用 ↑/↓
  与「＋子」改变树；也可以在节点编辑器里注册新监听器。随后继续「下一步」——
  路径芯片与步骤仍按开始时的冻结快照执行，被删除节点会标注
  “该节点已在暂停后被移动/删除（本次路径仍按冻结快照执行）”；
  暂停后新增的监听器不出现在本次时间线中。
- 一键演示：点 **「暂停中变异冻结演示」**（`[data-testid="btn-mutation-demo"]`），
  它会自动载入案例④、开始并执行第一步，然后删除目标、把宿主移到 document 下、
  注册一个“迟到监听器”，并在 `[data-testid="freeze-note"]` 列出变异清单；
  继续步进即可验证冻结不变量。

### 回放不重复副作用

1. 任意一次分发跑完后，轨迹出现在「⑥ Go 本地会话服务」的轨迹库与「⟲ 回放本次记录」
   按钮（`[data-testid="btn-replay"]`）。
2. 先记下底部 `[data-testid="live-exec-count"]` 的数值 N。
3. 点轨迹行的 **「▶ 回放」**（本页录制 `data-replay-local`，或服务端轨迹
   `data-replay-server`），进入琥珀色回放条（`[data-testid="replay-bar"]`）：
   用「上一步 / 下一步 / 自动回放」或 `←/→` 逐条重放。
4. 验证：回放期间 `live-exec-count` 始终为 N，实时副作用日志不新增；
   回放区 `[data-testid="replay-effect-log"]` 只从记录渲染“回放记录的副作用”，
   步骤卡片带「回放记录 · 未重新执行」标识。回放代码路径只读取 `trace.run.steps`，
   不调用分发器 `advance()`。

### Go 会话服务

- 顶栏胶囊显示连接状态；「新建会话」（`btn-new-session`）创建新会话；
  「刷新」（`btn-refresh-sessions`）拉取会话列表，「打开」可切换当前会话。
- 「保存当前结构」（`btn-save-workspace`）把节点树与监听器配置
  （`modelToJSON`）PUT 到会话。
- 每次实时分发完成自动 `POST /api/sessions/{id}/traces` 上传完整轨迹
  （含冻结 run 的全部步骤与观察者投影）；服务端会话中的轨迹可直接「回放」。
- 数据持久化在 `./data/store.json`（可用 `DATA_DIR` 改目录），重启 Go 服务后
  会话与轨迹仍在。

## 3. 自动检查

任务契约检查（评分入口）：

```bash
node task_support/check-inputs.mjs   # 材料完整性
node task_support/run-checks.mjs     # 运行 test/checks.mjs 的三组检查并输出收据
```

`test/checks.mjs` 导出 `checks = [normal, counterexample, recovery]`，
每组 `async run(c)` 用 `c.equal / c.ok` 调用**真实引擎** `web/engine.js`：

- `normal`：两监听器 a/b，a=`stopPropagation` → b 执行、祖先跳过；
  另含冻结路径、迟到监听器 exclusion、回放不增副作用、页面接线静态断言（20 条断言）。
- `counterexample`：a=`stopImmediatePropagation` → b 与祖先均跳过（12 条）。
- `recovery`：closed + composed=true + 外部观察者 → target=宿主、投影 JSON 不含
  内部标签/id、closed 遮罩无 `hiddenNodes`；并覆盖 non-composed 截断、open 对照、
  工作区序列化（28 条）。

额外测试：

```bash
node --test test/engine.test.mjs     # 阶段顺序、嵌套 shadow、投影、停止语义等 6 组
node test/app-smoke.mjs              # 最小 DOM 桩加载真实 app.js 的 42 条控制器冒烟
go test ./...                        # Go API、内嵌资源、持久化往返（httptest 录制器，不需端口）
```

## 4. 传播模型与投影规则（实现摘要）

`web/engine.js` 是无 DOM 依赖的纯逻辑模块，可被浏览器与 Node 直接导入：

- **模型**：`document / element / shadow-root` 三类节点；普通父子用 `order` 保存顺序；
  shadow root 经 `hostId` 挂到宿主，宿主经 `shadowRootId` 指回根。
- **路径**：`propagationChain` 从目标沿 `parentId` 上行，遇到 shadow-root 经 `hostId`
  跨边界；`effectivePath` 在 `composed=false` 时截断到首个 shadow root（含根自身）。
- **冻结**：`createRun` 把路径节点与每个路径节点的启用监听器复制为普通快照，
  再按“捕获 外→内 → 目标（全部监听器按注册序）→ 冒泡 内→外”展开为有序 entries；
  `stationOrder` 标识同一节点同一阶段的连续块。
- **步进**：`advance(run)` 每次处理一个 entry。执行监听器的可序列化 actions
  （日志 / 计数 / stop / preventDefault / throw，throw 被捕获记录且不中断后续）；
  若 `immediateStopped`，剩余 entries 一律记 `skip(stopImmediatePropagation)`；
  若仅 `propagationStopped`，同 `stationOrder` 的剩余监听器继续，之后 station 记
  `skip(stopPropagation)`。
- **观察者投影**：`projectView(run, observerNodeId)` 用 `decomposePath` 把冻结路径
  切成 tree-scope 段；观察者所在段之内的内侧影子段折叠为边界芯片：
  closed 只给 `boundary-hidden`（隐藏计数 + 宿主，**不含任何内部引用**），
  open 给 `boundary-open`（保留 `hiddenNodes` 供界面展开）；
  观察者视角 target 为其所在段首节点（跨边界即宿主，标记 `retargeted`）。
- **回放**：轨迹是纯 JSON；`getRecordedStep(trace, cursor)` 只读；前端回放不接触
  `advance` 与 action 执行器。

## 5. Go HTTP API

| 方法 | 路径 | 说明 |
| --- | --- | --- |
| GET | `/api/health` | 服务健康检查 |
| GET | `/api/sessions` | 会话摘要列表 |
| POST | `/api/sessions` | 创建会话，body 可选 `{"name":"..."}` |
| GET | `/api/sessions/{id}` | 会话详情（含工作区与全部轨迹原文） |
| DELETE | `/api/sessions/{id}` | 删除会话 |
| PUT | `/api/sessions/{id}/workspace` | 保存节点树/监听器工作区 JSON |
| POST | `/api/sessions/{id}/traces` | 提交一条完整轨迹（按 `id` upsert） |
| GET | `/api/sessions/{id}/traces/{tid}` | 读取单条轨迹原始 JSON |
| GET | `/`、`/app.js`、`/engine.js`、`/styles.css` | `go:embed` 内嵌的原生页面资源（显式 JavaScript MIME） |

## 6. 目录结构

```
.
├── go.mod / main.go / store.go / main_test.go   # Go 本地会话服务
├── package.json                                  # ESM 约定与测试脚本
├── web/
│   ├── index.html                                # 页面结构（含 data-testid）
│   ├── styles.css                                # 全部样式（无外部资源）
│   ├── engine.js                                 # 纯逻辑：树模型/冻结分发器/观察者投影
│   └── app.js                                    # UI 控制器、场景、回放、Go API 接线
├── test/
│   ├── checks.mjs                                # 契约检查：normal/counterexample/recovery
│   ├── engine.test.mjs                           # node:test 引擎边界测试
│   └── app-smoke.mjs                             # DOM 桩控制器冒烟
├── materials/、task_support/                     # 任务材料与官方检查入口（未改动）
└── README.md
```
