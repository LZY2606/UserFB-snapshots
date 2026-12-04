# 本地资源代理的重绑定与跳转防护

实现语言：Go + JavaScript。输入约定及公开操作样例在 materials/；核心实现、测试与示例不使用 Python。采用语言标准库和浏览器原生API，不接在线服务或账号。平台工具链前提见 requirements.md。

请提供应用启动命令、浏览器操作说明和 test/checks.mjs。该文件导出 checks 数组，包含 normal、counterexample、recovery 三组，每项为 {name, async run(c)}。c.equal(actual,expected,message) 与 c.ok(condition,message) 用于断言；每组调用真实实现并执行至少一条断言，界面操作还需有真实浏览器演示步骤。

材料完整性检查：`node task_support/check-inputs.mjs`。

实现后的检查入口：`node task_support/run-checks.mjs`。缺少实现测试或没有实际断言时此入口失败。当前材料检查只验证输入完整性，不表示应用功能已经实现。

## 应用启动命令

```sh
# 浏览器演示（仓库根目录执行；全部 DNS 与拨号均为本地模拟，不访问公网）
go run ./cmd/preview serve -addr 127.0.0.1:8080

# 命令行受控 fetch（输出每一跳的 JSON 轨迹）
go run ./cmd/preview fetch 'http://rebind.example.test/'
go run ./cmd/preview fetch --allow example.test 'http://example.test.evil/'
```

## 浏览器操作说明

1. 执行上面的 `serve` 命令后，用浏览器打开 `http://127.0.0.1:8080`。
2. 点击预设场景按钮（或手动输入 URL 后点“受控获取”）：
   - **正常多地址** `http://cdn.example.test/`：三个解析地址都在允许网段，固定其一拨号，通过。
   - **相对跳转** `http://pages.example.test/start`：`/start → /final`，两跳均重新校验，通过。
   - **重绑定脚本** `http://rebind.example.test/`：校验时解析到 `203.0.113.10`，若连接时重新解析会变成 `127.0.0.1`；页面底部可见 DNS 只查了 1 次、实际只拨 `203.0.113.10:80`，取不到内网内容。
   - **反例·白名单跳到禁止目标** `http://allowed.example.test/escape`：第一跳允许，第二跳 `forbidden.internal` 不在白名单，被拒绝。
   - **反例·HTTPS 降级** `https://example.test/a`：第二跳降级为 http，被拒绝且不再拨号。
   - **反例·固定 IP 冒充证书名称** `https://tls.example.test/`：证书签给 `203.0.113.70` 而非目标主机名，TLS 校验按原主机名比对，被拒绝。
   - **反例·跳转超过三次** `http://hop.example.test/0`：第四个 Location 被拒绝。
   - **反例·后缀碰瓷白名单** `http://example.test.evil/`：白名单按规范化完整名称精确匹配，被拒绝。
3. 每一跳以卡片展示：规范化主机、端口、全部解析地址、固定拨号地址、TLS 期望主机名与证书名称、响应状态/Location，以及“允许/拒绝及原因”；底部汇总 DNS 查询次数与实际拨号记录。

## 代码结构

- `internal/demo/policy.go`：主机名规范化（仅 ASCII 域名转小写、去一个末尾点）、白名单精确匹配、端口与网段校验。
- `internal/demo/simnet.go`：本地模拟 DNS（含重绑定脚本与查询计数）与只接受字面 IP 的拨号器。
- `internal/demo/client.go`：受控 fetch——每跳重新校验、固定地址拨号、TLS 用原主机名、最多 3 次跳转、禁止降级。
- `internal/demo/scenario.go`：演示网络拓扑与预设场景。
- `cmd/preview/main.go`：`fetch` CLI 与 `serve` HTTP 服务；`web/index.html` 为展示页。
- `test/checks.mjs`：normal / counterexample / recovery 三组检查，调用真实 Go 实现断言。
