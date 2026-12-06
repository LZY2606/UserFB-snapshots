# 真实浏览器演示脚本

本文件给出在浏览器里逐项演示安装向导的完整操作步骤，对应任务要求的
“计划、进度、取消和恢复”以及三个公开案例。所有操作都在 Go 进程对
`--root` 指定临时目录的真实文件操作上进行；页面只是观察与发令入口。

## 0. 启动（在你自己的终端，不要走受限沙箱）

```bash
cd <repo>
bash scripts/demo.sh
```

看到类似输出后，用浏览器打开 `WIZARD_READY` 后的地址（默认
<http://127.0.0.1:18080/>）：

```
WIZARD_READY http://127.0.0.1:18080/ root=/var/folders/.../install-wizard-demo
2026/... 浏览器打开: http://127.0.0.1:18080
```

- 页面右上角会显示唯一可写根目录；顶部材料包胶囊显示 2 个文件 sha256 全部通过。
- 如果 18080 被占用：`IW_ADDR=127.0.0.1:0 bash scripts/demo.sh`，以
  `WIZARD_READY` 打印的端口为准。
- 若你在 Claude Code 的 Bash 沙箱里启动并看到 `bind: operation not permitted`，
  说明本地端口绑定被沙箱禁止；请在系统终端运行同一命令，或在设置中允许
  `sandbox.network.allowLocalBinding`。自动化检查不受影响（走 stdio 协议）。

演示根目录布局（`demo` 子命令会重置并播种）：

```
<root>/target/cases.json            # 旧版本内容，权限 0640（用于“覆盖旧文件”）
<root>/target/config/legacy.ini     # 已存在目录里的旧文件（用于“原目录保留”）
<root>/state/journal.jsonl
<root>/state/backups/
```

---

## 1. 计划与磁盘预览（对应“安装前区分三类动作 + 备份计入磁盘”）

1. 打开页面，停留在 **① 安装计划**。
2. 左卡“安装来源”列出 `materials/cases.json`、`materials/requirements.md`
   的清单哈希、实际 sha256、大小与“✓ 校验通过”，以及安装目标相对路径
   （`materials/` 包名前缀被去掉，安装为 `cases.json` / `requirements.md`）。
3. 右卡“磁盘需求预览”分四行：可用空间、安装文件/生成配置、
   **覆盖前备份（计入需求）**、日志预留，以及合计需求与是否充足。
   播种状态下 `cases.json` 已存在，其旧字节大小被计入备份需求。
4. 下方计划步骤依次为：
   - `mkdir-config`：**新建/准备目录 config/**（检测到已存在 → 徽标“新建目录”，
     执行时会标注“目录已存在，保留”）；
   - `pkg-cases.json`：**覆盖旧文件**（琥珀色徽标），标题注明先备份原字节与权限；
   - `pkg-requirements.md`：**新建文件**（绿色）；
   - `gen-app-config`：**生成配置** `config/app.json`（蓝色，内容含
     app/version/installId/offline/sandboxRoot）；
   - `mkdir-app`：**新建目录 app/**（本次新建，回滚时仅删它）。
5. 点击任意文件步骤的 **“文件对照视图”**：弹窗展示元数据（大小/权限/哈希），
   下拉可切换“原始备份 ↔ 当前磁盘 / 安装写入 ↔ 当前磁盘 / 原始备份 ↔ 安装写入”
   的逐行 diff；此时尚未安装，备份/当前侧可能为空或为旧播种内容。

### 可控失败点（材料包流程）

在“可控失败点”行的“在某步执行前注入失败”下拉选择 `pkg-cases.json`，
点击 **开始安装**，自动跳到 **② 进度与取消**：

- 可以看到步骤依次进入执行中/完成（每步有 450ms 演示延迟与脉冲动画）。
- 到 `pkg-cases.json` 时引擎在执行真实操作前注入故障：该步红色失败，
  随后日志控制台出现 `rollback-start`、`step-rollback`、`run-terminal`。
- 进入 **③ 恢复与冲突**：横幅显示“已按反序恢复”。
- 用文件管理器/终端核对（以默认根目录为例）：

```bash
ROOT="${TMPDIR:-/tmp}/install-wizard-demo"
cat "$ROOT/target/cases.json"          # 仍是播种的旧版本
stat -f "%Sp" "$ROOT/target/cases.json" # 仍是 -rw-r----- (0640)
ls "$ROOT/target/config"               # legacy.ini 仍在（已存在目录未被删）
ls "$ROOT/target/app" 2>/dev/null || echo "app/ 未创建（故障点在其之前）"
```

把失败点下拉改回“（不注入）”，再点 **重置演示环境**（确认后重新播种），
即可演示完整成功安装：全部步骤绿色，`target/cases.json` 变为材料中的
`cases.json` 真实内容，`target/requirements.md` 出现，`target/config/app.json`
为生成配置，`target/app/` 目录存在；**④ 可恢复日志** 可看到完整事件链。

---

## 2. 案例 normal：失败反序回滚（公开期望：cfg=old，原目录仍在）

1. 在 **① 安装计划** 的“演示场景”下拉选择
   `案例 normal：backup:cfg → write:cfg=new → fail`。计划列表变为三步：
   `backup-cfg`（备份）、`write-cfg`（覆盖 cfg=new）、`fail-point`（可控失败点）。
2. 点击 **开始安装**（无需额外选择失败点——脚本最后一步本身就是 `fail`）。
3. 观察进度：备份步骤完成（紫色“备份”徽标，消息含字节数与权限 0640）；
   覆盖步骤完成并生成 `state/backups/<run>/write-cfg-cfg.bin`；
   `fail-point` 确定性失败 → 引擎自动反序补偿。
4. 到 **③ 恢复与冲突** 看到“已按反序恢复”，冲突报告为空。
5. 终端核对：

```bash
ROOT="${IW_ROOT:-${TMPDIR:-/tmp}/install-wizard-demo}"
# 注意：场景使用同一 root/target；若之前跑过 package 演示，可先点页面“重置演示环境”
# 并选择 normal 种子（重置按钮按当前下拉场景播种）。
printf '%s' "$(cat "$ROOT/target/cfg")"; echo          # 输出 old（无换行）
stat -f "%Lp" "$ROOT/target/cfg"                       # 640
ls -d "$ROOT/target/existing-app-dir" && cat "$ROOT/target/existing-app-dir/keep.txt"
```

预期：`cfg` 字节精确为 `old`、权限 `0640`；`existing-app-dir/` 与
`keep.txt`（内容 `keep`）原样保留。**④ 日志** 中可看到
`step-rollback`（write-cfg → restored；backup-cfg → backup-removed）。

---

## 3. 案例 counterexample：外部篡改 + 取消 → 保留 v2 并报告冲突

### 方式 A：一键演示（推荐录屏）

1. 下拉选择 `案例 counterexample`。
2. 点击进度页的 **一键演示反例（写入→篡改→取消）**。页面会自动：
   开始安装 → 等 `write-newfile` 完成（真实写入 `newfile=v1`）→
   通过外部修改通道把 `newfile` 改写为 `v2`（绕过安装器，记录
   `external-modify` 日志）→ 调用取消/撤销 → 等待冲突回滚结束 →
   自动跳到 **③ 恢复与冲突**。
3. 页面红色冲突卡显示：路径 `newfile`、原因
   `external-modified-new-file`、当前哈希 = sha256(v2)、安装哈希 = sha256(v1)、
   “保留外部修改”。
4. 点击冲突卡或步骤行的 **文件对照视图**：切换到“安装写入 ↔ 当前磁盘”，
   可见 v1 被删除行、v2 被新增行的 diff；当前磁盘侧就是 v2。
5. 终端核对：`cat "$ROOT/target/newfile"` 输出 `v2`（没有被备份压回）。

### 方式 B：手动逐步（更能体现“别的程序修改”）

1. 选择 counterexample → **开始安装**，等进度中 `write-newfile` 变绿。
2. 在 **② 进度与取消** 底部控制条：目标步骤选 `write-newfile`，
   外部写入内容填 `v2`，点 **模拟其他程序改写文件**。
3. 此时主按钮变为“取消 / 撤销本次安装（反序回滚）”，点击它。
4. 观察回滚：该步骤结果为 `kept-conflict`，文件保留 v2，冲突报告与日志齐全。

> 说明：该场景只有一个安装步骤且演示延迟很短，安装会先到达 completed；
> 抽象脚本里的 `cancel` 在此映射为“对最近一次运行按日志执行反序补偿”
> （与运行中点取消共用同一个 `compensate` 引擎）。若想演示**运行中**取消，
> 可在恢复场景里把延迟调大（`IW_DELAY_MS=1200 bash scripts/serve.sh`），
> 在 step2 完成后、step3 前点击“取消安装”，同样会反序恢复。

---

## 4. 案例 recovery：step2-complete 后中断 → 重启识别已执行动作

### 方式 A：页内模拟中断 + 引擎重启（浏览器内完整闭环，无需重启进程）

1. 下拉选择 `案例 recovery`。
2. 点击进度页 **演示恢复（页内中断→重启引擎）**。流程：
   - 真实执行 step1（`welcome.txt`）与 step2（覆盖 `cfg` 为 `step2-new`，
     备份 `old-recovery`）；
   - 在 step2 的 `step-done` 日志 fsync 后于引擎边界停止（等价进程中断，
     不写终态）；
   - 页面调用 `/api/restart-engine`，Go 引擎从 `journal.jsonl` 重放，
     生成“检测到未完成的安装”黄色横幅，列出已执行 `step1, step2`、
     未执行 `step3, step4`，并把 step1/step2 标记为
     “日志恢复·未重跑”。
3. 点横幅或恢复页的 **继续安装（跳过已完成步骤）**：进度中 step1/step2
   出现 `resume-skip` 日志事件（不重新备份、不重复覆盖），step3 创建
   `modules/`，step4 生成 `config/app.json`，最终状态“安装完成”。
4. 核对：

```bash
ROOT="${IW_ROOT:-${TMPDIR:-/tmp}/install-wizard-demo}"
cat "$ROOT/target/cfg"                         # step2-new（未被二次覆盖）
grep -rl old-recovery "$ROOT/state/backups"    # step2 的备份仍是 old-recovery
cat "$ROOT/target/config/app.json"             # scenario=recovery-demo
grep -c '"type":"step-done".*"stepId":"step2"' "$ROOT/state/journal.jsonl"  # 1
grep -o '"type":"resume-skip","stepId":"step[12]"' "$ROOT/state/journal.jsonl"  # 两条
```

5. 也可以在恢复页点 **按日志反序回滚** 演示另一条恢复路径：cfg 恢复为
   `old-recovery`（权限 0644），step1 新建的 `welcome.txt` 被删除。

### 方式 B：真实进程崩溃 + 新进程重启（最贴近“模拟进程中断再启动”）

1. 先启动服务（用 `scripts/demo.sh` 或 `scripts/serve.sh` 均可；记住 `$ROOT`）。
2. 页面选择 recovery 场景，在“模拟真实进程崩溃于”下拉选 `step2`，
   点击 **开始安装**。Go 进程在 step2 日志落盘后调用 `os.Exit(77)`，
   页面连接断开（状态点变红、轮询报错，属预期）。
3. 在终端用 **同一个 `$ROOT`** 重新启动服务（不要用会重置目录的 `demo` 子命令）：

```bash
IW_ROOT="$ROOT" IW_ADDR=127.0.0.1:18080 bash scripts/serve.sh
```

4. 刷新浏览器（<http://127.0.0.1:18080/>）：新进程启动时即重放日志，
   **③ 恢复与冲突** 出现中断横幅；此后与方式 A 第 3–5 步相同。
5. 自动化版本（每次检查都在临时目录里真实双进程完成该流程）：
   `node task_support/run-checks.mjs` 的 `recovery` 组包含“崩溃继续”和
   “崩溃回滚”两条分支共 28 条断言。

---

## 5. 日志与对照视图的讲解要点

- **④ 可恢复日志** 展示的是逐行 JSONL：`run-start → plan →
  step-start/step-done(含备份引用与哈希) → … → run-terminal`；
  取消/外部修改/冲突/恢复跳过都有独立事件类型与颜色。
- 每完成一步都立即 `Sync`，所以崩溃最多丢失“正在执行的半步”，而所有标记
  done 的步骤都可重放；重放以最新一次 `plan` 事件的 runId 为准。
- 文件对照视图的三侧数据来自：步骤记录的安装内容、`state/backups` 中的
  原字节、目标路径当前字节；冲突时两侧哈希与冲突卡一致。

## 6. 演示后清理

```bash
# 停止服务（Ctrl-C）后删除演示根目录即可，仓库与系统目录均未被写入：
rm -rf "${IW_ROOT:-${TMPDIR:-/tmp}/install-wizard-demo}"
# 构建产物 bin/ 已在 .gitignore 中，可保留以便下次启动。
```

## 7. 自动化检查（无需浏览器、无需端口）

```bash
node task_support/check-inputs.mjs
node task_support/run-checks.mjs   # 输出 CHECK_RECEIPT 与 APPLICATION_CHECKS_OK
go test ./...
```

`test/checks.mjs` 会自行 `go build` 并以 `installwizard cli` 行协议驱动真实
引擎；其中 recovery 组会 spawn 第一个进程跑到 step2 后断言退出码 77，再
spawn 第二个进程验证日志恢复。浏览器侧的人工演示步骤即本文件。
