# 层级布尔模块编辑器 HierBoole

数字逻辑课程用的**层级布尔模块编辑 / 版本绑定 / 穷举等价比较**应用。
后端用 Go 标准库实现全部权威语义（无第三方依赖、无外部求解器），前端是**原生 HTML/CSS/JavaScript**（无框架、无构建步骤），由 Go 以 `go:embed` 一起提供。

基本门只有 `AND / OR / NOT / XOR`；模块可以实例化别的模块；根模块输入最多 12 位；所有网络必须是无环组合电路。不画毛刺波形，只回答“修改前后是否真的等价”。

## 启动

要求 Go 1.22+（开发验证使用 Go 1.26）。在仓库根目录：

```bash
go run .
# 或编译后运行
go build -o hierlogic . && ./hierlogic
```

然后浏览器打开 <http://localhost:8090>。

可选环境变量：

- `HIERLOGIC_ADDR`：监听地址，默认 `:8090`（例如 `127.0.0.1:18090`）。
- `HIERLOGIC_DATA_DIR`：项目持久化目录，默认 `data/`（保存项目后写入 `data/project.json`；不存在时使用内置示例）。

> 若在禁止本地端口绑定的沙箱里启动遇到 `bind: operation not permitted`，请在你自己的终端运行上面的命令，或为沙箱开启本地端口绑定；`node task_support/run-checks.mjs` 走的是无端口 CLI，不受此限制。

## 自动化检查

```bash
node task_support/check-inputs.mjs     # 材料完整性（materials/ 校验）
go test ./...                          # 16 个 Go 引擎/HTTP 测试
node task_support/run-checks.mjs       # 验收入口：执行 test/checks.mjs 的三组真实实现检查
```

`test/checks.mjs` 导出 `checks = [normal, counterexample, recovery]`，与 `materials/cases.json` 三个用例一一对应。它会先用 `go build` 编译仓库根的同一个 Go 引擎到 `.cache/hierlogic-check`，再通过 `hierlogic check <cmd>` 的 JSON 协议（compare / switch / evaluate / validate）调用**真实实现**并断言：

| 检查组 | 场景 | 关键断言 |
| --- | --- | --- |
| `normal` | 根版本 `a AND b` vs `a OR b`，位序 `[a,b]` | 最小反例向量 `01`，旧输出 0、新输出 1；另有德摩根等价对报告已检查 4 组 |
| `counterexample` | 共享模块 `m` 的两个实例 `x,y` 都绑 `m@1`，只把 `x` 换到 `m@2` | `y` 仍绑 `m@1` 且仍表现为 AND；打乱节点排列后结果不变 |
| `recovery` | 目标版删除端口 `p` 且存在到 `p` 的连线 | 整次换版被拒（`port_deleted`），回显文档与提交前一致，实例绑定与连线保留；方向不符同样被拒 |

## 浏览器操作演示步骤（真实界面）

应用启动后默认加载内置课程示例（也可随时点右上角“重置内置示例”）。

### 1. 认识“共享子模块两实例，一旧一新”

左侧模块库有三个模块：

- **Top（ROOT 根模块）**：4 个输入 `in_a..in_d`、2 个输出 `out_old/out_new`。
- **共享子模块 Shared**：稳定端口 `sp_a/sp_b/sp_y`；
  - `v1 · 旧版 AND`（门 `sg_core=AND`）
  - `v2 · 新版 XOR`（同一组端口 ID，`sg_core=XOR`，门的摆放位置刻意不同）
  - `v3 · 破坏性：删除 sp_b`（只保留 `sp_a/sp_y`，`NOT sp_a`）
- **Eq（等价练习）**：`v1 = A AND B`，`v2 = NOT(NOT A OR NOT B)`（德摩根）。

打开 Top 画布，可直接看到两个实例节点：

- `U_old · 保留旧版 Shared@v1`（AND）
- `U_new · 已换新 Shared@v2`（XOR）

二者在画布上的坐标/排列不同，但语义只由稳定 ID 与连线决定。

### 2. 比较修改前后的根版本，得到最小反例与层级路径

1. 切到右侧 **「比较」** 页（应用启动时已自动对 `Top v1 / Top v2` 跑过一次）。
2. 模块选 `Top`，A 选 `v1 · 修改前`，B 选 `v2 · 修改后`，点 **按端口 ID 枚举并比较**。
3. 结果应为**不等价**：红色位向量框显示 **`0001`**。
   - 位序固定为输入端口 ID 字典序 `[in_a, in_b, in_c, in_d]`，`0<1`，首位对应最小 ID；
   - `0001` 即 `in_a=0, in_b=0, in_c=0, in_d=1`：旧版 `U_new` 的 AND 输出 0，新版 XOR 输出 1；
   - 这是字典序最小的反例（更早的 `0000` 等输入两侧输出相同）。
4. **第一个不同输出**按输出 ID 排序取到 `out_new`（`out_new < out_old`），卡片显示 A=0 / B=1。
5. 在 **层级实例路径** 中展开链路：
   `输出 out_new → 实例 U_new（Shared@v1 ⇄ Shared@v2）→ 子模块输出端口 sp_y → 门 sg_core（AND ⇄ XOR）`，
   末端双侧卡片给出该节点在 `sp_a=0, sp_b=1` 下的输入值与输出 0/1；下方还有两侧完整求值锥树可逐层展开。

### 3. 等价时给出已检查输入数

在比较页把模块切到 **Eq**，A=`v1`、B=`v2`，运行比较：

- 绿色 **EQUIVALENT 等价**；
- 提示“全部 `2^2=4` 组输入输出一致，**已检查输入数：4**”。

### 4. 换版前的全局检查与原子拒绝（recovery 流程）

1. 在 Top 画布单击选中 **U_old** 节点，右侧切到 **「属性」**。
2. 在“给该实例换版（整次事务）”的目标版本下拉中选 **`v3 · 破坏性：删除 sp_b`**，点 **检查兼容性与全局连线，并原子换版**。
3. 界面出现红色错误：`port_deleted`——目标版删除了稳定端口 `sp_b`，且全局连线 `tw2`（`in_b → U_old.sp_b`）仍在；顶部问题横幅与「检查」页同步列出。
4. **整次提交没有发生**：U_old 仍显示 `Shared@v1`，到 `sp_b` 的连线仍在，画布节点出现红色问题标记。可在「检查」页点问题项定位。
5. 同理可构造/观察另外三类拦截：把 Shared 端口方向改掉后换版（`direction_mismatch`）、目标版新增输入端口不接线（`dangling_input`）、连线接成环或层级依赖成环（`cycle`）。所有检查先完成，任一不过就返回原文档。

### 5. 成功换版与实例隔离（counterexample 流程）

- 在 U_old 属性中把目标版本选成 **`v2 · 新版 XOR`**（与 v1 端口 ID/方向完全一致），点换版：成功提示后 U_old 绑定变为 `Shared@v2`；画布上 U_new 本就绑定 v2，**其他实例的绑定与连线不受影响**。
- 想亲手复现“两个实例一旧一新”的产生过程：点右上角“重置内置示例”回到 Top v2 草稿状态；也可以把 U_new 先切回 `v1`（兼容，成功），此时两个实例都绑 v1，再只对 **U_new** 执行换版到 `v2`——U_old 始终停留在 `v1`。
- 「仿真」页可切换 Top 四个输入位并求值，输出芯片显示 `out_old/out_new`，并提供每个输出的层级求值轨迹。

### 6. 编辑能力

- 顶部工具条：添加输入/输出端口（根模块输入到 12 位后拒绝再加）、添加 AND/OR/NOT/XOR 门、选择模块后放置实例（只能绑定该模块**已提交**版本）。
- 从引脚圆点拖到引脚圆点连线：绿点=驱动端（模块输入端口/门输出/实例输出），红点=输入端；方向接反会被拒绝；每个输入引脚恰好一条驱动线，重复接线自动替换旧线。
- 拖动门/实例排列；单击选中后用属性面板改显示名、端口方向、门类型、实例显示名/引用模块；选中连线或节点后按 `Delete` 删除（会连带删除相关连线）。
- 「版本」页填写说明后 **校验并提交草稿为新版本**：校验通过才生成不可变的 `vN` 快照；旧版本与所有仍绑定旧版的实例不会被悄悄改写。左侧模块卡显示各模块全部版本 chip，根模块带 ROOT 标记。
- 右上角“保存项目”把当前文档写入服务器 `data/project.json`；换版/提交成功也会自动持久化。

## 核心语义与实现约定

- **身份**：端口 ID 模块内唯一且跨版本稳定；显示名只用于展示，不参与连接与比较。连线与比较全部按 ID 对齐。
- **版本绑定**：`Instance { moduleId, versionId }` 只指向已提交版本；`draft` 永远不是绑定目标。修改模块并提交只会新增版本，不会改动任何旧快照或实例绑定。
- **原子换版**（`ApplySwitch`）：深拷贝工程 → 先做端口删除/方向变更/新增输入的兼容性检查 → 在候选文档上只改目标实例 → 对候选做完整闭包校验（每输入恰一线、方向、悬空、内部环、版本依赖环）→ 全部通过才返回新文档；任何问题返回原文档与结构化 `Issue`。
- **环检查顺序**：先构建“模块版本依赖图”（`module@version → 实例绑定的 module@version`）并做 Kahn 无环检查，通过后才递归展开实例求值，避免层级环导致栈耗尽；版本内部另有节点依赖图环检测。
- **等价比较**（`CompareVersions`）：两个版本的输入/输出**稳定端口 ID 集合必须完全相同**，否则返回 `interface_mismatch`（列出各自独有 ID）。输入按 ID 字典序固定位序、`0<1`，按掩码升序枚举（首位 ID 为最高位），第一个出现输出差异的赋值即字典序最小反例；输出同样按 ID 排序取首个差异；随后在两侧同坐标锥树上确定性并行遍历，给出 `输出 → 实例路径 → 首个分歧节点（含两侧门型/绑定/引脚值）`。坐标、切片顺序、节点 X/Y 均不参与语义，Go 测试中有专门的打乱排列等价性测试。
- **求值**：纯布尔组合求值（AND/OR/NOT/XOR），层级实例按绑定版本递归展开并带路径环保护；不使用任何 SAT/SMT/外部求解器，枚举上限受根输入 12 位约束。

## 代码结构

```
go.mod              模块 hierlogic，仅标准库
model.go           Project/Module/Version/Port/Gate/Instance/Wire/PinRef/Issue 类型
engine.go          引脚解析、版本/连线校验、依赖 DAG 与环检测、原子换版、提交事务
eval.go            层级求值、数据锥轨迹、差异路径定位、穷举等价比较与最小反例
seed.go            内置课程示例（Top/Shared/Eq）与切片归一化
store.go           服务器内存存储 + data/project.json 持久化
server.go          HTTP API 与 go:embed 静态资源
cli.go             `hierlogic check <cmd>` JSON CLI（test/checks.mjs 使用）
main.go            入口：check 子命令或 HTTP 服务
engine_test.go     16 个引擎/事务/比较/排列无关/HTTP 契约测试
server_test.go     不绑定端口的 handler 级 HTTP 测试辅助
web/index.html     界面骨架
web/styles.css     样式
web/app.js         原生 JS：SVG 画布、拖拽连线/排列、属性面板、版本/比较/仿真/检查页
test/checks.mjs    验收三组检查（normal/counterexample/recovery）
task_support/      任务方提供的材料校验与检查入口（勿改）
materials/         需求与 cases.json（验收场景来源）
```

### HTTP / CLI 接口

| 接口 | 方法 | 请求体要点 | 返回 |
| --- | --- | --- | --- |
| `/api/project` | GET | — | 当前工程 `Project` |
| `/api/project` | PUT | `Project` | `{ok:true}`（持久化） |
| `/api/seed` | GET | — | 内置示例 `{ok,project}` |
| `/api/validate` | POST | `{project, moduleId}` | `{ok, issues[]}` |
| `/api/switch` | POST | `{project, moduleId, instanceId, versionId}` | 成功 `{ok,project}`；失败 `{ok:false,issues[]}`（文档不变） |
| `/api/commit` | POST | `{project, moduleId, note}` | 成功 `{ok,project}`（含新版本）；失败 issues |
| `/api/compare` | POST | `{project, moduleId, a, b}` | `{ok,result}` 或 `{ok:false,issues[]}` |
| `/api/evaluate` | POST | `{project, moduleId, versionId, inputs}` | `{ok,outputs,cones}` |

CLI 协议相同：`echo '<json>' | ./hierlogic check compare`（子命令 `seed|compare|switch|commit|evaluate|validate`），结果 JSON 写 stdout。
