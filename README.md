# 演示文稿遥控端的页面版本确认

实现语言：Go + JavaScript。输入约定及公开操作样例在 materials/；核心实现、测试与示例不使用 Python。采用语言标准库和浏览器原生API，不接在线服务或账号。平台工具链前提见 requirements.md。

请提供应用启动命令、浏览器操作说明和 test/checks.mjs。该文件导出 checks 数组，包含 normal、counterexample、recovery 三组，每项为 {name, async run(c)}。c.equal(actual,expected,message) 与 c.ok(condition,message) 用于断言；每组调用真实实现并执行至少一条断言，界面操作还需有真实浏览器演示步骤。

材料完整性检查：`node task_support/check-inputs.mjs`。

实现后的检查入口：`node task_support/run-checks.mjs`。缺少实现测试或没有实际断言时此入口失败。当前材料检查只验证输入完整性，不表示应用功能已经实现。

---

## 实现说明

### 启动命令

```sh
go run .            # 或 go build -o deckdemo . && ./deckdemo
# 参数：-addr :8080（监听地址）  -data data（状态持久化目录，重开恢复用）
#       -stdio（不监听端口，用 stdin/stdout JSON 行驱动同一套处理器，供自动化检查使用）
```

启动后在同一本机网络下打开三个页面（手机用电脑局域网 IP 访问）：

- 投屏端 `http://localhost:8080/screen` —— 只显示幻灯片，确认翻页指令，不展示备注
- 遥控端 `http://localhost:8080/remote` —— 翻页、看讲稿备注（按稳定页 ID 加载）
- 控制面板 `http://localhost:8080/control` —— 模拟断线、延迟确认、文稿换版

### 浏览器演示步骤

1. **正常翻页**：打开投屏端与遥控端。遥控端点“下一页 →”，动作出现在“我的动作”里为“待确认…”；投屏端自动确认（默认延迟 500ms）后，遥控端显示“投屏端已确认：已切换到 b”，备注随确认页更新。
2. **延迟确认**：控制面板把“自动确认”取消勾选。遥控端连点两次“下一页”，两条指令按发送顺序排队；投屏端出现“确认翻到 X”按钮，逐条点击确认，顺序不可逆。
3. **断线重连**：控制面板点“断开网络”。两端显示离线横幅；遥控端继续点“下一页”，指令显示“待发送/重试中”。点“恢复网络”后指令自动重发——同一动作 ID 被服务器去重，不会多翻一页。
4. **文稿换版**：确认到第 b 页后，控制面板点“V2 删除 b”。投屏端跳到旧顺序中 b 之后仍存在的 c 页；遥控端备注按 c 加载。换版前未确认的指令全部作废；用旧版本号发的“下一页”被拒绝（409 stale_revision），遥控端提示同步新版本。选“V4 空文稿”则投屏端显示“（空文稿）”。
5. **重开恢复**：在有待确认指令时 Ctrl+C 停掉服务再重启（同一 `-data` 目录），或直接刷新两个页面——两端底部都显示“最后确认：… · 待确认动作：…”，可继续确认。

### 检查

```sh
go test ./...                  # 状态机单元测试
node task_support/run-checks.mjs   # 三组应用检查（normal/counterexample/recovery）
```

`test/checks.mjs` 通过 `server -stdio` 模式调用真实实现（与浏览器共用同一套 HTTP 处理器与状态机，仅传输层换成 JSON 行），以便在不监听端口的环境运行；浏览器端走真实 HTTP+SSE。
