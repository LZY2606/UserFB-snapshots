# 手写应用的笔压配置提交边界

实现语言：Go + JavaScript。输入约定及公开操作样例在 materials/；核心实现、测试与示例不使用 Python。采用语言标准库和浏览器原生API，不接在线服务或账号。平台工具链前提见 requirements.md。

请提供应用启动命令、浏览器操作说明和 test/checks.mjs。该文件导出 checks 数组，包含 normal、counterexample、recovery 三组，每项为 {name, async run(c)}。c.equal(actual,expected,message) 与 c.ok(condition,message) 用于断言；每组调用真实实现并执行至少一条断言，界面操作还需有真实浏览器演示步骤。

材料完整性检查：`node task_support/check-inputs.mjs`。

实现后的检查入口：`node task_support/run-checks.mjs`。缺少实现测试或没有实际断言时此入口失败。当前材料检查只验证输入完整性，不表示应用功能已经实现。

## 应用启动与操作

启动（Go 服务，前端资源已 `go:embed` 进二进制，无外部依赖）：

```bash
go run ./cmd/penapp -addr 127.0.0.1:8080 -data ./data
```

- 启动命令、HTTP API 与测试说明见 [RUNBOOK.md](RUNBOOK.md)
- 真实浏览器逐步演示（曲线草稿、阈值迟滞、版本固定、取消不入历史、乱序回复）见 [DEMO.md](DEMO.md)
- 无笔设备时运行随包脚本：`node tools/simulate-pen.mjs`（复用浏览器同一套纯逻辑模块，不接厂商 SDK）

实现分层：Go 侧 `internal/pressure`（曲线校验/插值、接触迟滞状态机）、`internal/config`（版本化文件存储，原子写 + 乐观并发）、`internal/httpapi`（标准库 HTTP，含 `httptest` 无端口测试）；浏览器侧 `cmd/penapp/web/js`（原生 ES Module + SVG 编辑器 + Pointer Events，无第三方库、无平滑滤波或图像处理）。
