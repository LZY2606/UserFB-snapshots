# 手写应用的笔压配置提交边界

实现语言：Go + JavaScript。输入约定及公开操作样例在 materials/；核心实现、测试与示例不使用 Python。采用语言标准库和浏览器原生API，不接在线服务或账号。平台工具链前提见 requirements.md。

请提供应用启动命令、浏览器操作说明和 test/checks.mjs。该文件导出 checks 数组，包含 normal、counterexample、recovery 三组，每项为 {name, async run(c)}。c.equal(actual,expected,message) 与 c.ok(condition,message) 用于断言；每组调用真实实现并执行至少一条断言，界面操作还需有真实浏览器演示步骤。

材料完整性检查：`node task_support/check-inputs.mjs`。

实现后的检查入口：`node task_support/run-checks.mjs`。缺少实现测试或没有实际断言时此入口失败。当前材料检查只验证输入完整性，不表示应用功能已经实现。

## 实现说明

- `internal/store/`：Go 设备配置存储（校验、版本递增、HTTP 路由），仅标准库。
- `cmd/server/`：应用服务器，提供静态页面与 `/api/devices`、`/api/devices/{id}/config`。
- `cmd/clictl/`：不绑定端口的场景入口，驱动同一 store 包，供无法监听端口的环境验证。
- `web/core.js`：曲线映射、接触阈值滞回、笔划会话、配置存储客户端；页面与 `test/checks.mjs` 共用同一份实现。
- `web/index.html`：手写板（Pointer Events）；`web/settings.html`：独立笔压设置页（曲线编辑 + 逐样本数值回放）；`web/simulate.js`：无笔设备时的随包模拟脚本。

### 启动命令

```
go run ./cmd/server          # 默认 127.0.0.1:8080，可用 -addr / -dir 覆盖
```

### 浏览器操作演示步骤

1. 打开 `http://127.0.0.1:8080/settings.html`，选择设备 `pen-a`，拖动曲线内部控制点（端点固定 (0,0)/(1,1)）；把点拖过相邻点造成非法草稿，界面提示"草稿非法（保留未发布）"，不会发布半条曲线。
2. 设置 press=0.25、release=0.12，点"保存为新版本"，提示"已保存并发布 v2，下一笔生效"；若把 press 调到 release 以下，保存被拒绝。
3. 打开 `http://127.0.0.1:8080/`，用真实笔（Pointer Events）或点"模拟一笔"画一笔，状态区实时区分原始压力、映射压力、接触状态、配置版本；画到一半去设置页再存新版本，回到手写板继续画，当前笔仍是旧版本，下一笔才用新版本。
4. 点"模拟取消笔"，该笔不出现在"完整笔历史"中。
5. 回到设置页"逐样本数值回放"，选择刚画的笔迹，拖动滑块或点上一个/下一个样本，逐样本查看原始压力、映射压力、接触状态与配置版本（按该笔按下时固定的曲线与阈值重算）。

### 检查

```
node task_support/check-inputs.mjs   # 材料完整性
node task_support/run-checks.mjs     # 应用检查（normal/counterexample/recovery）
go test ./...                        # Go 存储与 HTTP 路由测试
```

检查中的 Go 存储场景优先通过真实 HTTP 服务验证；运行环境禁止绑定端口时自动回退到 `cmd/clictl`（同一 store 包）。
