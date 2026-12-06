# 单向密钥棘轮的乱序接收事务

实现语言：Go + JavaScript。输入约定及公开操作样例在 materials/；核心实现、测试与示例不使用 Python。采用语言标准库和浏览器原生API，不接在线服务或账号。平台工具链前提见 requirements.md。

请提供应用启动命令、浏览器操作说明和 test/checks.mjs。该文件导出 checks 数组，包含 normal、counterexample、recovery 三组，每项为 {name, async run(c)}。c.equal(actual,expected,message) 与 c.ok(condition,message) 用于断言；每组调用真实实现并执行至少一条断言，界面操作还需有真实浏览器演示步骤。

材料完整性检查：`node task_support/check-inputs.mjs`。

实现后的检查入口：`node task_support/run-checks.mjs`。缺少实现测试或没有实际断言时此入口失败。当前材料检查只验证输入完整性，不表示应用功能已经实现。

---

## 实现说明

教学演示应用：单向密钥链在乱序交付下的可恢复状态。仅传教学字节串，不是聊天产品，不宣称实现 Signal；不包含密钥协商、双向棘轮或生产协议安全认证。仅用 Go 标准库与浏览器原生 API。

### 启动命令

```sh
go run . -addr 127.0.0.1:8080
# 或编译后运行：
go build -o ratchet-demo . && ./ratchet-demo -addr 127.0.0.1:8080
```

浏览器打开 `http://127.0.0.1:8080`。参数：`-state` 状态持久化文件（默认 `ratchet-state.json`）、`-channel` 通道样例（默认 `materials/channel.json`）。另有 `-stdio` 模式（JSON Lines，不监听网络），供 `test/checks.mjs` 在无网络权限环境驱动同一实现。

### 协议约定（帧 / nonce / AAD / 派生）

- 初始 32 字节链密钥与 8 字节 channelID 来自 `materials/channel.json`，index 从 0 起。
- 每步派生：`msgKey = HMAC-SHA256(chainKey, UTF8("message"))`，`nextKey = HMAC-SHA256(chainKey, UTF8("chain"))`。
- 帧格式：`channelID(8) ‖ index(8, 大端) ‖ ciphertext ‖ GCM tag(16)`。
- 加密：AES-256-GCM，密钥为本步 msgKey；**nonce 固定为 12 个零字节**（每个 msgKey 只加密一份密文，故安全）；**AAD 为帧头 16 字节**（channelID ‖ index 大端）。
- 接收事务：先验证序号差 ≤ 剩余跳过缓存容量（上限 8，超出有界拒绝，不派生、不挤占缓存）→ 派生临时副本 → GCM 认证 → 持久化成功 → 才提交链状态并发布明文。任一环节失败都不推进链、不删除旧密钥、不发布明文。
- 发送重试：同一逻辑消息 ID + 同一载荷返回原已保存密文；换载荷不能复用原序号。

### 浏览器演示步骤

1. **正常乱序**：在“① 发送端”连发 3 条消息（改逻辑消息ID，如 msg-1/2/3）→ “③ 网络缓冲区”点「乱序交付全部」→ “⑤ 接收日志”可见全部按认证顺序交付，“④ 通道状态”中跳过密钥计数先升后降为 0。
2. **篡改标签**：再发 1 条 → 在缓冲区点「篡改标签」→「交付」→ 日志显示认证失败，链序号与跳过计数不变；未认证内容不作为预览显示。
3. **重复拒绝**：对已交付的帧再点「交付」→ 日志显示重复消息拒绝。
4. **持久化失败恢复**：“② 实验控制”点「模拟持久化失败」→ 发 1 条并交付 → 日志显示保存失败、状态未提交；再点一次关闭模拟 → 对同一帧「交付」→ 正常接收并发布明文。
5. **发送重试**：同一逻辑消息ID+同一载荷再点「发送」→ 显示“重试：返回原已保存密文”；保持 ID 改载荷发送 → 拒绝复用序号。
6. 「重置实验」恢复初始链状态。

### 测试

- `go test ./...`：核心逻辑单元测试（乱序、篡改、伪造大序号有界拒绝、持久化失败不提交、发送重试语义）。
- `node task_support/run-checks.mjs`：经 stdio 模式驱动真实服务的三组检查（normal / counterexample / recovery）。
