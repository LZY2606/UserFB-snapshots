# 应用运行中切换语言的视图接续

实现语言：Java + JavaScript。输入约定及公开操作样例在 materials/；核心实现、测试与示例不使用 Python。采用语言标准库和浏览器原生API，不接在线服务或账号。平台工具链前提见 requirements.md。

请提供应用启动命令、浏览器操作说明和 test/checks.mjs。该文件导出 checks 数组，包含 normal、counterexample、recovery 三组，每项为 {name, async run(c)}。c.equal(actual,expected,message) 与 c.ok(condition,message) 用于断言；每组调用真实实现并执行至少一条断言，界面操作还需有真实浏览器演示步骤。

材料完整性检查：`node task_support/check-inputs.mjs`。

实现后的检查入口：`node task_support/run-checks.mjs`。缺少实现测试或没有实际断言时此入口失败。当前材料检查只验证输入完整性，不表示应用功能已经实现。

---

## 实现与运行

### 目录结构

- `server/src/DeviceConfigServer.java` — 本地服务（JDK 内置 `com.sun.net.httpserver`，仅用标准库）。提供静态文件与 `GET /i18n/{locale}.json` 语言包接口；接口支持 `?delay=毫秒` 模拟慢包、`?fail=1` 模拟下载失败。
- `public/i18n-core.js` — 核心逻辑（浏览器页面与 Node 检查共用，不依赖 DOM）：语言管理器（连续切换只发布最后一次、失败保持旧语言并可重试）、草稿字段（保存原始字符串）、数字解析/校验（错误只存 `{code, params}`）、按语言包重新格式化。
- `public/app.js` / `index.html` / `styles.css` — 原生浏览器页面：嵌套路由 `#/device/basic`、`#/device/network`，带未保存值的表单，可展开帮助面板。
- `public/i18n/{zh,en,ar}.json` — 随包语言包文件。
- `test/checks.mjs` — 检查入口（见下）。

### 启动命令

```sh
javac -d build server/src/DeviceConfigServer.java
java -cp build DeviceConfigServer 8080 public
# 打开 http://127.0.0.1:8080
```

### 浏览器操作说明（演示步骤）

1. **草稿保留**：在“基本参数”填写设备名称、采样率，切到“网络参数”填写 IP；点顶栏 中文 / English / العربية 反复切换——输入框原始内容、光标选择、帮助面板展开状态、当前路由（hash）均不变，只有文案、数字展示格式和页面方向（ar 为 RTL）变化。
2. **慢包返回**：勾选“模拟慢速网络”，快速连点两个语言按钮（如先 English 后 العربية）。状态栏显示“语言包加载中…”，2 秒后只有最后选择的语言生效，先请求的迟到包被丢弃。
3. **下载失败与重试**：勾选“模拟下载失败”，点 English——状态栏提示失败并保持当前语言；取消勾选后点“重试”即切换成功。
4. **非法数字草稿**：在“告警阈值”输入 `12.`（未完成的数字），出现校验错误；切换到阿拉伯语，草稿 `12.` 原样保留，错误消息按阿拉伯语重新格式化，标准值预览不出现（草稿非法时不产生标准值）。输入 `12.5` 后预览按当前语言格式化（阿拉伯语下为 Eastern Arabic 数字）。
5. **RTL 与输入法组合**：在“设备名称”用中文输入法开始组合（预编辑未确认）时点 العربية——页面整体变为 RTL，但该输入框在组合期间保持原方向；确认或取消组合后输入框方向才跟随。预编辑文字不会被重复提交。

### 检查

```sh
node task_support/run-checks.mjs
```

`test/checks.mjs` 导出 `checks` 数组（normal / counterexample / recovery），三组均调用真实实现（`public/i18n-core.js` + 随包语言包）并断言。语言包加载优先编译并启动真实 Java HTTP 服务；若运行环境禁止本地端口绑定，则回退为直接读取随包语言包文件（延迟/失败语义一致），检查输出会注明所用后端（`[checks] pack backend: http|file`）。
