# 应用扩展热替换的资源交接

本地应用的计算扩展运行在 **Node.js Worker Threads** 宿主中，可在**不重启文档窗口**的情况下热升级。
浏览器控制台显示扩展版本、活动调用与三类受控资源（定时器、事件订阅、文档命令，每项都带扩展代次）。
扩展样例仅实现**整数变换**，包与源码全部在本地 `extensions/`，没有插件商店、不接任何在线服务，只使用 Node 与浏览器标准能力。

## 目录结构

```
server/
  protocol.mjs        宿主 <-> worker 消息类型约定
  host.mjs            宿主核心：代次守卫、资源台账、调用管理、热替换状态机
  http-app.mjs        本机 HTTP 表现层（node:http / node:fs，JSON API + 静态页面）
  main.mjs            启动入口（npm start）
extensions/
  worker-bootstrap.mjs  worker 沙箱引导：向扩展暴露三个带代次的受控资源接口
  v1/index.mjs          扩展 v1：n -> n+1
  v2/index.mjs          扩展 v2：n -> 2n+1，迁移 v1 状态（可手动触发失败）
  v3/index.mjs          扩展 v3：n -> 3n-1，迁移 v1/v2 状态
public/
  index.html / app.js  浏览器控制台（原生 DOM + fetch，无框架）
test/
  checks.mjs           normal / counterexample / recovery 三组真实实现检查
  http-smoke.mjs       不绑定端口的 HTTP 路由冒烟测试
```

## 启动

```bash
node server/main.mjs        # 或 npm start，默认 http://127.0.0.1:8080
PORT=9000 node server/main.mjs
```

然后浏览器打开 `http://127.0.0.1:8080`。页面每 700ms 轮询一次宿主快照，升级过程中无需刷新（文档窗口不重启）。

## 热替换协议（host.mjs 中的状态机）

1. **暂停接单**：`paused=true`，新调用直接被拒（错误码 `paused`），进行中的旧调用不受影响。
2. **排空旧调用**：等待活动调用全部完成；每个调用只按 `callId` 结算一次。等待可**超时**或由界面**取消**，两种情况都只结束升级流程，**绝不 terminate 仍在服务的旧 worker / 旧调用**。
3. **导出状态**：旧扩展 `exportState()` 序列化自身状态。
4. **启动候选**：新 worker 以 `generation+1` 启动；它申请的命令只进入**暂存区**，对外不可见，也不覆盖活动命令。
5. **候选迁移**：新扩展 `migrate(oldState, fromVersion)`。失败则销毁候选、旧版恢复接单，**旧资源原封不动、不存在半激活实例**。
6. **一次性交接**（同步关键区，无中间 await）：清除旧代次全部定时器/订阅/命令 → 发布候选暂存命令 → 切换活动槽位与代次 → 收口旧 worker。

**代次守卫**：所有资源请求统一走 `requestResource(generation, kind, payload)`，只有 `active/candidate` 槽位的代次被接受；旧代次的迟到回调（包括 worker 迟到消息路径）注册命令一律返回 `stale-generation`。旧定时器的迟到 tick 走同一守卫，返回 `ignored-stale` 并丢弃，旧回调无法借此复活任何资源。

## 浏览器操作说明与演示场景

页面四个面板：**调用**、**热替换**、**受控资源**、**Worker 槽位**，底部是宿主日志。

1. **正常调用**：输入整数 n → “同步调用并等待”，观察输出与完成代次；资源面板可看到每个资源标注的代次。
2. **连续升级两次**：热替换面板选 v2 → “开始升级”，活动代次 1→2，资源全部变为代次 2；再选 v3 升级，代次 2→3。分别调用确认变换从 n+1 变为 2n+1、3n-1。
3. **迁移失败恢复**：勾选“触发迁移失败”后开始升级。结果提示 `migration-failed`，活动版本/代次不变，旧资源（定时器、订阅、命令）逐条保留，槽位面板没有候选残留，旧版仍可正常调用。
4. **超时/取消不杀旧调用**：先点“发起活动调用（阻塞）”制造一个活动调用，再开始升级（状态变为暂停、等待排空）；点“取消升级”，界面显示旧调用仍在活动列表中，宿主恢复接单；点该调用行内的“手动释放”，它自然完成并返回真实结果。也可把排空超时调小（如 200ms）观察超时自动取消、旧调用同样存活。
5. **旧定时器迟到**：完成至少一次升级后点“模拟旧定时器迟到”，裁决显示 `ignored-stale`，活动代次的定时器投递数不增加。
6. 辅助按钮：“派发 document:saved 事件”验证事件按代次投递；“调用命令 extension.ping”验证已发布命令随代次交接（返回当前版本号）。

## 测试

```bash
node task_support/check-inputs.mjs   # 材料完整性（sha256）
node task_support/run-checks.mjs     # normal/counterexample/recovery 三组真实 worker 检查
node test/http-smoke.mjs             # HTTP 全部路由的进程内冒烟测试（无需监听端口）
```

`test/checks.mjs` 导出 `checks` 数组，每组 `{name, async run(c)}` 通过 `c.equal` / `c.ok` 断言，驱动真实的 `ExtensionHost` 与真实 worker_threads 扩展实例：

- **normal**（30 条断言）：v1→v2→v3 连续两次升级、状态迁移、整数变换结果、资源一次性交接、旧定时器迟到被丢弃。
- **counterexample**（17 条断言）：活动调用未完成时取消升级与排空超时，旧调用存活、v1 恢复接单、手动释放后返回真实结果。
- **recovery**（21 条断言）：迁移失败回滚后旧资源原样保留、无半激活候选；旧代次（gen 1/2）迟到注册命令/定时器被 `stale-generation` 拒绝（含 worker 消息路径）。

> 备注：在禁止本地端口绑定的沙箱中 `node server/main.mjs` 会在 `listen` 处报 `EPERM`，这是环境限制而非程序问题；HTTP 层逻辑由 `test/http-smoke.mjs` 在进程内完整覆盖。在普通本机环境可直接启动并用浏览器操作。
