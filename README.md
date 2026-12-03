# 单向密钥棘轮的乱序接收事务

实现语言：Go + JavaScript。输入约定及公开操作样例在 materials/；核心实现、测试与示例不使用 Python。采用语言标准库和浏览器原生API，不接在线服务或账号。平台工具链前提见 requirements.md。

请提供应用启动命令、浏览器操作说明和 test/checks.mjs。该文件导出 checks 数组，包含 normal、counterexample、recovery 三组，每项为 {name, async run(c)}。c.equal(actual,expected,message) 与 c.ok(condition,message) 用于断言；每组调用真实实现并执行至少一条断言，界面操作还需有真实浏览器演示步骤。

材料完整性检查：`node task_support/check-inputs.mjs`。

实现后的检查入口：`node task_support/run-checks.mjs`。缺少实现测试或没有实际断言时此入口失败。当前材料检查只验证输入完整性，不表示应用功能已经实现。

## 实现入口

- 启动浏览器应用（Go 标准库，零第三方依赖）：`go run ./cmd/server`，然后打开 http://127.0.0.1:8080/
- 帧、nonce、AAD、乱序/重试/持久化事务约定与浏览器演示步骤：见 [PROTOCOL.md](PROTOCOL.md)
- Go 测试：`go test ./...`；三组真实实现检查：`node task_support/run-checks.mjs`
- 检查脚本通过 `cmd/harness`（JSON-lines 子进程）驱动真实 Go 实现，不重写协议。

## 定位声明

仅传教学字节串的协议实验，不是聊天产品，也不宣称实现 Signal；不含密钥协商、双向棘轮或生产协议安全认证。
