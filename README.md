# 本地内网桌面应用安装向导（Go + 原生 JavaScript）

一个**可演示、可验证**的安装向导：Go 标准库实现全部真实文件操作与可恢复日志，
浏览器原生 API 展示计划、磁盘预览、进度、取消、冲突与恢复。安装包就是仓库里的
`package/` 目录与 `package/manifest.json`（含每个源文件的 SHA-256），
以及任务材料 `materials/` 中的抽象样例 `cases.json`；**全程不下载任何东西**。

所有写操作被严格限制在启动参数 `-root` 指定的**唯一临时目录**内：路径拼接后做
目录包含校验，拒绝绝对路径与 `..` 逃逸；不写系统目录、不碰注册表/LaunchServices。

---

## 1. 快速开始（浏览器演示）

要求：Go 1.22+（开发环境为 go1.26.4）、Node 18+（仅自动化检查需要）。无第三方 Go 依赖。

```bash
# 在仓库根目录执行
go build -o wizard .

# 用一个专用临时目录作为唯一写入边界启动服务（默认端口 18080）
./wizard serve \
  -package package \
  -root "$TMPDIR/intranet-wizard-demo/target" \
  -addr 127.0.0.1:18080
```

也可以直接用脚本（自动构建、自动选 `$TMPDIR` 根目录）：

```bash
scripts/demo.sh                 # 浏览器打开 http://127.0.0.1:18080/
WIZARD_ADDR=127.0.0.1:18081 scripts/demo.sh
```

启动后用浏览器打开终端打印的地址（如 <http://127.0.0.1:18080/>）。
详细的逐步演示脚本（含三个公开样例的点击路径与预期现象）见
[`docs/browser-demo.md`](docs/browser-demo.md)。

> 若端口被占用，换 `-addr 127.0.0.1:换一个端口`。若在某些受限沙箱里绑定
> loopback 报 `bind: operation not permitted`（EPERM），那是运行环境禁止监听端口，
> 在你自己的终端里执行上面的命令即可；后端逻辑已由 `go test ./...` 与
> `node task_support/run-checks.mjs` 完整验证。

### 浏览器里建议的演示顺序

1. 打开页面，先点 **“① 预置旧版本现场（演示覆盖与备份）”** —— 后端会在根目录写入
   旧版 `version.txt`、`conf/intranet.conf`、`bin/intranet-desk`（0755）、
   `assets/welcome.txt`，随后计划实时重新分类：出现 **覆盖旧文件** 条目，
   磁盘预览里的“覆盖前备份”占用随之增加。
2. 在计划表里点任意条目的 **“对照视图”**：左侧是包内/计划内容，右侧是目标当前内容，
   差异行高亮（LCS 行 diff，Go 实现）。
3. 故障点保持“不注入故障”，节奏选“标准（120ms/步）”，点 **开始安装**：
   观察进度条、逐步状态与实时日志；完成后跳到结果页，可展开文件树，
   并能在根目录运行 `bin/intranet-desk` 看到装好的应用读取渲染后的配置。
4. 对应 `materials/cases.json` 的三组行为演示见 `docs/browser-demo.md`：
   - **normal**：选择在某步骤注入“写入失败”→ 自动反序回滚，`cfg` 恢复原字节与权限；
   - **counterexample**：利用屏障/或在安装进行中手工改写目标文件后点“取消”
     → 回滚列出冲突并保留外部修改，对照视图可见 v1 vs v2；
   - **recovery**：故障类型选“该步骤完成并落盘后模拟进程中断”→ 服务进程退出；
     用**相同的 `-root`** 重新启动服务并刷新页面 → 出现恢复横幅，
     可“继续安装（跳过已完成步骤）”或“全部反序回滚”。

---

## 2. 自动化检查（任务要求的入口）

```bash
node task_support/check-inputs.mjs     # 校验 materials/ 完整性（SHA-256）
node task_support/run-checks.mjs       # 构建 Go 二进制并运行 test/checks.mjs
```

`test/checks.mjs` 导出固定的三组 `checks`（名称经 `run-checks.mjs` 校验为
`normal` / `counterexample` / `recovery`，每组都有真实断言）：

| 组 | 对应材料样例 | 真实实现验证的行为 |
|---|---|---|
| `normal` | `backup:cfg` → `write:cfg=new` → `fail`（preexisting `cfg=old`） | 故障后反序回滚；`cfg` 字节回到 `old`、权限回到 `0600`；预先存在的 `keepdir/` 与哨兵文件保留；无冲突；备份产物清理；`journal.json`/`events.ndjson` 落盘 |
| `counterexample` | `write:newfile=v1` → `external:newfile=v2` → `cancel` | 屏障确定时序；外部直接写盘模拟别的程序；取消后回滚检出 `external-modified` 冲突（记录 v1/v2 哈希），**保留 `v2`**，不用备份压回；对照视图显示差异 |
| `recovery` | `journal: step2-complete` + `restart` | 第一步进程在 step2 落盘后被 `SIGKILL`；新进程读 journal 识别 `done=[step1,step2]`、`pending=[gate,step3]`；`resume` 发出 `step-skip`、step2 执行计数仍为 1；另有第二现场验证重启后“按日志全部回滚”恢复 `old3` 与权限 |

检查通过 `test/lib.mjs` 执行 `go build` 得到真实二进制，再以
**JSON-lines stdio 协议** 驱动 `wizard engine` 子命令（与浏览器 `wizard serve`
共用同一个 `internal/wizard` 引擎），所有文件操作发生在 `$TMPDIR` 下的独立目录。
最近一次运行收据：

```
CHECK_RECEIPT:[{"name":"normal","assertions":16},{"name":"counterexample","assertions":11},{"name":"recovery","assertions":27}]
APPLICATION_CHECKS_OK
```

额外的 Go 测试与包级端到端脚本：

```bash
go test -race ./...                       # 引擎/HTTP/SSE/内嵌 UI/真实包安装
node scripts/e2e-package.mjs              # 用真实 package/ 完整安装并运行装好的启动器
node scripts/build-package-manifest.mjs  # 重新计算 payload SHA-256 生成 manifest
```

---

## 3. 架构与代码地图

```
main.go                     入口：serve（浏览器 HTTP+SSE）与 engine（stdio JSON 协议）
web/                        浏览器界面（index.html / styles.css / app.js，原生 JS）
internal/wizard/            核心引擎（无第三方依赖）
  model.go                  清单/计划/步骤/日志/冲突/回滚报告类型
  paths.go                  根目录包含校验、SHA-256、权限解析
  package.go                package/manifest.json 加载与 SHA-256 完整性校验
  planner.go                计划展开、三类分类（新建/覆盖/生成配置）、磁盘预算
  journal.go                原子 journal.json（tmp+fsync+rename）、events.ndjson、备份
  engine.go                 执行/取消/放行屏障/恢复/反序回滚/冲突判定/对照/文件树/演示播种
  diff.go                   LCS 行 diff 与模板渲染
  disk_darwin.go / ...      Statfs 可用空间（darwin/linux/其它）
internal/server/server.go   /api/* JSON、/api/events SSE、静态资源与安全头
package/                    演示安装包（manifest.json + payload/ 真实文件，含 0755 启动器）
materials/                  任务输入材料：cases.json（抽象动作样例）、requirements.md、完整性清单
test/checks.mjs             任务要求的三组检查
test/lib.mjs                构建二进制 + stdio 客户端
scripts/                    demo.sh（浏览器启动）、e2e-package.mjs、build-package-manifest.mjs
docs/browser-demo.md        真实浏览器演示步骤（三个场景的点击脚本与预期）
```

### 关键语义

- **计划分类**：每个写入条目按目标现状分为 `new`（新建文件）、`overwrite`（覆盖旧文件，
  先产生独立 `backup:` 步骤）、`config`（模板渲染生成配置；已存在时同样先备份）；
  目录步骤记录 `existsBefore`，回滚时对安装前已存在的目录只保留、绝不删除。
- **磁盘预览**：峰值 = 新内容字节 + 所有覆盖目标的原字节备份 + 日志余量 + 现有状态目录；
  并通过 `Statfs` 显示目标盘可用空间，不足时计划页红色告警。
- **每步可恢复日志**：步骤状态（pending/running/done/failed）与结果（原哈希/原权限/
  备份路径/安装后哈希）在每步完成后原子写入 `<root>/.wizard-state/journal.json`，
  另有 `events.ndjson` 追加审计流；备份位于 `.wizard-state/backups/`。
- **原子写入**：同目录临时文件 → `Chmod` → `Sync` → `rename` → `Chmod`，
  覆盖前先快照原字节与 `mode`/mtime；回滚恢复同样走临时文件+rename 并还原权限与时间。
- **反序回滚与冲突**：取消或任一步失败后，按步骤逆序补偿。回滚时重新计算目标哈希：
  - 与“本步骤写入后的哈希”一致 → 安全逆转（覆盖项从备份恢复原字节+权限；新建项删除）；
  - 不一致（安装期间被其他程序修改）→ **不触碰目标**，生成 `external-modified` 冲突
    （记录双方哈希与路径），在结果页/对照视图中保留该修改；
  - 新建目录仅在为空时删除，非空（可能有外部写入）按 `dir-not-empty` 冲突保留。
- **中断恢复**：硬杀进程后 journal 停在 `running`；新进程用同一 `-root` 打开即可识别
  已完成/未执行步骤。`resume` 只执行 pending 步骤，done 步骤发 `step-skip`，
  不会重复覆盖；也可对已完成步骤执行 `RollbackNow` 做补偿。
- **可控失败点**：浏览器可对任意计划步骤注入“写入错误”（触发失败+回滚）或
  “该步骤落盘后 `os.Exit(137)` 模拟进程中断”；检查脚本则用屏障步骤 + `SIGKILL`
  确定性地模拟中断与外部修改。

## 4. 浏览器 API（供参考）

`GET /api/state`、`GET /api/plan`、`GET /api/journal`、`GET /api/tree`、
`GET /api/compare?rel=<路径>&mode=plan|installed|backup`、
`GET /api/events`（SSE，连接即推 snapshot）、
`POST /api/install`（`{resume?,fault?,delayMs?}`）、`POST /api/resume`、
`POST /api/cancel`、`POST /api/rollback`、`POST /api/reset`、`POST /api/seed-demo`。

`wizard engine` 子命令提供同样能力的 JSON-lines 协议（`hello/init/status/plan/start/
cancel/release/rollback/compare/tree/seed/reset`），事件以
`{"kind":"event","event":{...}}` 输出，响应以 `{"kind":"response","id":...}` 输出。

## 5. 说明与边界

- 本项目是**演示/教学实现**：面向内网单机、单会话、本地材料包；不做用户认证、
  签名校验链、Windows 注册表操作（任务明确禁止写系统目录/注册表，故不实现）。
- 所有数据都在本地；唯一的网络行为是浏览器访问本机 `127.0.0.1` 向导服务。
- 任务材料 `materials/` 保持原样（其 SHA-256 由 `task_support/check-inputs.mjs` 校验）；
  演示安装包是独立的 `package/`，其清单哈希可由 `scripts/build-package-manifest.mjs` 重建。
