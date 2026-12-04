# 触屏原型编辑器的嵌套手势竞争仲裁

一个可复用的手势仲裁组件：**原生 JS + Pointer Events** 实现竞争状态机，**Go 标准库**保存手势配置与可重放的合成输入脚本，并提供 Go 侧同语义的服务端重放。不使用任何绘图库、框架或真实触屏；双触点用鼠标模拟器 + 合成脚本驱动。

材料约定见 `materials/requirements.md` 与 `materials/cases.json`（normal / counterexample / recovery 三组样例）。

## 启动

要求：Go 1.26+（仅用标准库，无第三方依赖）、Node.js 20+（仅运行检查）。

```bash
# 在仓库根目录（本文件所在目录）
go run .
# 或编译后运行
go build -o gesturelab . && ./gesturelab
# 可选参数
go run . -addr 127.0.0.1:8080 -data data
```

打开浏览器访问 **http://127.0.0.1:8080**。

- 前端静态资源与 5 个内置脚本通过 `go:embed` 打进二进制，单文件即可运行。
- 配置持久化在 `data/config.json`；用户保存的脚本在 `data/scripts/*.json`（目录首次启动自动创建，已被 `.gitignore` 忽略）。
- 若 8080 被占用，用 `-addr :端口` 换端口。

## 一键检查

```bash
node task_support/check-inputs.mjs   # 材料完整性（manifest 哈希）
node task_support/run-checks.mjs     # 必需入口：运行 test/checks.mjs 的三组检查
node test/smoke-app.mjs               # 可选：DOM 桩下导入真实 app.js 的接线/交互冒烟
go test ./...                         # Go 仲裁移植、脚本库、HTTP 处理器测试
```

`test/checks.mjs` 导出 `checks` 数组，恰好包含 `normal`、`counterexample`、`recovery` 三组，每组 `async run(c)`，使用 `c.equal(actual, expected, message)`（内部为 deepEqual）与 `c.ok(condition, message)`。检查直接调用真实实现：

- `web/gesture/arbiter.js` —— DOM 无关仲裁核心（浏览器与 Node 共用同一份）；
- `web/gesture/script.js` —— 脚本校验/重放；
- `web/gesture/dom-handlers.js` —— 三个识别器的真实 DOM 效果处理器（检查中注入假 DOM）；
- `web/scripts/*.json` —— 与 Go 内嵌/持久化的同一批脚本。

当前结果：`APPLICATION_CHECKS_OK`（normal 66 条断言、counterexample 21、recovery 28），`go test ./...` 全部通过，`node test/smoke-app.mjs` 16 项冒烟通过。

## 浏览器操作说明（真实演示步骤）

页面布局：顶栏（阈值配置 + 保存/刷新）、左侧**可滚动侧栏**（28 张 `sidebar-card`）、右侧**画布**（网格视口 + 6 张 `canvas-card` + 可缩放舞台）、底部**双触点模拟器 / 脚本重放台**。

1. **normal：6/6 相等 → 竖向优先，滚动获胜，拖动被取消一次**
   - 启动后页面会自动载入并播放 `normal-tie` 脚本（也可在脚本库点击「normal · 侧栏卡片 6/6…」后按「▶ 播放」或「⏭ 单步」）。
   - 轨迹表第 2 步显示两个候选同时越阈：`侧栏竖向滚动·y 距6/6 ✓` 与 `卡片拖动·x 距6/6 ✓`；胜者列为「侧栏滚动」，取消列出现 `card-drag:lost`（累计 1）。
   - 画面左侧栏滚动（`scrollTop` 跟随），侧栏第 3 张卡片没有任何残留位移；状态栏「取消次数 = 1」。
   - 手动等价操作：在侧栏任意卡片上按住鼠标，沿 45° 方向一次拖动约 6px 以上（如从卡片处向右下各 6px），结果相同。

2. **counterexample：拖动先胜出，第二触点后加入不能抢手势**
   - 脚本库选择「counterexample · 拖动胜出后第二触点才加入」并播放。
   - 第 2 步（p1 横向 10px）`card-drag` 获胜，画布 `canvas-1` 卡片跟随到 `translate3d(28px,10px,0)`；第 4 步 `pointerdown #2` 被标记 `rejected / second-pointer-after-win`，胜者仍为「卡片拖动」，`pinch-zoom` 从未成为胜者，取消次数始终为 0；随后 p1 抬起卡片位移保留并提交。
   - 对照脚本「附加 · 胜出前第二触点 → 双指缩放」：两个触点在任何裁决前加入，间距 120→126（变化 6）时 `pinch-zoom` 获胜，`card-drag` 收到一次落败取消，舞台按 160/120≈1.33 缩放。

3. **recovery：阈值内移动后 pointercancel —— 不提交，取消与捕获释放各一次**
   - 播放「recovery · 阈值内移动后 pointercancel」：第 2 步位移仅 (4,2)，候选显示 `距4/6` 未越阈（`observing-below-threshold`）；第 3 步 `pointercancel` 行标记中止，取消记录 `card-drag:pointercancel` 一条，`captureReleased=[1]`，摘要「捕获 获取/释放 1 / 1」，`canvas-2` 无 transform、无提交标记。
   - 「附加 · 拖动已发布预览后 pointercancel → 回滚无残留」演示胜者预览（transform 已写入）在取消后被处理器恢复为空、拖拽样式移除、无 commit。
   - 手动验证失焦：在画布卡片上按住鼠标拖动（胜出或观望均可），用 `Cmd+Tab` 切换窗口或点击浏览器外窗口使窗口失焦 —— 仲裁器收到 `window blur`，结束竞争、向候选/胜者投递取消并释放指针捕获；回到页面后视图可点「复位视图」。

4. **鼠标驱动的双触点模拟器（真实双指的等价物）**
   - 打开底部「鼠标双指模式」开关：真实鼠标始终是触点 1；在画布卡片上按住左键时，组件自动向同一仲裁管线合成 `pointerId=2` 的第二触点（默认水平偏移 120px，可用「双指间距」滑块预设 40–300px）。
   - 按住拖动期间用**鼠标滚轮**改变间距（步长 0.6px/格），间距变化越过 6px 后 `pinch-zoom` 获胜，画布舞台实时缩放，右上角缩放徽标更新；松开鼠标两个触点一起结束。
   - 确定性的双触点时序请用上面的 `pinch-before-win` 脚本（播放时勾选「同步派发真实 PointerEvent」，会在真实 DOM 元素上 `dispatchEvent(new PointerEvent(...))`，经过与真实输入完全相同的桥接管线）。

5. **重放轨迹与 Go 服务端重放**
   - 每次播放/单步，轨迹表逐行给出：步骤事件（类型/触点/区域/坐标/合成标记）、**每个候选**的轴与 `距离/阈值` 及越阈状态、**胜者**、**取消记录与累计取消次数**、捕获释放。
   - 点「Go 服务端重放」会 `POST /api/replay`（按脚本 id），由 `internal/gesture` 的 Go 移植状态机返回同形轨迹，表格徽标切换为「轨迹来源：Go 服务端重放」，可与 JS 核心结果对照（`go test ./internal/gesture` 用同一批 JSON 断言了相同结论）。
   - 在「编辑 / 保存当前脚本到 Go」中可修改 JSON 并保存为 `data/scripts/u-*.json`，随后出现在脚本库并可重放。

6. **配置刷新不影响进行中的手势**
   - 顶栏把阈值改为如 `10` 后点「保存到 Go」（`PUT /api/config` 持久化），或点「刷新配置」重新拉取；提示明确「仅对之后开始的手势生效」。
   - 仲裁器在每个 `pointerdown` 创建会话时**快照配置**，会话内所有阈值裁决都用快照；状态栏显示「会话阈值：Npx（开始时快照）」。该语义在 `test/checks.mjs` 的 config-snapshot 序列与 `internal/gesture/arbiter_test.go::TestConfigSnapshotMidGesture` 中均有断言（阈值 6 会话进行中把全局配置改成 1，位移 5 仍不触发，到 6/6 才按旧规则竖向裁决；新会话才用阈值 1）。

## HTTP API

| 方法 | 路径 | 说明 |
| --- | --- | --- |
| `GET` | `/api/health` | 健康检查 |
| `GET` | `/api/config` | 读取配置（默认 threshold=6、pinchThreshold=6、tieBreak=vertical） |
| `PUT`/`POST` | `/api/config` | 保存配置，校验 threshold/pinchThreshold ∈ 1..200、tieBreak=vertical |
| `GET` | `/api/scripts` | 内置脚本（embed）+ `data/scripts` 用户脚本摘要 |
| `GET` | `/api/scripts/{id}` | 取完整脚本 |
| `POST` | `/api/scripts` | 校验并保存用户脚本（内置 id 受保护，重名自动生成 `u-<name>-<ts>`） |
| `POST` | `/api/replay` | body `{"id":"normal-tie"}` 或 `{"script":{...}}`，返回逐步轨迹 |
| `GET` | `/` 及静态路径 | 嵌入的前端（`web/`） |

```bash
curl -s http://127.0.0.1:8080/api/config
curl -s -X PUT http://127.0.0.1:8080/api/config \
  -H 'Content-Type: application/json' \
  -d '{"threshold":6,"pinchThreshold":6,"tieBreak":"vertical","allowSecondBeforeWin":true}'
curl -s http://127.0.0.1:8080/api/scripts
curl -s -X POST http://127.0.0.1:8080/api/replay \
  -H 'Content-Type: application/json' -d '{"id":"recovery-cancel"}'
```

## 仲裁规则（实现约定）

1. 首个 `pointerdown` 开启竞争会话并快照配置；位移按相对按下点的累计逻辑像素（CSS px）计算。
2. 任一候选的触发位移 `< threshold`（默认 6）时只观望，不调用任何手势效果。
3. 每个 move 步评估全部已登记候选；**第一个有候选越阈的步骤**即裁决：
   - 仅一个越阈 → 它获胜；
   - 同一步多个越阈 → 触发位移更大者胜；位移相等时按轴优先级 **竖向 y（侧栏滚动）> 横向 x（卡片拖动）> 间距 dist（双指）**，即材料要求的「相等时竖向优先」。
4. 区域路由：`sidebar`/`sidebar-card` → `sidebar-scroll`（`sidebar-card` 同时登记 `card-drag`）；`canvas`/`canvas-card` → `card-drag`（仅卡片）与 `pinch-zoom`（第二触点加入时解锁）。
5. 第二触点仅在会话 `pending` 且同分组（sidebar/canvas）且配置允许时加入并解锁 pinch；`resolved` 后加入的触点记 `rejected`，不进入竞争、不改变胜者。
6. 裁决后每个落败识别器**恰好收到一次** `cancel({reason:'lost'})`；已发布预览由处理器在 cancel 中回滚。
7. `pointercancel` 或窗口 `blur`（`arbiter.abort`）结束当前竞争：已胜者收到一次 abort cancel（回滚预览、不 commit），观望阶段则向已登记候选各投递一次取消；会话获取过的指针捕获全部释放（每个 pointerId 一次）。正常 `pointerup` 且有胜者则 commit；阈值内抬手为安静结束（点击），不产生取消。
8. 每次 `dispatch` 产生一条逐步轨迹（候选距离/越阈、胜者、本步取消、累计取消数、捕获释放），重放台与 `/api/replay` 共用同一轨迹形状。

## 目录结构

```
main.go                      # 入口：-addr / -data
go.mod                       # 仅标准库
web/
  index.html styles.css app.js
  assets.go                  # go:embed web 资源（Go 包）
  gesture/
    arbiter.js               # 可复用仲裁核心（DOM 无关，ESM）
    script.js                # 脚本校验 / runScript / playScript / 轨迹文案
    dom-bridge.js            # 原生 Pointer Events 委托监听 + 真实捕获 + 合成事件派发
    dom-handlers.js          # scroll/drag/pinch 的 DOM 效果与取消回滚
  scripts/*.json             # 5 个可重放脚本（3 个材料样例 + pinch + 回滚）
internal/
  config/store.go            # config.json 原子持久化与校验
  script/store.go            # 内置脚本(embed) + data/scripts 用户脚本库
  gesture/arbiter.go         # 仲裁核心 Go 移植 + Replay（与 JS 同语义/同 JSON 形状）
  gesture/arbiter_test.go    # 三组材料样例 + pinch + 配置快照测试
  server/server.go           # HTTP 路由 + 静态服务
  server/server_test.go      # 配置/脚本/重放/首页处理器测试（httptest 不占端口）
test/
  checks.mjs                 # 必需检查：checks = [normal, counterexample, recovery]
  smoke-app.mjs              # DOM 桩下 app.js 接线冒烟（可选）
task_support/                # 题目提供的材料检查与检查运行器（未改动）
materials/                   # 题目输入材料（未改动，哈希校验通过）
```

## 设计说明

- **一份语义、两个运行时**：交互期由浏览器 JS 核心驱动真实 Pointer Events；Node 检查直接 import 同一核心；Go 移植提供服务端重放并由 `go test` 用同一批 JSON 脚本锁定结论，避免「文档行为」与实现脱节。
- **组件可复用**：`GestureArbiter` 不依赖 DOM，识别器定义（`RECOGNIZER_DEFS`）、效果处理器（`handlers`）、捕获适配器（`capture.acquire/release`）均可注入；接入新表面时只需在事件上给出 `zone` 并登记区域路由。
- **无外部依赖**：前端原生 ESM + Pointer Events/CSS Transform；Go 仅用标准库；检查只用 Node 内置 `assert`/`fs`。
