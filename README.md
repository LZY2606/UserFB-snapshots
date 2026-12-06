# 键盘布局编辑器的死键组合机

一个纯本地的多语种输入训练工具：老师在浏览器里编辑键盘布局的**有限状态表**，
重点演示**死键（dead key）**和**组合序列**，不修改操作系统键盘，也不接任何输入法 SDK。
Go 服务负责校验、模拟与本地持久化；浏览器负责编辑与模拟键盘。

## 组成

| 路径 | 作用 |
| --- | --- |
| `cmd/server` | 本地 HTTP 服务：`/api/*` 校验/模拟/预览/保存，并托管 `web/` 静态页面 |
| `cmd/layouttool` | 离线 CLI 与 JSON-lines `stdio` 模式，供 `test/checks.mjs` 驱动真实实现 |
| `cmd/exportweb` | 把 Go 里的内置布局导出为 `web/demos.js`，供 `file://` 离线使用 |
| `internal/layout` | 状态表模型、校验器（重复边/不可达/无出口环）、状态机模拟 |
| `internal/demos` | 两个材料内置布局：`demo-accents`（重音）与 `demo-double`（双前缀） |
| `internal/store` | 校验后写入、按原样重开的 JSON 持久化（状态身份不变） |
| `internal/service` | HTTP 路由与请求处理 |
| `web/` | 浏览器编辑器、模拟键盘、浏览器演示页 |
| `test/checks.mjs` | 必需的三组检查：`normal` / `counterexample` / `recovery` |

## 启动应用

```sh
# 在仓库根目录
go run ./cmd/server
# → layoutlab editor: http://127.0.0.1:8787/
```

可选参数：

```sh
go run ./cmd/server -addr 127.0.0.1:8787 -web web -data data
```

`-data` 指定保存目录（默认 `data/`，保存时创建）。服务只监听本机回环地址。

> 若所在环境禁止监听本地端口（`listen ... EPERM`），这是环境沙箱限制，不是应用错误；
> 浏览器 UI 仍可用 `file://` 打开（见下），Go 逻辑可用 `node task_support/run-checks.mjs` 与 `go test ./...` 验证。

### 离线打开浏览器编辑器（无服务）

直接打开 `web/index.html`（例如 `open web/index.html`）。页面用 `web/demos.js` 中内嵌的
同一批状态表运行，保存会退化为浏览器 `localStorage`；所有校验与模拟仍在本机完成。

## 浏览器操作说明

1. 打开 `http://127.0.0.1:8787/`，顶部选择内置布局并点「载入」。
2. **模拟键盘**：点按 `´`（死键）——「候选预览」显示 `´`，而「已提交正文」仍为空。
   再点 `x`——页面先输出回退文本 `´` 再把 `x` 按根状态处理，正文变为 `´x`。
3. **Backspace**：回退一级前缀（不删除已提交正文）。在双前缀布局连按两次 `´` 后，
   Backspace 让状态 `double` 退回 `acute`，正文不变。
4. **Escape**：丢掉当前前缀，不输出任何回退文本。
5. **Shift 层**：点右上 `Base`/`Shift` 切换；按下键盘 `Shift` 键或层按钮都会切层。
   切层会取消前缀且**不输出回退**。处于 Shift 层时 `´ + e` 提交 `É`。
6. **状态表编辑**：右侧表格可直接改回退文本、增删出边（`键@层 → 目标 = 文本`）。
   文本为空表示「继续前缀」，非空表示提交字符串。相同状态+同键+同层再加一条边会即时标红，
   保存时被拒绝。不可达状态、无任何提交出口的前缀环也会阻止保存。
7. **保存 / 重开**：点「保存到本地服务」后，在「已保存」下拉里重新打开；状态 id 与出边原样保留。

也可打开 `web/demo.html` 查看五段可重复运行的浏览器演示（正常回退、Backspace 反例、
切层恢复、重复边拒绝、保存重开状态身份），每步显示期望/实际/结论。

## 布局数据模型

```jsonc
{
  "schema": 1,
  "id": "demo-accents",
  "rootState": "root",
  "keys": [ { "id": "x", "base": "x", "shift": "X", "kind": "letter" } ],
  "states": [
    { "id": "root", "kind": "root", "edges": [
        { "key": "acute", "layer": "base", "to": "acute", "output": "" } ] },
    { "id": "acute", "kind": "prefix", "fallback": "´", "edges": [
        { "key": "e", "layer": "base", "to": "root", "output": "é" } ] }
  ]
}
```

- **普通键**：无显式边时输出按键文本；有边则按边处理。
- **死键**：进入 `prefix` 状态，其回退文本即独立符号（`´`、`` ` `` 等）。
- **继续前缀**：目标仍是 `prefix` 状态。边上的 `output`（若为空则取该前缀状态的回退文本）
  只作为该层的候选预览，永不写入正文。
- **提交字符串**：目标为 `root` 的边。提交时清空前缀栈，只写 `output`。
- **未匹配普通键**：先输出当前整个前缀的回退文本，再在根状态处理该键。
- **Backspace**：弹出一层前缀；已提交正文不动。
- **Escape**：清空前缀栈，不输出回退。
- **切换层**：切换到**不同**图层时清空前缀栈，不输出回退；选中当前已激活的层是无操作，不取消前缀。

模拟键盘覆盖 Base 与 Shift 两层；同一按键的 `base`/`shift` 出边各自独立。

## 校验规则（保存前强制）

- 同一状态、同一按键、同一层出现两条边 → `edge-duplicate`，拒绝保存。
- 从根状态不可达的状态 → `state-unreachable`。
- 由「不输出文本的前缀→前缀边」构成、且无法到达任何提交出口（非空输出 / 回到 root /
  有回退文本）的强连通分量（含自环）→ `cycle-no-commit`。
- 另有引用完整性检查：未知按键、未知目标状态、无效层、重复 id 等。

`base` 与 `shift` 属于两条不同的物理输入，因此同键不同层不算重复边。

## 运行检查

```sh
go test ./...                      # Go 单元/服务测试
node task_support/check-inputs.mjs # 材料完整性
node task_support/run-checks.mjs   # 必需入口，输出 APPLICATION_CHECKS_OK
```

`test/checks.mjs` 导出 `checks` 数组，含 `normal`、`counterexample`、`recovery` 三组，
每组为 `{name, async run(c)}`，调用真实实现（编译后的 `cmd/layouttool`，其内部即
`internal/layout`/`internal/demos`/`internal/store`）并执行断言；`c.equal`/`c.ok` 断言失败即抛出。
三组各执行 15 / 10 / 18 条断言，且按 `materials/cases.json` 的公开期望校验。

开发时可单独自检：

```sh
node test/checks.mjs --self
```

## 内置演示布局

- `demo-accents`：`´`(acute)、`` ` ``(grave)、`ˆ`(circumflex)、`¨`(diaeresis) 四个死键，
  覆盖 a/e/i/o/u 的大小写组合；用于正常回退与切层取消演示。
- `demo-double`：`root → acute → double` 与 `root → grave → grave-acute` 等双前缀路径，
  用于 Backspace 回退一级与双前缀候选预览演示；提交可产生叠加变音符。

两者都由 `internal/demos` 生成；改动 Go 数据后运行 `go run ./cmd/exportweb` 同步 `web/demos.js`。

## 本地性与限制

- 无网络请求、无账号、无第三方 SDK；只用 Go 标准库与浏览器原生 API。
- 仅编辑应用内布局，绝不调用操作系统键盘 API。
- 服务绑定 `127.0.0.1`；数据以 JSON 文件存于本地 `-data` 目录。
