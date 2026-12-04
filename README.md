# 移动页面的软键盘视口锚定

实现语言：Go + JavaScript。输入约定及公开操作样例在 materials/；核心实现、测试与示例不使用 Python。采用语言标准库和浏览器原生API，不接在线服务或账号。平台工具链前提见 requirements.md。

请提供应用启动命令、浏览器操作说明和 test/checks.mjs。该文件导出 checks 数组，包含 normal、counterexample、recovery 三组，每项为 {name, async run(c)}。c.equal(actual,expected,message) 与 c.ok(condition,message) 用于断言；每组调用真实实现并执行至少一条断言，界面操作还需有真实浏览器演示步骤。

材料完整性检查：`node task_support/check-inputs.mjs`。

实现后的检查入口：`node task_support/run-checks.mjs`。缺少实现测试或没有实际断言时此入口失败。当前材料检查只验证输入完整性，不表示应用功能已经实现。

---

## 实现：移动页面的软键盘视口锚定（Go + 原生 JS，无布局框架）

### 启动

```bash
go run .                      # 服务 http://127.0.0.1:8787 ，web/ 经 go:embed 内嵌
# 真实手机同局域网验证：
go run . -addr 0.0.0.0:8787  # 手机访问 http://<电脑局域网IP>:8787
```

浏览器打开后建议用 DevTools 设备模式（390×844）。完整操作脚本（键盘弹出、工具栏收缩、连续事件合并、旋转、安全区、真实手机 visualViewport 观测、回执核对）见 **[docs/BROWSER-DEMO.md](docs/BROWSER-DEMO.md)**。

### 目录

- `main.go` / `main_test.go`：Go 标准库服务，内嵌 `web/`，提供 `/api/health`、`POST/GET /api/receipts`（轨迹留档，SIM/REAL 分源标记）；测试用 httptest，不绑定端口。
- `web/index.html`：应用壳——固定顶部工具栏、长内容区（外层滚动 `#pageScroll` + 阅读锚点）、内层滚动表单 `#formScroll`、固定底部操作条 `#actionBar`、显式视口模型面板 `#vpPanel`。
- `web/css/app.css`：纯手写 CSS（flex/grid/absolute 外壳 + `env(safe-area-inset-*)`），无任何布局框架。
- `web/js/viewport-core.mjs`：无 DOM 核心——布局/可视视口坐标换算、`computeSafeRect`（可视区 ∩ 安全区 ∩ 固定条）、`planReveal`（最内层先消费余量、不足外溢、已可见增量 0）、`createOrchestrator`（rAF 合并、每帧基于最新 `measure()`、绝对 scrollTop 写入、轨迹记录）、`createScriptedEnv`（面板重放与测试共用的虚拟环境）。
- `web/js/sim-scenarios.mjs`：面板重放脚本（键盘弹出=cases.json normal 数值 480/450/20→20+10；工具栏收缩=recovery；旋转；安全区；counterexample 的 a→b 合并对）。
- `web/js/app.mjs`：真实装配——`visualViewport` 观测、镜像法光标矩形、滚动链收集、resize/scroll/focus 合并接入、面板坐标表/SVG 示意图/双源日志/JSON 复制/回执上报。
- `web/js/selftest.mjs`：`index.html#selftest` 时在真实浏览器内输出 `SELFTEST_ALL_PASS` 报告（无头浏览器核对用）。
- `test/checks.mjs`：导出 `checks = [normal, counterexample, recovery]`，由 `node task_support/run-checks.mjs` 执行；直接 import 浏览器同款核心与场景脚本，并在 normal 组运行 `go test ./...`。

### 验证

```bash
node task_support/check-inputs.mjs   # 材料完整性
node task_support/run-checks.mjs     # 三组真实断言（含 go test ./...）
go test ./...                         # Go 服务测试
node --check web/js/viewport-core.mjs && node --check web/js/app.mjs  # 语法
```

设计要点：所有坐标统一到布局视口 CSS 逻辑像素；模拟观测（`source:"sim:replay"`）与真实观测（`source:"real:visualViewport"` / `real:window-fallback`）在面板与回执中严格分开；连续事件在同一帧合并为一次基于最新布局的调整，写入绝对滚动位置，旧补偿不会重复累加。
