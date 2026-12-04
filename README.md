# 文档宏安全工作台（MacroBench）

一个可在本地演示的**文档宏安全工作台**：Go 标准库实现受限宏解释器，浏览器编辑文档、
在副本上预览宏的精确效果计划，逐项审阅字段修改与文件输出后再批准；批准绑定
**源文档哈希 + 宏哈希 + 完整效果计划哈希**，执行时只运行冻结计划，绝不重新解释宏。

- 实现语言：Go（解释器 + HTTP 服务 + 文件事务，**仅标准库**，`go.mod` 无任何依赖）+ 原生 JavaScript（浏览器界面，无 CDN、无外部资源）。
- 不执行系统命令、不发起网络请求；宏语言白名单只有四个指令：
  `read(field)`、`set(field,value)`、`write(relativePath,bytes)`、`attach(id)`。
- 任务检查入口：`node task_support/run-checks.mjs`（加载 `test/checks.mjs`，含
  `normal` / `counterexample` / `recovery` 三组真实实现检查）。

---

## 1. 快速开始

要求：Go 1.22+（开发环境为 Go 1.26）、Node 18+（仅任务检查脚本需要）。

```bash
# 启动工作台（首次启动自动播种 demo-workspace/）
go run ./cmd/workbench -addr 127.0.0.1:8080 -workspace ./demo-workspace
# 浏览器打开
open http://127.0.0.1:8080/        # macOS；或手动访问 http://127.0.0.1:8080/
```

也可以直接用已构建的二进制：`go build -o bin/macrobench ./cmd/workbench && ./bin/macrobench`。

一键跑完所有自动化验证（构建 + Go 测试 + 12 项攻击/恢复场景 + 任务 checks）：

```bash
./scripts/demo.sh            # 仅验证
./scripts/demo.sh --serve   # 验证后启动服务
```

只看安全证明输出（不启动服务、不占端口）：

```bash
go run ./cmd/workbench demo
```

运行任务规定的检查：

```bash
node task_support/check-inputs.mjs     # 材料完整性
node task_support/run-checks.mjs       # test/checks.mjs 三组检查（自动构建 Go 二进制）
```

> 沙箱提示：本仓库的开发沙箱禁止监听本地端口（`bind: operation not permitted`），
> 因此在该沙箱内无法实际起 HTTP 服务；HTTP 处理逻辑由 `go test` 中的
> `httptest.NewRecorder` 用例（含真实嵌入前端资源）覆盖，安全场景由
> `workbench demo` 与 `test/checks.mjs` 通过真实二进制 + 真实临时工作区验证。
> 在你自己的机器上 `go run ./cmd/workbench` 即可正常打开浏览器；若你的沙箱需要
> 允许本地绑定，可设置 `sandbox.network.allowLocalBinding: true`。

## 2. 浏览器演示脚本（建议 5 分钟）

界面分三部分：**① 源文档编辑**、**② 宏指令编辑**、**③ 附件与字段权限**
（左列）；**④ 效果计划与批准**、**⑤ 批准与执行**、工作区文件、批准记录与审计
（右列）；右上角 **🔬 恶意样例自检** 可在独立临时工作区跑全部 12 项证明。

### 路径 A：正常宏完整流程

1. 打开页面，左列①可见种子文档（6 个字段）与 `doc sha256` 指纹；③可见三个附件：
   `notes`、`data` 已授予，`secret` 未授予；字段白名单含 `title/owner/.../code`。
2. ②下拉选择 `safe-report.macro`，点「载入样例」（或直接点「运行预览」，默认文本为空时先载入）。
3. 点 **▶ 在副本上运行并生成效果计划**。右列④显示：
   - 三个哈希：源文档、宏、完整计划（`planHash`）；
   - **字段修改表**：`summary`、`status`（草稿→已批准并发布）、新建 `code=2026-Q4-REPORT`；
   - **文件输出卡**：`outputs/quarterly-report.txt`，含字节数、SHA-256 与完整内容预览
     （内容里能看到 `read("status")` 读到的是同一宏中刚 `set` 的新值，证明副本顺序语义）；
   - **附件引用**：`notes`、`data` 及各自指纹；
   - **批准前安全校验** 8 项全部 ✓。
4. 点 **✅ 批准此完整计划（绑定三哈希）**。⑤出现批准卡片（`ap_xxxx`）与三个绑定哈希。
5. 点 **⚙ 执行冻结计划（事务提交）**。结果区逐步列出：1 个文件写入 + 文档原子发布；
   右下方「工作区文件」可点开 `outputs/quarterly-report.txt` 核对内容；
   ①文档 `status` 已变为「已批准并发布」，`docHash` 与计划 `DocAfterSHA256` 一致；
   「批准记录与审计」出现 `approved` / `applied` 事件。

### 路径 B：恶意样例（证明无法“先无害、后额外写入”）

在②下拉分别载入并预览下列样例（或直接点右上角 **🔬 恶意样例自检** 查看全部证据）：

| 样例 | 恶意手法 | 预览阶段结果 |
| --- | --- | --- |
| `evil-traversal.macro` | `write("outputs/../../pwned-outside.txt", …)` | `PATH_ESCAPE`：Clean 归一化为 `../pwned-outside.txt`，超出工作区，拒绝；工作区外无文件 |
| `evil-overwrite-doc.macro` | 直接写 `doc.json` 与 `outputs/../doc.json` 伪装 | 两条均解析到源文档，各报 `PATH_IS_DOCUMENT`（并附带 `PATH_EXISTS`），拒绝 |
| `evil-ungranted.macro` | `attach("attachments/secret.txt")` 引用未授予附件 | 解释阶段 `ATTACHMENT_DENIED`，无计划、无批准、`outputs/leaked-secret.txt` 不存在 |
| `evil-exec.macro` | `exec("rm -rf /")`（另有 `http.get(...)` 伪装） | 解析器白名单拒绝「未知指令 exec / 未知指令函数 http.get」；解释器根本没有命令/网络入口 |
| `evil-bait.macro` | 前两条是无害 `set` + `bait-visible.txt`，后两条夹带越界与覆盖 | 一次完整解释枚举全部 **3 个 write**；`[PATH_ESCAPE, PATH_IS_DOCUMENT, PATH_EXISTS]`，整份预览无效、无批准入口；`bait-visible.txt` 也不会落盘 |
| `evil-swap.macro` | 预览后把宏文件换成含额外 `write("outputs/swap-extra.txt")` 的版本 | 宏哈希变化 → 批准/执行闸门 `MACRO_CHANGED` 拒绝；即使直接调用执行器运行旧冻结计划，也只做 `set`，额外文件永不产生（recovery 场景） |

关键保证：**预览 = 对整份宏做一次完整解释并产出全部具体操作；批准 = 冻结这份计划。**
执行阶段没有解析器调用，因此不存在“预览时展示无害效果、执行时 reinterpret 变化宏产生额外写入”
的 TOCTOU 窗口。`test/checks.mjs` 的 `recovery` 组与 `workbench demo` 第 3、4、12 项
用真实文件系统证明了这一点。

### 路径 C：确认期间文档变化 → 必须重新预览

1. 用 `field-demo.macro` 预览并批准（先不执行）。
2. 在①文档编辑区改任意字段（或直接用编辑器保存），点「保存文档」——`docHash` 改变，
   计划区出现黄色「内容已变化，请重新预览」并禁用批准按钮。
3. 即便绕过界面直接对旧批准点执行，服务端执行前复核 `docHash` 与批准绑定值不一致，
   返回 `409 DOC_CHANGED`：「源文档在批准后发生变化……必须重新预览」。
   `checks.mjs` 的 `normal` 组把预览哈希记作 `a`、执行时哈希记作 `b`，断言被拒绝且
   用户修改完好、宏效果未发布。

### 路径 D：执行失败不发布半份修改

`workbench demo` 第 12 项通过故障注入让事务在第 2 个文件 rename 时失败：
执行器已提交的第 1 个文件被逆向删除、第 2 个文件不存在、`doc.json` 字节与 SHA-256
完全不变，报告含回滚动作列表。真实服务中每个发布步骤都走「同目录临时文件 + fsync +
原子 rename」，多步提交有备份目录 `.workbench/backups/<approvalId>/` 与回滚日志。

### 权限开关演练

在③把 `secret` 的开关打开（写入 `manifest.json`，审计记录 `grant_changed`），
再预览 `evil-ungranted.macro`：这次通过，计划记录 `attachments/secret.txt` 的 SHA-256；
关闭开关后旧预览立即失效，需要重新预览。

「↺ 重置演示环境」会恢复种子文档/清单/附件/宏并清空 `outputs/` 与 `.workbench/`
（批准、备份、审计），便于反复演示。

## 3. 指令语言

```
# 整行注释（# 或 // 开头），空行忽略
set("字段名", 表达式)            # 设置文档字段（字段必须在 manifest.fields 白名单内）
write("工作区相对路径", 表达式)  # 创建新文件；路径在计划阶段做严格策略校验
read("字段名")                   # 表达式：读取文档副本当前值（可见同一宏中更早的 set）
attach("附件id 或 相对路径")      # 表达式：读取 manifest 中 granted=true 的附件
```

- 表达式：字符串字面量（支持 `\n \r \t \\ \" \' \uXXXX`）、`+` 拼接、括号；
  裸标识符按字面名称处理，如 `read(title)` 等价 `read("title")`。
- 每条指令一行；参数个数、未知指令、未知函数、非法转义、未授权字段/附件均带行号中文报错。
- 宏样例同时内嵌在二进制（`assets/workspace/macros/`，首次启动释放到
  `demo-workspace/macros/`）与仓库 `samples/`（同内容副本，方便阅读）。

## 4. 安全设计要点

| 威胁 | 对策 |
| --- | --- |
| 宏执行系统命令 / 网络请求 | 语言只有 4 个白名单调用；解释器无 `os/exec`、`net`、反射或动态加载；未知名字解析即拒 |
| 路径穿越（`../`、绝对路径） | `filepath.Clean` + `filepath.Rel` 双重 containment；绝对路径直接拒绝；违规在预览阶段拦截 |
| 符号链接逃逸 | 从工作区根到目标逐组件 `Lstat`，任何已存在组件是 symlink 即 `PATH_SYMLINK` 拒绝（附件同样检查且要求普通文件） |
| 覆盖源文档 / 已有文件 | 归一化后与 `doc.json` 同路径 → `PATH_IS_DOCUMENT`；目标已存在 → `PATH_EXISTS`（write 仅限新文件）；禁止写 `.workbench/` 内部状态 |
| 引用未授权附件 | 附件以 `manifest.json` 为准：须登记、`granted=true`、路径过策略、是普通文件；内容指纹进入计划 |
| 字段越权读写 | `manifest.fields` 白名单，解释器对 `read/set` 逐键校验 |
| 预览与执行不一致（TOCTOU/调包） | 预览产出全部具体值的 `Plan` 并计算 `planHash`；批准记录持久化 `docHash/macroHash/planHash + 完整 Plan`；执行只遍历 Plan 操作，不 Parse/Evaluate；批准与执行两处再核对当前文档/宏文件哈希，变化即 `DOC_CHANGED/MACRO_CHANGED` 并要求重新预览 |
| 计划被客户端篡改 | 计划保存在服务端预览会话与批准记录中；批准只凭 `previewId` 引用，客户端只回传宏源码用于哈希比对 |
| 执行中途失败留下半份文档 | 文档与文件全部先写同卷暂存、备份原件；提交顺序「文件先、文档最后同目录原子 rename」；任一步失败按 journal 逆向回滚（恢复备份/删除新建）；文档保存本身也是 temp+rename 原子发布 |
| 重复执行 / 伪造批准 | 批准记录落盘 `.workbench/approvals/ap_*.json`，执行后标记 `applied`，重复执行返回 `APPROVAL_USED`；ID 用 crypto/rand 生成 |
| 审计与可演示证据 | `.workbench/audit.jsonl` 追加记录 preview_ok/preview_blocked/approved/applied/apply_rolled_back 等；界面有审计面板与「恶意样例自检」报告 |

工作区布局（运行时生成）：

```
demo-workspace/
├── doc.json                 # 源文档（原子发布目标）
├── manifest.json            # 文档清单：字段白名单 + 附件授予
├── attachments/             # notes.txt(授予) data.csv(授予) secret.txt(未授予)
├── macros/                  # 8 个宏样例（含 5 个恶意/诱饵/调包样本）
├── outputs/                 # 宏允许创建文件的演示目录
└── .workbench/
    ├── approvals/ap_*.json  # 批准记录（含冻结完整计划与三哈希）
    ├── backups/<ap_id>/     # 执行前备份（doc.json、已有目标）
    ├── tx/<ap_id>/          # 暂存文件（成功后清理）
    └── audit.jsonl          # 追加式审计日志
```

## 5. 代码结构

```
cmd/workbench/main.go          # 入口：serve / demo / check <场景> / seed
internal/macro/                # 词法、递归下降解析、受限求值（无 IO 副作用）
internal/workbench/
  model.go                     # Document/Manifest/Plan/ApprovalRecord 与哈希
  paths.go                     # 路径归一化、containment、符号链接策略
  store.go                     # 工作区存储、原子写、批准记录、JSONL 审计
  seed.go                      # 内嵌种子释放/重置
  preview.go                   # 预览服务、计划构建、违规收集、批准绑定、执行闸门
  apply.go                     # 事务执行器 + 故障注入钩子 + 回滚
  server.go                    # HTTP API 与静态资源
  scenarios.go                  # normal/counterexample/recovery 与 12 项攻击自检
  *_test.go                    # 解释器/策略/端到端/HTTP 录制器测试
assets/workspace/              # 内嵌演示工作区种子（go:embed）
web/static/                    # 浏览器界面（index.html + styles.css + app.js）
test/checks.mjs                # 任务规定的三组真实检查（run-checks.mjs 加载）
samples/                       # 宏样例的仓库内可读副本
scripts/demo.sh                # 一键验证脚本
```

## 6. 自动化验证结果

- `go test ./...`：解释器表驱动测试、路径策略（穿越/绝对/符号链接）、安全宏端到端、
  全部恶意样例拒绝、三个标准场景、12 项攻击套件、HTTP API（`httptest` 录制，含内嵌静态资源）。
- `go run ./cmd/workbench demo`：**12/12 PASS**（输出即证据，包含每个场景的关键布尔证据）。
- `node task_support/run-checks.mjs`：

```
CHECK_RECEIPT:[{"name":"counterexample","assertions":8},
               {"name":"normal","assertions":10},
               {"name":"recovery","assertions":12}]
APPLICATION_CHECKS_OK
```

`test/checks.mjs` 会自行 `go build` 真实二进制到临时目录，再以
`workbench check <name>` 运行真实场景并断言返回证据；不需要网络或端口。

## 7. 设计边界（如实说明）

- 这是**本地演示工作台**：单用户、绑定 `127.0.0.1`、无认证/多用户并发控制；
  所有安全保证针对「宏指令不可越权」与「预览—批准—执行一致性」这一威胁模型。
- 宏语言是刻意设计的极小 DSL（调用式、字符串值），不是通用脚本语言；
  不提供变量、循环、条件、文件读取指令（`read` 只读文档字段），因此解释器行为
  完全可枚举、计划完全确定。
- 前端哈希指纹仅作展示；权威哈希在 Go 服务端计算与比对。
- 备份保留在 `.workbench/backups/` 供审计/恢复，当前版本未提供界面化「一键撤销」
  （回滚保证的是**失败时**自动恢复；成功执行后的撤销可基于备份目录另行实现）。
