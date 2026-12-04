# 教学调试器的热替换安全点

一个用于课堂演示“**函数修改后，为什么旧调用不会自动变成新代码**”的小型脚本调试器。
Go 实现一个受限语言的解释器与调试会话，浏览器用于编辑源码、查看调用栈和单步执行。
**不运行任何用户提供的 Go 或 JavaScript 代码**：前端是随二进制发布的固定脚本，
用户输入的程序只交给内置解释器。

## 受限语言

词法作用域、`let`、`fn`（支持嵌套函数与闭包）、`if`/`else`、`return`、
有符号 64 位整数的 `+ - * / %` 与比较运算、函数调用、内置 `print`。
整数溢出与除零在运行期报错；热替换只发生在语句边界，绝不会在一条表达式执行中途改代码。

## 核心语义（本工具要演示的内容）

1. **旧栈帧锁定旧版本**：每个调用帧直接持有自己那一份函数版本指针和字节码。
   暂停在语句边界替换函数时，只改全局名字绑定；已在栈上的帧继续执行旧函数体。
2. **新全局调用进入新版本**：替换之后，从全局名字发起的调用才解析到新版本。
   递归中途替换会出现“旧帧 + 新帧”混合计算（示例输出 `201`，全新调用才是 `300`）。
3. **闭包保留创建时的函数体与捕获环境**：闭包对象持有版本指针和定义时刻的词法环境，
   全局改名不影响已存在的闭包（反例：替换后旧闭包仍输出 `42` 而非 `1040`）。
4. **每帧显示实际代码版本**：栈帧快照严格携带该帧所属版本的源码与行号，
   不会把旧帧的行号画到新源码上。
5. **断点绑定函数版本 + 语句身份**：语句在编译时获得全局唯一 `StmtID`。
   替换后按 AST 结构路径迁移；无法唯一映射的断点置为**悬置**并要求用户确认，
   绝不自动挪到同一行。
6. **错误新版本不影响当前程序**：词法/语法/语义错误的草稿整体拒绝，会话状态不变，
   旧程序可继续单步。
7. **可重放调试动作**：单步、断点、替换（含被拒绝的）全部按序记录，可保存为 JSON
   并在全新虚拟机逐动作重演。`docs/examples/replay-recursive.json` 即“递归帧未退出时改函数”的实例。

## 目录结构

```
cmd/debugd/        Web 服务器入口（内嵌前端，net/http 标准库）
cmd/selftest/      用 httptest 驱动真实 HTTP handler 的端到端自测（不监听端口）
cmd/mkreplay/      生成可重放调试动作脚本
internal/interp/   词法/语法/AST/语义检查/字节码/虚拟机/热替换/断点/重放
internal/web/      JSON API、会话、内嵌静态前端（assets/）
test/checks.mjs    官方检查入口调用的断言（normal/counterexample/recovery）
docs/              浏览器手工演示步骤与重放示例
materials/         输入约定与公开操作样例（未改动）
```

## 启动

```bash
go run ./cmd/debugd                 # http://127.0.0.1:8080
go run ./cmd/debugd -addr 127.0.0.1:9090
```

浏览器操作的完整三场景演示见 [`docs/browser-demo.md`](docs/browser-demo.md)。
若在禁止本地监听的沙箱中启动报 `bind: operation not permitted`，是环境限制，
在普通终端运行同一命令即可；自动化检查不依赖端口（见下）。

## 验证

```bash
node task_support/check-inputs.mjs  # 材料完整性
go test ./...                        # 解释器与 Web handler 的单元/集成测试
node task_support/run-checks.mjs     # normal / counterexample / recovery 三组断言
go run ./cmd/selftest                # 打印端到端事实 JSON
```

`run-checks.mjs` 通过 `go run ./cmd/selftest` 驱动**与浏览器相同的真实 HTTP 处理器**
（基于 `net/http/httptest`，不绑定端口），并直接导入浏览器使用的纯逻辑模块
`internal/web/assets/model.js` 断言前端版本判定。真实浏览器手工步骤在
`docs/browser-demo.md`。

## 设计要点：语句身份而非行号

每次编译语句都获得全局递增、跨版本永不复用的 `StmtID`，并记录它在 AST 中的
结构路径（如 `1`、`0/then/0`）。断点迁移时：

- 新版本同结构路径存在同身份语句 → 自动迁移并保持 active；
- 路径消失 → 断点悬置，列出新版本候选语句（优先同一源码行，行也消失则列全部），
  由用户显式确认或删除，系统从不猜测。

## 重放脚本格式

```json
{ "schema": 1, "initial": "<初始源码>", "actions": [ { "seq": 1, "type": "step", "mode": "run" } ] }
```

动作类型：`step`、`setBreakpoint`、`removeBreakpoint`、`confirmBreakpoint`、
`replace`、`replaceRejected`。被拒绝的替换也在动作流中，重演时同样被拒绝，
因此轨迹与原会话逐动作一致。
