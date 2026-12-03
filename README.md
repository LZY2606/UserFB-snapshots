# SecBox — 安全培训用 AES-256-GCM 加密文档容器

Go 负责全部密码学（仅标准库 `crypto/aes`、`crypto/cipher`、`crypto/sha256`、`crypto/rand`，
无第三方加密库、无 `go.mod` 外部依赖），浏览器负责选择文件、调用接口、构造攻击样本并对照结果。
本应用**不是密码管理器**：不存储、不托管任何密钥。

## 1. 设计要点（与需求逐条对应）

- **密钥**：每个容器使用一把独立随机 32 字节密钥（`crypto/rand`），**不从密码派生**（无 KDF/口令）。
  教学样例密钥是界面与文档中显式显示的常量：
  `0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef`。
- **分块**：明文按 64 KiB 分块；每块的 AAD 认证头摘要（SHA-256）、连续序号与本块实际长度。
- **结束清单**：容器末尾固定一条 GCM 认证记录，内含受认证的总块数与总明文长度，且必须是最后一条记录（其后只允许 EOF）。
- **nonce 规则**：每条记录 12 字节随机 nonce，编码器在同一容器内去重；
  结束清单 nonce 与任何数据块 nonce 都不重复，解密端发现 nonce 重复即整体拒绝。
- **两遍解密**：输入密文先暂存（Web 端为服务端临时文件，CLI 为 `-spool-dir` 中的临时文件）。
  第一遍逐条 GCM 认证并校验序号/长度/nonce/结束清单，通过前预览区、下载口、明文临时文件都不会得到任何字节；
  第二遍才逐块流式输出。任一遍解码器只持有一个明文块，全流程同时存在的明文块不超过两个。
- **失败即清理**：任何截断、换序、重复、跨容器拼块、篡改、缺结束清单都返回统一认证错误；
  暂存密文临时文件立即删除，解码器丢弃全部中间状态，下一次合法导入不受污染。
- 完整字节级格式见 [`docs/FORMAT.md`](docs/FORMAT.md)。

## 2. 目录结构

```
cmd/secbox/       CLI 驱动（keygen/encrypt/decrypt/inspect），与 Web 端共用同一核心包
cmd/secbox-web/   Web 服务器与 /api 处理器（含 httptest 处理器测试）
internal/container/ 容器格式、AES-256-GCM 两遍验证解码器（含完整攻击场景单元测试）
internal/spool/   密文暂存 + 两遍解密共享流程，保证暂存文件必被清理
web/              浏览器前端（index.html/app.js/styles.css/secbox-format.js）
docs/FORMAT.md    公开容器格式与 nonce 规则说明
test/checks.mjs   normal/counterexample/recovery 三组真实实现检查
```

## 3. 应用启动命令

需要 Go 1.23+（开发环境为 Go 1.26）。

```bash
# 方式 A：go run（默认监听 127.0.0.1:8080，前端目录 web/）
GOTELEMETRY=off go run ./cmd/secbox-web -addr 127.0.0.1:8080 -web web

# 方式 B：先编译再运行
GOTELEMETRY=off go build -o secbox-web ./cmd/secbox-web
./secbox-web -addr 127.0.0.1:8080 -web web
```

然后浏览器打开 <http://127.0.0.1:8080/>。
（当前自动化沙箱禁止本地端口绑定，所以仓库内的自动化检查改走同一核心包编译出的 CLI；
在你本机直接运行上述命令即可启动 Web 界面。）

CLI 用法（也被自动化检查复用）：

```bash
go run ./cmd/secbox keygen
go run ./cmd/secbox encrypt -key <64 hex> -in 明文文件 -out 容器.secbox
go run ./cmd/secbox decrypt -key <64 hex> -in 容器.secbox -out 明文.out -spool-dir 暂存目录
go run ./cmd/secbox inspect -key <64 hex> -in 容器.secbox   # 输出 {"chunks":N,"total":M}
```

认证/结构失败时 `decrypt` 退出码为 3，且不创建明文输出、暂存目录无残留。

## 4. 浏览器操作说明（真实浏览器演示步骤）

1. 打开页面后，在「1. 密钥」区点击**生成新随机密钥**（或**填入固定教学样例密钥**），
   密钥以 64 位十六进制显式显示，可手工粘贴替换。
2. 在「2. 加密」区选择任意文件，点击**加密并下载容器**；也可点击**生成空文件样本**。
   结果区会显示容器字节数与互不重复的 nonce 数量（数据块 + 结束清单）。
3. 在「3. 解密」区选择刚下载的 `.secbox` 文件，点击**验证并解密**：
   服务端第一遍整体认证通过后，预览区才出现明文预览、下载口才出现明文下载链接。
4. 在「4. 攻击样本对照实验」区依次点击：
   - **删尾（移除结束清单）**：即使数据块仍有效，也整体拒绝，预览/下载保持为空；
   - **换块**：交换前两个数据块，拒绝且不发布已通过认证的前缀；
   - **重复块 / 翻转一个密文字节**：均整体拒绝；
   - **跨容器拼块**：先在「第二个容器」处选择另一把密钥生成的容器，再点击按钮，异密钥认证失败；
   - **空文件样本**：0 数据块但带受认证结束清单，合法接受；
   - **恢复验证**：在上述失败后再导入合法容器，证明暂存与中间状态已清空、无污染。
   每次尝试的期望与实际结果会写入对照表，详细过程写入「5. 操作日志」。
5. 「6. 公开格式与 nonce 规则说明」区在页面内内嵌格式摘要，完整版见 `docs/FORMAT.md`。

## 5. 自动化检查

```bash
# 输入材料完整性
node task_support/check-inputs.mjs

# 应用检查：test/checks.mjs（normal / counterexample / recovery 三组，均驱动真实 Go 实现）
node task_support/run-checks.mjs

# Go 单元测试（容器攻击场景、暂存清理、HTTP 处理器）
GOTELEMETRY=off go test ./...
```

`test/checks.mjs` 复用浏览器同一个字节级模块 `web/secbox-format.js` 做删尾/换块/重复/拼块/篡改，
密码学全部发生在由本仓库源码编译出的 `secbox` CLI 中，Node 侧不实现任何加密：

- **normal**：合法往返字节一致、nonce 全唯一；有效数据块但移除结束清单时整体拒绝且无明文、无暂存残留。
- **counterexample**：换序、重复、单字节篡改、跨容器拼块、记录体截断、错误密钥全部退出码 3，无明文发布。
- **recovery**：合法空文件（仅结束清单）可解出 0 字节；多次失败后合法导入仍成功且字节正确、暂存无残留。
