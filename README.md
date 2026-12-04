# 组件实例覆写在主组件改版后的迁移

实现语言：Java + 原生 JavaScript。不使用任何第三方依赖（Java 端只用 JDK 自带的
`com.sun.net.httpserver` 和自研小型 JSON 编解码；前端无框架、无绘图库，预览只使用
普通 HTML 控件），不接在线服务或账号。

## 1. 它解决什么问题

原型工具里一个按钮主组件会派生很多实例。设计师改版主组件（改名、挪动节点、增删
属性、删除节点）时，实例上专门改过的文案和颜色不能丢，也不能因为节点位置变化而
错贴到邻居节点上。核心做法：

- **节点身份（稳定 id）与显示名称（`name` 属性）分开**。实例覆写以
  `"节点id.属性名"` 为键，跟身份走，与树路径和名称无关。
- **实例只记录改过的属性**（稀疏 overrides map），其余值全部从主组件实时继承。
- **主节点删除**时子树进回收站，实例渲染树暂时移走该节点，但覆写原样保留为
  **孤立覆写**；**撤销删除**后节点带着原 id 回到原位，覆写自动重新绑定。
- **脱离（detach）**时把当前解析出的完整树**物化**为普通组件（`masterId=null`），
  此后主组件如何修改都不再影响它。
- 界面用三种徽标区分 **继承值 / 覆写值 / 孤立覆写**；所有变更即时写入 JSON 数据
  文件，保存重开可完整恢复（包括回收站和孤立覆写）。

## 2. 目录结构

```
server/src/main/java/com/example/ct/
  Json.java          零依赖 JSON 解析/序列化
  Models.java        Node / Component / Instance / TrashEntry / AppState
  Store.java         JSON 文件持久化（原子写：先写 .tmp 再 move）
  AppService.java    全部业务规则：覆写解析、回收站、撤销、脱离物化、视图模型
  WebServer.java     JDK httpserver，/api/* JSON 接口 + 静态前端
  Main.java          服务入口
  CheckHarness.java  离线入口：stdin/stdout JSON 协议，复用同一个 AppService
web/
  index.html  app.js  styles.css   原生 JS 三栏界面与 HTML 控件预览
test/checks.mjs                        normal / counterexample / recovery 三组检查
build.sh / run.sh                      编译与启动脚本
```

HTTP 层和离线检查层调用的是同一个 `AppService`，没有两套逻辑。

## 3. 启动命令（需要 JDK 17+，开发环境为 JDK 21）

```bash
./build.sh                 # 编译到 build/classes（也会被 run.sh 自动触发）
./run.sh                   # 启动 http://127.0.0.1:8080
# 可选环境变量：PORT=9000 DATA_FILE=/tmp/my-state.json ./run.sh
```

浏览器打开 <http://127.0.0.1:8080>。首次启动若数据文件为空，会写入一份演示数据
（主组件 `ButtonCard`，含两个实例，其中实例-1 已覆写按钮文案与颜色）。

> 本任务所在的执行沙箱禁止本地端口绑定（`java.net.SocketException: Operation not
> permitted`），所以沙箱内无法实际监听端口；代码已在沙箱内完成编译、领域逻辑与
> 持久化验证。在普通机器上 `./run.sh` 即可正常启动。

## 4. 浏览器操作说明与演示步骤

界面分三栏：左=主版组件树与回收站，中=属性编辑，右=实例预览与孤立覆写。

### 场景 A（normal）：覆写跟着节点身份走，重排不串位

1. 顶部「实例」选择 **实例-1**，左树点选节点 `#b`，中间把 `text` 改成 `专用`，
   点「覆写」；右栏预览中 `#b` 的 `text` 出现橙色 **覆写值** 徽标。
2. 在左树 `#b` 所在行点 **↑/↓** 调换 `#b` 与 `#c` 的兄弟顺序（对应材料里的
   `reorder: [b, a]`）。
3. 观察右栏：`专用` 仍然挂在 `#b` 上，`#c` 仍是灰色 **继承值**——覆写没有按树
   路径错贴到邻居。
4. 点左树「改名」修改 `#b` 的显示名称，id `#b` 不变，预览里覆写依旧生效；
   在中间给主节点「增加属性」（如 `size=large`），实例上立即以继承值出现。

### 场景 B（counterexample）：删除→孤立覆写→撤销恢复

1. 仍选中实例-1，在左树删除节点 `#b`（确认对话框提示覆写会保留）。
2. 右栏预览里 `#b` 子树消失；右下「孤立覆写」面板出现红色
   `#b text=专用 …`（对应材料 `override:a.color=red → delete master:a`）。
   可在此直接「丢弃该孤立覆写」，或什么都不做。
3. 左下「回收站」出现 `#b`，点 **撤销删除**。
4. `#b` 带着原 id 回到原位置，孤立覆写面板清空，预览中 `#b` 重新显示覆写值
   （对应材料 `undo-master-delete:a` 后颜色仍为 red）。

### 场景 C（recovery）：脱离后物化，主版更新不再传导

1. 选中实例-1，点右栏 **脱离为普通组件（物化）**。
2. 实例从下拉框消失，左侧组件下拉出现新的普通组件，顶部出现绿色提示：内容已
   物化、主版更新不再影响它。
3. 切回主组件 `ButtonCard`，修改 `#b` 的文案/颜色；再切回脱离组件，物化快照
   内容保持脱离那一刻的完整结果，完全不变（对应材料
   `detach:i → change-master:a.text` 后 i 不再变化）。

### 保存重开

任何变更都会即时落盘到 `data/app-state.json`；也可点顶部「保存」。停止服务后重新
`./run.sh`，组件树、实例覆写、回收站与孤立覆写全部恢复。

## 5. HTTP 接口（均为 POST JSON，路径前缀 `/api/`）

| 路径 | 关键字段 | 说明 |
| --- | --- | --- |
| `view` | （空 body） | 全量视图：组件树、实例解析结果（含来源标记）、回收站 |
| `master/create` | name | 新建主组件 |
| `node/create` | componentId, parentId, type | 新建子节点（自动分配稳定 id） |
| `node/rename` | componentId, nodeId, name | 改显示名，id 不变 |
| `node/set-prop` / `node/remove-prop` | componentId, nodeId, prop[, value] | 主版属性增改/删除 |
| `node/delete` / `node/undo-delete` | componentId, nodeId | 进回收站 / 撤销 |
| `node/reorder` | componentId, parentId, orderedIds | 按 id 重排兄弟 |
| `node/move` | componentId, nodeId, targetParentId, index | 跨父移动 |
| `instance/create` | masterId, name | 新建实例（无任何覆写） |
| `instance/set-override` | instanceId, nodeId, prop, value | 写入/更新覆写 |
| `instance/reset-override` | instanceId, nodeId, prop | 删除覆写，恢复继承 |
| `instance/detach` | instanceId, name | 物化脱离为普通组件 |
| `instance/delete` | instanceId | 删除实例 |
| `state/save` | | 显式落盘 |

## 6. 检查

```bash
node task_support/check-inputs.mjs   # 输入材料完整性（随任务提供）
node task_support/run-checks.mjs     # 应用检查：test/checks.mjs 三组真实断言
```

`test/checks.mjs` 导出 `checks` 数组（`normal` / `counterexample` /
`recovery`），每组通过 `CheckHarness` 在独立 JVM 中驱动真实 `AppService`：

- **normal**：重排后覆写仍属于原节点 id、邻居保持继承；改名不影响绑定；主版新增
  属性被实例继承；并断言前端无外链绘图库、预览使用普通 HTML 控件。
- **counterexample**：删除后节点移出渲染树且覆写成为孤立覆写；**跨 JVM 重开**
  数据文件后孤立覆写仍在；撤销删除后覆写自动恢复为覆写值。
- **recovery**：脱离产物为 `masterId=null` 的普通组件且原实例被移除；之后修改主
  版文案与颜色，物化快照均不变化。

> 为什么检查不走 HTTP：当前沙箱禁止本地端口绑定。`CheckHarness` 与 Web 服务共用
> 同一套业务类，只是入口不同，因此断言覆盖的是真实实现而非模拟。
