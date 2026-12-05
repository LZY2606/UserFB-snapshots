# 固件二进制编辑训练台（Go + 原生 JavaScript）

面向固件培训的**安全二进制编辑页面**：浏览器只处理用户显式选入的文件副本，
由本机 Go 服务保存权威工作副本（每次提交原子写入 `work.bin`），页面提供
**十六进制 / ASCII 两个同步虚拟视图**，支持半字节事务输入、覆盖、插入、
区间删除与带选区恢复的撤销。不访问设备、不联网、不执行用户文件、无第三方依赖。

> 任务材料与公开行为用例见 [`materials/cases.json`](materials/cases.json)
> （`normal` / `counterexample` / `recovery` 三组）；本仓库的
> [`test/checks.mjs`](test/checks.mjs) 逐组调用真实 Go 服务与浏览器同款核心逻辑。

## 快速启动

需要 Go 1.24+（开发环境使用 Go 1.26）与 Node.js 20+（仅检查脚本使用）。

```bash
# 1) 启动 Go 服务（默认监听 127.0.0.1:18080，工作副本在 ./.hexedit-data/）
go run .

# 或构建后运行
go build -o bin/hexedit .
./bin/hexedit
```

浏览器打开 <http://127.0.0.1:18080> ，点击 **「载入演示样本」** 即可开始。

环境变量：

| 变量 | 默认 | 说明 |
| --- | --- | --- |
| `HEXEDIT_ADDR` | `127.0.0.1:18080` | 监听地址（仅本机回环） |
| `HEXEDIT_DATA_DIR` | `./.hexedit-data` | 会话工作副本根目录（`sessions/<id>/{original.bin,work.bin,meta.json}`） |

也可以直接 `npm start`（等价 `go run .`）。

## 浏览器操作说明（真实演示步骤）

### 0. 打开副本（二选一）

- **选择文件…**：在系统文件选择器中选入培训用固件副本（≤ 16 MiB；不限制扩展名）。
  文件以原始字节上传到本机 Go 服务，服务创建独立会话目录并保存 `original.bin`
  （基线）与 `work.bin`（可编辑工作副本）。页面不会、也无法访问任何真实设备。
- **载入演示样本**：内置 20 字节样本
  `00 7F 80 FF 46 49 52 4D 57 41 52 45 2D 56 31 2E 30 2E 30 0A`
  即首行 `00 7F 80 FF FIRMWARE-V1.`、末行只有 4 字节 `0.0\n` 的**不完整末行**。
- **16 MiB 压测样本**：Go 端生成恰好 `16 MiB` 的确定性数据，用于观察虚拟滚动
  （DOM 中始终只有视口附近约几十行，而不是 1,048,576 行）。

### 1. 两个同步视图与定位

- 左侧（或左栏）**十六进制视图**：每行 16 字节，每字节两个半字节格；
  右侧 **ASCII 视图**：同样 16 列，行高/行序与 Hex 完全一致，滚动双向同步、
  选区与光标共享同一状态。
- ASCII 中不可打印字节（含 `00`、`7F`(DEL)、`80`、`FF`、`0A`）一律显示为
  **点 `.`**（灰色），但每个点都是带 `data-offset` 的真实字节格——
  **点击任意点**，两个视图的光标都会定位到该原始偏移（见
  `test/browser-demo.mjs` 第 1 组断言）。
- 鼠标：单击定位；按住拖动或 **Shift+点击** 形成区间选区；
  工具栏「跳转」可输入十六进制偏移（如 `20` 或 `0x20`）并滚动到该行。
- 工具栏视图布局可切换 **双视图 / 仅 Hex / 仅 ASCII**。

### 2. 半字节事务（核心约定，对应 `normal` 与 `counterexample`）

在 Hex 视图中点击某个字节定位光标后：

1. 输入**第一个**十六进制数字（`0–9 A–F`）：该半字节只以琥珀色波浪下划线
   显示**预览**（`nib.preview`），状态条提示「半字节预览 高位=…」，
   **不产生任何提交、Go 保存字节不变、撤销深度不增加**。
2. 输入**第二个**数字：两个半字节组合成**一个完整字节**，只发送**一次**
   `POST /api/sessions/<id>/byte`，作为**一个撤销步骤**落盘。
3. 以下任一动作都会**取消未完成半字节**，且**不自动补零**：
   - 移动光标（方向键、Home/End、点击其他字节、拖动）；
   - 切换视图布局（双视图/仅 Hex/仅 ASCII）或点击另一个视图；
   - 切换编辑模式（覆盖 ↔ 插入，或按 `Insert` 键）；
   - 按 `Esc`。
   取消后预览消失，服务端与 `work.bin` 均无变化。

材料用例的等价手动操作：

- **normal**：载入字节 `12` 的副本 → 光标在偏移 0 → 按 `A`
  （只看到 `A?` 半字节预览）→ 按 `→` 移动光标 → 预览取消；
  「下载工作副本」或检查 `work.bin`，内容仍是 `12`。
- **counterexample**：打开字节为 `12` 的副本 → 光标置于文件末尾（偏移 1 的
  虚线 EOF 格），模式保持**覆盖** → 依次按 `A`、`B` → 末尾完整字节 `AB`
  被提交；覆盖模式在文件末尾输入完整字节按**追加**处理，结果为 `12 AB`；
  按一次 `Ctrl/Cmd+Z`（或点「撤销」）即还原为 `12`，光标恢复到操作前的
  `{1,1}`。两次按键不会被拆成两步撤销。

### 3. 覆盖 / 插入 / 区间删除 / 撤销

- 模式开关：**覆盖 Overwrite**（替换光标处字节；EOF 处完整输入=追加）与
  **插入 Insert**（在光标处插入一个字节，后续字节后移）；`Insert` 键切换。
- ASCII 视图中键入可打印字符（`0x20–0x7E`）直接写入一个字节（一键一字节）；
  不可打印字符仍通过 Hex 半字节输入。
- **区间删除**：在任一视图拖选或 Shift+点击选出 `[start,end)` 区间，
  点「删除选区」或按 `Delete`/`Backspace`。删除后**选区折叠到被删起点**
  `start`，Hex、ASCII 与 Go 的 `work.bin` 立即一致（删除经 API 原子落盘后
  重新拉取可见行窗口）。折叠光标下按 `Backspace`/`Delete` 可删单个相邻字节。
- **撤销**：工具栏「撤销」（显示步数）或 `Ctrl/Cmd+Z`。撤销栈在 Go 端按操作
  记录（字节提交 / 区间删除，含操作前选区 `selBefore`）；撤销时恢复字节并把
  浏览器选区还原为**操作前选区**。例如删除 `00 11 22 33` 的 `[1,3)` 得到
  `00 33`（选区折叠@1），撤销后恢复 `00 11 22 33` 与原区间 `[1,3)`。
- 「下载工作副本」导出 Go 当前保存的 `work.bin`（文件名沿用用户选入的名字，
  支持 UTF-8 文件名）；「关闭会话」删除该会话目录。
- 所有变更经一条串行队列提交，快速连续输入的完整字节与撤销不会乱序。

### 4. 大文件与性能

- 行数据按窗口分页：`GET /api/sessions/<id>/rows?start=<行>&count=<n>`
  （每页 ≤ 256 行）；浏览器 `RowCache` 只缓存视口 + 6 行 overscan，
  滚动时按 `requestAnimationFrame` 增量渲染，两个视图共享同一行缓存与
  滚动同步；16 MiB（1,048,576 行）下 DOM 行节点始终只有几十个。

## 自动化检查

```bash
# 材料完整性（校验 materials/ 哈希）
node task_support/check-inputs.mjs

# 规定的检查入口：运行 test/checks.mjs 的 normal / counterexample / recovery 三组
node task_support/run-checks.mjs

# Go 单元/HTTP 测试（引擎三用例、插入、样本形状、16MiB 分页、handler 全链路）
go test ./...

# 前端 DOM ID 与标记一致性静态检查
node scripts/check-dom-ids.mjs
```

`test/checks.mjs` 会自动 `go build` 并在 `127.0.0.1:18080` 启动真实服务
（若已设置 `HEXEDIT_BASE_URL` 则复用外部服务；也可用 `HEXEDIT_SERVER_BIN`
指定预构建二进制、`HEXEDIT_TEST_PORT` 改端口）。三组检查分别：

- `normal`：上传 `12` → 验证首数字预览不落库、移动/切模式取消、`work.bin`
  仍为 `12`；并校验演示样本的 `00/7F/80/FF`、4 字节末行与点映射；
- `counterexample`：核心状态机走完 `A` 预览 → `B` 提交一个 `0xAB`
  （EOF 覆盖追加），断言服务端恰好 1 次字节操作、`work.bin=12ab`、
  一次撤销还原 `12` 与选区 `{1,1}`；
- `recovery`：`00112233` 删除 `[1,3)` → `0033` 且 `selAfter={1,1}`，
  行视图/下载/`work.bin` 三方一致，撤销恢复四字节与 `[1,3)`；
  并校验 16 MiB 样本的分页与行数。

真实浏览器演示脚本（可选，需要 Playwright）：

```bash
npm i -D playwright && npx playwright install chromium
node test/browser-demo.mjs            # 自动构建并启动 Go 服务，驱动真实 Chrome
# 或复用已运行的服务：HEXEDIT_BASE_URL=http://127.0.0.1:18080 node test/browser-demo.mjs
# 或使用系统 Chrome：CHROME_PATH="/Applications/Google Chrome.app/Contents/MacOS/Google Chrome" node test/browser-demo.mjs
```

脚本会在 `.demo-artifacts/` 保存各阶段截图。另有三个不依赖端口/浏览器的自检：
`node scripts/check-dom-ids.mjs`（DOM ID 一致性）、
`node scripts/mock-checks-selftest.mjs`（用同构 API 桩执行 `test/checks.mjs` 全部 90 条断言）、
`node scripts/app-shim-selftest.mjs`（DOM 桩中真实加载执行 `web/app.js` 并走通全部交互）；
`node scripts/cdp-smoke.mjs` 用 CDP 管道驱动系统 Chrome + API 桩做真实浏览器接线自检；
`bash scripts/demo.sh` 是真实 Go 服务的命令行走查。

## HTTP API 一览

| 方法 | 路径 | 说明 |
| --- | --- | --- |
| `GET` | `/api/health` | 健康检查、上限、数据目录 |
| `POST` | `/api/sessions?name=<文件名>` | 原始字节体上传，创建 Go 工作副本（≤16 MiB） |
| `POST` | `/api/sessions/sample` | `{"kind":"firmware"}`（默认）或 `{"kind":"large"}` |
| `GET` | `/api/sessions/{id}` | 会话元数据 |
| `DELETE` | `/api/sessions/{id}` | 关闭并删除会话目录 |
| `GET` | `/api/sessions/{id}/rows?start=&count=` | 虚拟行窗口（`bytes` 为 0..255 数组，末行可 <16） |
| `POST` | `/api/sessions/{id}/byte` | `{offset,value,mode:"overwrite"\|"insert",selBefore}` 提交**一个**完整字节 |
| `POST` | `/api/sessions/{id}/delete` | `{start,end,selBefore}` 区间删除，返回 `selAfter={start,start}` |
| `POST` | `/api/sessions/{id}/undo` | 撤销最近一步，返回 `op`（含 `selBefore`）与新 `size` |
| `GET` | `/api/sessions/{id}/undo` | `{depth}` 撤销步数 |
| `GET` | `/api/sessions/{id}/download` | 下载当前 `work.bin` |

所有响应为 JSON（下载除外），错误为 `{"error":"..."}` 与合适状态码；
静态资源由 `go:embed web` 嵌入二进制，并带严格 CSP
（`script-src 'self'`，无内联脚本）、`nosniff`、`frame-ancestors 'none'` 等头。

## 代码结构

```
main.go                 进程入口、地址/数据目录配置
api.go                  路由、DTO、HTTP handler、静态资源与 MIME
middleware.go           安全头、访问日志、panic 恢复
internal/hexedit/
  engine.go             权威引擎：字节切片、操作栈、撤销逆运算、原子落盘、会话 Store
  sample.go             20 字节演示样本与 16 MiB 模式样本
  engine_test.go        三组材料用例 + 插入/分页/样本/上限测试
server_test.go          不监听端口的 handler 全链路测试（httptest.Recorder）
web/
  index.html            页面结构（工具栏/状态条/着陆页/双虚拟视图）
  styles.css            主题与虚拟行几何（--row-h 与 app.js ROW_H 同步）
  core.js               纯状态机：半字节事务、选区、模式、行派生（浏览器与 Node 检查共用）
  app.js                虚拟滚动、双视图同步、指针/键盘、串行变更队列、API 同步
samples/firmware-sample.bin  生成好的演示样本（go run ./cmd/mksample 可再生成）
cmd/mksample/main.go    样本生成器
test/checks.mjs         任务规定的三组检查（normal/counterexample/recovery）
test/browser-demo.mjs   Playwright 真实浏览器演示
scripts/                demo.sh、cdp-smoke.mjs、check-dom-ids.mjs
task_support/           任务自带的材料/检查入口（未改动）
materials/              需求与公开用例（未改动）
```

## 安全边界说明

- 服务只监听回环地址；会话 ID 为 16 字节随机十六进制，且严格白名单校验，
  不存在路径穿越；上传大小限制 16 MiB。
- Go 端不包含任何设备通信、Shell 执行、外部网络或用户文件解析逻辑；
  写入的只有会话目录下的 `work.bin`/`original.bin`/`meta.json`，
  每次编辑经临时文件 + `rename` 原子替换。
- 前端无第三方脚本、无内联事件/脚本，CSP 限定同源；文件仅通过浏览器
  File/Form 字节流上传到本机服务。
- 本仓库开发与验证在一个**禁止本地端口绑定**的 macOS 沙箱中完成：
  `go test ./...`（含用 `httptest.ResponseRecorder` 直驱全部 handler 的
  端到端测试）、`node task_support/check-inputs.mjs`、`node scripts/check-dom-ids.mjs`
  与 `core.js` 的 Node 场景验证均通过；活服务器/真实 Chrome 浏览器步骤需在
  允许 `sandbox.network.allowLocalBinding` 的环境运行（或直接在普通终端执行
  上面的启动与演示命令）。
