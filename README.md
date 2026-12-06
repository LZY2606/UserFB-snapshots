# DebugLab · 函数热替换演示调试器

编程课用来演示一件事：**函数被修改后，已经进入的旧调用不会自动变成新代码**。
这是一个小型脚本调试器：用 Go 实现受限语言的词法、语法、字节码虚拟机、
版本化函数、断点映射与动作回放；浏览器端用原生 HTML/CSS/JavaScript 做
源码编辑、调用栈、变量环境与单步界面。浏览器只负责界面和 API 调用，
**不会执行任何用户代码，也不运行任意 Go 或 JavaScript 代码**——
被调试的 `let / fn / if / return / print / 整数运算 / 函数调用` 程序
全部由 Go 核心解释执行。

语言语义（见 `materials/requirements.md`）：

- 词法作用域；语句：`let`、`fn`（可嵌套形成闭包）、`if`（含 `else`）、
  `return`、表达式语句；内置 `print(...)`。
- 整数为**有符号 64 位**（内部用 `math/big` 运算后校验范围），溢出、除零
  都会产生运行时错误；除法向零截断、取模余数跟随被除数（与 Go 一致）。
- 支持 `+ - * / %`、比较 `== != < <= > >=`、逻辑 `&& ||`、一元 `- !`。
- 兼容少量 Go 风格标注（参数/返回值上的 `int` 类型名会被跳过），
  示例统一使用无类型写法。

## 启动应用

需要 Go 1.22+（开发环境为 Go 1.26），仅用标准库，无第三方依赖。

```bash
# 在仓库根目录
go run ./cmd/debuglab serve --addr 127.0.0.1:8080
```

然后用浏览器打开：

```
http://127.0.0.1:8080
```

也可以先构建再运行（界面与示例通过 `go:embed` 打进二进制，可在任意目录运行）：

```bash
go build -o debuglab ./cmd/debuglab
./debuglab serve --addr 127.0.0.1:8080
```

> 若环境禁止监听本地端口（沙箱会报 `bind: operation not permitted`），
> 可在设置中允许 `sandbox.network.allowLocalBinding`，或直接使用下面的
> CLI 回放与 `node task_support/run-checks.mjs`（它们走子进程 stdin/stdout，
> 不需要端口）。

打开页面时，服务端已载入内置脚本「递归帧未退出时替换函数」，并停在主程序
第一条语句边界。

## 浏览器操作说明

- **源码编辑**：左侧「源码编辑」标签是带行号、语法高亮的编辑器；
  点行号可在当前最新版本上切换断点；`Tab` 缩进两个空格；`Ctrl/Cmd+Enter` 继续。
  编辑区只是草稿：点顶栏「载入源码 / 重新开始」才会整份重载；
  点「替换光标处函数」会把光标所在的顶层 `fn` 切片交给 Go 核心发布新版本。
- **单步**：顶栏「步入 F11」「步过 F10」「步出 Shift+F11」「继续 F5 / Ctrl+Enter」。
  执行只在语句边界暂停，热替换也只允许在暂停时发生。
- **调用栈**：中栏按栈顶在前列出每一帧，徽章显示该帧**实际执行的代码版本**
  （如 `fact#v1`、`fact#v2`、闭包帧显示 `add@make#v1`）、当前行与实参。
  点击任意帧，左下「帧版本源码」标签会渲染**该版本自己的源码快照**，
  行号、PC 箭头、断点圆点都属于这个版本——旧帧的行号绝不会画到编辑区的新源码上。
- **变量与环境**：选中帧的参数、本帧 `let`、闭包捕获环境（创建时的环境链）
  与全局环境分区展示；函数值带版本归属。
- **断点**：断点绑定「函数版本 + 语句身份（结构路径/签名）」。
  替换函数后，能唯一映射的断点自动迁移到新版本；不能唯一映射
  （无同结构语句，或有多条同结构候选）的断点变为**悬置**（琥珀色菱形），
  不出现在新源码行号上，也不会命中；在右栏点「确认重绑」后，
  在新版本源码里点击目标语句行完成确认（或删除）。系统不会把断点随便挪到同一行。
- **版本链**：右栏「函数版本与断点」列出每个全局函数的 v1/v2/… 徽章，
  点徽章查看该历史版本源码；「替换（取编辑区切片）」可替换指定函数。
- **输出**：`print` 的内容显示在左下角控制台。
- **动作录制与重放**：所有调试操作实时记录为 JSON 动作；
  「导出动作 JSON」保存可重放脚本，「导入并回放」重放任意日志；
  右栏下拉可一键回放两个内置脚本（带逐步动画，结束后回到实时会话）。

## 课堂演示步骤（真实浏览器路线）

1. 启动服务并打开 `http://127.0.0.1:8080`，确认状态徽章为「已暂停 · 语句边界」，
   左栏编辑器中是递归示例。
2. 在右栏下拉选择「递归帧未退出时替换函数」，点「回放脚本」，
   观察动作列表逐条高亮、栈与帧源码随脚本变化。也可以手动按
   `web/examples/recursion-replace.actions.json` 中的动作操作：
   两个断点（`fact` 基例行、递归返回行）→ 继续到 `fact(4)` 命中递归断点 →
   步入、继续、步入、继续，使栈上出现三层 `fact@v1`（n=4/3/2）。
3. 把编辑器里的 `fact` 改成新版本（加法 + 新基例，动作日志中已附文本）：
   ```go
   fn fact(n) {
     if (n <= 0) {
       return 100;
     }
     return n + fact(n - 1);
   }
   ```
   光标放在该函数内，点「替换光标处函数」。弹出提示说明：
   `bp-base` 唯一映射到 v2 第 3 行；`bp-rec` 无法唯一映射已悬置。
4. 在断点面板对 `bp-rec` 点「确认重绑」，在自动打开的 `fact#v2` 源码中
   点第 5 行（`return n + fact(n - 1);`）。
5. 点「继续」：栈顶出现 **`fact#v2`（n=1，命中重绑断点）**，
   其下仍是三个 **`fact#v1`** 旧帧；再继续命中 v2 基例断点（`return 100`）。
6. 继续到结束：全局 `answer = 2424`。讲解混合语义：
   三个旧帧仍执行 v1 的乘法结构，但它们经全局名字 `fact` 发起的新递归调用
   解析到当前最新 v2；v2 基例返回 100、`fact(1)=101`，
   于是旧帧依次算出 `2*101=202`、`3*202=606`、`4*606=2424`
   （纯 v1 是 24，纯 v2 是 110，可点「载入源码」载入纯 v2 源码对照）。
7. 点击栈中任意 `fact#v1` 帧：帧源码区显示 v1 快照与第 5 行 PC；
   切换到「源码编辑」标签，说明编辑区是另一套当前草稿，二者行号互不借用。
8. 演示闭包反例：回放「旧闭包保留旧函数体与捕获环境」脚本
   （`web/examples/closure.actions.json`）。停在 `r = oldc(2)` 时把 `make`
   替换为 v2（嵌套 `add` 改为 `x*y+100`），步入 `oldc`：
   栈帧是 `add@make#v1`、捕获 `x=5`、源码仍是 `return x + y`；
   结束后 `r=7`（旧闭包）而 `r2=114`（替换后新建的闭包）。
9. 演示恢复：把某函数替换成语法错误的文本（如 `fn f(n {`），
   界面提示「新版本被拒绝，当前程序与所有栈帧仍使用旧版本」；
   继续单步，旧程序结果不变。

## 保存与重放调试动作

动作协议是纯 JSON：`load` / `addBreakpoint` / `removeBreakpoint` /
`step`（`into|over|out|continue`）/ `replaceFunction` / `rebindBreakpoint`。
内置可重放脚本：

- `web/examples/recursion-replace.actions.json` —— 递归帧未退出时改函数
  （含断点映射、悬置、用户确认重绑的完整序列与 `expect` 检查点）；
- `web/examples/closure.actions.json` —— 旧闭包保留旧函数体与捕获环境。

命令行直接回放并输出完整轨迹 JSON（不启动浏览器、不监听端口）：

```bash
go run ./cmd/debuglab replay web/examples/recursion-replace.actions.json
go run ./cmd/debuglab replay web/examples/closure.actions.json
# 也可从 stdin 读入：cat my.actions.json | go run ./cmd/debuglab replay
```

浏览器里「导出动作 JSON」得到的文件可用同样方式重放，或用
「导入并回放」在页面上逐步动画重放。回放是确定性的：无时钟、随机数或网络。

## 检查与测试

任务约定的检查入口（会构建真实 Go 核心并执行 `test/checks.mjs` 的
`normal` / `counterexample` / `recovery` 三组断言，每组都调用真实实现）：

```bash
node task_support/check-inputs.mjs     # 材料完整性
node task_support/run-checks.mjs       # 三组应用检查，输出 APPLICATION_CHECKS_OK
```

其他验证：

```bash
go test ./...                          # Go 核心单元/HTTP 契约测试
node tools/check-ui.mjs                # app.js 元素 ID 与 /api 路由接线核对
node tools/smoke-app.mjs               # 用真实快照在桩 DOM 中跑 app.js 渲染
node --check web/app.js                # 浏览器脚本语法检查
```

`test/checks.mjs` 会自动查找 Go 工具链（`PATH`、`/opt/homebrew/bin/go`、
`/usr/local/go/bin/go` 等，也可用 `DEBUGLAB_GO` 指定），把二进制构建到
系统临时目录，再以 `debuglab replay` 子进程方式验证：

- `normal`：回放递归脚本，断言替换检查点栈上全为 `fact#v1`、替换后新调用
  进入 `fact#v2` 且旧帧保留 v1 源码、断点映射/悬置/重绑行为、最终 `answer=2424`；
- `counterexample`：回放闭包脚本，断言步入旧闭包时帧版本为 `make#v1`、
  捕获 `x=5`、`r=7` 而新闭包 `r2=114`；
- `recovery`：在递归活帧存在时提交两种语法错误新版本，断言被拒绝、
  版本链仍只有 v1、栈帧不变，旧程序继续单步得到 `a=6`。

## 目录结构

```
cmd/debuglab/main.go            CLI：serve（HTTP 服务）/ replay（动作回放）
internal/debuglab/
  lexer.go                       词法分析（位置、注释、int64 字面量）
  ast.go                         AST 定义（语句带解析期 UID）
  parser.go                      递归下降解析器
  value.go                       运行时值、环境链、int64 校验
  compiler.go                    AST → 栈式字节码 + 语句身份/结构签名/断点映射
  machine.go                     虚拟机：显式帧栈、语句边界暂停、单步语义、版本分派
  session.go                     会话：版本表、断点存储、热替换原子提交
  actions.go                     动作协议与确定性 Replay
  views.go                       给浏览器/CLI 的 JSON 快照 DTO
  server.go                      JSON over HTTP API + 内嵌静态资源
  locate.go                      编辑器光标处顶层 fn 定位与切片
  engine_test.go                 Go 单元与 HTTP 录制器测试
web/
  index.html styles.css app.js   浏览器界面（原生 API，无框架、无外部依赖）
  embed.go                       go:embed 打包界面与示例
  examples/*.mini                示例程序源码（教学语言，非 Go 编译单元）
  examples/*.actions.json        可重放调试动作脚本
test/checks.mjs                  任务要求的三组真实实现检查
tools/check-ui.mjs               界面接线契约检查
tools/smoke-app.mjs              无浏览器环境的 app.js 渲染冒烟
materials/                       任务给定的需求与用例材料（未改动）
task_support/                    任务给定的检查入口（未改动）
```

## HTTP API（浏览器使用）

- `GET  /api/state` —— 当前会话完整快照；
- `POST /api/actions` —— 执行一条动作（load/step/replaceFunction/断点…），
  返回 `{result, snapshot}`；
- `POST /api/replay` —— 提交动作日志，返回逐步轨迹报告；
- `POST /api/function-at` —— 按 `{source,line}` 或 `{source,name}` 取函数切片；
- `GET  /api/examples` —— 内置动作脚本清单；
- `GET  /`、`/app.js`、`/styles.css`、`/examples/*` —— 内嵌静态资源。

## 设计要点：为什么旧调用不会变成新代码

- 每个全局函数名字只绑定一个**版本引用** `GlobalFn{Name}`；调用发生时才解析
  当前最新 `Version`，新帧持有该不可变版本快照（字节码、语句目录、源码文本）。
- 已在栈上的帧直接引用进入时的 `Version` 指针；替换只是向版本链追加新版本
  并更新全局名字的解析结果，从不改写旧版本或旧帧。
- 热替换先完整解析+编译新版本，成功后才提交；失败时版本表、断点、栈帧全部不动。
- 闭包值固定引用创建它的外层函数版本与当时的环境链，因此旧闭包的函数体和
  捕获变量都不会随后续替换改变。
- 断点绑定 `(版本 ID, 语句 UID/结构身份)`；跨版本迁移走结构路径+签名的
  唯一映射，映射不了就悬置并要求人工确认。
