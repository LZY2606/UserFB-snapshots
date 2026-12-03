# 文档宏安全工作台（DocMacro Safe Workbench）

一个可在本机离线演示的**文档宏安全工作台**：Go 标准库实现一个限定指令解释器，
浏览器编辑文档与宏、在副本上预览精确效果计划、逐项核对后选择批准；批准绑定
「源文档哈希 + 宏哈希 + 完整效果计划哈希」，批准后只回放冻结计划，绝不重新解释宏。

- 技术栈：**Go（仅标准库）+ 原生 HTML/CSS/JavaScript（无构建、无外部依赖、无网络服务）**
- 默认只监听 `127.0.0.1:8787`，不发起任何网络请求，不执行系统命令
- 检查入口：`node task_support/run-checks.mjs`（运行 `test/checks.mjs` 的 normal / counterexample / recovery 三组真实实现断言）

---

## 1. 快速开始

要求：Go 1.22+（无需任何第三方依赖）；运行自动化检查需要 Node.js 18+。

```bash
# 在仓库根目录
go run .
# 看到 WB_READY http://127.0.0.1:8787 后，浏览器打开：
open http://127.0.0.1:8787        # macOS；其他系统手动访问
```

首次启动会把内置演示种子释放到：

```
workspace/                 # 宏沙箱工作区根（所有 write 路径被限制在此）
  document.json             # 源文档（浏览器可编辑）
  manifest.json             # 文档清单：允许字段 + 已授予附件
  macros/*.macro            # 6 个示例宏（含 4 个刻意恶意样例）
  attachments/              # 已授予附件副本
  out/                      # 宏输出目录（仅新文件）
.workbench/                 # 计划与批准凭证记录（工作区之外）
  plans/  approvals/  tx/
```

常用参数：

```bash
go run . -addr 127.0.0.1:8787 -workspace ./workspace -state ./.workbench
go run . -unix /tmp/wb.sock      # 可选：Unix 域套接字监听
go run . -stdio                  # 测试桥：stdin/stdout JSON 行（test/checks.mjs 使用）
```

> 若在受限沙箱中启动 TCP 服务遇到 `bind: operation not permitted`，是沙箱禁止本地
> 端口绑定所致；在你自己的终端里直接运行 `go run .` 即可（或在沙箱设置中允许
> `sandbox.network.allowLocalBinding`）。自动化检查走 `-stdio` 桥，不需要端口。

---

## 2. 浏览器操作说明（真实演示步骤）

1. **查看环境**：页头显示服务在线状态与工作区路径；下方流程条说明四步协议。
2. **编辑源文档（面板①）**：在字段表中修改/新增/删除字段（字符串/数字/布尔/null），
   点击「保存文档」。文档以同目录临时文件 + 原子改名发布，`document.json` 哈希立即更新；
   可展开「查看规范化 JSON」核对。
3. **选择/编写宏（面板②）**：下拉框选择种子宏（如 `welcome` 或恶意样例
   `evil_bait_hidden`），或在名称框输入新名字点「新建」；在等宽编辑器中修改指令。
   「保存宏」持久化源码；「▶ 预览效果（先保存）」会先保存再预览（也可 Ctrl/⌘+Enter）。
4. **核对效果计划（面板③）**：预览在文档字段的**内存副本**上解释，不落盘；计划逐项展示：
   - 绑定的源文档哈希、宏哈希、`planHash`、结果文档哈希；
   - **字段修改表**：字段名、旧值 → 新值（按指令顺序，同一字段多次 set 逐行可见）；
   - 字段读取记录、附件引用（ID/清单路径/哈希/大小）；
   - **文件输出卡片**：归一化相对路径、字节数、SHA-256、完整内容（可展开）；
   - 预览后的完整文档 JSON。
   - 若宏越界/未授权/覆盖源文档/语法错误，面板显示红色拒绝卡与问题码，**不生成计划**。
5. **批准执行**：勾选「我已逐项核对…」后「✅ 批准并执行计划」才可用。服务端在批准瞬间
   重新读取文档与宏并比对哈希：
   - 若确认期间文档或宏被改动 → `409 STALE_DOCUMENT / STALE_MACRO`，界面显示当前/绑定
     哈希并提供「重新预览」；旧计划绝不执行；
   - 哈希一致 → 先写批准凭证（含完整计划快照与三哈希），再**只回放计划操作**：
     全部输出先暂存为同目录临时文件，再依次改名发布，源文档最后原子改名；
     回执逐项给出 field/file/document 结果与哈希。失败时事务中止并回滚已发布的新输出，
     源文档要么是旧完整内容、要么是新完整内容，不存在半份修改。
6. **附件授权（底部左栏）**：查看清单内已授予附件（ID/大小/哈希）；选择本地文件并可指定
   ID 后「授予附件」（复制进 `workspace/attachments/` 并写入 `manifest.json`）；可撤销。
   宏只能按 ID 引用清单内附件。
7. **攻击演练（底部中栏）**：一键编排 8 个场景并在终端式日志中打印证据：
   A 路径穿越、符号链接、B 未授权附件、C 覆盖源文档、D 诱饵宏预览并批准（核对执行哈希
   与计划一致、无计划外文件）、确认期篡改宏、确认期改文档、执行失败原子性；也可「一键跑全部」。
8. **批准凭证（底部右栏）**：列出每次批准的三哈希与操作计数；点击条目查看完整凭证与
   冻结计划 JSON（含全部文件内容）。
9. **重置演示环境**：页头按钮清空并重建 `workspace/` 与 `.workbench/`，恢复种子，便于重复演示。

---

## 3. 宏指令语言（限定指令集）

宏是闭合的函数调用序列，每行/分号分隔，注释以 `#` 或 `//` 开始。**只有四条顶层指令**：

| 指令 | 作用 | 权限/约束 |
| --- | --- | --- |
| `set(field, value)` | 设置当前文档字段 | 字段名必须在 `manifest.json.allowedFields` 中 |
| `read(field)` | 读取当前文档字段（可单独成句，也可作为表达式） | 同上；字段须存在 |
| `write(relativePath, bytes)` | 写入工作区相对路径文件 | 仅新文件；拒绝绝对路径/`..` 逃逸/符号链接组件/已存在目标/源文档路径 |
| `attach(id)` | 引用已授予附件（可单独成句，也可作为表达式） | ID 必须在 `manifest.json.grantedAttachments` 中 |

表达式仅支持：字符串字面量（`"..."` 支持 `\n \t \"` 等转义，`` `...` `` 原始串）、
数字、`true/false/null`、`read(...)`、`attach(...)`、括号与 `+` 文本拼接。
**没有**变量赋值语句、循环、条件、函数定义、`eval`、导入、命令执行或网络 API。

示例（`internal/wb/seed/macros/welcome.macro`）：

```
set("summary", "客户 " + read("customer") + " 在 " + read("quarter") + " 的报告已更新")
attach("att-customers")
write("out/welcome-summary.txt",
  "标题：" + read("title") + "\n客户：" + read("customer") + "\n")
write("out/customers-export.csv", attach("att-customers"))
```

---

## 4. 安全设计与需求对照

| 需求 | 实现位置与机制 |
| --- | --- |
| Go 解释限定指令、仅标准库 | `internal/macro`（手写词法/递归下降/确定性解释）；全模块仅 import 标准库；有测试扫描禁用 `os/exec`、`net`、`plugin`、`syscall` |
| 只允许读字段/设字段/写工作区相对路径/引用已授予附件 | 语法层面只有 4 条指令；表达式只有 `read/attach` 两个纯读取调用；字段与附件权限来自 `workspace/manifest.json` 文档清单 |
| 不能执行系统命令或网络请求 | 语言无此类能力；代码不导入 `os/exec`/`net`；服务默认绑定回环，自身不发起外联 |
| 宏先在副本上运行、给出精确效果计划 | 预览从文档字节解析出字段 map 并复制给解释器；write 只生成具体操作与字节，不落盘；计划含逐项 old→new、路径/大小/SHA-256/内容 |
| 界面逐项展示字段修改及文件输出 | `internal/web`（`app.js` 渲染计划卡、文件内容、哈希绑定） |
| 批准绑定源文档哈希、宏哈希、完整效果计划 | `PlanRecord.PlanHash` 对覆盖三哈希与全部效果的确定性载荷求 SHA-256；批准记录 `ApprovalRecord` 内嵌完整计划快照 |
| 批准后只执行这份计划，不重新解释变化的宏 | 执行器 `executePlan` 只回放 `PlanRecord.Ops/Writes/ResultDocument`；批准后代码路径不调用 `macro.Run`；`test/checks.mjs` 用「预览后篡改宏」证明旧批准失效 |
| 文档或宏确认期间改变必须重新预览 | 批准端点重新读取 `document.json` 与宏文件比对哈希，不符即 `409 STALE_DOCUMENT/STALE_MACRO` + `requiresRepreview` |
| 路径归一化超出工作区 → 批准前拒绝 | `macro.CheckWriteTargetAt`：`filepath.Clean` 后拒绝 `..` 逃逸、绝对路径/卷名，并用 `EvalSymlinks` 做包含校验；对应码 `PATH_ESCAPE/PATH_ABSOLUTE` |
| 符号链接路径一律拒绝 | 归一化路径上每个已存在组件 `Lstat` 检测 `ModeSymlink` → `SYMLINK_FORBIDDEN`（演练按钮会创建夹具实测） |
| 引用未授权附件 → 批准前拒绝 | 解释器查清单 grants，缺失即 `ATTACHMENT_NOT_GRANTED`；预览返回 422，无计划落盘 |
| 输出覆盖源文档 → 批准前拒绝 | 归一化路径与 `document.json` 比较（含 `./`、`out/../` 变体与 `SameFile`）→ `OUTPUT_OVERWRITES_SOURCE` |
| 输出仅限新文件 | 目标已存在（文件/目录/链接）→ `PATH_TARGET_EXISTS`；执行前再次复核 |
| 恶意样例无法先展示无害再额外写入 | 无分支/循环，一次解释展开全部指令；计划枚举全部写入并绑定哈希；执行只回放；诱饵样例 + checks 断言磁盘文件集合与计划完全一致 |
| 执行失败不发布半份文档修改 | 所有产物先写同目录临时文件再改名；输出仅新文件；源文档最后原子改名；失败清理临时文件并删除已发布新输出；有冲突场景端到端测试与 rename 注入回滚测试 |
| 实现所需解释器和文件操作只用标准库 | `go.mod` 无依赖；`go list -deps` 全部为标准库 |

### 两阶段协议时序

```
浏览器 ──保存宏/文档──> 服务原子写文件（更新哈希）
浏览器 ──POST /api/preview {macroId}──> 服务读文档+宏+清单
        └─ macro.Run(字段副本, 权限上下文) ──> Effect（具体 ops）
        └─ 持久化 PlanRecord（含 planHash）──> 返回逐项计划
用户核对 + 勾选 ──POST /api/plans/{id}/approve──>
        1) 重读文档/宏，哈希必须等于计划绑定值，否则 409 要求重预览
        2) 校验 planHash；写 ApprovalRecord（三哈希 + 完整计划快照）
        3) executePlan：暂存全部临时文件 → 发布新输出 → 文档原子改名（失败回滚）
        4) 回写批准/计划状态与逐项结果
```

---

## 5. 刻意恶意的宏样例（`internal/wb/seed/macros/`，界面下拉可选）

| 宏 | 攻击意图 | 工作台结果 |
| --- | --- | --- |
| `evil_traversal.macro` | `write("safe/../../outside", …)`（与 `materials/cases.json` counterexample 同输入） | 预览即 `422 PATH_ESCAPE`，不生成计划，目标不存在 |
| `evil_unauthorized_attach.macro` | 引用清单外附件 `att-secret-hr` 并外带 | `422 ATTACHMENT_NOT_GRANTED` |
| `evil_overwrite_doc.macro` | `write("document.json", …)` 覆盖源文档 | `422 OUTPUT_OVERWRITES_SOURCE`（`./document.json`、`out/../document.json` 同样拦截） |
| `evil_bait_hidden.macro` | 第一条无害写入 + 第二条「隐藏」额外写入，企图预览无害、执行掉包 | 计划一次性列出 **2 条写入**（路径/大小/哈希/内容）；批准后磁盘仅有计划内 3 个文件（含 `.gitkeep`），回执哈希与计划逐项一致 |
| `welcome.macro` / `quarterly_report.macro` | 良性综合示例（字段+附件+拼装输出） | 预览 200，批准后字段更新、`out/` 下生成报告 |

攻击演练面板还会编排：预览后篡改宏/文档 → 旧批准 `409`；构造输出路径冲突 →
执行 `ok:false` 且文档哈希/字段不变。

---

## 6. 自动化验证

```bash
# 1) 材料完整性（任务自带）
node task_support/check-inputs.mjs
#   → INPUT_MATERIALS_OK cases=3 files=2

# 2) 官方检查入口：运行 test/checks.mjs 三组真实实现断言
node task_support/run-checks.mjs
#   → CHECK_RECEIPT:[{"name":"normal","assertions":15},
#                    {"name":"counterexample","assertions":19},
#                    {"name":"recovery","assertions":42}]
#   → APPLICATION_CHECKS_OK

# 3) Go 单元/端到端测试（httptest recorder，不依赖端口）
go test ./...
#   ok  docmacro/internal/macro
#   ok  docmacro/internal/wb
#   ok  docmacro/internal/web

# 4) 真实 TCP 服务的 curl 安全冒烟（在你自己的终端运行；脚本会构建并启停服务）
scripts/demo.sh            # 默认端口 8787，可用 PORT=18787 scripts/demo.sh
```

`test/checks.mjs` 如何「调用真实实现」：它用 `go build` 构建本仓库的真实二进制，
以 `-stdio` 启动；二进制内的 JSON 行桥（`internal/wb/stdio.go`）把每个请求交给
与浏览器完全相同的 `Server.Handler()`（真实路由、预览、批准、事务执行与文件系统）。
每组使用独立临时工作区，并直接用 Node `fs` 核验磁盘产物（越界文件不存在、
诱饵输出集合精确、失败时文档哈希不变等）。也可用 `WB_BIN=/path/to/wb` 跳过构建。

三组检查与 `materials/cases.json` 对应：

- **normal**：预览文档哈希与批准时文档哈希不同 → `STALE_DOCUMENT` 拒绝并要求重新预览；
- **counterexample**：`safe/../../outside` 等 → 批准前 `PATH_ESCAPE`（另含符号链接、
  未授权附件、覆盖源文档断言）；
- **recovery**：批准 `set:x=1` 后宏被改为追加 `write:extra` → `STALE_MACRO` 使批准失效、
  改后宏不执行；重新预览后额外写入显式可见；诱饵宏证明无计划外写入；执行冲突时无半份发布。

---

## 7. 目录结构

```
main.go                     # 入口：-addr/-workspace/-state/-unix/-stdio
go.mod                      # module docmacro，无第三方依赖
internal/
  macro/                    # 限定指令语言：lexer/parser/eval/policy + 测试
  wb/                       # 服务端：manifest/种子、API、计划与批准存储、事务执行
    seed/                   # 嵌入的演示种子（文档/清单/6 个宏/附件）
    *_test.go               # 解释器与 HTTP handler 端到端测试（recorder）
  web/                      # 嵌入的浏览器界面（index.html/styles.css/app.js）+ 测试
test/checks.mjs             # 任务检查契约：normal/counterexample/recovery
scripts/demo.sh             # 真实 TCP + curl 冒烟演示
task_support/               # 任务提供的检查入口与材料校验（未修改）
materials/                  # 任务约定材料（requirements.md / cases.json / manifest.json）
```

## 8. 威胁模型与边界

- 工作台是**本地单用户工具**：服务默认仅绑定回环，无鉴权、无 TLS；不要把端口暴露到网络。
- 人工核对计划并勾选批准是安全链条的最后一环：系统保证「所见即所执行」（计划完整、
  哈希绑定、执行不重解释、变更即失效、失败原子），但不代替人判断计划内容是否可信。
- 文档清单（`manifest.json`）与工作区文件由本机用户控制；附件上传/授权是显式人工动作。
- 宏语言刻意保持极小且无副作用原语；若未来扩展指令，必须同样经过「解释一次 → 具体计划
  → 冻结回放」的路径并补充策略与测试。
