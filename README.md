# 剧场提示应用的接管与效果确认

实现语言：Go + JavaScript。输入约定及公开操作样例在 materials/；核心实现、测试与示例不使用 Python。采用语言标准库和浏览器原生API，不接在线服务或账号。平台工具链前提见 requirements.md。

请提供应用启动命令、浏览器操作说明和 test/checks.mjs。该文件导出 checks 数组，包含 normal、counterexample、recovery 三组，每项为 {name, async run(c)}。c.equal(actual,expected,message) 与 c.ok(condition,message) 用于断言；每组调用真实实现并执行至少一条断言，界面操作还需有真实浏览器演示步骤。

材料完整性检查：`node task_support/check-inputs.mjs`。

实现后的检查入口：`node task_support/run-checks.mjs`。缺少实现测试或没有实际断言时此入口失败。当前材料检查只验证输入完整性，不表示应用功能已经实现。

## 已实现的应用

代码结构：

- `stage/`：Go 服务（标准库 `net/http`），提示表、待命/GO 状态机、模拟设备与执行收据。
  `stage/internal/stage/engine.go` 为可单测的状态机，`stage/main.go` 为 HTTP/静态文件服务。
- `web/`：原生 JS，`index.html` 为主控窗口，`stage.html` 为只读舞台视图。
- `test/checks.mjs`：normal / counterexample / recovery 三组，启动真实 Go 服务并走真实 HTTP 路由。
- `docs/usage.md`：启动命令、浏览器双窗口演练步骤与 API 说明。

启动：

```sh
cd stage && go run . -addr 127.0.0.1:8788 -web ../web
```

然后打开 <http://127.0.0.1:8788/index.html>（主控，可开两个窗口）与
<http://127.0.0.1:8788/stage.html>（只读舞台视图）。完整演练见 `docs/usage.md`。

Go 单元测试：`cd stage && go test ./...`。

> 沙箱说明：本环境禁止绑定本地端口（`listen tcp ... operation not permitted`，unix socket 同样被拒）。
> 因此 `test/checks.mjs` 以 `-stdio` 模式启动同一个 Go 服务，请求经过与浏览器相同的
> HTTP mux 和引擎。在允许绑定的机器上，按上面的命令正常启动即可使用浏览器。
