# 组件导航树：懒加载与选择意图传播

应用开发工具的组件层级导航（不是文件管理器）。Go 后端维护带稳定节点 ID 的
组件树与权威选择语义；浏览器端用原生 JavaScript 手写虚拟化树，不使用任何现成
树组件。

## 目录结构

```
cmd/componenttree/   主程序：stdio JSON-RPC（默认）与 HTTP 两种模式
internal/model/      权威模型：稳定 ID、懒加载、关系版本、意图传播、移动、导出、持久化
internal/service/    应用门面与 JSON-RPC 分发（HTTP 与 stdio 共用同一套实现）
internal/httpapi/    HTTP 路由（可用 httptest 无端口测试）
web/assets/          浏览器应用：index.html / app.js / vtree.js / api.js / styles.css
test/
  checks.mjs         任务要求的检查入口（normal / counterexample / recovery）
  browser-dom.mjs    可选：jsdom + 真实 Go 进程的浏览器 DOM 级验证
  lib.mjs            构建并驱动真实 Go 二进制的辅助库
```

## 启动命令

需要 Go 1.26+（仅用标准库）。

```bash
# 1) 浏览器模式（在允许监听本地端口的环境中）
go run ./cmd/componenttree -http 127.0.0.1:8080
# 打开 http://127.0.0.1:8080/

# 2) stdio 模式（默认，无需网络；行分隔 JSON-RPC）
go run ./cmd/componenttree
# 每行一个请求：{"method":"seed"}
# 每行一个响应：{"result":{...}} 或 {"error":"..."}
```

当前沙箱禁止本地端口绑定（`bind: operation not permitted`），因此自动化检查
全部走 stdio 模式；HTTP handler 用 `httptest.ResponseRecorder` 测试，不绑定
socket。

## 浏览器操作说明

- **懒加载与暂停回复**：点击节点左侧 ▸ 展开未加载节点。子节点回复不会立刻到达，
  而是以卡片形式停在右侧「挂起的子节点回复」面板，卡片标注父节点 ID、关系版本
  和令牌。可编辑子节点 JSON 后点「释放回复（按版本挂载）」，或「拒绝回复（模拟
  加载失败）」。
- **四种选择状态**：勾选框分别显示 `✓ 全选`、空 `未选`、`▭ 部分选`、`? 未知范围`。
  选中父组件表示包含其当前及未来全部子孙；只要包含意图下还有未加载（或挂起）的
  分支，父节点就显示「未知范围」，绝不会被直接算成全选。排除意图下的未加载分支
  是确定的未选，不报未知。
- **鼠标**：单击选中行；Shift+点击 / Ctrl(⌘)+点击扩选；点勾选框切换该节点的
  显式包含/排除；Shift+勾选框对可见范围批量切换；点 ▸ 懒加载展开。
- **键盘**：↑/↓ 移动焦点，Shift+↑/↓ 范围扩选，空格切换意图，←/→ 折叠/展开，
  Home/End 跳转，回车展开。展开集合按稳定 ID 保存，刷新与移动后展开位置保留。
- **移动节点**：选中焦点节点后点「移动焦点节点…」，输入新父组件 ID。节点保留
  稳定 ID 与自身显式意图，同时按新祖先的意图重新求值。
- **三个引导场景**（对应 materials/cases.json）：
  - 场景1 normal：挂起期间显示未知范围，释放后 a、b 继承包含；
  - 场景2 counterexample：排除 a 后，a 未选、b 全选、p 部分选，新增未来子孙仍继承包含；
  - 场景3 recovery：x 从 p 移到 q 后释放 p 的旧关系回复，回复因关系版本不符被
    标记 invalidated，x 不会被挂回 p。
- **导出**：右侧面板（及 `export` API）输出显式 intents、已知 included/excluded
  成员、unknownScopes 与 knownComplete；未知子孙只报范围，不枚举成员。
- **重新打开**：「保存（模拟关闭）」把快照写入 localStorage，「重新打开并恢复」
  后所有状态由原始意图重新计算，而非缓存旧状态。

## stdio API 一览

`state, seed, expand, resolve, release, reject, setIntent, move, addRoot,
addChild, markLoaded, export, save, load, snapshot, restore`。

示例：

```bash
printf '%s\n' \
  '{"method":"seed"}' \
  '{"method":"setIntent","params":{"nodeId":"p","intent":"include"}}' \
  '{"method":"expand","params":{"nodeId":"p"}}' \
| go run ./cmd/componenttree
```

## 测试

```bash
# 任务要求的检查入口：构建真实 Go 二进制，经 stdio 驱动真实实现，
# 并导入浏览器同款虚拟化逻辑模块 vtree.js 做双重验证。
node task_support/run-checks.mjs

# Go 单元测试（模型语义 + 无端口 HTTP handler 测试）
go test ./...

# 可选的真实浏览器 DOM 验证（jsdom 为可选开发依赖，装在缓存目录，
# 不进入仓库、不影响 run-checks 的零依赖运行）
npm i --prefix ../cache/jsdom-env jsdom@26
node test/browser-dom.mjs
```

## 关键语义如何落地

- **稳定节点 ID**：ID 在创建时确定，移动只改 parent 链接与关系版本，ID 不复用。
- **关系版本**：每次 expand 捕获父节点当前 `relVersion` 写入挂起回复；移动使父
  节点版本自增。释放回复时版本不符即整体 `invalidated`，已移动节点不会被旧回复
  挂回旧父组件。
- **意图传播**：每个节点只存自己的显式 include/exclude（或 inherit）；有效意图
  沿祖先链实时解析。移动后自然继承新祖先意图，而节点自身的显式意图保留。
- **未知不等于全选**：状态计算区分「已知后代存在分歧（partial）」与「包含意图下
  存在未加载/挂起分支（unknown）」；导出用 knownComplete/unknownScopes 显式声明
  未枚举范围。
