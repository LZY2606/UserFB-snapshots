# 离线发布包：快照、取消边界与崩溃恢复

小型浏览器编辑页 + Go 导出服务。文档由多篇相互引用的文本和本地附件构成；
每次导出都生成一个标准的 ZIP，内部包含 `manifest.json`、`pages/*.txt`
和 `attachments/*`。没有网络抓取，也没有第三方转换。

## 启动

```sh
go run ./cmd/server            # 默认 127.0.0.1:随机端口，数据目录在临时目录
# 或固定端口和数据目录：
go run ./cmd/server -addr 127.0.0.1:8787 -data ./data
```

用 `go run ./cmd/server -addr 127.0.0.1:0 -port-file /tmp/addr` 可让服务把
实际监听地址写入文件。启动日志会打印 `LISTENING ... data=...`。

> 受限沙箱可能禁止监听端口或 Unix socket（本会话的沙箱两种都拒绝，报
> `bind: operation not permitted`）。服务同时支持 `-socket /tmp/export.sock`
> （Unix socket）；自动化检查不依赖任何监听端口，见下文。

## 浏览器操作

打开服务打印的地址（如 `http://127.0.0.1:8787/`）：

1. 左侧新建或选择一个文档。
2. 中间编辑篇目标题、正文、引用篇目（`refs`，逗号分隔的篇目 id）和
   引用附件（`attachments`，逗号分隔的附件 id）；也可以上传/删除本地附件。
   每次保存都会产生新的 `revision`。
3. 在“导出”卡片里选择任务名称、勾选一个或多个暂停检查点，点击
   **提交导出**。提交的瞬间服务在文档锁内复制当前 revision 的正文和附件
   到该任务专属的快照目录。
4. 右侧任务卡片显示收集/打包/发布三个阶段的真实状态（每 600ms 轮询）。
   刷新页面会重新拉取任务列表并接回同一个任务 id 和下载地址。
5. 暂停的任务显示“继续”；在前两阶段或改名之前点“取消”会清掉临时产物。
   已完成任务显示“下载 ZIP”，即使再点“取消”也只返回已完成，不会删文件。

手动暂停演示（不依赖真实耗时）：

- 勾选 **收集完成后暂停**（`after-collect`）：收集阶段结束后任务停在
  `paused`，此时可继续或取消。
- 勾选 **打包完成后暂停**（`after-pack`）：临时 ZIP 已写入私有 staging 目录，
  发布尚未发生，此时取消不会有可下载文件，只有取消成功和清理。
- 勾选 **原子改名之前暂停**（`before-rename`）：临时 ZIP 已完整生成并校验，
  正处于提交点前。此时取消 → `canceled`；点击继续 → 原子改名 →
  `completed`，下载立即可用。用这个暂停点可以稳定地复现“取消 vs 提交”的
  竞态，而不用靠 sleep 碰运气。

暂停由任务创建时选定的检查点决定；服务在检查点处阻塞，只有“继续”或
“取消”会推进它。

## 行为约定

- **快照固定**：创建任务时在文档锁内复制该 revision 的所有篇目正文与附件
  字节。之后编辑、重命名、删除篇目/附件甚至删除整个文档，都不会改变该任务
  的导出内容。
- **三阶段**：collect（校验快照副本）→ pack（写临时 ZIP 并计算摘要）→
  publish（校验临时 ZIP 字节摘要后 `os.Rename` 到 `data/downloads/<id>.zip`）。
- **取消边界**：`cancel` 在提交点（rename）之前生效：任务进入 `canceled`，
  staging ZIP、快照目录和 exporting 目录全部删除，`downloads/` 保持不存在。
  提交点之后 cancel 是无操作，直接返回 `completed` + 可下载。
  cancel 与 rename 都在同一个状态锁下判定，因此不会两边都说自己成功。
- **独立身份**：任务 id 由时间戳 + 原子递增序号 + 目录内唯一性检查生成；
  即使两个任务同名，它们的 id、`downloadUrl` 和最终文件名都不同。
  每个任务只写自己的 `downloads/<taskID>.zip`，较晚完成的旧任务不会覆盖
  较新任务的文件。
- **发布前校验**：staging 中临时 ZIP 的 SHA-256、大小和中央目录在 rename
  之前重新校验；即便 staging 被外部破坏，也只会让任务失败，不会出现
  “已完成但下载内容损坏”。
- **刷新与重启**：任务元数据以原子写持久化；页面轮询即可接回。服务启动时
  遍历任务记录：
  - 已存在且可读的 `downloads/<id>.zip` = 已跨过提交点 → 恢复为
    `completed`（即使记录还没来得及更新，比如 rename 之后进程崩溃）；
  - 未提交任务 → `interrupted`，清理其快照和 staging，不提供下载；
  - 已发布包保持原样，仍可下载。
- **完整性**：下载 URL 只服务 `downloads/` 下的文件；路径参数只接受
  `[A-Za-z0-9-]`，不会出现目录穿越。ZIP 内页名和附件名都做了安全化与
  重名消歧，重复附件名会生成唯一归档路径。

## 数据目录布局

```
data/
  documents/<docID>.json          文档 revision 记录
  attachments/<attID>             原始附件字节（编辑态）
  tasks/<taskID>.json             任务状态机与阶段状态
  snapshots/<taskID>/             该任务的冻结副本（未提交时清理）
  exporting/<taskID>/             打包用私有目录（未提交时清理）
  staging/<taskID>-*.zip.tmp      未发布的临时 ZIP（未提交时清理）
  downloads/<taskID>.zip          唯一提交点：已发布包
```

## 测试

```sh
node task_support/check-inputs.mjs   # 输入材料完整性
node task_support/run-checks.mjs     # 实现检查（normal / counterexample / recovery）
go test ./...                        # Go 单元 + HTTP 集成测试（含 -race 建议）
go run ./cmd/checkpage               # 检查嵌入页面/脚本装配
```

`test/checks.mjs` 导出 `checks` 数组，三组都调用真实实现。checks 在被加载
时自行用 `go build` 编译 `cmd/driver`（复用真实 HTTP handler，不依赖监听
端口），再通过行分隔 JSON 驱动它执行提交、编辑、暂停、取消、重启恢复、
下载 ZIP 并解析内容；也可用 `DRIVER_BIN` 指向已编译的 driver。每组内的
浏览器操作步骤写在注释中，并在上面的“浏览器操作”里给出。

`cmd/driver` 只是测试适配层：所有请求都走 `Server.Handler()`（与
`cmd/server` 相同的路由和状态机），`restart` 用同一数据目录创建新的
`Server`，因此恢复逻辑与真实重启一致。
