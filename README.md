# 组件树编辑台 —— 节点身份稳定的实例覆写（Java + 原生 JS）

一个从零实现的小型组件树编辑应用：Java 本地服务（仅 JDK 标准库，零第三方依赖）
存储**主组件**与**实例**，前端用原生 JavaScript 展示结构树与普通 HTML 控件预览。

核心问题：按钮主组件会生成很多实例，设计师改版主组件后，实例上专门改过的
**文案 / 颜色**不能丢。本应用把「节点身份（稳定 `id`）」与「显示名称（可变 `name`）」
分开，实例的覆写只按节点身份记录，因此：

- 主组件**改名**：实例树的显示名称实时跟随；
- 主组件**挪动节点 / 重排**：树顺序跟随，覆写跟着原节点 `id` 走，**不会按树路径错贴到邻居**；
- 主组件**新增属性**：未覆写的新属性以「继承」态出现；
- 主节点被**删除**：实例有效树中暂时移走该节点，但该节点的覆写作为**孤立覆写**保留；
  顶栏「撤销」恢复带同一 `id` 的节点后，原覆写自动重新挂回；
- 实例**脱离为普通组件**：把当时的完整有效结果（继承值 + 覆写值）深拷贝物化，
  此后主组件再怎么改都不影响它；
- 界面用三种徽章区分 **继承值 / 覆写值 / 孤立覆写**；
- 所有修改自动原子写入 `data/store.json`，重启服务 / 重开浏览器数据仍在。

> 无绘图库：预览就是递归渲染的普通 `<button>` / `<span>` / `<div>` / `<input>` /
> 图标文本控件，点击预览元素可选中对应树节点。

## 环境要求

- JDK 17+（开发与验收使用 OpenJDK 21；`javac` / `java` 在 PATH 中）
- Node.js 18+（仅用于运行 `test/checks.mjs` 验收检查；应用本身不需要 Node）
- macOS / Linux / Windows 均可；服务默认只监听 `127.0.0.1:8080`

## 启动命令

```bash
# 在仓库根目录
./run.sh
# 或自定义端口 / 数据目录
PORT=9090 DATA_DIR=/path/to/data ./run.sh
```

`run.sh` 会先用 `javac -encoding UTF-8` 编译 `server/src/app/*.java` 到 `build/classes`，
然后启动 `app.Server`。看到下面输出即成功：

```
SERVER_READY port=8080
APP_URL=http://127.0.0.1:8080/
```

浏览器打开 <http://127.0.0.1:8080/> 即可。首次启动若 `data/store.json` 不存在，
会写入内置演示数据：主组件「主按钮（Button）」「信息卡片（Card）」和三个实例
（含一个故意保留 `btn-badge` 孤立覆写的「旧版 · 含孤立覆写」实例）。

不使用 `run.sh` 的等价手动命令：

```bash
mkdir -p build/classes
find server/src -name '*.java' > build/sources.txt
javac -encoding UTF-8 -d build/classes @build/sources.txt
java -Dfile.encoding=UTF-8 -cp build/classes app.Server 8080 data web
# 参数依次为：端口（0 = 随机端口）、数据目录、前端静态目录
```

## 浏览器操作演示步骤（对应 materials/cases.json 三组场景）

打开页面后默认进入演示实例「首页 · 立即购买按钮」，并选中「按钮文案」节点，
右侧检查器可直接看到 `text=立即购买` 是橙色「● 覆写」徽章，并显示主组件继承值
`确认提交`；`background` 等属性同样标注覆写。

### 场景一 normal：重排后覆写仍属于原节点（专用文案不串到邻居）

1. 左侧「主组件」点击 **主按钮（Button）**，进入主组件编辑视图。
2. 在树中选中 **按钮文案（id=`btn-label`）**，右侧把「显示名称」改成「按钮文字」
   （只改 `name`，`id` 不变）——可切回任意实例看到树里的名字已跟随。
3. 选中 **勾选图标（`btn-check`）**，用树上方工具条的「↑ 上移 / ↓ 下移 /
   ⇤ 升级 / ⇥ 降级」或悬停行尾「＋」调整结构；也可以选中「按钮文案」后点
   「↓ 下移」，让两个子节点顺序互换。
4. 切回实例「首页 · 立即购买按钮」：树顺序与主组件一致；带橙色「覆写」标记的
   仍是 `btn-label`（文案「立即购买」）和 `btn-check`（图标颜色），
   没有跑到相邻节点上。
5. 在主组件选中某节点，在属性区「新属性 key」输入 `radius`、值 `12`，点「＋」；
   回到实例选中同一节点，检查器出现蓝色「继承」徽章的 `radius=12`。

等价抽象用例：主节点 `a`、`b`，覆写 `a.text="专用"`，重排为 `[b,a]`，
结果 `a.text` 仍为「专用」、`b` 不受影响（自动化断言见 `test/checks.mjs` 的
`normal` 组，共 14 条断言，含重启持久化）。

### 场景二 counterexample：删除主节点 → 孤立覆写保留 → 撤销删除恢复颜色

1. 打开主组件「主按钮」，选中 **勾选图标（`btn-check`）**（它在实例
   「首页 · 立即购买按钮」上有 `color=#fde68a` 的覆写）。
2. 点工具条「🗑 删除节点」，按钮变为「确认删除？」时再点一次确认。
3. 打开实例「首页 · 立即购买按钮」：树里 `btn-check` 已消失，树面板顶部出现
   琥珀色横幅；右侧检查器底部出现红色 **⚠ 孤立覆写** 卡片，列出
   `节点身份 btn-check` 及其 `color` 覆写（可逐条「✕」丢弃或「丢弃全部」）。
   左侧实例列表也会出现「孤立 1」标签。
   （内置实例「旧版 · 含孤立覆写」的 `btn-badge` 是同一状态的现成样例。）
4. 点击顶栏 **↶ 撤销**（或在非输入框焦点下按 `Ctrl/Cmd+Z`）：删除前的完整
   文档快照恢复，`btn-check` 以**同一个 id** 回到原位置；实例里该节点重新出现，
   `color` 覆写自动重新挂回，徽章恢复为「覆写」，孤立区清空。

等价抽象用例：`override:a.color=red` → `delete-master:a` →
`undo-master-delete:a`，恢复后 `a.color` 仍为 `red`（`counterexample` 组，
15 条断言）。

### 场景三 recovery：脱离物化后，主版更新不再影响它

1. 打开任意实例（如「列表 · 删除按钮」），在右侧检查器顶部点
   **⤓ 脱离为普通组件（物化当前结果）**，按钮进入确认态后再点一次。
2. 应用自动跳转到新生成的普通组件（左侧「主组件」区出现带绿色「已脱离」标签的
   文档，id 形如 `cmp-det-xxxx`）；它的树与属性是脱离瞬间「继承值 + 覆写值」
   的完整快照。
3. 回到主组件「主按钮」，修改对应节点的文案 / 颜色（例如把 `btn-label.text`
   改成「主版新文案」）。
4. 重新打开那个「已脱离」组件：预览与检查器仍是脱离时的物化内容，不随主版变化。

等价抽象用例：`detach:i` 后 `change-master:a.text`，`i` 的物化内容不变
（`recovery` 组，12 条断言）。

### 保存重开

- 每次修改都立即落盘到 `data/store.json`（先写 `.tmp` 再原子替换），顶栏右侧
  显示「已保存到 data/store.json · 时间」；也可点「💾 保存」手动触发。
- 停止服务（Ctrl+C）后重新 `./run.sh`，或在浏览器刷新 / 重开
  `http://127.0.0.1:8080/`：组件、实例、覆写、孤立覆写、脱离组件全部恢复。
- 顶栏「重置演示」（二次确认）可恢复内置种子数据；该操作本身也进撤销栈，
  可点「撤销」找回。

## 自动化检查（验收入口）

```bash
node task_support/check-inputs.mjs   # 材料完整性（INPUT_MATERIALS_OK）
node task_support/run-checks.mjs     # 编译真实 Java 实现并运行 test/checks.mjs
```

`test/checks.mjs` 导出 `checks` 数组，恰有 `normal` / `counterexample` /
`recovery` 三组，每组通过 `c.equal`（deepStrictEqual）与 `c.ok` 对**真实运行的
Java 实现**发 HTTP 请求断言，并包含：

- 用与 `materials/cases.json` 相同的抽象身份 `a` / `b` / 实例 `i` 复现三个场景；
- `normal` 组还会停止进程、用同一数据目录重启，验证 `store.json` 保存重开；
- HTTP 模式下校验首页 / `app.js` / `styles.css` 由 Java 服务正确提供；
- 检查启动时自动 `javac` 编译全部 Java 源码并 `node --check web/app.js`。

传输方式：默认 `auto` —— 优先启动 `app.Server`（随机端口，解析
`SERVER_READY port=<n>`）；若运行环境禁止绑定本地端口（EPERM / BindException），
自动回退到 `app.Cli` 的 stdin/stdout JSON 行桥。两者调用同一个
`app.App.handle(method, path, body)` 路由与领域逻辑、同一份 `Store` 持久化，
因此回退不降低「调用真实实现」的覆盖。可用 `CHECK_TRANSPORT=http|cli` 强制。

本机沙箱内无法绑定端口时，可这样验证 CLI 全链路：

```bash
CHECK_TRANSPORT=cli node task_support/run-checks.mjs
# 期望输出 CHECK_RECEIPT:[{...normal...},{...counterexample...},{...recovery...}]
# 与 APPLICATION_CHECKS_OK
```

## HTTP API 一览（请求 / 响应均为 JSON）

| 方法 | 路径 | 说明 |
| --- | --- | --- |
| GET | `/api/health` | 健康检查 |
| GET | `/api/state` | 全量文档 `{components, instances, undoDepth}` |
| POST | `/api/save` | 立即落盘 |
| POST | `/api/reset` | 重置为演示数据（可撤销） |
| POST | `/api/undo` | 撤销最近一次修改（恢复修改前整份快照） |
| POST | `/api/components` | 新建组件，body 可带 `id/name/rootId/rootName/rootKind` |
| GET/PATCH | `/api/components/{cid}` | 读取 / 改名组件 |
| POST | `/api/components/{cid}/nodes` | 新增节点 `{id?, parentId?, kind, name, props?}` |
| PATCH/DELETE | `/api/components/{cid}/nodes/{nid}` | 改显示名 / 类型；删除子树（保留实例覆写） |
| PUT | `/api/components/{cid}/nodes/{nid}/props` | 设置主组件属性 `{key, value}`（upsert） |
| DELETE | `/api/components/{cid}/nodes/{nid}/props/{key}` | 删除主组件属性 |
| POST | `/api/components/{cid}/nodes/{nid}/move` | 移动 `{parentId, index}`（index 为摘除后插入位） |
| POST | `/api/instances` | 新建实例 `{id?, masterId, name?}` |
| GET | `/api/instances/{iid}` | 读取实例 |
| PATCH | `/api/instances/{iid}` | 改实例显示名 |
| GET | `/api/instances/{iid}/resolved` | 按 id 合并的有效树 + 每属性来源 + `orphans` |
| POST | `/api/instances/{iid}/overrides` | 写一条覆写 `{nodeId, key, value}` |
| DELETE | `/api/instances/{iid}/overrides/{nodeId}/{key}` | 清除单条覆写（恢复继承） |
| DELETE | `/api/instances/{iid}/overrides/{nodeId}` | 清除某节点全部覆写（丢弃孤立覆写） |
| POST | `/api/instances/{iid}/reset` | 清空实例全部覆写 |
| POST | `/api/instances/{iid}/detach` | 物化为普通组件，返回 `{component}` |

静态资源：`GET /`、`/app.js`、`/styles.css` 等由 `web/` 目录提供（带路径穿越防护）。

## 代码结构

```
repo/
├── run.sh                     # 编译 + 启动（验收/演示入口）
├── test/checks.mjs            # normal/counterexample/recovery 真实实现检查
├── task_support/              # 任务自带的材料与检查运行器（勿改）
├── materials/cases.json       # 三组抽象交互样例（本应用逐一等价实现）
├── server/src/app/
│   ├── Json.java              # 零依赖 JSON 解析 / 序列化（含 pretty）
│   ├── ApiException.java      # 带状态码的业务错误
│   ├── Seed.java              # 内置演示数据（含一条孤立覆写样例）
│   ├── Store.java             # 文档状态、原子持久化、撤销快照栈、树查询/移动/子树
│   ├── App.java               # 传输无关路由 + 全部用例 + id 键控解析 + 脱离物化
│   ├── Server.java            # com.sun.net.httpserver HTTP 适配器 + 静态文件
│   └── Cli.java               # stdin/stdout JSON 行桥（无端口，供检查/脚本复用）
├── web/
│   ├── index.html             # 三栏骨架
│   ├── styles.css             # 全部样式（继承/覆写/孤立徽章配色）
│   └── app.js                 # 原生 JS：状态、解析、树、预览、检查器、交互
└── data/store.json            # 首次运行生成的演示数据（可删除后重新种子）
```

## 关键设计决策

1. **身份与名称分离**：节点 `{id, name, kind, props, children}`，`id` 由服务端生成或
   由调用方指定（检查用 `a`/`b`），改名 / 移动 / 换类型都不动 `id`；`name` 只是
   树面板里的显示标签。
2. **覆写按 id 键控**：`instance.overrides[nodeId][propKey] = value`，只存差异。
   解析 = 遍历主组件当前节点，先铺主组件 props 并标记 `inherited`，再用同 id 的
   override 覆盖并标记 `override`。树顺序直接取主组件 `children`。
3. **孤立覆写与撤销**：删除节点只动主组件树，不碰任何实例的 overrides；解析时
   主树缺失的 nodeId 归入 `orphans`。每次修改前把整份文档 JSON 压入内存撤销栈
   （上限 100），撤销即恢复快照——被删节点连同原 id 一起回来，覆写自然重新挂载。
4. **脱离即物化**：`detach` 用解析出的有效 props 深拷贝出新组件（保留节点 id 作为
   树内身份，但新组件不再持有 `masterId`），并移除实例记录；此后两条文档线独立。
5. **持久化与并发**：每次成功修改后原子替换 `data/store.json`；`Store` 的修改/读取
   加锁，HTTP 线程池下状态一致；撤销栈为进程内内存（重开后从磁盘加载最新文档，
   撤销历史重置，符合本地单用户工具预期）。
