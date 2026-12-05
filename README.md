# 补丁审阅器：重复上下文定位与本地挑补丁

维护人员要把旧分支的几个补丁块挑进**改过的配置示例**：文件里常有两段完全相同的说明，
前置插入的无关行会造成行号偏移，多个补丁块还可能区间重叠。本仓库提供一个
**本地补丁审阅应用**：浏览器三栏（基线 / 补丁 / 工作副本），Go 标准库负责
LCS 映射、歧义判定、批量规划、原子写盘与撤销；全程离线，不接在线服务或账号。

实现语言：Go（标准库，无第三方依赖）+ 原生 JavaScript（无构建步骤、无前端框架）。
核心实现、测试与示例不使用 Python。输入格式与公开样例在 `materials/`。

## 快速开始

前提：Go 1.22+（开发机验证版本 go1.26）、Node.js 18+（仅运行材料/检查脚本用）。

```sh
# 1) 材料完整性检查（只读校验 materials/ 的哈希）
node task_support/check-inputs.mjs

# 2) 启动浏览器应用（构建后用临时副本承载 examples，演示写盘不污染原件）
./scripts/demo.sh
#   然后浏览器打开终端打印的 http://127.0.0.1:8787/
```

也可以直接运行（以仓库为工作区，页面里的示例路径即 `examples/...`）：

```sh
go run ./cmd/patchreview serve -addr 127.0.0.1:8787 -root "$PWD" -state-dir .patchreview-state
```

浏览器操作的完整逐步演示（四个示例的预期行号与按钮）见
[`docs/BROWSER_DEMO.md`](docs/BROWSER_DEMO.md)。要点：

1. 页面自动载入 **重复段落** 示例并分析；出现两个同权候选时，必须在补丁卡片
   （或右侧工作副本蓝色高亮行）中**选择位置**，未选择前“确认写入”禁用、不写盘。
2. 选择后看“应用预览”标签的行号；确认后点“确认写入（原子）”，回执给出
   写入前后 sha256、备份路径与最终区间。
3. 点“撤销上次写入”用首次写入前的逐字节备份原子恢复。
4. 工具栏可切换 **相邻块**（`[4,5]` 与 `[6]` 首尾相接，批量应用）、
   **混合行尾**（CRLF/LF 与末尾无换行保持原样）、**重叠拒绝**（整批拒绝）。

命令行等价流程（脚本化，`test/checks.mjs` 就是这样调用真实实现的）：

```sh
go build -o .build/patchreview ./cmd/patchreview
.build/patchreview analyze --base examples/duplicate-paragraph/base.conf \
  --work examples/duplicate-paragraph/work.conf --patch examples/duplicate-paragraph/patch.json
# 歧义时选择候选起始行（块序号从 0 开始）：
.build/patchreview apply ... --choose 0=6 --state-dir .patchreview-state
.build/patchreview undo --work examples/duplicate-paragraph/work.conf --state-dir .patchreview-state
```

退出码：`0` 成功；`3` 歧义待选；`4` 区间重叠；`5` 无法定位；`2` 用法/IO 错误；
`6` 没有撤销备份。`analyze` 始终输出完整计划 JSON（歧义也是正常结果）。
`bash scripts/cli-walkthrough.sh` 会在临时副本上把四个示例的流程与字节断言跑一遍。

## 简化行补丁格式

与 `materials/cases.json` 中 `hunk: [2, "x", "y"]` 的形状一致。补丁文件为 JSON：

```json
{
  "format": "line-patch/1",
  "hunks": [
    [2, "x", "y"],
    [[5, 7], ["旧行1", "旧行2"], ["新行1", "新行2"]]
  ]
}
```

- 元组三项：`[基线区间, 旧行, 新行]`。区间可以是单个基线起始行
  （止点按旧行行数推导），或 `[起, 止]`（1-based 闭区间）。
- 旧行/新行可以是字符串（内含 `\n` 表示多行）或字符串数组；行内容**不含行尾分隔字节**。
- 另支持等价的纯文本形式：`@@ 2 @@` 后接 `-旧行` / `+新行`，多块用多个 `@@`
  （`@@ 5-7 @@` 表示区间）。不需要兼容任何 git patch 扩展。

## 关键语义（对应 materials/requirements.md）

- **字节忠实的行模型**：`internal/patch/lines.go` 把文件拆成 `Text + EOL`
  （`\n` / `\r\n` / 末行无终止符 `""`），拼接可逐字节还原；内容匹配只比 `Text`。
- **LCS 映射定位**：`lcs.go` 用前缀/后缀 LCS 表，对每个旧行块枚举所有
  既能精确匹配内容、又能嵌入某个**最优**基线↔工作 LCS 对齐的工作区间
  （条件 `pref[a][s] + len(old) + suff[b][e] == LCS`）。前面插入无关行的偏移
  由映射吸收——材料 normal 场景中基线第 2 行 `x` 因此定位到工作第 3 行，
  而不是按原行号替换第 2 行的 `head`。
- **歧义人工选位**：若同一块有多个可行目标区间（如材料 counterexample 的
  工作副本 `["x","a","x"]` 给出候选 `[1,3]`），计划状态为 `ambiguous`，
  UI/CLI 要求显式选择；系统绝不静默取第一个。
- **同初始副本求区间 + 重叠整批拒绝**：所有块的目标区间都在**同一个初始工作副本**
  坐标上计算，两两检查闭区间相交（共享任一行即重叠，材料 recovery 的
  `[[2,4],[4,5]]` 重叠于第 4 行）；重叠时不备份、不写盘。首尾相接
  （如 `[2,3]` 与 `[4,5]`）允许。
- **预览行号 ↔ 最终位置 ↔ 撤销对应**：`RenderPreview` 按初始坐标拼接并累计
  位移，给出每行预览号与每块在结果文件中的 `finalInterval`；apply 回执返回同一
  区间；写入后磁盘行号与预览一致。
- **行尾与 EOF 保持**：未改动行直接复制原始 `Text+EOL`；新行按位置继承被替换
  跨度的行尾，多出的新行取最后一个旧行的行尾，因此文件末尾有无换行保持原样。
  混合行尾示例有逐字节测试。
- **原子写入与撤销**：`Apply` 先把原始字节写入状态目录的备份
  （`manifest.json` 记录绝对路径键、sha256、文件模式；首次 apply 的备份不会被
  重复 apply 覆盖），再在目标同目录写临时文件、`chmod`/`fsync`、`os.Rename`
  原子替换。`Undo` 把备份同样原子写回并清除清单条目。

## 目录结构

```
cmd/patchreview/        命令行入口：analyze / apply / undo / serve
internal/patch/         核心：行模型、补丁解析、LCS、规划、应用/备份/撤销（含 Go 测试）
internal/server/        标准库 HTTP API 与静态资源服务（handler 级测试）
web/                    浏览器 UI：index.html / app.js / styles.css（go:embed 进二进制）
examples/               四个示例：duplicate-paragraph、adjacent-hunks、mixed-eol、overlap-reject
docs/BROWSER_DEMO.md    真实浏览器演示步骤与预期行号
scripts/demo.sh         构建并启动应用（临时副本工作区）
scripts/cli-walkthrough.sh  四个示例的 CLI 全流程字节断言
test/checks.mjs         官方检查：normal / counterexample / recovery 三组真实实现断言
materials/              任务材料（cases.json、requirements.md、manifest.json，勿改）
task_support/           材料检查与检查入口
```

## 测试与检查

```sh
node task_support/check-inputs.mjs   # 材料完整性：INPUT_MATERIALS_OK
node task_support/run-checks.mjs     # 运行 test/checks.mjs 三组检查：APPLICATION_CHECKS_OK
go test ./...                        # Go 核心与 HTTP 处理器测试
go vet ./... && gofmt -l cmd internal web
```

`test/checks.mjs` 导出 `checks = [normal, counterexample, recovery]`，
由 `task_support/run-checks.mjs --worker` 加载；每组都用 `go build` 编译
`cmd/patchreview` 并以子进程调用真实实现（analyze/apply/undo），断言覆盖：

- **normal**（25 条断言）：材料 normal 输入下 LCS 偏移定位工作第 3 行、
  映射含 `base2→work3` 且不含 `base2→work2`、预览/写入内容与最终区间一致、
  撤销逐字节恢复；外加混合行尾示例的精确字节与撤销校验。
- **counterexample**（22 条）：候选起始行恰为 `[1,3]`、分析与未选 apply 不写盘、
  退出码 3、选择第 3 行/第 1 行分别正确落位并可撤销；仓库重复段落示例候选
  `[2,3]/[6,7]` 与未选拒绝。
- **recovery**（23 条）：重叠区间与材料 `selected_intervals` 完全一致、
  apply 退出码 4 且文件逐字节不变、不留备份清单；相邻块 `[2,3]+[4,5]`
  成功应用并撤销；仓库 overlap-reject 示例 `[[3,5],[5,6]]` 拒绝。

## 离线与安全说明

- 仅依赖 Go 标准库；`go.mod` 无第三方 require。前端无 CDN、无外部字体/脚本，
  资源经 `go:embed` 打包；HTTP 服务默认绑定 `127.0.0.1`，并带基础 CSP 头。
- 本地单用户工具：API 接受绝对路径，相对路径以 `-root` 为基准。
- 沙箱环境若禁止本地端口绑定（EPERM），浏览器服务无法在该沙箱内监听；
  此时 `test/checks.mjs` 与 `go test`（用 `httptest.ResponseRecorder`，不监听端口）
  仍完整验证实现，在普通终端运行 `./scripts/demo.sh` 即可进行浏览器演示。
