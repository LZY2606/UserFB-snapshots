# 内网桌面应用 · 可演示安装向导（Go + 原生 JavaScript）

一个可离线演示的安装向导：**Go 负责全部真实文件操作**，浏览器原生 JS 展示
**安装计划、磁盘预览、实时进度、取消、中断恢复、回滚冲突与文件对照**。
安装包就是 `materials/` 目录与其清单 `materials/manifest.json`（含 sha256），
**不下载任何东西、不接在线服务、不写系统目录、不碰注册表**。

所有文件操作被严格限制在启动时通过 `--root` 指定的一个临时目录内：

```
<root>/
  target/   模拟的桌面应用安装目录
  state/
    journal.jsonl      每步 fsync 的可恢复日志（JSONL）
    backups/<run>/     覆盖前原字节 + 权限/哈希 sidecar
```

路径解析统一经过 `SafeJoin`  containment 校验，绝对路径与 `..` 逃逸一律拒绝；
根目录若指向 `/`、`/usr`、`/Library`、`/Applications` 等系统位置会直接拒绝启动。

## 启动命令

前置：Go 1.22+（开发环境为 go1.26）、Node 18+（仅运行检查）。无需任何第三方依赖。

```bash
# 方式一：一键构建并启动浏览器演示（自动重置并播种演示环境）
bash scripts/demo.sh
# 然后浏览器打开脚本打印的地址，默认 http://127.0.0.1:18080/
# 端口被占用时：IW_ADDR=127.0.0.1:0 bash scripts/demo.sh   （实际端口看 WIZARD_READY）
# 自定义唯一可写目录：IW_ROOT="$TMPDIR/my-wizard-demo" bash scripts/demo.sh
```

```bash
# 方式二：手动构建 / 启动（serve 不重置目录，适合崩溃后重启恢复）
go build -o bin/installwizard .
./bin/installwizard demo  --root "$TMPDIR/install-wizard-demo" --package materials --addr 127.0.0.1:18080
./bin/installwizard serve --root "$TMPDIR/install-wizard-demo" --package materials --addr 127.0.0.1:18080
```

启动后终端会打印机器可读行 `WIZARD_READY http://127.0.0.1:18080/ root=...`。
服务只监听 `127.0.0.1`，前端资源通过 `go:embed` 编入二进制，无外部 CDN。

> 沙箱提示：若在受限 Agent 沙箱内运行，本地 TCP 绑定可能被 Seatbelt 拒绝
> （`bind: operation not permitted`）。这是沙箱限制，不是程序问题——请在你
> 自己的终端执行 `bash scripts/demo.sh`，或在设置中允许
> `sandbox.network.allowLocalBinding`。自动化检查 `test/checks.mjs` 走
> `installwizard cli` 的 stdio JSON 协议（与 HTTP 共用同一引擎），不依赖端口，
> 在受限沙箱内也能完整验证真实文件操作与真实进程崩溃/重启。

## 浏览器操作说明（完整分步脚本见 docs/DEMO.md）

1. **① 安装计划**：查看材料包 2 个文件的 sha256 校验结果；磁盘卡片把
   “安装文件 + 覆盖备份 + 日志预留”分开计数（覆盖备份计入需求）。计划步骤用
   徽标区分 **新建文件 / 覆盖旧文件 / 生成配置 / 新建目录 / 备份 / 可控失败点**。
   - “重置演示环境”会把根目录恢复到播种状态（`cases.json` 为旧版 0640、
     `config/` 为已存在目录并含 `legacy.ini`）。
   - 可在“可控失败点”选择任意步骤在执行前注入失败，或选择在某步后**真实崩溃**
     （Go 进程退出码 77）。
2. **② 进度与取消**：进度条、每步状态、实时事件日志；运行中点“取消安装”
   会在步骤边界协作取消并**按反序恢复**。底部控制台可“模拟其他程序改写文件”
   （写入指定内容并记录 `external-modify` 事件），或一键演示反例。
3. **③ 恢复与冲突**：重启后若日志停在未终态，页面显示已执行/未执行步骤，
   可“继续安装”（已完成步骤按日志跳过，**不重复覆盖**）或“反序回滚”。
   回滚冲突列表展示路径、双方/备份哈希、字节数与保留说明。
4. **④ 可恢复日志**：直接查看 `journal.jsonl` 原始事件。
5. 每个文件步骤的“文件对照视图”提供 **原始备份 ↔ 安装写入 ↔ 当前磁盘**
   三侧数据与逐行 diff（可切换对照对）。

三个内置场景与 `materials/cases.json` 一一对应：

| 场景 | 抽象输入 | 真实等价动作与公开结果 |
|---|---|---|
| normal | `preexisting.cfg="old"`；`backup:cfg` `write:cfg=new` `fail` | 真实备份+覆盖+注入失败；反序回滚后 `cfg` 字节为 `old`、权限恢复 0640，原存在目录 `existing-app-dir/` 保留 |
| counterexample | `write:newfile=v1` `external:newfile=v2` `cancel` | 安装写入 v1；外部通道改写 v2；取消/撤销回滚检测到当前字节与安装版、备份均不同 → 列冲突并**保留 v2**，不用备份压回 |
| recovery | `journal="step2-complete"` `restart=true` | step2 落日志后真实进程退出 77；新进程重放日志识别 step1/2 已执行，跳过且不重复覆盖，可继续到完成或按日志回滚 |

## 检查

```bash
node task_support/check-inputs.mjs   # 材料与清单哈希完整性
node task_support/run-checks.mjs    # 规定入口：运行 test/checks.mjs 的三组检查
go test ./...                        # Go 引擎、回滚/冲突、日志重放与 HTTP 处理测试
bash scripts/verify.sh                # 以上三项串联
```

`test/checks.mjs` 导出 `checks = [normal, counterexample, recovery]`，每组
`run(c)` 都构建并启动**真实 Go 二进制**（stdio 行 JSON 协议），执行真实文件
操作与真实进程崩溃/重启，并用 `c.equal/c.ok` 断言；本次实现的断言数为
normal 19 / counterexample 17 / recovery 28（运行输出以 `CHECK_RECEIPT` 为准）。

## 代码结构

```
main.go                 入口：serve / cli / demo 子命令，go:embed web/
web/                    浏览器界面（index.html + app.js + styles.css，原生 API）
internal/wiz/
  model.go              步骤/运行/事件/请求 DTO 与并发快照
  paths.go              唯一根目录布局、系统目录拒绝、SafeJoin 越界防护
  manifest.go           materials/manifest.json 加载与 sha256 校验
  journal.go            fsync JSONL 日志与中断重放
  disk.go (+平台文件)   磁盘空间与需求预览（含备份）
  scenarios.go          材料包计划与三个 cases 场景的具体动作/播种
  engine.go             运行生命周期、恢复、重置、外部修改、对照数据
  execute.go            步骤执行、原子写、备份、反序补偿与冲突判定
  cli.go                stdio JSON 协议（检查与自动化使用）
  server.go             HTTP API + SSE + 嵌入 UI
  *_test.go             Go 测试（含 httptest 处理器与真实 embed 资源）
test/checks.mjs         任务要求的三组真实实现检查
scripts/                demo.sh / serve.sh / verify.sh
docs/DEMO.md            真实浏览器演示脚本（含崩溃重启）
materials/              任务给定的安装包材料与清单（只读输入）
task_support/           材料检查与检查运行器（题目提供）
```

## 关键正确性约定

- **新建 vs 覆盖 vs 生成配置**：计划阶段按目标当前状态分类；覆盖/已存在配置
  先把原字节复制到 `state/backups/<run>/<step>-<file>.bin` 并写
  `.meta.json`（权限位、大小、sha256），再用同目录临时文件 + rename 原子替换，
  替换后保持原权限位。
- **反序恢复**：失败或取消后只补偿状态为 done 的步骤，按步骤逆序执行；
  新建文件内容未变才删除，新建目录仅在本运行创建且为空时删除；**计划时已存在
  的目录永远不会被删除**。
- **外部修改冲突**：回滚前重新计算目标哈希。若当前字节既不等于安装写入版本也
  不等于覆盖前备份，则保留当前文件、写入冲突报告与 `conflict` 日志事件，绝不
  用备份直接覆盖。
- **可恢复日志**：每个状态迁移（尤其每步 `step-done`，含备份引用与哈希）
  立即 append + fsync；重启后重放最新运行，已完成步骤标记 `replayed` 并跳过，
  因此不会重复备份/覆盖；恢复时可选择继续或反序回滚。
- **不以打印代替操作**：所有成功结论都来自对磁盘字节、权限、哈希和日志的
  实际读取断言（见 `test/checks.mjs` 与 `go test`）。
