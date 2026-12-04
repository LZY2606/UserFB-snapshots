# 死键布局编辑器 · 有限状态表（Go 校验服务 + 浏览器编辑器/模拟器）

面向多语种输入训练的老师自定义键盘布局工具：重点是**死键（dead key）与组合序列**。
布局是一张有限状态表——普通键直接输出文本；死键进入前缀状态；后续键可以继续前缀或提交字符串。
**不修改操作系统键盘、不接入任何输入法 SDK、不连接在线服务**；编辑器、模拟器、校验服务全部在本机运行。

材料 `materials/cases.json` 的三个公开场景（`normal` / `counterexample` / `recovery`）都有等价的界面动作与自动化断言，
内置示例即材料中的 **acute 重音布局（回退 `´`）与 root→acute→double 双前缀布局**，并覆盖 Shift 层。

## 1. 启动

工具链：Go 1.22+（开发机使用 Go 1.26）、Node.js 18+（仅用于材料/检查脚本；前端零依赖、无需 `npm install`）。

```bash
# 方式一：一键脚本（仓库根目录）
./start.sh            # 默认 http://127.0.0.1:8090 ，可加端口参数 ./start.sh 9000

# 方式二：直接用 Go
go run ./server -addr 127.0.0.1:8090 -web web

# 方式三：npm 脚本
npm run serve
```

然后用浏览器打开 **http://127.0.0.1:8090** 。页面右上角服务胶囊显示
“Go 校验服务已连接”即表示浏览器与 Go 校验 API（`POST /api/validate`、`GET /api/health`）同源连通。
服务只绑定本机回环地址；也可用 `-addr :8090` 监听其他地址（请自行注意网络边界）。

> 若只运行 `node task_support/run-checks.mjs`，不需要启动 Go 服务——检查直接导入浏览器同款引擎 `web/engine.mjs`。

## 2. 浏览器操作说明（真实演示步骤）

打开页面后右栏是**模拟键盘**（含默认层/Shift 层双标签键帽、Shift 锁定、Esc、⌫、候选高亮），
左栏是**布局编辑器**（布局信息、状态表、边表、Go 校验结果）。页面底部卡片有同样的脚本。

### 场景 A — normal：未匹配普通键先输出回退，再回根处理（对应 materials/cases.json: normal）

1. 点“载入材料示例”（首次打开已是该示例）。
2. 在模拟键盘点默认层的 `'`（Quote 键，键帽下方主标签 `'`）。
   - 预览区出现前缀状态 **acute（急性重音前缀）**、回退文本 `´ (U+00B4)`，以及候选 `a→á、e→é …`、`⇧'→双前缀`；
   - 正文区仍为空——前缀未完成时页面只显示候选预览，回退文本不会提前写入正文。
3. 点 `x`（acute 状态没有定义 KeyX 边）。
   - 正文得到 **`´x`**（码位行显示 `U+00B4 U+0078`），状态回到根；
   - 事件轨迹记录：“前缀「acute」中按 x 无匹配边 → 先输出回退 `´`，回根重处理：根状态普通输出 `x`”。

### 场景 B — counterexample：Backspace 回退一级，不删正文（对应 counterexample）

1. 先点 `a`、`b`，正文为 `ab`（已提交正文）。
2. 点 `'` 进入 **acute**；点屏幕键盘左侧/右侧 **Shift** 键帽使其点亮（锁定 Shift），再点 `'`（Shift 层 Quote 即 `"`），
   沿真实边 `root → acute → double` 进入**双前缀状态**（预览标题为 double，候选为 `a→á̈ …` 等叠加组合）。
3. 点键盘内 `⌫ Backspace` 键帽（或键盘上方“⌫ 回退一级”按钮）：
   - 预览状态从 double 回到 **acute**（前缀栈弹出一级）；
   - 正文仍是 **`ab`**，一个字符都没有被删除。
4. 再点一次 `⌫`：回到根状态，正文依旧 `ab`（根状态下的 Backspace 才按常规删除最后一个已提交字符）。

### 场景 C — recovery：切换布局层取消前缀，不输出回退（对应 recovery）

1. 点 `'` 进入 acute（预览显示 `´`）。
2. 点预览/键盘上方的层分段开关 **“Shift 层”**（这是“切换布局层”动作，不是单次 Shift 修饰）。
3. 前缀立即取消、回到根，正文保持空——**没有任何 `´` 输出**；分段开关停在 Shift 层，
   此后点 `'` 会走 Shift 层死键边进入 **diaeresis（¨）**，再点 `A`（Shift 层）提交 `Ä`。

补充控制：**Esc** 随时丢弃整个前缀且不输出回退；物理键盘在焦点不位于左侧输入框时可直接按键
（`Shift` 按住、`Esc`、`Backspace`、字母数字均按 `KeyboardEvent.code` 映射，与操作系统键盘布局无关）；
在左侧编辑框内打字不会被模拟器劫持。

### 编辑器与校验演示

- **改状态**：“＋ 添加前缀状态”生成稳定 id（`st_xxxx`），可改名称与 fallback；根状态不可删，被边引用的状态需先删边。
- **改边**：边表用“默认层 / Shift 层”页签过滤；每行可选来源状态、层、按键 code（下拉或“拾取”后点屏幕键盘）、
  类型（`prefix` 选目标状态 / `commit` 填提交字符串与提交后状态）、删除。
- **重复边拒绝保存**：在默认层页签给 `root / default / Quote` 再加一条边（或把任意 root 边的按键改成 Quote）。
  该行立即变红并提示冲突；约 0.3 秒后 Go 校验面板给出 `duplicate-edge`（error）；点“保存布局”会弹出
  “校验未通过……已拒绝保存”，布局**不会**写入 localStorage。
- **不可达状态 / 无出口环**：添加一个不连线的状态 → Go 报告 `unreachable-state`（warning，不阻止保存）；
  构造 `a↔b` 两个只互相 prefix 的状态环且没有任何 commit 边 → 报告 `dead-cycle`（error，拒绝保存）。
  若环上存在可达的 commit 出口则不误报（自动化断言覆盖这一对反例）。
- **保存重开身份不变**：校验通过后“保存布局”写入浏览器 `localStorage`（键 `deadkey-studio:layout:v1`）；
  刷新页面后原样恢复，所有状态/边 id 与保存前完全一致。也可用“导出 JSON”下载、“导入 JSON”恢复（导入后需再点保存）。
- “载入材料示例”随时恢复内置种子（固定 id：`root / acute / diaeresis / double / tilde` 与 `ed-*` 边 id）。

## 3. 自动化检查

```bash
# 材料完整性（sha256 校验 materials/）
node task_support/check-inputs.mjs          # INPUT_MATERIALS_OK

# 任务要求的检查入口：运行 test/checks.mjs 的三组 checks
node task_support/run-checks.mjs            # APPLICATION_CHECKS_OK
#   normal        18 条断言：´x 回根 + Shift 层死键/大写提交覆盖
#   counterexample 20 条断言：root/acute/double 路径 + Backspace 回退正文不变
#                             + duplicate-edge / unreachable-state / dead-cycle 及有出口环对照
#   recovery      18 条断言：switch-layer 取消前缀无 ´、Esc 等价语义、保存重开状态身份
```

`test/checks.mjs` 直接导入浏览器与 Node 共用的真实实现 `web/engine.mjs`（FSM 运行时 + 同规则校验器 + 种子布局），
每组都调用真实实现并执行多条 `c.equal` / `c.ok` 断言。

Go 校验服务另有单元/HTTP 链路/静态资源测试（不依赖真实端口，使用 `httptest.ResponseRecorder`）：

```bash
go test ./server/              # ok deadkey-studio/server
go vet ./server/
node scripts/export-seed.mjs   # 重新导出 server/testdata/seed-layout.json（Go 测试读取同一份浏览器种子）
```

## 4. 目录结构

```
README.md                 本文件（启动命令 + 浏览器操作说明）
package.json              npm 脚本（check / serve / test:go / build:go）
start.sh                  一键启动 Go 服务并托管 web/
go.mod                    Go 模块 deadkey-studio（无第三方依赖）
server/
  main.go                 HTTP 服务：GET /api/health、POST /api/validate、静态托管 web/
  validate.go              有限状态表校验（重复边 / 悬空引用 / 可达性 / Tarjan SCC 死环）
  validate_test.go        校验规则与 HTTP handler 测试
  seed_fixture_test.go    用 web 种子导出的 testdata/seed-layout.json 校验 Go 规则一致性
  static_test.go          静态资源与 MIME 测试
  testdata/seed-layout.json  由 scripts/export-seed.mjs 从 web/engine.mjs 导出
web/
  index.html              编辑器 + 模拟器页面结构
  styles.css              样式（无外部字体/CDN）
  engine.mjs              纯 ES 模块：种子布局、键表、validateLayout、createSession 运行时
  app.js                  DOM 装配：编辑、校验调用、键盘模拟、预览、轨迹、localStorage、导入导出
test/checks.mjs           任务要求的 checks 数组（normal / counterexample / recovery）
materials/                任务材料（cases.json 三场景、requirements.md、manifest.json）
task_support/             材料检查与检查入口（不修改）
scripts/export-seed.mjs  种子布局 → Go 测试夹具导出
```

## 5. 状态表语义与校验规则（实现约定）

- 布局：`{ layers:[{id:'default'|'shift'}], states:[{id,name,root,fallback}], edges:[{id,from,layer,code,kind,to,output}] }`。
  按键事件以物理键 `code`（`KeyboardEvent.code`，如 `Quote`、`KeyX`）+ 层（`shift` 与否）定位边，与操作系统布局无关。
- 会话维护已提交正文 `doc` 与前缀栈 `stack`（栈底为根状态，如 `['root','acute','double']`）。
- `press` 顺序：控制键（Esc/Backspace）→ 当前栈顶状态按 `(from,layer,code)` 查边：
  `prefix` 压栈；`commit` 追加 `output` 并转到边目标（示例均回 root）→
  当前前缀无匹配边时，先把**当前前缀状态的 fallback** 追加进正文、栈重置到根，再按根状态处理同一键
  （根边可能又是死键，则进入新前缀）→ 根状态仍无边则按键表输出该层恒等文本（普通键直接输出）。
- `Escape`：清空前缀栈，不输出 fallback。`Backspace`：栈深 >1 时弹一级且不动 `doc`；在根状态时删除正文末字符。
- `switchLayer(layer)`（层分段开关）：清空前缀栈且不输出 fallback，并切换模拟器当前层；
  而按键事件上的 Shift 修饰只决定该次按键解析哪一层的边，**不**取消前缀。
- 校验发现：
  - `duplicate-edge`（error）：同一 `(from,layer,code)` 多条边 —— 唯一明确拒绝保存的编辑冲突；
  - `dangling-edge` / `missing-root` / `missing-layer` / `duplicate-state-id` / `bad-kind` / `commit-no-output`（error）；
  - `unreachable-state`（warning）：从根沿所有边 BFS 不可达；
  - `dead-cycle`（error）：Tarjan 求 SCC，含环 SCC 若沿边闭包到达不了任何 `commit` 边即判为“无提交出口的环”。
  - `POST /api/validate` 返回 `{ valid, findings:[{code,severity,message,...}] }`；`valid` 仅在无 error 时为 true。
  浏览器编辑时另有 `web/engine.mjs` 的同规则即时镜像用于行内高亮与服务不可达兜底，保存的权威判定来自 Go 服务。

## 6. 隐私与离线

页面不引用任何 CDN / 字体 / 统计脚本；Go 服务仅监听本机；布局数据只保存在浏览器 localStorage 或用户导出的 JSON 文件中。
所有状态机运算在浏览器内完成，Go 服务只做本地校验与静态托管。
