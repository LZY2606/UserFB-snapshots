# 一次性配置区 OTP 写入预演台

这是一个工位培训用的本地应用：用 Go 实现模拟 OTP 设备与写入计划服务，用原生浏览器
（无框架、无构建步骤）展示旧配置、逐位预演和失败后的实际图像。

**它只操作随包的 JSON 模拟设备图像，不访问任何真实芯片或在线服务。**
**它不会把不可逆写入伪装成数据库回滚：任何已经烧成 0 的位都会真实保留，并在界面上
如实显示。**

## 快速开始

```sh
# 1) 材料完整性（可选）
node task_support/check-inputs.mjs

# 2) 启动应用（默认 http://127.0.0.1:8099）
go run ./cmd/server

# 3) 运行实现检查（normal / counterexample / recovery）
node task_support/run-checks.mjs
```

首次启动会把 `materials/device-image.json` 复制为运行镜像 `var/device-image.json`，
会话状态写到 `var/state/`。**之后的普通重启会保留运行镜像与会话**，这正是“重启后基于
当前图像重新规划”的训练前提；`materials/` 与 `scenarios/` 中的源文件永远不被修改。

常用参数：

```sh
go run ./cmd/server -port 8099            # 端口
go run ./cmd/server -image scenarios/counterexample.json -reset  # 从场景重置
go run ./cmd/server -state path/to/dir    # 指定会话状态目录
go run ./cmd/server -reset                # 重新复制源镜像并清空会话
```

### 训练环境重置（离线文件恢复）

真实 OTP 位无法恢复。为了反复练习，可以停止服务后用显式的 `-reset` 或文件覆盖：

```sh
go run ./cmd/server -reset
# 或
cp materials/device-image.json var/device-image.json
rm -rf var/state
```

或直接以某个训练场景启动：

```sh
# 反例：bank 1 的 bit 1 已烧成 0，目标 mode=2 需要它为 1，必须跳过 bank 1
go run ./cmd/server -image scenarios/counterexample.json -reset

# 已提交奇偶损坏：bank 1 data=0003 的实际奇偶应为 0，却存成 1，应报损坏
go run ./cmd/server -image scenarios/corrupted.json -reset
```

这只替换本地模拟 JSON 文件并清空训练会话，**不是硬件回滚**，也不存在于应用内的
“撤销”按钮——界面刻意不提供这种误导性操作。

## 浏览器操作说明

打开 `http://127.0.0.1:8099`：

1. **左栏：设备图像** 逐个展示 8 个有序 bank。每个 bank 显示 16 位 data、4 位组奇偶、
   1 个提交位。`1`（灰）是未烧位，`0`（橙）是已烧位；`commit=0` 表示已提交，最高已
   提交的 bank 用蓝框标出，它就是当前配置。
2. **左栏下方：旧配置** 显示当前已提交 bank 的 data/mode/calibration/奇偶，并列出组
   奇偶的 4 个异或分组计算过程。
3. **右栏：目标与预演** 输入 mode（data 低 8 位）和 calibration（data 高 8 位），点击
   “预演计划（不写入）”。预演会展示：
   - 选中哪个 bank、目标 data/parity；
   - 被跳过的每个 bank 及**不可逆位冲突**（哪位已经是 0、目标却需要它为 1）；
   - 逐步计划：先写 data、再写 parity、读回校验、最后才烧 commit；
   - **零写动作证明**：计划前后图像摘要一致，且发出的写动作数为 0。
4. 计划可用时点击“确认执行该计划”，进入写会话；用“执行下一步并暂停”逐步推进。
   每步都会重新从磁盘读取图像，写动作持久化后才允许下一步。提交位永远是最后一步。
5. **故障练习**：在“故障点”选择步骤与模式（之前中断 / 烧一半位后中断 / 完整执行后
   中断），设置后逐步执行到该点。中断后右栏“失败 / 中断后的实际图像”会重新读取磁盘，
   显示真实保留的 0 位和仍然有效的旧配置。
6. **中断后重新开始**：点击“基于当前图像重新规划”。它会重新读取现图像、重新判断兼容
   性，不沿用旧容量结论，也不撤销任何已烧零位。已经提交但奇偶损坏的 bank 会直接报
   “损坏”，不会偷偷回退到更旧的已提交版本。

### 真实浏览器演示步骤（可复现）

以下步骤在任意现代浏览器中按顺序操作即可复现三类场景：

**A. 正常写入（normal）**
1. 使用默认随包图像（bank 0 已提交为 `0000`，bank 1..7 空白）。
2. mode 填 `1`，calibration 填 `0`，点“预演计划”。
3. 预期：选中 bank 1，目标 data `0001`、parity `1`；计划为 data → parity → 校验 → commit；
   零写动作证明显示摘要一致、写动作 0。
4. 确认后连续点“执行下一步并暂停”4 次。前 3 次后 bank 1 的 commit 仍为 `1`、当前配置仍是
   bank 0；第 4 次后 bank 1 的 commit 变为 `0`，蓝框移到 bank 1。

**B. 反例：位冲突跳过（counterexample）**
1. 用 `go run ./cmd/server -image scenarios/counterexample.json -reset` 启动（bank 1 的 data
   为 `FFFD`，bit 1 已为 0，commit=1）。
2. mode 填 `2`，预演。
3. 预期：bank 1 被跳过，界面列出“data 位 1 已为 0，目标需要该位为 1”的不可逆冲突；
   bank 2 被选中。预演前后图像摘要不变。

**C. 中断与恢复（recovery）**
1. 默认图像，mode `1`，预演并确认。
2. 在故障点选择 commit 步骤 + “之前中断”，设置；逐步执行到该点。
3. 预期：会话变为“已中断”；实际图像显示 bank 1 的 data/parity 已是目标值、commit 仍为 1、
   当前配置仍是 bank 0。
4. 点“基于当前图像重新规划”，预期新计划只包含“读回校验 → 提交”两步，选中 bank 1。
5. 确认并执行两步，bank 1 提交成功成为当前配置。

### 破坏性奇偶演示
用 `go run ./cmd/server -image scenarios/corrupted.json -reset` 启动：bank 1 是最高已提交 bank，
data `0003` 需要 parity `0`，实际存成 `1`。预览时会报“当前配置奇偶损坏”并拒绝写入，且不会
回退到更旧的已提交 bank 0。

## 规则实现说明

- 设备：8 个有序 bank；每 bank 16 位 data + 4 位组奇偶 + 1 个 commit 位；空为 1。
- 组奇偶：parity 第 j 位 = data 第 4j..4j+3 位的异或（j=0..3）。
- 写入合法条件：`old & desired == desired`（只能 1→0）。提交后不可再改。
- 当前配置：最高的 `commit=0` bank。规划前先校验它的奇偶，坏了就停止报损坏。
- bank 选择：从当前配置之后开始，取最低的、data 与 parity 都兼容目标的未提交 bank；
  不兼容则记录跳过原因并继续；全部耗尽则拒绝。
- 数据语义：data 低 8 位为 mode、高 8 位为 calibration；修改 mode 必须保留当前
  calibration。
- 目标与当前数据完全相同 → 无写入（noop）。
- 计划绑定整设备图像摘要；同一设备只允许一个写入会话；预览后摘要变化则确认被拒绝。
- 执行：先写 data 与 parity 并读回校验，最后才烧 commit；每个写动作持久化并重新读回后
  才继续。故障后重新读取 JSON，从不重建全 1 影子图像。
- 重启：会话标记为 `stale`，必须基于当前图像重新规划，不能沿用旧容量判断。

## 目录

```
cmd/server          HTTP 服务入口（本地 127.0.0.1）
cmd/checkdriver     供 test/checks.mjs 进程内驱动真实 HTTP 处理器
internal/model      设备图像、组奇偶、可烧性、原子持久化
internal/plan       纯规划：选 bank、跳过原因、步骤、零写动作审计
internal/hw         写入会话状态机、逐步执行、故障、恢复、重启
internal/server     HTTP 路由与静态文件
web/                原生 HTML/CSS/JS 界面
scenarios/          浏览器演示用的训练场景图像（反例、损坏奇偶）
test/checks.mjs     normal / counterexample / recovery 三组真实检查
```

## 检查

```sh
node task_support/check-inputs.mjs   # 输入材料完整性
node task_support/run-checks.mjs     # 应用程序检查（真实实现，含断言）
go test ./...                        # Go 单元与集成测试
```

`run-checks.mjs` 的 `test/checks.mjs` 通过 `cmd/checkdriver` 进程内调用真实 HTTP
处理器、控制器与规划逻辑。之所以不使用监听端口，是因为本任务环境的沙箱禁止本地端口
绑定；浏览器演示仍使用真实的 `go run ./cmd/server` 服务。
