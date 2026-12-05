# 精确数量输入组件与 Java 校验服务

工程设置页面的长度输入：现成数字框会在用户刚输入负号或小数点时立即格式化。本仓库提供：

- **可复用数量输入组件**（浏览器原生 DOM + ES Module，无任何前端依赖）：草稿态不被格式化、
  光标/选中/粘贴/撤销保持原生行为、提交或失焦才按指定小数位四舍五入、换单位不改变精确值、
  草稿无效时拒绝换单位并解释原因、服务端约束与版本守卫。
- **Java 校验服务**（仅 JDK，`BigInteger` 整数分子/分母保存毫米值；自带 JSON 编解码、CLI 与
  `com.sun.net.httpserver` HTTP 服务，不引入任何第三方库或数值库）。
- **`test/checks.mjs`**：`normal / counterexample / recovery` 三组检查，每组调用真实 JS 核心/组件
  与真实 Java 进程（JSONL CLI），由 `node task_support/run-checks.mjs` 统一执行。

约定与用例来自 `materials/requirements.md`、`materials/cases.json`（材料完整性由
`node task_support/check-inputs.mjs` 校验）。

## 1. 核心语义

- 标准值（standard value）恒为**毫米精确有理数** `Rational(num, den)`（约分、分母为正）。
- 显示单位的精确毫米因子：`mm = 1/1`，`cm = 10/1`，**`inch = 127/5`（即 1 inch = 25.4 mm，明确定义）**。
- 输入语法（JS 与 Java 同构实现，结果逐用例互验）：
  - 完整数字：有限十进制（`1`、`25.4`、`.5`、`1.` 仅在其后还有内容时……见下）与带正负指数的
    科学记数（`1e-3`、`1.5E+2`、`1.e2`）。
  - **草稿（draft）**：空串、单独的 `+`/`-`、末尾小数点（`.`、`-.`、`1.`、`-12.`）、
    未完成指数（`1e`、`1e+`、`1e-`、`1E-`、`1.e`）。草稿只给提示，**不会变成 0、不会提交、
    不会触发硬错误**。
  - 非法（invalid）：`abc`、`1.2.3`、`1e2.3`、`--1`、`NaN` 等。
  - 限制：科学计数法指数 ∈ [-18, 18]；十进制有效位 ≤ 30。
- 构造精确值时不经过 `double`：`sign × mantissaDigits × 10^(exponent - fractionalDigits)`，
  再用 `BigInteger` 约分。
- 舍入：**中点远离零（round half away from zero）**，按指定小数位；显示默认去掉尾随零
  （`127/5` 在 4 位小数下显示 `25.4`，固定形式为 `25.4000`；`1/3` 在 2 位下显示 `0.33`，
  `-1/2` 在 0 位下显示 `-1`）。
- 三层值严格分离：**输入文本**（编辑框原始字符串，打字期间绝不回写）、**单位**（mm/cm/inch）、
  **标准值**（mm 分数；界面同时给出近似小数）。提交/失焦后的舍入文本只用于显示，
  后续换单位一律从精确 `Rational` 换算，**从不把舍入后的显示串重新解析**。
- 服务端约束（最大文本长度 `maxTextLength`、毫米上下限 `minMm/maxMm`）按精确有理数比较；
  长度约束按字符数。每次校验带递增 `version`；客户端 `QuantityField` 只应用最新请求版本的响应，
  迟到的旧响应被丢弃（Java 侧 `VersionGuard` 也会把旧会话版本标记 `stale:true`）。

### 三个材料用例的落点

| 用例 | 操作 | 期望 | 实现/检查位置 |
| --- | --- | --- | --- |
| normal | `text="1", unit="inch"`，切换到 `mm` | 精确 `127/5 mm`，显示 `25.4` | `QuantityField.switchUnit`；`checks.mjs normal`；Java `validate` + `convert` |
| counterexample | `text="1e-"`，动作 `switch:cm` | 保留草稿 `1e-` 与原单位，未提交数值，给出原因 | `QuantityField.switchUnit` 阻塞；`QuantitySyntax` 草稿分类；`checks.mjs counterexample` |
| recovery | 标准值 `1/3 mm`，依次切 `cm → inch → mm` | 内部始终 `1/3 mm`，显示 `0.03 / 0.01 / 0.33`（2 位） | `QuantityField.setCommittedMm` + 从 `committedMm` 换算；Java `convert` 序列；`checks.mjs recovery` |

## 2. 目录结构

```
src/java/com/quantlab/quantity/
  Rational.java            # 精确有理数 + 中点远离零舍入 + 定长/去尾零格式化
  Unit.java                # mm/cm/inch 与精确毫米因子（inch=127/5）
  QuantitySyntax.java      # 草稿/完整/非法分类与精确解析（指数、有效位限制）
  Json.java                # JDK 自带的极简 JSON 解析/编码（无第三方依赖）
  VersionGuard.java        # 会话级版本新旧标记
  QuantityService.java     # validate / convert / config，约束按有理数比较
  QuantityCli.java         # JSONL 批处理 CLI 与 flag 模式（checks 使用）
  QuantityServer.java      # JDK HttpServer：/api/config|validate|convert + 静态页面
  QuantitySelfTest.java    # 114 条 Java 断言（main 直接运行）
src/js/
  quantity-core.mjs        # BigInt Rational、分类器、QuantityField 状态机/版本门（DOM 无关）
  quantity-input.js        # 可复用 QuantityInput DOM 组件（事件、三层展示、阻塞换单位）
  quantity-api.mjs         # 浏览器 fetch 客户端（可注入延迟以演练乱序）
src/web/
  settings.html            # 工程设置演示页（两个工程参数 + 三个用例演练 + 服务面板）
  styles.css
  settings-demo.js         # 页面装配、服务日志、约束 chips、保存载荷
test/
  checks.mjs               # ★ 必需检查入口导出的 checks（normal/counterexample/recovery）
  java-bridge.mjs          # 按需 javac 编译并以 JSONL 驱动 Java CLI
  dom-shim.mjs             # 最小 DOM，供 Node 内驱动真实 QuantityInput
  dom-smoke.mjs            # 真实组件类 + DOM 事件 wiring/原始报文断言（50 项）
  demo-smoke.mjs           # 加载真实 settings-demo.js 装配断言（26 项）
  browser-smoke.mjs        # 启动真实 Chrome + CDP 运行 test/browser/smoke.html
  browser/smoke.html, smoke.js
scripts/
  build-java.sh  test-java.sh  run-server.sh
task_support/              # 任务提供的材料检查与检查运行器（未改动）
materials/                 # 任务材料（requirements.md / cases.json / manifest.json）
```

## 3. 工具链与启动

前提：JDK 17+（本仓库在 JDK 21 验证；`javac`/`java` 在 PATH 或设置 `JAVA_HOME`）、Node.js 18+
（在 Node 26 验证；仅运行 `test/checks.mjs` 不需要安装任何 npm 包，仓库没有运行时依赖）。

```bash
# 1) 材料完整性（任务给定入口）
node task_support/check-inputs.mjs          # 期望 INPUT_MATERIALS_OK

# 2) 实现检查（编译 Java → 运行三组 checks；checks 内会真实启动 java CLI）
node task_support/run-checks.mjs            # 期望 APPLICATION_CHECKS_OK
# 或：npm run check

# 3) Java 服务自测（122 条断言）
bash scripts/test-java.sh                   # 期望 JAVA_SELFTEST_OK assertions=122
# 或：npm run java:test

# 4) 启动应用（编译 + JDK HTTP 服务，默认 127.0.0.1:8080）
bash scripts/run-server.sh                   # 或 npm run serve；PORT=9090 bash scripts/run-server.sh
```

启动后浏览器打开：

```
http://127.0.0.1:8080/settings.html
```

可用 curl 直接验证服务：

```bash
curl -s http://127.0.0.1:8080/api/config
curl -s -X POST http://127.0.0.1:8080/api/validate \
  -H 'Content-Type: application/json' \
  -d '{"text":"1","unit":"inch","decimals":4,"version":1}'
# → "mm":{"num":"127","den":"5"},"displayText":"1"（输入单位 inch 下的显示）
curl -s -X POST http://127.0.0.1:8080/api/convert \
  -H 'Content-Type: application/json' \
  -d '{"mmNum":"127","mmDen":"5","unit":"mm","decimals":4}'
# → "displayText":"25.4"（切换到 mm 后的显示）
```

命令行也可直接用 flag 模式或 JSONL：

```bash
bash scripts/build-java.sh
java -cp build/classes com.quantlab.quantity.QuantityCli validate --text 1e- --unit cm
printf '%s\n' '{"id":"a","text":"1","unit":"inch"}' '{"id":"b","op":"convert","mmNum":"1","mmDen":"3","unit":"inch","decimals":2}' \
  | java -cp build/classes com.quantlab.quantity.QuantityCli
```

不启动服务时，也可以直接用浏览器打开 `src/web/settings.html`（`file://`）：组件全部本地交互可用，
服务面板会显示“服务离线”，启动服务后点“重新读取约束”即可。

## 4. 真实浏览器操作演示步骤（人工验收脚本）

打开 `http://127.0.0.1:8080/settings.html`（或直接打开 `src/web/settings.html`）。

1. **打字草稿不被格式化（核心痛点）**：在“导轨有效长度”输入框中依次敲入 `-`、`1`、`.`、`2`：
   敲 `-` 时框内就是 `-`，状态条提示“只有负号……”，标准值行显示“尚未确认”；敲到 `1.` 时
   提示“末尾的小数点……”，框内文本绝不被替换成 `0` 或 `1.00`。继续敲成 `-1.25` 后失焦，
   框内才按 3 位小数规则显示（本例 `-1.25` 去尾零不变），标准值行显示精确分数 `-5/4 mm`。
2. **科学记数草稿与完成**：在任意组件输入 `1e-`：状态为草稿（“指数尚未写完”）；补 `3` 变成
   `1e-3`，标准值行显示 `1/1000 mm`；失焦后按小数位显示。再试 `1e19` 会得到明确的越界解释
   （指数须在 -18..18），不会提交。
3. **normal 用例**：在“用例 normal”卡片（初始 `1` / inch）把单位下拉切到 `mm`：
   输入框变为 `25.4`，标准值行显示 `127/5 mm`，单位行显示 `mm · 毫米`。
4. **counterexample 用例（换单位被阻止）**：在“用例 counterexample”卡片（初始草稿 `1e-`）
   把下拉从 `mm` 改成 `cm`：下拉**自动弹回 mm**，输入框仍是 `1e-`，状态条变为紫色阻塞提示，
   内容包含“无法切换到 厘米（cm）：科学计数法的指数尚未写完……已保留草稿“1e-”和原单位 mm”。
   把文本补全为 `1e-3` 后再切 cm 即成功（精确 `1/1000 mm`）。
5. **recovery 用例（精度不被舍入反算破坏）**：在“用例 recovery”卡片（标准值 `1/3 mm`，
   初始显示 `0.33`）依次选择 `cm`、`inch`、`mm`：输入框依次显示 `0.03`、`0.01`、`0.33`，
   而“标准值（mm）”一行始终是 **`1/3 mm`**；状态条说明未按舍入显示反算。
6. **选中部分替换**：在任意输入框输入 `1234`，用鼠标/Shift 选中中间的 `23`，直接键入 `9`：
   结果为 `194`，组件不干预选择与替换。
7. **粘贴**：复制 `12.5`（或 `1.2e2`），在输入框中 `Cmd+V`/`Ctrl+V`：文本原样插入光标处
   （受服务端 `maxTextLength` 约束时浏览器原生 `maxlength` 生效），随后失焦才格式化。
8. **撤销**：完成上面的选中替换或粘贴后按 `Cmd+Z`（macOS）/`Ctrl+Z`（Windows/Linux）：
   浏览器原生撤销栈恢复到编辑前文本（组件在 `input` 事件中从不回写 `value`，因此不会破坏撤销栈）。
9. **服务端约束与版本守卫**：启动服务后页面自动读取 `/api/config`，约束 chips 显示
   `maxTextLength=80`、`minMm=-1000000/1`、`maxMm=1000000/1`、inch 定义等；在“导轨长度”
   快速连续两次“确认”（或勾选“模拟服务端响应延迟 1.2s”后先提交一个值、立即改成新值再提交），
   服务日志中旧版本响应到达时会出现黄色 `旧版本 vN 的响应迟到，已丢弃……`，“最近一次服务端响应”
   始终对应最新值。提交超过毫米上限的数值（如 `1000001` mm）会收到 `ABOVE_MAX` 的精确有理数
   比较解释。
10. **保存载荷**：在“工程参数”卡片设置两个长度后点“保存工程设置”，下方 JSON 只收集
    `{num,den}` 精确毫米值与近似小数，不含格式化字符串。

自动化的真实浏览器冒烟（需要本机允许绑定端口与启动 Chrome）：

```bash
node test/browser-smoke.mjs          # 自动查找 Google Chrome / Chromium，CDP 加载 test/browser/smoke.html
```

该页面在真实 Chrome 中执行三个用例组件、选中替换、`execCommand` 撤销、失焦舍入等断言并输出
`BROWSER_SMOKE_OK`。本仓库的检查入口 `node task_support/run-checks.mjs` 不依赖浏览器或端口，
其中的组件 wiring 由 `test/dom-shim.mjs` 驱动真实 `QuantityInput` 类完成，跨实现数值一致性由
Java 进程对同一语料逐案比对。

## 5. 作为可复用组件使用

```html
<div id="length-mount"></div>
<script type="module">
  import { QuantityInput } from './src/js/quantity-input.js';
  const qi = new QuantityInput(document.querySelector('#length-mount'), {
    label: '导轨长度',
    unit: 'mm',            // 'mm' | 'cm' | 'inch'
    decimals: 3,           // 提交/失焦/换单位时的最大小数位（中点远离零、去尾零）
    maxTextLength: 80,     // 可选；也可由服务端 /api/config 经 applyServerConstraints 下发
    initialMm: { num: '1', den: '3' }, // 或 initialText: '1e-'
    validator: async (payload) => {     // 可选：注入 Java 服务客户端
      const r = await fetch('/api/validate', {
        method: 'POST', headers: {'Content-Type': 'application/json'},
        body: JSON.stringify(payload),
      });
      return r.json();
    },
    onServerResult: (state) => console.log('applied version', state.version),
    onServerStale: (info) => console.warn('stale response ignored', info),
    onUnitBlocked: (result) => alert(result.message),
  });
  // qi.field.committedMm -> Rational（毫米精确值）
  // qi.switchUnit('cm'); qi.setText('1.2'); await qi.submit(); qi.getState();
</script>
```

组件本身不发起任何网络请求；`validator` 由页面注入，版本门在 `QuantityField.requestValidation`
内实现，因此组件可在无服务环境独立使用。

## 6. 测试与验证记录

- `node task_support/check-inputs.mjs` → `INPUT_MATERIALS_OK cases=3 files=2`。
- `node task_support/run-checks.mjs` → `APPLICATION_CHECKS_OK`，收据
  `normal=30 assertions, counterexample=87, recovery=110`（共 227 条断言；每组都启动真实 Java CLI
  或驱动真实组件/核心）。
- `bash scripts/test-java.sh` → `JAVA_SELFTEST_OK assertions=122`（含静态路由/路径穿越用例）。
- `node test/dom-smoke.mjs` → `DOM_SMOKE_OK assertions=50`；`node test/demo-smoke.mjs` →
  `DEMO_SMOKE_OK assertions=26`。
- 所有 JavaScript 文件通过 `node --check`；Java 9 个源文件在 JDK 21 下编译通过
  （删除 `build/` 后 `run-checks.mjs` 会自动冷编译，已验证）。
- 在本任务的执行沙箱中，操作系统禁止绑定 TCP/Unix 套接字（`EPERM / Operation not permitted`），
  因此 Java HTTP 服务与 Chrome 无法在沙箱内实际监听/启动；服务逻辑已由 CLI 与自测完整覆盖
  （CLI 与 HTTP 共用 `QuantityService` 与 `Json`），`test/browser-smoke.mjs` 与第 4 节人工步骤
  供在普通机器上完成真实浏览器/HTTP 验收。

## 7. 设计约束说明

- JDK 之外不添加数值库：Java 仅用 `java.math.BigInteger/BigDecimal` 与 JDK 内置 HTTP/JSON 工具
  （JSON 编解码为仓库内约 200 行手写实现）；前端仅用 JS 标准 `BigInt` 与浏览器原生 API。
- 不接在线服务、不需要账号；所有数据留在本机。
- `task_support/` 与 `materials/` 为任务提供内容，未修改；`test/checks.mjs` 导出的 `checks`
  严格包含 `normal`、`counterexample`、`recovery` 三组，名称与 `materials/cases.json` 对应。
