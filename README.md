# 异步组件树的选择意图传播

应用开发工具的组件导航树（不是文件管理器）：Go 提供带**稳定节点 ID** 的组件
层级与可暂停懒加载，浏览器用原生 DOM 实现**虚拟化树**，支持四态选择、批量
扩选、移动继承、版本守卫的异步回复与“只陈述已知范围”的导出。

## 目录结构

```
cmd/treeserver/          唯一入口：HTTP 服务（浏览器）与 -cli 行 JSON 模式（自动化）
internal/
  tree/                  组件层级存储：稳定 ID、父子关系版本、移动与快照重建
  load/                  可暂停懒加载：挂起/放行、按关系版本判定过期回复
  selection/             显式意图存储（include/exclude）、祖先链继承规则、JSON 持久化
  evaluate/              四态求值（checked/unchecked/partial/unknown）与导出文档
  service/               与传输无关的应用服务，HTTP 与 CLI 共用
  httpapi/               HTTP Handler（含 httptest 测试）
  webassets/web/         浏览器端原生 ES 模块（无任何现成树/列表组件）
test/
  checks.mjs             官方检查入口使用的三组检查（normal/counterexample/recovery）
  lib/cli.mjs            子进程驱动真实 Go 二进制
  lib/ui-harness.mjs     无头驱动真实前端控制器（mock fetch → 真实 Go 进程）
  dom-stub.mjs           无第三方依赖的最小 DOM 桩
task_support/            材料完整性与检查入口（任务提供，未修改）
```

## 启动命令

前置：Go 1.26+、Node 20+（仅检查脚本需要）。无外部服务、无第三方依赖。

```bash
# 1. 运行全部 Go 单元测试
go test ./...

# 2. 构建并启动浏览器应用（前端通过 go:embed 内嵌，单二进制）
go build -o bin/treeserver ./cmd/treeserver
./bin/treeserver                 # 默认监听 http://127.0.0.1:8080/
./bin/treeserver -addr 127.0.0.1:9090

# 3. 自动化检查（会自行构建二进制，无需先手动 build）
node task_support/check-inputs.mjs   # 材料完整性
node task_support/run-checks.mjs     # normal / counterexample / recovery 三组真实断言
```

> CLI 模式（每行一个 JSON 请求、每行一个 JSON 回复，与 HTTP 共用同一个
> `service.Service`）：`./bin/treeserver -cli`，请求格式见下文“API”。

## 浏览器操作说明（真实演示步骤）

打开 `http://127.0.0.1:8080/`，界面是一棵虚拟化组件树（`App` 下有
HomePage / SettingsPage / SharedKit 等组件，深层组件初始未加载）。

1. **懒加载与四态**
   - 点击组件前的 `▸` 展开。先勾选 **HomePage**：由于其子组件尚未加载，
     复选框显示紫色斜纹的 **未知范围（unknown）**，而不是全选。
   - 点工具栏 **⏸ 暂停加载**，再展开任意未加载组件：树中出现
     “⏳ 子节点回复已暂停挂起（关系版本 vN）”占位行，状态保持未知。
   - 点 **▶ 放行挂起回复**：子组件到达并继承祖先的选中意图，HomePage
     变为绿色 **全选（checked）**。
2. **部分选（明确排除挖洞）**
   - 展开 SettingsPage 并勾选它，再点其中某个子组件（如 DarkToggle）的
     复选框取消：该组件为**未选（unchecked）**，SettingsPage 变为黄色
     **部分选（partial）**。未表态的子孙继续继承 include。
3. **鼠标 / 键盘扩选**
   - 鼠标：先点一行作为锚点，**Shift+点击**另一行，区间统一施加意图。
   - 键盘：点树区域聚焦后，`↑/↓` 移动焦点、`Shift+↓/↑` 范围扩选、
     `→/←` 展开折叠、`空格` 切换选中、`Enter` 清除显式意图恢复继承、
     `Home/End` 跳到首尾。虚拟化只渲染视口内行，焦点行会自动滚入视口。
4. **移动与继承**
   - 在右侧“移动组件”选择节点（如 NavBar）和新父组件（如 SharedKit），
     点 **移动**。节点 ID 不变、自身显式意图保留，有效意图改按新祖先链
     求值；展开位置与滚动位置保留。
5. **过期回复不重挂（恢复语义）**
   - 暂停加载 → 展开 HomePage 挂起回复 → 把 NavBar 移到 SharedKit →
     放行。旧回复因父节点关系版本变化被标记 `stale` 并整体丢弃，
     NavBar 不会被挂回 HomePage；界面日志会打印丢弃原因，随后的新鲜
     回复只含当前真实子孙。
6. **导出与重新打开**
   - 点 **⤓ 导出选择**：输出显式意图、已知包含/排除成员、未加载范围
     `unloadedScopes` 与已知节点快照；`enumeratedUnknown` 恒为 `false`，
     不声称枚举了任何未加载子孙。
   - 点 **🔁 模拟重新打开**（或刷新页面）：层级（含移动结果）与意图按
     文档恢复，展开节点仍按原意图计算；未展开的选中节点依旧是未知范围。

## 关键语义如何落地

- **稳定 ID 与关系版本**：`tree.Store` 以节点 ID 为主键，移动只改父边；
  每个父节点维护单调版本，子集合任何变化都递增（`internal/tree/store.go`）。
- **意图继承**：只持久化显式 include/exclude（键为稳定 ID），有效意图沿
  祖先链取最近显式记录；因此移动后自动继承新祖先，自身显式记录仍保留。
- **四态**：`evaluate` 汇总已知子树证据——选中与未选并存为 partial；
  选中意图下存在未加载子孙为 unknown，**unknown 永不折算成 checked**；
  未加载父节点不向客户端揭示任何成员。
- **版本守卫**：加载回复携带请求时的 `parentVer` 与当前 `currentVer`，
  不一致即 `stale`；前端 `isFreshReply` 再做一次同构校验后才挂载。
- **导出边界**：仅遍历已加载父节点枚举已知成员，未加载子树只登记范围；
  带显式意图但当前不可达的节点（如刚移入未展开父组件）也会兜底保留。
- **虚拟化**：`virtual-list.mjs` 用上下占位元素撑起滚动高度，容器内只
  保留视口附近的行；数据刷新时复用行节点并保持 `scrollTop`。

## API（HTTP `POST /api` / CLI 同构）

| op                | 关键字段                         | 作用 |
|-------------------|----------------------------------|------|
| `seed-demo`       | —                                | 装入演示组件层级 |
| `tree`            | `parentId`                       | 取已加载父节点的直接子视图 |
| `load`            | `parentId`                       | 懒加载（暂停时返回 `pending:true`） |
| `pause`/`resume`  | —                                | 暂停/放行挂起回复 |
| `intent`          | `nodeId`, `intent`               | 设置 include/exclude/unspecified |
| `move`            | `nodeId`, `newParentId`          | 移动（新旧父版本都递增） |
| `add-node`        | `nodeId`, `parentId`, `name`     | 新增“未来子孙” |
| `export`          | —                                | 导出意图 + 已知成员 + 未知范围 |
| `restore-snapshot`| `intents`, `nodes`               | 重新打开：恢复层级边界与意图 |
| `view`            | `nodeId`                         | 单节点四态视图 |
