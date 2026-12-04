# 浏览器真实演示步骤（安装向导）

本文件给出可照做的浏览器演示脚本，对应 `materials/cases.json` 的三个公开样例
（normal / counterexample / recovery）以及正常安装与文件对照。所有命令在仓库根目录执行。

> 后端是同一个 Go 引擎：浏览器经 `wizard serve` 的 HTTP/SSE 调用；
> `node task_support/run-checks.mjs` 则用 `wizard engine` stdio 协议驱动同一引擎，
> 并在真实临时目录中完成 SIGKILL 中断、外部改写等确定性验证。

## 0. 启动

```bash
# 终端 A：构建并启动（默认根目录在 $TMPDIR 下，端口 18080）
scripts/demo.sh
# 或自定义：
WIZARD_ROOT="$TMPDIR/wizard-demo" WIZARD_ADDR=127.0.0.1:18080 scripts/demo.sh
```

浏览器打开终端打印的地址：<http://127.0.0.1:18080/>。
页面顶部会显示**唯一可写目录**（`-root`）与日志位置
`<根目录>/.wizard-state/journal.json`。

若浏览器无法连接而终端报 `bind: operation not permitted`，说明你所在的执行环境
禁止监听本地端口（与应用无关）；在自己的终端直接运行上面的命令即可。

约定下文用：

```bash
ROOT="${WIZARD_ROOT:-$TMPDIR/intranet-wizard-demo/target}"   # 与 scripts/demo.sh 默认一致
```

---

## 场景 A：正常计划 → 对照 → 安装 → 运行装好的应用

1. 页面停在 **① 计划预览**。先点 **“① 预置旧版本现场（演示覆盖与备份）”**。
   后端在 `$ROOT` 写入旧版 `version.txt`、`conf/intranet.conf`、
   `bin/intranet-desk`（0755）、`assets/welcome.txt`，并重建计划。
2. 观察顶部四张计数卡：出现 **覆盖旧文件** 与 **生成配置**（`conf/intranet.conf`）；
   磁盘卡片中“覆盖前备份”有非零字节，公式行展示
   `峰值 = 新内容 + 覆盖备份 + 日志余量 + 现有状态`。
3. 点任意行的 **“对照视图”**（例如 `conf/intranet.conf`）：
   左侧是模板渲染后的计划内容（`SERVER=intranet.example.internal`），
   右侧是旧配置（`SERVER=old-intranet.local`），差异行红/绿高亮；
   可切换视角为“计划内容 vs 当前目标 / 安装写入 vs 当前目标 / 覆盖前备份 vs 当前目标”。
4. 故障点保持 **“不注入故障”**，节奏选 **标准（120ms/步）**，点 **开始安装**。
   - 切到 **② 安装进度**：步骤逐条变 ✓，进度条推进，日志控制台滚动
     `step-start/step-done`；备份步骤明确写出备份字节数。
5. 完成后自动进入 **③ 结果与恢复**：绿色“安装完成”；下方文件树列出真实产物。
6. 在终端运行安装好的应用启动器，证明不是“打印成功”：

```bash
"$ROOT/bin/intranet-desk"
# 应打印 Intranet Desk 1.4.0、APP_HOME=$ROOT、渲染后的 SERVER/PORT/ENV
```

也可以运行包级端到端脚本（独立临时目录，不影响上面的演示）：

```bash
node scripts/e2e-package.mjs     # 末尾应输出 E2E_PACKAGE_OK
```

---

## 场景 B：normal —— 可控失败点触发反序回滚（对应 cases.json `normal`）

抽象样例：`preexisting.cfg="old"`，动作 `backup:cfg → write:cfg=new → fail`，
预期回滚后 `cfg` 字节为 `old`、原目录仍在。浏览器等价操作：

1. 用一个**全新根目录**启动最干净：

```bash
WIZARD_ROOT="$TMPDIR/wiz-normal-demo" WIZARD_ADDR=127.0.0.1:18081 scripts/demo.sh
ROOT="$TMPDIR/wiz-normal-demo"
```

   打开 <http://127.0.0.1:18081/>，点 **预置旧版本现场**。
2. 在 **可控失败点** 下拉中选择标签含 `docs/guide.txt` 的那一步
   （形如 `16. [write] 新建文件 docs/guide.txt`；序号随预置状态变化，认准路径），
   故障类型保持 **“在该步骤注入写入失败 → 触发反序回滚”**，节奏选快速或标准。
3. 点 **开始安装**。该步骤被注入模拟 I/O 错误，页面出现红色失败步骤，
   随后引擎自动按反序补偿，日志出现一连串 `rollback-action`。
4. 结果页显示 **“某一步写入失败，已按反序恢复”**；
   “反序恢复报告”中 `恢复原字节/权限` 与 `删除本次新建` 计数大于 0，
   动作列表逐条列出恢复/删除/保留目录。
5. 终端核对真实字节与权限（这是断言级证据）：

```bash
# 被覆盖过的配置应恢复为预置旧内容，且权限保持 0644
grep -q 'SERVER=old-intranet.local' "$ROOT/conf/intranet.conf" && echo "cfg 字节已恢复 old"
stat -f '%Lp %N' "$ROOT/conf/intranet.conf"          # 期望 644
# 旧启动器被恢复（内容仍是 1.3.0，权限仍是 0755）
grep -q '1.3.0 (old)' "$ROOT/bin/intranet-desk" && echo "launcher 原字节已恢复"
stat -f '%Lp %N' "$ROOT/bin/intranet-desk"            # 期望 755
# 安装中新文件已被删除；安装前就存在的目录保留
test ! -e "$ROOT/data/servers.json" && echo "新建文件已删除"
for d in bin conf assets; do test -d "$ROOT/$d" && echo "预先存在目录保留: $d"; done
# 备份产物已清理，日志仍在
ls "$ROOT/.wizard-state/backups" | wc -l              # 期望 0
test -f "$ROOT/.wizard-state/journal.json" && echo "journal 可恢复日志存在"
```

权威的自动化等价断言见 `test/checks.mjs` 的 `normal` 组（16 条断言，
包含 `cfg` 权限恢复为 `0600`、`keepdir/sentinel.txt` 保留等）。

---

## 场景 C：counterexample —— 安装中被外部改写，回滚保留修改并报告冲突

抽象样例：`write:newfile=v1 → external:newfile=v2 → cancel`，
预期保留 `v2` 并报告回滚冲突。浏览器提供了一个**绕过引擎直接写盘**的演示按钮，
等价于“别的程序”改文件：

1. 启动一个新根目录（端口可换）：

```bash
WIZARD_ROOT="$TMPDIR/wiz-conflict-demo" WIZARD_ADDR=127.0.0.1:18082 scripts/demo.sh
ROOT="$TMPDIR/wiz-conflict-demo"
```

   打开页面，点 **预置旧版本现场**（让步骤足够多、节奏选 **慢速 400ms/步**）。
2. 点 **开始安装**，切到进度页；等前几个 `write:` 步骤出现 ✓
   （日志出现 `完成：…`）。
3. 点击进度页下方的 **“模拟其他程序改写文件（制造回滚冲突）”**。
   后端会把**最近一个已完成的写入目标**直接改写为外部内容
   （`/api/demo-external-edit`，不经过计划/日志），控制台打印被改路径与当前哈希。
4. 立即点击 **“取消安装并反序恢复”**（慢速节奏下有充足窗口；
   即使多走了几步也不影响判定）。
5. 结果页出现黄色 **回滚冲突** 面板：
   - 冲突条目给出路径、类型 `external-modified`、安装后哈希与回滚时当前哈希；
   - 报告中 `保留的冲突修改` 计数为 1；
   - 点 **“查看对照（安装写入 vs 当前保留）”**：左栏是安装内容，
     右栏是外部写入的 `EXTERNAL-MODIFIED-AT …` 内容，差异清晰可见；
   - 也可点 **“查看备份 vs 当前”** 确认备份仍在但**没有被压回**。
6. 终端核对修改确实保留：

```bash
# 被按钮改写的那个文件（路径以页面冲突面板为准，通常是较早完成的写入目标之一）
grep -l 'EXTERNAL-MODIFIED-AT' "$ROOT" -r --exclude-dir=.wizard-state || true
# 例如冲突面板显示 conf/intranet.conf 时：
# cat "$ROOT/conf/intranet.conf"
```

确定性的自动验证（用 Node `fs.writeFileSync` 直接写 `v2`、屏障保证时序、
`SIGKILL` 级别的进程隔离由 recovery 组覆盖）见 `test/checks.mjs` 的
`counterexample` 组（11 条断言，校验 `v2` 保留、冲突哈希分别等于
`sha256(v1)`/`sha256(v2)`）。

> 也可以不用按钮：在安装进行中自行用终端改写目标，例如
> `printf 'v2' > "$ROOT/<某个正在安装的文件>"`，效果相同——
> 引擎只在回滚时比对哈希，任何外部修改都会被识别并保留。

---

## 场景 D：recovery —— 模拟进程中断 → 重启 → 继续或补偿

对应材料样例 `journal: "step2-complete"` + `restart: true`，
预期不重做 step2、按日志恢复到可继续或可补偿状态。

### D1. 浏览器崩溃故障 + 重启恢复（继续安装）

1. 启动专用根目录：

```bash
WIZARD_ROOT="$TMPDIR/wiz-recovery-demo" WIZARD_ADDR=127.0.0.1:18083 scripts/demo.sh
ROOT="$TMPDIR/wiz-recovery-demo"
```

   打开 <http://127.0.0.1:18083/>。
2. 在 **可控失败点** 选择最后一步 `write:version.txt`（认准路径 `version.txt`），
   故障类型选 **“该步骤完成并落盘后模拟进程中断（需重启服务恢复）”**，节奏选快速。
3. 点 **开始安装**。该步骤完成、`journal.json` 原子落盘后，服务进程以
   `os.Exit(137)` 退出（终端 A 打印 `CRASH_FAULT: …` 并回到提示符）；
   浏览器的 EventSource 断开并自动重连失败，轮询持续重试。
4. 在**同一个终端**用**相同的 `WIZARD_ROOT`** 重新启动：

```bash
WIZARD_ROOT="$TMPDIR/wiz-recovery-demo" WIZARD_ADDR=127.0.0.1:18083 scripts/demo.sh
```

   回到浏览器刷新页面（<http://127.0.0.1:18083/>）。
5. 结果页顶部出现橙色 **恢复横幅**：
   “检测到上次安装中断……已完成 N 步（…）；未执行 M 步（…）”。
   这来自新进程加载 `<root>/.wizard-state/journal.json` 的真实状态。
6. 点 **继续安装（跳过已完成步骤，不重复覆盖）**：
   进度日志中已完成步骤显示 `↷ 跳过已完成步骤`（`step-skip`），
   只有未执行步骤真正运行；最终绿色“安装完成”。
7. 查看日志文件确认恢复痕迹（纯 Node 一行）：

```bash
ROOT="$TMPDIR/wiz-recovery-demo" node -e '
const fs=require("fs");
const j=JSON.parse(fs.readFileSync(process.env.ROOT+"/.wizard-state/journal.json","utf8"));
for (const s of j.steps) console.log(s.seq, s.id, s.status, "executions="+s.executions);
console.log("journal.status =", j.status);'
# 期望：崩溃点及其之前的步骤 status=done 且 executions=1；全部最终 done，journal.status=completed
```

### D2. 重启后选择“全部反序回滚”（可补偿状态）

重复 D1 的第 1–4 步制造一个停在 `running` 的日志（例如把崩溃点选在中间某步），
刷新后在恢复横幅点 **“按日志全部反序回滚”**：引擎对所有 `done` 步骤逆序补偿，
结果页出现回滚报告；被覆盖文件恢复原字节与权限，新建文件/空目录被删除，
预先存在的目录保留。

### D3. 自动化的硬中断验证（最确定）

```bash
node task_support/run-checks.mjs
```

`recovery` 组（27 条断言）会：启动真实二进制 → 在 `step2` 完成、屏障挂起时
`SIGKILL` 进程 → 直接解析磁盘 journal 断言 `step1/step2=done`、`step3=pending`、
`status=running`、备份字节与权限正确 → 启动**新进程** `init` 断言
`doneIds=[step1,step2]`、`pendingIds=[gate-crash,step3]` → `resume` 并放行屏障 →
断言没有任何 `step-start` 落在 step1/step2、step2 `executions===1`；
另有第二现场验证新进程直接 `rollback` 后 `cfg` 恢复 `old3` 与 `0644`。

---

## 演示后清理

所有产物都在各自的 `$WIZARD_ROOT`（默认 `$TMPDIR/intranet-wizard-demo/target`）内，
不涉及系统目录或注册表；删除这些临时目录即可完全清理：

```bash
rm -rf "$TMPDIR/intranet-wizard-demo" "$TMPDIR/wiz-normal-demo" \
       "$TMPDIR/wiz-conflict-demo" "$TMPDIR/wiz-recovery-demo" \
       "$TMPDIR/wiz-e2e-package-"* "$TMPDIR/wizard-check-bin" "$TMPDIR/wizard-demo"
```

仓库内不会产生安装目标；构建二进制默认输出到 `$TMPDIR/wizard-demo/wizard`
（手动 `go build -o wizard .` 会在仓库根生成 `wizard`，已被 `.gitignore` 忽略）。
