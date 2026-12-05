# 培训手册原文 / 改写版 · 双窗格对照阅读应用

用 **Go 标准库**提供两份本地培训手册文档与**人工给定的块对应表**（含校验 / 更新 API），
前端是**原生浏览器 ES Module**（无框架、无第三方运行时依赖、不做自动翻译或文本相似度匹配）。
核心同步不是 `scrollHeight` 比例硬跟随，而是：

> 以当前主窗格视口顶部所在**对应组**，按“组内顶部像素偏移 ÷ 该侧当前可见块真实总高”得到比例，
> 投影到另一边**同一组**的真实块高序列；未入表段落保持原位并显示“无对照”，绝不跳到相近文字。

## 快速启动

要求 Go 1.22+（开发机使用 go1.26 验证，仅用标准库，无需联网下载依赖）。

```bash
# 在仓库根目录
go run . -addr 127.0.0.1:8080
# 浏览器打开
open http://127.0.0.1:8080/        # macOS；或直接在浏览器输入 http://127.0.0.1:8080/
```

也可以 `go build -o pairdoc . && ./pairdoc -addr 127.0.0.1:8080`。
监听地址可用 `-addr` 或环境变量 `ADDR` 覆盖（默认 `127.0.0.1:8080`）。

> 若你的运行环境禁止绑定本地端口（本任务的沙箱即如此，`bind: operation not permitted`），
> 请在本机终端直接运行上面的命令；沙箱内可用 `go test ./...`（handler 级测试，不监听端口）
> 与 `node scripts/dom-smoke.mjs`（jsdom 真实 DOM 集成）验证，见文末。

## 浏览器操作说明（真实演示步骤）

页面布局：顶栏（联动开关 / 主窗格选择 / 对应表版本 / 对应表抽屉 / 回放控制台 / 重置）、
状态条（输入序号、当前投影读数、无对照提示、表版本）、左=原文、右=改写版，
中间分隔条可拖动改栏宽（也可聚焦后用 ←/→/Home 键），底部是可收起的**回放控制台**与轨迹日志。

手动演示路径（与内置脚本一一对应）：

1. **一对多**：在左栏滚动到 `G2`（第二章“个体防护”，原文 1 个块 `o-2-2`，
   改写版 3 个块 `r-2-1/r-2-2/r-2-3`）。状态条显示
   `组 G2 比例 xx%（源可见块总高 …）→ 右栏组内偏移 … 落点 r-2-2 块内 …px → scrollTop=…`，
   右栏对应组块会闪烁高亮。`cases.json` 的 normal 数值契约
   （源高 [100,100]、偏移 50；目标高 [50,150,100] → 偏移 75、第二块 25px）由同一函数实现并被 `test/checks.mjs` 断言。
2. **空对应**：滚到左栏 `o-admin-1`（培训签到，v1 表未收录）。状态条变黄显示“无对照”，
   右栏**保持原位置不动**；右栏 `r-admin-1` 内容虽相近，但 v1 人工表没有配对，程序不会按相似度跳过去。
   `G12`（附录电话，左 2 块 / 右为空）是单侧组，驱动到它时提示“无可见对照”。
3. **折叠**：点块右上角“折叠”，整个段落替换为虚线占位条（该块几何高度按 0 计），
   布局代次 +1 并基于稳定块 ID 重算。折叠右栏 `r-5-2`（G10 的第二个目标块）后再滚 G10，
   比例分母改变、落点变化；折叠 G8 唯一右块 `r-4-3` 后驱动左栏 G8，目标组总高为 0，
   应用**不移动右栏**并提示“无可见对照”。点占位条即可展开。
4. **双侧交替**：在左右两栏交替滚轮 / 触摸 / 按 PageDown。状态条的 `输入序号 #N` 单调递增，
   最后接收输入的窗格成为主导；轨迹日志中可见每次投影、`回声抑制`（程序滚动事件被吞掉，不回传）
   与 `丢弃迟到投影`（旧序号 / 旧布局代次）记录，不会出现两栏互相抢权的抖动。
5. **改栏宽**：拖动中间分隔条（或回放脚本切到 30%/70%），中文换行改变真实 `offsetHeight`，
   ResizeObserver 防抖后升布局代次，按稳定 ID 重新测量并重投影。
6. **更新对应表**：顶栏下拉切到 `manual-v2`（Go 从 `data/mapping-alt.json` 提供）：
   人工补登 `G14 = o-admin-1 ↔ r-admin-1`、新增单侧 `G13 = 空 ↔ r-end-1`、合并原 G10/G11。
   块 ID 全部不变，徽标与投影立即按新表重算。也可打开“块对应表”抽屉，编辑 JSON 后点
   “Go 校验”（`POST /api/mapping/validate`）或“校验并应用”（`POST /api/mapping`，Go 端先校验再生效）。
   点抽屉里任一组行可把两栏定位到该组。
7. **关闭联动 / 恢复**：点“联动：开”切为关，两栏可独立阅读、互不影响；
   点击任一窗格栏头（或顶栏“原文·左 / 改写·右”）选定主窗格；再点“联动：关”恢复，
   应用立即以**当前选定窗格**的组位置投影到另一边。
8. **可重放输入控制**：展开底部“回放控制台”，选择 8 个脚本之一
   （全流程导览、①一对多、②空对应、③折叠、④双侧交替、⑤栏宽、⑥换表、⑦联动恢复），
   点“播放”，支持暂停 / 停止 / 0.5–4× 速度；脚本动作与真人输入走同一条仲裁管线。
   点“● 录制我的操作”后手动操作（滚轮/触摸/键盘/折叠/栏宽/换表/联动，含滚动条位置记录），
   停止后点“回放录制”即可重放你的操作轨迹。也可用 URL 参数自动播放：`http://127.0.0.1:8080/?demo=alternate`
   （`tour|one-to-many|empty|collapse|alternate|width|mapping|link`）。
   自动化/验收可读取 `window.__compareApp`（公开方法：`runScenario(id)`、`replayWheel`、
   `toggleCollapse`、`setSplit`、`loadMappingVersion`、`setLink`、`selectPane`、`locateGroup`、
   `arb` 仲裁器与 `lastDecision`），关键 DOM 带 `data-testid`（如 `scroll-left`、`driver-seq`、
   `projection-readout`、`trace-list`、`scenario-select`）。

## 目录结构

```
go.mod                  Go 模块（仅标准库）
main.go                 HTTP 服务、嵌入资源、API、MIME/日志中间件
validate.go             Go 端对应表/文档校验（与 web/engine.mjs 同规则）
main_test.go            Go 测试：内置数据合法性、拒绝交叉/共享/双空/未知 ID、HTTP API、MIME
data/original.json      培训手册原文（26 个稳定 ID 块，含可折叠长段）
data/rewrite.json       改写版（24 个稳定 ID 块，一对多拆分/合并）
data/mapping.json       人工块对应表 manual-v1（12 组，含 1→3、2→1、右侧空组 G12）
data/mapping-alt.json   人工块对应表 manual-v2（13 组，演示更新：补登/单侧/合并）
web/index.html          双窗格页面与回放控制台结构
web/styles.css          阅读排版、组配色、无对照/折叠/轨迹样式
web/engine.mjs          纯核心：组比例投影、块内落点、未对应决策、对应表校验（浏览器与 Node 共用）
web/arbitrator.mjs      主导权仲裁：输入序号、rAF 合并、回声抑制、序号/布局代次守卫
web/app.js              渲染、真实 DOM 测量、投影调度、事件接线、对外 API
web/replay.mjs          8 个可重放脚本 + 录制/回放控制台
test/checks.mjs         任务契约检查：normal / counterexample / recovery 三组
scripts/verify-wiring.mjs  元素 ID / 导入 / 脚本引用 / API 路由接线自检
scripts/dom-smoke.mjs       可选 jsdom 真实 DOM 集成冒烟（38 项断言 + 完整 tour）
task_support/           任务提供的材料完整性与检查入口（勿改 materials/）
materials/              任务需求与 cases.json（校验材料哈希，请勿修改）
```

## 算法与仲裁规则（实现要点）

- **组比例投影**（`web/engine.mjs: projectGroupRatio / decideDrive`）：
  组高取各成员块 `offsetHeight` 之和，折叠/缺失块按 0；主窗格顶部 `y` 先定位到所在组
  （组跨度由真实 `getBoundingClientRect` 相对滚动容器计算），再用块栈坐标得到组内偏移；
  `ratio = clamp(sourceOffset / sourceTotal, 0, 1)`，
  `targetOffset = clamp(ratio * targetTotal, 0, targetTotal)`，
  并定位到目标块索引与块内像素，最终滚动值用目标块**真实 top + 块内偏移**换算。
  源/目标任一侧可见总高为 0 时不移动，返回 `target-empty/source-empty` 与“无可见对照”提示。
- **未对应**：`y` 不在任何组跨度内（未入表块或未映射区间）→ `hold / unmatched / 无对照`，
  不写目标 `scrollTop`；不存在任何文本相似度或翻译逻辑。
- **输入主导权**（`web/arbitrator.mjs: SyncArbitrator`）：
  只有真实 `wheel/touch/keydown/pointerdown` 或显式重放控制调用 `userInput()` 才分配单调
  接收序号 `seq` 并设置 `driver`；普通 `scroll` 通知（`handleScroll`）**永不取得主导**。
  同一帧内多次输入经 rAF 合并，帧执行时只读取最新 driver——两侧几乎同时输入时**序号后者为准**。
- **回声抑制防抖动**：程序投影经 `applyProjection()` 下发前登记
  `echoes[pane] = {value, seq}` 并写入 `scrollTop`（滚动区 `scroll-behavior:auto` 保证瞬时）；
  随后的 scroll 事件若位置与期望值吻合（容差 2px / 150ms 窗口）判定为回声并吞掉，不触发反向同步；
  若该窗格已有更新的用户输入把位置带走，旧回声自动作废。
- **迟到旧布局/旧输入防护**：折叠、栏宽（ResizeObserver 防抖）、换表都会 `layoutRev++`；
  投影下发校验 `sourceSeq === driver.seq` 且 `layoutRev === 当前代次`，否则返回
  `stale-input / stale-layout` 并在轨迹中记录 `丢弃迟到投影`。换表的异步 fetch 还有请求令牌，
  晚到的旧表不会覆盖新表。所有测量都在帧内基于当前稳定块 ID 与当前对应表实时进行，
  保证“布局测量与对应表版本一致”。
- **联动恢复**：关闭联动时帧刷新直接跳过；`selectedPane` 始终跟随最近输入/栏头选择，
  重新开启联动时以 `selectedPane` 重建 driver 并立即投影。

## Go HTTP API（均返回 JSON，前端同源调用）

| 方法与路径 | 说明 |
| --- | --- |
| `GET /api/health` | 健康检查 |
| `GET /api/documents` | 两份文档摘要（id/标题/块数） |
| `GET /api/documents/{id}` | 完整文档，`id` 为 `original` 或 `rewrite` |
| `GET /api/mapping` | 当前生效对应表（默认 v1；POST 更新后返回自定义表） |
| `GET /api/mapping?version=v1|alt` | 读取内置 `data/mapping.json` / `data/mapping-alt.json` |
| `GET /api/mapping/versions` | 内置表版本清单 |
| `POST /api/mapping/validate` | 校验请求体中的对应表（支持裸 Mapping 或 `{"mapping":...}`），返回 `{ok,errors,groupCount}` |
| `POST /api/mapping` | 校验通过后设为当前表（内存态），返回该表 |
| `POST /api/mapping/reset` | 恢复内置 v1 |
| `GET /` 及 `/app.js /engine.mjs /arbitrator.mjs /replay.mjs /styles.css` | 嵌入的前端资源（`.mjs` 显式 `text/javascript`） |

校验规则（Go `validate.go` 与 JS `validateMapping` 同源同规则，`main_test.go` 与 `test/checks.mjs` 都覆盖）：
块 ID 文档内唯一；组 ID 唯一；每组左右不得同时为空；引用块必须存在；同一块不得被多组共享；
按组顺序拼接每侧块 ID 的文档位置必须严格递增（顺序不交叉）。

## 检查与自测

```bash
# 任务材料完整性（校验 materials 哈希，应输出 INPUT_MATERIALS_OK）
node task_support/check-inputs.mjs

# 任务契约检查：导出 checks = [normal, counterexample, recovery]，
# 每组调用真实 engine/arbitrator 并包含断言；通过时输出 APPLICATION_CHECKS_OK 与 CHECK_RECEIPT
node task_support/run-checks.mjs

# Go 测试（内置数据合法性、拒绝各类坏表、HTTP API、MIME）
go test ./...

# 前端接线自检（49 个元素 id、模块导入、103 个脚本事件引用、API 路由对齐）
node scripts/verify-wiring.mjs

# 可选：真实 DOM 集成冒烟（需先 npm i --no-save jsdom；已在本环境跑通 38 项断言 + 完整 tour）
node scripts/dom-smoke.mjs
```

本次实现的验证记录：`node task_support/run-checks.mjs` 输出
`CHECK_RECEIPT:[{"name":"normal","assertions":14},{"name":"counterexample","assertions":11},{"name":"recovery","assertions":24}]`
与 `APPLICATION_CHECKS_OK`；`go test ./...` 通过；`verify-wiring` 全部 OK；
`dom-smoke` 38 项断言全部通过（含真实 jsdom DOM 点击折叠、G2 投影落点、未对应保持、
零高度组提示、突发序号仲裁、联动关闭/恢复、v1↔v2 换表、完整 tour 回放 86 行轨迹、录制接口）。
本执行沙箱禁止绑定本地 TCP 端口（Go 服务 `listen tcp 127.0.0.1:18080: bind: operation not permitted`），
因此未能在沙箱内启动常驻服务做浏览器截图；HTTP 行为由 `go test` 的路由级测试覆盖，
前端运行时由 jsdom 集成冒烟覆盖。请在本机按上面的启动命令用真实浏览器打开验收。
