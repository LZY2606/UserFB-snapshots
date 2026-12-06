# 移动页面的软键盘视口锚定

一个不用布局框架的移动应用壳：Go 标准库本地服务 + 原生 HTML/CSS/JS。
解决两个老问题——软键盘弹出后底部编辑框被遮住、顶部地址栏收起导致整页多滚一次。

## 目录结构

```
main.go / go.mod            Go 本地静态服务（仅标准库，含 httptest 路由测试）
web/
  index.html                应用壳：固定工具栏 / 外层长内容 / 内层滚动表单 / 底部操作条 / 模型面板
  styles.css                原生 flex 布局，env(safe-area-inset-*) 安全区
  js/viewport-engine.mjs    纯逻辑引擎（无 DOM，Node 可直接测）：观测换算、内层优先滚动计划、帧合并、锚点
  js/viewport-model.mjs     显式视口模型：键盘/工具栏/旋转/安全区事件重放
  js/app-shell.mjs          浏览器接线：双通道观测、合并调度、日志与面板
test/
  checks.mjs                强制检查（normal/counterexample/recovery，共 68 条断言）
  browser-demo.mjs          真实 Chrome CDP 演示（stdio pipe，无需额外端口）
task_support/               任务给定的检查入口（勿改）
materials/                  任务给定的输入材料（勿改）
```

## 启动

```bash
# 1. 启动 Go 本地服务
go run .                       # 默认 http://127.0.0.1:8080/
go run . -addr 127.0.0.1:9000  # 自定义端口

# 2. 跑测试（不需要端口、不需要浏览器）
node task_support/check-inputs.mjs   # 材料完整性
node task_support/run-checks.mjs     # 应用三组检查（APPLICATION_CHECKS_OK）
go test ./...                         # Go 路由测试（httptest，不绑定端口）
```

也可以不启动服务，直接用浏览器打开 `web/index.html`（资源全部使用相对路径，`file://` 可用）。

## 浏览器操作说明

1. 手机或桌面浏览器打开页面。桌面端自动套一个 390×844 的手机外框；真机铺满屏幕。
2. 点击右上「视口模型」打开面板。面板提供重放按钮：
   - **键盘弹出 / 收起**：压缩可视视口高度、显示模拟键盘遮罩；
   - **工具栏收缩 / 展开**：工具栏变矮，同时布局视口增高（复刻地址栏收起）；
   - **屏幕旋转**：宽高互换并切换横屏安全区；
   - **安全区变化**：切换刘海/ Home 指示区内嵌；
   - **组合重放**：四个事件连续发生，验证只调整一次；
   - **重置模型**：回到竖屏初始状态。
3. 点击内层表单里的任意输入框（字段 A–L）。调整逻辑保证：
   - 焦点控件的光标矩形落在当前**可见矩形**内，底部操作条遮不住它；
   - 位移先由最内层表单容器消费，内层余量不足才传给外层长内容区；
   - 外层只在必要时滚动，键盘收起后尽量恢复之前的阅读锚点。
4. 面板顶部可切换观测来源：
   - **sim 模拟观测**（琥珀色标签）：全部来自页面内的视口模型；
   - **real 真实观测**（绿色标签）：来自 `window.visualViewport` 的实时字段。
   两种来源在日志里分别标记，模拟数据不会冒称真实设备结果。
5. 每条日志给出可核对的数字（均为**布局视口 CSS 逻辑像素**）：
   `visible` 可见矩形四边、`visual` 可视视口、`occluder` 操作条遮挡区、
   `deltaInner/deltaOuter/total` 内层与外层滚动增量、`caretBefore/caretAfter` 光标矩形、
   `coalesced/seq` 帧合并计数。

## 真实浏览器演示（CDP 自动化）

```bash
# 需本机装有 Chrome/Chromium（macOS 会自动发现 /Applications 下的 Chrome）
node test/browser-demo.mjs                  # headless，file:// 直开页面
node test/browser-demo.mjs --headed         # 有头模式，肉眼可见
node test/browser-demo.mjs --url http://127.0.0.1:8080/   # 走 Go 服务
CHROME_BIN=/path/to/chrome node test/browser-demo.mjs
```

演示用 `--remote-debugging-pipe`（stdio，不开 TCP 端口）驱动 Chrome，
自动完成：聚焦字段 → 键盘弹出 → 组合重放合并 → 切换 real 通道读取 `visualViewport`，
结尾打印 `BROWSER_DEMO_OK` 与每一步的坐标/增量报告。

## 设计要点（与需求逐条对应）

- **布局视口 vs 可视视口**：`buildObservation()` 统一把
  `visualViewport.offsetTop/offsetLeft/width/height`、安全区、固定工具栏与底部操作条
  换算到布局视口坐标；可见矩形 = 可视视口 ∩ 安全区，再去掉工具栏与操作条遮挡。
- **内层优先、余量外传**：`computeScrollPlan()` 先计算让光标矩形可见所需的带符号位移，
  内层只在 `[0, scrollHeight-clientHeight]` 范围内消费，剩余量才传给外层；
  已可见时 `needed=0`，不产生任何滚动。
- **合并为一次调整**：resize/scroll/focusin/visualViewport 事件全部进入同一个
  rAF `Scheduler`，一帧内只执行最后一次任务并读取最新几何；计划永远从当前真实
  `scrollTop` 重算，不保存历史补偿，重复执行幂等（测试里有断言）。
- **阅读锚点**：键盘弹出前捕获锚点；收起时 `AnchorTracker.restorePlan()` 仅在
  回滚不会重新遮住光标时恢复外层位置，否则如实记录漂移。
- **来源隔离**：模型事件与观测恒为 `source:'sim'`，真实通道恒为 `source:'real'`，
  日志标签与面板状态分开渲染；切到 real 时清除模拟写入的安全区/键盘 CSS 变量。

## 受限环境说明

当前交付所在的执行沙箱禁止一切 socket 绑定（TCP 与 Unix domain 均为 `EPERM`），
因此：Go 服务无法在沙箱内监听端口、Chrome 也因无法创建 ProcessSingleton 套接字而启动失败。
上述两个命令请在本机正常环境运行；沙箱内的验证由不依赖端口的
`node task_support/run-checks.mjs`（真实引擎逻辑）与 `go test ./...`（httptest）完成。
