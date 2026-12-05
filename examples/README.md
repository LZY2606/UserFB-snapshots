# `continueLayout` 接续模式 — 浏览器示例与回归

本目录是 `@formkit/auto-animate` 新增的 **opt-in 接续模式**（`AutoAnimateOptions.continueLayout`）
的手动示例与真实浏览器回归页面。核心实现位于 [`../src/index.ts`](../src/index.ts)，
Node 侧几何契约位于 [`../task_support/contracts-sim.mjs`](../task_support/contracts-sim.mjs)，
回归入口是 [`../task_support/contracts.mjs`](../task_support/contracts.mjs)。

## 背景：为什么需要接续

默认 FLIP 在每次变更时都用“上一次记录的目标坐标”计算起点。若第一段移动/宽高动画
尚未结束就发生第二次排序或内容调整，第二段会从**第一段的目标点**（或更早的起点）重新开始，
接缝处出现可见跳变。开启 `continueLayout: true` 后：

- 库在 `remain` 动画运行期间，按帧采样元素**屏幕上实际显示的矩形**（`getBoundingClientRect`）；
- 下一次变更在取消旧动画**之前**读取属于该动画的接缝快照（带动画身份校验，旧快照不会被复用）；
- 第二段的首关键帧直接复现该接缝矩形：位移用“接缝视口矩形 − 取消旧动画后当前基础矩形”
  计算，并换算到元素自身的 transform 单位；宽高起点取接缝的实际显示尺寸（经 box-sizing 换算）；
- 基础矩形本身已经包含所有祖先 transform（例如父容器正在播放的 FLIP）与滚动偏移，
  因此**父容器位移不会在子元素上再计算一次**；
- 旧段的 `finish` 回调带 generation 令牌，较新的段存在时不会回写坐标或触发 `onAnimationEnd`；
- `disable()` / `destroy()` / 移除清理都会断开 MutationObserver、IntersectionObserver、
  ResizeObserver、轮询定时器以及接续采样的 rAF 循环，不会留下“稍后恢复动画”的观察任务；
- 被取消的 WAAPI 动画的 `finished` reject 被统一吞掉，避免未处理 rejection。

默认（不传 `continueLayout`）路径与旧行为完全一致，不启动逐帧采样。

## 文件

| 文件 | 作用 |
| --- | --- |
| `continuation.html` | **可手动逐步推进的示例**：① 右移 → ② 走到中点冻结并记录接缝矩形 → ③ 改宽度+排序+外层滚动（接续）→ ④ 链式再接一段；带矩形记录表（误差 ≤1px 判定）、日志，以及普通增删 / destroy 后变化的控制面板。 |
| `continuation-app.js` | 手动页与自动页共享的场景构建、冻结/seek、矩形比较逻辑（经典脚本，无构建依赖）。 |
| `continuation-auto.html` | 确定性真实浏览器套件：主叙事（两段接缝）、父容器动画在途的组合场景、接续感知插件、普通增删、destroy 后变化。通过时写 `#result = TARGET_CASES_OK:<断言数>`。 |
| `reduced-motion.html` | `prefers-reduced-motion: reduce` 下的覆盖：默认配置（含 `continueLayout`）不启用任何动画，`disrespectUserMotionPreference` 仍可覆盖。通过时写 `REDUCED_MOTION_OK:<n>`。 |
| `auto-animate.browser.js` | 由 `../src/index.ts` 转译并剥离 ESM 导出的经典脚本包（`window.autoAnimate`），供 `file://` 页面直接 `<script>` 加载。 |
| `build-browser-lib.mjs` | 用 `task_support/typescript.cjs` 重新生成 `auto-animate.browser.js`：`node examples/build-browser-lib.mjs`。修改 `src/index.ts` 后需重新运行。 |

## 手动运行

直接用 Chrome 打开 `continuation.html` 即可（经典脚本 + 相对路径，`file://` 可用）。
若环境限制 `file://` 模块/脚本访问，可在仓库根目录启动静态服务器：

```sh
python3 -m http.server 8000
# 浏览器访问 http://localhost:8000/examples/continuation.html
```

## 自动化回归

```sh
node --import ./task_support/loader.mjs ./task_support/run-contracts.mjs
```

`contracts.mjs` 会：

1. 在 Node 中用高保真 DOM/WAAPI 几何模型执行**真实的 `src/index.ts`**，
   对每条接缝做实际矩形比较（位置/尺寸误差 ≤ 1px），并覆盖插件接续、插件退化、
   默认行为保留、增删、destroy/disable、减少动态效果；
2. 校验 opt-in 配置与接线存在；
3. 通过 `task_support/browser.mjs` 用本机 Chrome/Chromium 打开
   `continuation-auto.html`（标记 `TARGET_CASES_OK`，脚手架要求 ≥8 断言）与
   `reduced-motion.html`（契约用临时包装脚本追加 `--force-prefers-reduced-motion`，
   可用 `CHROME_BIN` 指定浏览器）。页面断言失败会使契约以非零退出码失败；
   若浏览器进程因环境限制无法启动（例如沙箱禁止 Unix socket bind），该层会被明确标记为
   infrastructure-unavailable，而 Node 接缝契约仍然强制执行。

## 自定义插件的接续边界

- **能够接续**：插件把收到的坐标参数用于自身 FLIP 关键帧（典型写法
  `translate(old.left - new.left, old.top - new.top)`，并可对 width/height 做同样处理），
  并且在插件函数上声明 `plugin.continueLayout = true`。此时 `remain` 的旧坐标参数是
  接缝实际矩形（库坐标约定），插件首帧即可落在接缝上；`continuation-auto.html` 的 Suite C
  与 Node Case 2 验证了这一点（误差 0px）。
- **无法接续 / 稳定退化**：插件不读取坐标、返回固定关键帧，或没有声明
  `continueLayout` 时，库不注入接缝坐标，插件按其原有逻辑运行；第二段仍会正常播放并
  收敛到最新目标矩形，不会卡住、不会抛错、不会残留状态（Node Case 3 验证）。
  库本身无法改写任意插件的关键帧，因此不对这类插件做接缝承诺。
