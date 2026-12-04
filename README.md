# 单向密钥链的乱序接收实验（教学）

安全培训演示：一条单向密钥链在乱序交付下如何保持可恢复状态。

- **只搬运教学字节串**，不是聊天产品，也**不实现 Signal**。
- 不包含密钥协商、双向棘轮或生产协议安全认证。
- 只用 Go 标准库 + 浏览器原生 Web Crypto；无在线服务、无账号、无第三方加密库。

## 快速开始

环境：Go ≥ 1.22、Node.js ≥ 20（测试用）。Go 1.26 本机已可用。

```sh
# 1) 启动页面（仅监听回环地址，默认 127.0.0.1:8765）
go run ./cmd/server

# 可选参数
go run ./cmd/server -addr 127.0.0.1:9000 -channel materials/channel.json -static cmd/server/web
```

浏览器打开 `http://127.0.0.1:8765/`。页面启动时向 `/api/channel` 读取
`materials/channel.json` 的公开样例（`channelIDHex`、`rootKeyHex`），发送端与接收端都从同一根密钥开始。

> 本沙箱关闭了本地端口绑定，无法在此环境实际起服务；请在允许本地监听的环境运行上述命令。
> 若状态页报 `Startup failed`，说明页面不是从 `cmd/server` 提供的。

### 测试入口

```sh
node task_support/check-inputs.mjs   # 材料完整性
node task_support/run-checks.mjs     # 三组应用检查（normal / counterexample / recovery）
node test/all.mjs                    # 本地全量：Go 单测 + 三组检查 + 浏览器控制器演示检查
```

`test/checks.mjs` 导出 `checks = [{name, async run(c)}, ...]`，三组都调用真实实现
（`cmd/server/web/protocol.js`）并各自断言；`task_support/run-checks.mjs` 打印
`CHECK_RECEIPT` 并输出 `APPLICATION_CHECKS_OK`。

Go 单测：

```sh
GOCACHE=$PWD/.gocache GOTELEMETRY=off go test ./...
```

（沙箱内 `GOCACHE` 必须指向工作区，Go 默认缓存目录不可写，会打印 telemetry token 警告，可忽略。）

## 浏览器操作说明（真实演示步骤）

页面分三栏：发送端、接收端、状态。

1. **正常（normal）——坏标签不能提交**
   1. 逻辑 ID 填 `msg-a`，载荷填任意教学字节，点 **发送**。列表出现 `#0`。
   2. 再点 **发送**（同 ID 同载荷）：提示“重试：返回已保存的原密文（序号 0）”，列表不增加，发送端下一序号不变。
   3. 把载荷改成别的文本，点 **用同 ID 换载荷**：被拒绝（`payload-mismatch`），原密文与序号保持不变。
   4. 用新的逻辑 ID 再发一条，得到 `#1`。在“篡改序号”填 `1`，点 **篡改标签后交付**：状态栏提示认证失败；**下一链序号、跳过密钥计数、链摘要、明文**都不变，明文区显示灰态占位而非内容。
   5. 把“交付序号”填 `1`，点 **按序号交付（原密文）**：成功，明文区出现已认证明文，链序号变为 2。

2. **乱序与重复（counterexample）**
   1. 点 **重置到样例根密钥**，依次发送 3 条（`#0`、`#1`、`#2`）。
   2. 先交付 `#2`：跳过密钥计数显示 `2 / 8`，缓存序号 0, 1。
   3. 再交付 `#0`、`#1`：各消耗一个跳过密钥，计数归 0。
   4. 再交付 `#0`：提示重复消息（duplicate），状态不变。

3. **恢复（recovery）**
   1. 重置，发送一条 `#0`。点 **模拟持久化失败：开/关**，状态栏变 `FAIL`。
   2. 交付 `#0`：提示持久化失败；链序号仍 0，明文未发布，提交次数不变。
   3. 再点 **模拟持久化失败：开/关** 恢复，重复交付同一序号：成功，明文出现，提交次数 +1。

## 帧与 nonce 约定

公开样例：`materials/channel.json`

| 项 | 值 |
| --- | --- |
| channelID（8 字节） | `0102030405060708` |
| 初始链密钥（32 字节） | `000102…1e1f`（即 `rootKeyHex`） |
| 起始序号 | 0，每条单向通道独立根密钥 |

派生：

```text
msgKey  = HMAC-SHA256(chainKey, UTF8("message"))
nextKey = HMAC-SHA256(chainKey, UTF8("chain"))
```

加密：AES-256-GCM，密钥 `msgKey`（32 字节），**nonce = 12 个零字节**，128 位标签。

AAD：`channelID(8 字节) || index(无符号 64 位大端)` = 16 字节。

帧：

```text
frame = channelID(8) || index(uint64 BE, 8) || ciphertext(含 16 字节 GCM 标签)
```

空明文也是合法教学帧，此时帧长为 32 字节。每条消息密钥只用于该序号的一份密文；
发送端按**逻辑消息 ID** 保存首次生成的帧，重试同 ID 同载荷返回逐字节相同的原帧与
原序号，换载荷则拒绝。

## 接收端状态机（事务语义）

状态为 `{ nextIndex, chainKey, skipped[] }`，`skipped` 最多 8 项。`Store.Save` 必须原子：
要么完整写入候选状态，要么报错且不改动已持久化状态。**只有认证成功且 Save 成功**，
接收端才替换内存状态并返回明文。

- **未来序号 `i ≥ nextIndex`**
  1. 先检查 `i - nextIndex ≤ 8 - len(skipped)`；不满足立即 `ErrTooFarAhead` 拒绝，
     **不进入循环派生**，也不挤掉已缓存的合法密钥。
  2. 在临时副本上派生 `i - nextIndex` 个跳过密钥，再派生本步 `msgKey` / `nextKey`。
  3. 用 `msgKey` 认证；失败返回 `ErrAuthentication`，不提交。
  4. 认证成功后 `Save(候选)`；失败返回 `ErrPersistence`，不提交，原密文可重试。
- **迟到序号 `i < nextIndex`**
  - 在 `skipped` 中查找；找不到即 `ErrDuplicate`。
  - 用对应跳过密钥认证；失败不消费该密钥（伪造标签不会毁掉合法迟到消息）。
  - 认证成功后从候选副本删除该密钥并 `Save`；失败则密钥保留，可重试。
- 倒序 / 乱序交付 2、0、1 时各交付一次，重复 0 被拒绝。
- 界面只显示：下一序号、跳过密钥计数、缓存序号、链密钥 SHA-256 摘要、已认证明文。
  不显示链密钥或跳过密钥本身，也不把未认证内容当预览。

## 目录

```text
cmd/server/            回环地址静态服务 + /api/channel（读取公开样例）
cmd/server/web/        浏览器端：protocol.js（纯协议）、lab.js（会话/事务）、app.js（DOM）、index.html、style.css
cmd/labtool/           无浏览器教学工具：--script normal|counterexample|recovery，--frames N 输出真实帧十六进制
internal/ratchet/      Go 标准库参考实现 + 单测（与浏览器端约定一致）
test/checks.mjs        三组应用检查（graded entry: task_support/run-checks.mjs）
test/browser-demo.mjs  控制器级演示检查（DOM 桩驱动真实按钮，验证乱序/篡改/持久化失败/重试）
test/all.mjs           本地全量检查
materials/             公开样例与需求（勿改）
```

`cmd/labtool` 与浏览器端不共享网络：它只在本地进程内跑发送/接收，输出 JSON 供人对照：

```sh
go run ./cmd/labtool --script normal          # 坏标签不提交
go run ./cmd/labtool --script counterexample  # 乱序 2,0,1 + 重复 0
go run ./cmd/labtool --script recovery        # 持久化失败后重试原密文
go run ./cmd/labtool --frames 4               # 输出 4 条真实帧的十六进制
```

语言边界：核心实现、测试与示例都是 Go/JavaScript，不使用 Python；加密只用
Go `crypto/*` 与浏览器 `crypto.subtle`。

## 安全声明

这是教学实验，不是生产协议：固定全零 nonce 只为展示帧约定（同密钥只加密一份密文），
不提供密钥协商、身份认证、前向保密或抗重放以外的生产级保障。请勿用于真实通信。
