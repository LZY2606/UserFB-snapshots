# 启动与真实浏览器演示步骤

## 1. 启动 Go 本地服务（仅标准库，无第三方依赖）

在仓库根目录（包含 `go.mod` 的目录）执行：

```bash
go run .
# 看到：mobile-viewport-shell: serving embedded web/ on http://127.0.0.1:8787
```

浏览器打开：

- 本机桌面浏览器：<http://127.0.0.1:8787>
- 同一局域网的真实手机：用 `go run . -addr 0.0.0.0:8787` 启动，手机访问
  `http://<电脑局域网 IP>:8787`（macOS 可在「系统设置 → Wi-Fi → 详细信息」查看 IP；
  需允许 Go/终端接收入站连接）。

服务把 `web/` 用 `go:embed` 打进单个二进制；另有两个核对接口：

```bash
curl -s http://127.0.0.1:8787/api/health
curl -s http://127.0.0.1:8787/api/receipts   # 页面上报的全部调整轨迹（SIM/REAL 分开标记）
```

> 沙箱环境若禁止绑定本地端口（`bind: operation not permitted`），请在你自己的
> 终端里运行上述命令；代码与检查不依赖端口绑定（`go test` 使用 httptest）。

## 2. 桌面浏览器模拟手机（推荐先做这一步）

1. 用 Chrome / Edge 打开 <http://127.0.0.1:8787>。
2. 按 `F12` 打开开发者工具，点击设备工具栏图标（Cmd+Shift+M）。
3. 设备选 **iPhone 14 / 390×844**，DPR 3，刷新页面。
   - 也可以用任意尺寸，例如 390×844、360×780、横屏 844×390。
4. 页面结构自上而下：固定顶部工具栏（含「视口模型」「收缩」）、长内容区
   （外层滚动 `#pageScroll`，含三段可标记阅读锚点的章节与 20 段补充阅读）、
   内层滚动表单（`#formScroll`，含姓名/手机/邮箱/地址/下拉/单多选/最底部
   「备注」多行框）、固定底部操作条（重置 / 提交操作条）。

## 3. 核心交互演示（对照需求逐条核对）

### 3.1 软键盘弹出，底部编辑框不被遮住

1. 点击顶部工具栏的 **「视口模型」** 打开面板。
2. 在「场景重放」里点击 **「键盘弹出」**：
   - 面板出现一条 `模拟 SIM` 记录，坐标为可核对的确定值：
     光标前 `B480`、安全矩形 `T56 B450`，`need=30`；
   - 写入：`formScroll +20（540→560）`、`pageScroll +10（120→130）`；
   - 光标后 `B450`，状态 `✓ 已按最新布局调整一次…`；
   - 示意图中红色虚线光标（调整前）落到绿色光标（调整后），与绿色安全矩形底边齐平。
   - 这正是 `materials/cases.json` 的 normal 用例：先内层 20、再外层 10。
3. 关闭面板，在设备模拟下聚焦表单最底部的 **「备注」** 文本框并输入多行文字，
   再用设备工具栏的「设备方向/缩放」或 DevTools 的传感器模拟键盘？
   桌面 DevTools 不弹真实软键盘；真实键盘效果请用第 4 步的手机验证。
   桌面下聚焦字段会产生 `真实 REAL` 记录（来自 `visualViewport` 与镜像光标矩形），
   可核对真实坐标与滚动增量。

### 3.2 工具栏收缩不再导致「整页多滚一次」

1. 点击顶部工具栏右侧 **「收缩」**：工具栏上滑隐藏，内容区顶部留白同时收回；
   左上角出现 **「⌄ 展开工具栏」** 恢复按钮。
2. 打开面板查看 `真实 REAL` 记录：若焦点控件/阅读锚点仍在安全矩形内，
   记录为 `· 已可见…，不滚动`，`writes: 无`。
3. 面板场景 **「工具栏收缩」** 是同一语义的确定性重放（对应 recovery 用例）：
   `needed=0`、零写入、两个容器 scrollTop 不变。
4. 对比传统写法（resize 里无条件 `scrollBy(Δ)`）：本实现每次刷新都从最新测量
   计算绝对 `scrollTop`，且同一帧内的多个事件合并为一次。

### 3.3 连续事件合并（counterexample）

1. 打开面板，点击 **「连续事件合并演示」**。
2. 该按钮在同一个同步任务里依次发出 `keyboard-resize`（旧焦点 a，越界 40，
   需内层 20 + 外层 20）与 `toolbar-resize`（焦点已切到 b，仅越界 12）。
3. 结果只有 **一条** SIM 轨迹（`#seq` 递增一次），目标为 `f-new-b`：
   `need=12`、`formScroll +12（540→552）`、外层 `0`；
   记录头显示 `合并事件[keyboard-resize → toolbar-resize]`。
   若错误累加旧补偿，会看到 552 之外的额外位移或两条轨迹——本实现不会。

### 3.4 屏幕旋转与安全区变化

- 点击 **「屏幕旋转」**：模型切换为 844×390，安全区 `T0/R44/B21/L44`；
  示意图 viewBox 同步变为横屏；光标越界 15，内层消费 10、外层补 5。
- 点击 **「安全区变化」**：竖屏 + 刘海 `top=47` + Home 指示条 `bottom=34`；
  安全顶由工具栏底边 103 决定、安全底由操作条顶边 746 决定；光标越界 14，
  内层恰好消费 14。
- 用滑块可连续微调键盘高、工具栏高、四个安全区（左右共用一个滑块）；
  `input` 事件经 `requestAnimationFrame` 合并，拖动过程中每帧最多一次调整。

### 3.5 阅读锚点保留

1. 在任一长内容章节标题右侧点击 **「⚑ 设为阅读锚点」**，章节高亮，
   工具栏出现锚点芯片；选择会写入 `localStorage`。
2. 滚动到别处后触发工具栏收缩/场景重放/旋转：没有焦点控件时，编排器以锚点
   矩形为目标做最小修正；锚点仍可见时增量为 0，不会把页面重置到顶部。

### 3.6 核对服务端留档

在页面上操作若干次后：

```bash
curl -s http://127.0.0.1:8787/api/receipts | python3 -m json.tool | less
```

每条 receipt 含 `source`（`sim:replay` / `real:visualViewport` /
`real:window-fallback`）、`model`、`safeRect`、`caretBefore`、`plan.steps`、
`writes`、`caretAfter` 与服务端 `seq/receivedAt`。Go 终端同时打印
`RECEIPT seq=… source=… reason=… writes=…`。

面板里的 **「复制全部记录 JSON」** 可把 SIM/REAL 两组轨迹复制到剪贴板。

## 4. 真实手机 + 真实软键盘验证

1. 电脑与手机连同一 Wi-Fi，服务以 `-addr 0.0.0.0:8787` 启动。
2. 手机浏览器（iOS Safari / Android Chrome）打开 `http://<电脑IP>:8787`。
3. 打开面板，确认「观测源」中真实徽章显示
   `真实 REAL · visualViewport` 及实时 `vv 宽×高 @offset(...) scale=…`
   （不支持 visualViewport 的旧浏览器会诚实回退为 `real:window-fallback`）。
4. 聚焦「备注」字段唤起软键盘，观察：
   - 真实记录连续产生（键盘动画的多帧会各按最新布局调整，但每次都是绝对写入、
     无补偿累加）；
   - `caretAfter.bottom ≤ safeRect.bottom`，且安全底是
     `visualViewport ∩ 安全区 ∩ 操作条顶边` 的交集；
   - 底部操作条始终不压住光标；
   - 滚动只发生在 `#formScroll`（记录中第一个 write），内层到顶/底余量不足时
     `#pageScroll` 才出现增量。
5. 旋转手机、从底部上滑收起地址栏/工具栏、切换安全区（带刘海机型），
   分别观察 REAL 记录与 `GET /api/receipts`。
6. 可用 `chrome://inspect`（Android）或 Safari 开发菜单（iOS）远程检查，
   在 Console 执行 `window.__vpBoot` 可确认装配状态；
   在 URL 后加 `#selftest` 会运行浏览器内自检并在页面顶部输出
   `SELFTEST_ALL_PASS` 报告（该自检不替代 `test/checks.mjs`）。

## 5. 自动化检查

```bash
node task_support/check-inputs.mjs     # 材料完整性
node task_support/run-checks.mjs       # 运行 test/checks.mjs（normal/counterexample/recovery）
go test ./...                          # Go 服务路由与嵌入资源测试（httptest，不绑端口）
```

`test/checks.mjs` 直接 import 浏览器实际使用的 `web/js/viewport-core.mjs` 与
`web/js/sim-scenarios.mjs`，并用手动帧队列驱动同一个 `createOrchestrator`，
断言 `materials/cases.json` 三组用例的坐标与增量；其中 normal 组还会执行
`go test ./...` 验证 Go 实现。
