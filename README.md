# 触读缩写的双视图消歧编辑

特教课程的演示应用：左侧原文、右侧触读单元，用教材作者提供的规则表展示
**“原文缩写后为什么不能直接逐格反译”**。

> 这是**课程自定义编码**，不宣称符合任何通行盲文标准，也不调用任何翻译服务。
> 规则表由教材作者提供，程序不按语言猜测含义。

## 启动

需要 Go 1.22+ 与支持 `Intl.Segmenter` 的浏览器（Chrome / Edge / Safari / Firefox 现代版）。

```bash
go run ./cmd/editor                 # http://127.0.0.1:8765
go run ./cmd/editor -addr 127.0.0.1:9090 -data ./data -web ./web
```

打开 <http://127.0.0.1:8765>。页面打开时会连接本地保存服务；若服务未启动，
仍可用内置示例做只读演示，保存按钮会提示启动命令。

> 如果运行环境禁止进程监听本地端口（部分沙箱会以 `EPERM` 拒绝 `listen`），
> 可以改用纯静态预览（无持久化 API）：`node web/serve.mjs 8765`。

### 浏览器操作说明（真实演示步骤）

1. **载入示例**：点「载入示例」，输入 `lesson-basic`。左侧显示 `ab abc ab`，
   右侧出现 6 个触读单元：首、尾两处 `ab` 命中整词规则 `ab-whole`（cells `⠁⠃`），
   中间的 `ab` 位于词内，命中普通规则 `ab-any`（cells `⠁`）。
2. **追踪原文**：点右侧第一个单元，下方检查器显示原文字符区间 `[0,2)`、
   字素 2 个，并提示缩写单元只能整体选择。
3. **相邻改动导致整词失效**：在左侧把第一处 `ab` 后插入 `c`（得到 `abc abc ab`）。
   右侧立即重算：第一段不再出现 `ab-whole`，而是词内 `ab` 的普通单元与逐字素的
   未编码单元；状态提示“#0 的映射改变/整词规则失效”。此后任何基于旧单元列表的
   反向写回都会报 `STALE_MAPPING`（core 的 `mapUnitsChecked`/`checkMapping`
   拒绝复用旧区间）。
4. **同一 cells，不同原文**：点「载入示例」，输入 `lesson-ambiguous`。
   规则里 `ab-any` 与 `x-any` 共用 cells `⠁`。选中中间的空白单元（`⠀`），
   在「整段替换为 cells」里输入 `⠁` 并点替换：这段 `⠁` 同时对应 `ab`、`x`
   和字面 `⠁`，右侧列出候选并**要求确认**，不会自动选第一个
   （原来的空白解释已经不再合法，所以不适用“保留旧解释”）。
   要直观看到同一 cells/两个 source，可在载入 `lesson-basic` 后点选正文
   中间词内的 `ab`（`ab-any`，cells `⠁`），它的候选列表同时包含 `a-any`
   产生的单个 `a` 等合法解释；确认后才写回并记录选择。
5. **人工消歧**：在确认面板点「x」。原文写回为 `abxx`（右侧不再是空格），
   右栏「人工消歧记录」出现 `⠁ → x`。点「保存」后再刷新页面、
   从文档下拉框重新打开该文档，规则版本、原文和消歧选择保持一致。
6. **同一 cells/两个 source 的直观样例**：载入 `lesson-basic` 后，中间的
   `ab`（`ab-any`）与 `a-any` 都产出 cells `⠁`。选中中间的 `ab` 单元，在
   「整段替换为 cells」里保持输入 `⠁`：它在词内上下文中仍推出 `ab`，所以
   默认保留原解释；改成别的 cells 或改变相邻文字后，候选列表会同时出现
   `ab`、`a` 和字面 `⠁`，必须点选一个才会写回。

## 规则模型

每条规则：`{ id, source, cells, priority, wholeWord }`（`priority` 省略为 0，
`wholeWord` 省略为 false）。`source` 非空；`cells` 为 1–3 个 Unicode 盲文区码点
（U+2800–U+28FF）；`id` 全局唯一。

- **正向选择顺序**：最长 `source`（按**字素簇个数**计）→ `priority` 大者 →
  规则 `id` 字典序小者。`source` 按完整字素簇比较，不做 Unicode 归一化。
- **wholeWord**：只在两侧相邻字符都不是 ASCII 字母（`A-Z`/`a-z`）时生效；
  标点、数字、汉字和文本两端都算词边界。
- **未匹配字符**：逐字素簇保留为显式的“未编码单元”（`kind: "unencoded"`），
  它的 cells 就是该字素本身，不会被悄悄丢弃或合并。
- **可追溯**：每个单元带 `[start,end)` 原文字符区间，由浏览器
  `Intl.Segmenter` 字素簇定位；缩写产生的单元只能整体选择、整体替换。
- **取最长时，规则可以在任意字素边界开始对齐**：只要在该位置 `source` 与原文
  完整匹配即参与竞争。
- 材料 `materials/cases.json` 中的规则省略了 `id`，导入时会按文档顺序补成
  稳定且唯一的 `rule-000`、`rule-001`，保持同值决胜的确定性。

## 反向（cells → 原文）

- 输入 cells 会枚举**全部候选原文**（不同规则共用同一段 cells、或规则 cells
  与字面字素混排都可能产生多个候选）。
- 若当前原文解释仍在候选内 → 默认保留（`keep`）。
- 否则列出候选并要求用户确认（`confirm`）；即使只剩一个候选、或用户还没有
  任何旧解释，也不会静默选择。
- 反向写回前先经过 `checkMapping`：重新编码当前原文并与待写单元列表逐项比对，
  相邻文字改动使整词规则失效后，旧映射报 `STALE_MAPPING`，不能继续写回。
- 反向编辑只替换一个或多个**完整映射单元**；截断某条缩写产生的 cells 会被
  `SPLIT_RULE` 拒绝。

## 持久化

`PUT /api/docs/:id` 保存 `{ schema, id, name, rules, text, choices }`：
规则表（含规则版本摘要）、原文、每一条人工消歧选择（cells、选定 source、
当时的候选、时间）。服务端再次校验规则约束并以原子方式写入 `data/:id.json`。
重新打开时原文、右侧单元、规则版本与消歧记录一致。

| 接口 | 说明 |
| --- | --- |
| `GET /api/docs` | 列出已保存文档（按保存时间倒序） |
| `GET /api/docs/:id` | 读取文档 |
| `PUT /api/docs/:id` | 校验并保存文档 |
| `DELETE /api/docs/:id` | 删除文档 |
| `GET /api/health` | 健康检查 |

## 代码结构

```
cmd/editor/main.go      启动本地服务
internal/state/         规则/文档校验、规则版本摘要
internal/store/         文档原子持久化
internal/server/        静态文件 + JSON API
web/core.js             共享领域核心（正向、反向候选、映射新鲜度、编辑）
web/session.js          双视图状态机与人工确认流程
web/app.js              浏览器界面（仅渲染与事件）
web/samples.js          内置教材示例（含同一 cells/两个 source）
test/checks.mjs         normal / counterexample / recovery 三组检查
test/dom-smoke.mjs      界面静态接线检查（DOM id、导入、未定义调用、运行时桩）
test/preview-smoke.mjs  静态预览文件完整性
test/state-smoke.mjs    文档与消歧选择往返
```

## 测试

```bash
go test ./...                    # Go：校验、持久化、API
node task_support/check-inputs.mjs
node task_support/run-checks.mjs  # 导出 checks（normal/counterexample/recovery）
node test/dom-smoke.mjs          # 可选：DOM id / 导入 / 未定义调用 / 运行时接线
node test/preview-smoke.mjs      # 可选：静态预览文件完整性
node test/state-smoke.mjs        # 可选：文档与消歧选择往返
```

`test/checks.mjs` 直接导入浏览器使用的同一份 `web/core.js`、`web/session.js`
并调用真实实现；三组都包含实际断言，且 `normal` 组附带上述真实浏览器演示步骤。
