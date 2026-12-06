# 借用图检查器

内存安全课程演示：**对象明明还活着，为什么某条访问也可能不合法？**

本项目用材料（`materials/`）定义的小型借用图语言建模这一问题。它不解析
C 或 Rust，也不执行任何本机代码；Go 检查服务只解释这几条借用指令。

- 语言：`own` / `shared` / `mut` / `read` / `write` / `move` / `end`，
  以及只读布尔开关的 `if`（`not` / `and` / `or` 条件）。
- 检查：枚举所有布尔赋值（最多 8 个 flag ⇒ 256 条路径），逐条执行；
  非法指令只记录诊断，不改变状态，路径继续。
- 诊断：每个违规位置给出 `false<true`、flag ID 排序下的**最小条件见证**
  （可放松的 flag 会被去掉），一条**借用链**，并由一个**独立重放器**
  核对（重放器不调用分析器的内部传播函数）。
- 界面：原生浏览器编辑页；诊断可单步回放到具体路径，查看冻结与恢复。
- 编辑后旧见证失效：检查结果携带 `programHash`，任何 trace/replay
  请求若哈希不符即返回 `409 stale witness`。

## 启动

```sh
go build -o .build/borrow-server ./cmd/server
.build/borrow-server            # 默认 http://127.0.0.1:8787
# 或：go run ./cmd/server -addr 127.0.0.1:8787
```

打开 `http://127.0.0.1:8787`。页面内嵌在 Go 二进制里，无需 Node 或构建步骤。

> 注意：本会话的沙箱禁止监听本地端口（`listen EPERM`），因此在当前环境里
> 服务器可以构建但无法绑定端口。请在你自己的终端直接运行上面的命令。

## 浏览器操作说明

1. 页面启动即检查「正常共享」示例：共享引用 `r`/`s` 并存，所有者 `A`
   仍可 `read`。
2. 点「重借用冻结」示例：`mut A as p`、`mut p as c` 之后 `p` 进入**冻结**
   （紫色"冻结"徽标），`write p` 在第 4 行报 `FROZEN`；`end c` 之后
   `p` 恢复为"可读写"，最后一条 `write p` 合法。用「单步冻结 / 恢复」页的
   下一步按钮逐条观察绑定树和 `frozen` 徽标。
3. 点「相关分支」示例：同一个开关 `b` 两次判断保持关联；`b=true` 走
   `read r`，`b=false` 走 `write r`。诊断的见证是 `b=false`，并且只出现在
   该分支。两个互不可能的路径不会被拼成假警告。
4. 点「分支不误报」示例：`r` 在两条互斥分支里分别指向 `A` 和 `B`；
   随后写另一侧所有者。若把两条分支的状态直接合并，会凭空得到冲突；
   按赋值逐条检查则不报错。
5. 「所有路径」页列出每个布尔赋值及其是否违规。
6. 修改编辑区 JSON 后，任何旧诊断都立即失效；重新点「检查全部赋值」才会
   产生新的见证。把旧见证（含旧 `programHash`）发给 `/api/trace` 会得到
   409。

## 语言与语义摘要

| 指令 | 含义 |
| --- | --- |
| `own X` | 建立独立所有者 `X`；名称必须当前未绑定 |
| `shared S as R` | 取得共享引用；源可以是所有者或引用 |
| `mut S as R` | 取得独占引用；源可以是所有者或引用 |
| `read X` / `write X` | 访问所有者或引用 |
| `move A as B` | 转移所有者；目标名必须未绑定 |
| `end R` | 结束引用；必须无活跃子引用且不是所有者 |

规则（与 `materials/requirements.md` 一致）：

- 多个共享引用可共存；所有者可被 `read` 但不能在活跃独占根借用下被访问。
- 独占引用排斥其他根借用（共享或独占根借用）。
- 从独占引用产生子引用时，父引用冻结；**所有**子引用结束后才恢复。
- 共享引用只读，不因共享子引用冻结。
- 有借用时不能 `move` / `write` 所有者；仍有活跃子引用的父不能 `end`。
- `if` 不建立词法作用域，选中分支的绑定可用于后续指令。
- 所有者和引用共用名称空间；活跃名称不可覆盖，`end` 后可重新绑定。

## 检查

```sh
node task_support/check-inputs.mjs     # 材料完整性
node task_support/run-checks.mjs       # 应用检查（自动构建 .build/borrow-cli）
go test ./...                          # Go 单元与 HTTP 测试
```

`test/checks.mjs` 导出 `checks`，含 `normal`、`counterexample`、`recovery`
三组，每组通过子进程调用真实 CLI 并执行断言；`run-checks.mjs` 会核对
`CHECK_RECEIPT` 收据和断言数量。

无网络的等价入口：

```sh
printf '%s' '{"program":["own A","mut A as p","mut p as c","write p","end c","write p"]}' \
  | .build/borrow-cli check
```
