# 对象检查器：惰性属性求值教学面板

Node.js 作为受控程序宿主持有内置对象图，原生浏览器只负责树形渲染。
展开属性只读取属性描述符；只有用户显式点“求值”才调用一次 getter。
不依赖 Proxy，不执行上传代码，不发外部请求。

## 启动

```bash
node src/host/server.mjs              # 默认 http://127.0.0.1:4310/
node src/host/server.mjs --port 5123  # 指定端口
```

如果当前环境的沙箱禁止绑定本地端口，两个进程内入口不需要监听端口：

```bash
node src/host/cli.mjs demo    # 终端完整演示，打印每步的 getter 计数
node test/ui-walkthrough.mjs  # 无头浏览器面板行走（见下）
```

## 浏览器操作说明

打开 `http://127.0.0.1:4310/`（或换成本机可用端口），然后：

1. 点 **暂停并检查**。左侧出现 5 个根对象，均带句柄号（`#1` 起）。
   - 计数器对象：`counted` 是访问器。
   - 循环引用对象：`self`/`again` 指回自身，`left`/`right` 互指，`leaf`/`shared` 是同一对象。
   - 继承与同名遮蔽：原型上有与自身同名的 `shadowedValue`、`shadowedGetter`。
   - 抛错与副作用 getter：`thrower`、`emptyThrower` 抛错，`mutator` 修改 `other` 并新增属性。
   - 深层链（深度上限）：逐层展开会在深度 12 截断。
2. 点根节点旁的三箭头展开。**展开只列描述符**，访问器显示“尚未求值”；
   右侧“getter 调用计数”保持 0。可以先点 **记录基线**，再反复展开，新增调用应为 0。
3. 访问器行末尾点 **求值**。该 getter 恰好调用一次，回复出现在右侧“求值回复”面板，
   面板显示本次结果或错误、getter 本次调用的增量、以及需要刷新的节点。
4. 在回复面板点 **应用并标记刷新**（树里的受影响节点标黄）或 **手动释放（丢弃）**
   （树完全不变）。也可以先点“刷新”同步服务器上的待处理回复。
5. 勾选 **展开时同时读取继承属性** 后重新展开“继承与同名遮蔽”。
   原型属性出现在“继承分组 · 第 N 层”里，与自身同名者标为“继承·被遮蔽”，
   不会与自身同名属性合并。
6. 点 **恢复运行**：当前暂停的所有句柄和未释放求值立即失效，树清空。
   再点 **再次暂停（新代次）**（或“暂停并检查”）：新对象图重新构建，
   句柄号会从 `#1` 重新分配；旧代次的展开/求值回复即使带着同号句柄也不会进入新树，
   操作记录会写明“旧回复被丢弃”。这就是“同号句柄不串树”的代次边界。

## 内置对象与安全边界

- 对象只在 `src/host/samples.mjs` 里用普通对象字面量 + `Object.create` 构造。
- 展开路径只调用 `Reflect.ownKeys`、`Object.getOwnPropertyDescriptor`、`Object.getPrototypeOf`；
  对象摘要不读取对象内容，避免“看摘要触发别的 getter”。
- `src/core/model.js` 只有一个 getter 调用点（`Pause.evaluate` 里的 `getter.call`），
  且每个请求恰好一次。计数由 `src/core/metrics.js` 包装的 getter 自证。
- 服务器只暴露 `public/` 白名单文件，POST 参数按键做类型校验，未知方法返回 400。
- 没有上传入口、没有 `eval`、没有动态执行路径；`Proxy` 完全不使用。

## 求值回复与代次

- 每次 `evaluate` 产生一条回复，先入 `pause.replies` 队列；应用前不改树。
- `apply` / `release` 都必须带 `pauseId`；`src/host/session.mjs` 的
  `requirePause` 与 `staleVerdict` 会拒绝旧代次，即使 `replyId`/`handle` 碰巧相同。
- `resume` 调用 `Pause.settle()` 清空句柄表、求值记录和未释放回复。
- 旧代次回复在 `retiredReplies` 里只保留“失效原因”，不会进入新树的 `replies`。

## 检查与测试

```bash
node task_support/check-inputs.mjs   # 材料完整性
node task_support/run-checks.mjs     # 官方入口：加载 test/checks.mjs 并运行三组
node test/ui-walkthrough.mjs         # 无头界面行走（需要全部断言通过）
```

`test/checks.mjs` 是检查模块，导出 `checks` 数组（`normal`、`counterexample`、
`recovery` 三组，每组 `{name, run(c)}`），由 `run-checks.mjs` 调用。

- **normal**：展开访问器计数为 0、显示 `unevaluated`、显式求值恰好 +1、
  数据描述符字段、回复入队与手动释放。
- **counterexample**：对照“读值即展开”的错误实现（计数会 +1），
  再证明本实现展开 0 次；回链指向原对象句柄、同句柄复用、跨分支引用、
  继承分组不合并同名项、深度上限不无限展开。
- **recovery**：恢复 → 新暂停（同号句柄）→ 旧回复被丢弃；
  副作用 getter 列出 `other`/`addedByGetter` 刷新节点；`Error` 与空字符串异常
  都显示为错误对象而非空值；释放后回复不可应用。

`test/ui-walkthrough.mjs` 用进程内的真实请求处理函数 + 轻量 DOM 存根运行未改写的
`public/app.js`，验证“点展开计数不变、点求值计数 +1、点释放清空回复、
树上显示回链/尚未求值/继承·被遮蔽/错误/需要刷新”这条界面链路。
真实浏览器没有自动化驱动时，按上文“浏览器操作说明”逐条手动点一遍即可复现同样状态。

## 文件

```
public/index.html      页面结构
public/style.css       树形检查器样式
public/app.js          原生浏览器面板（只经 /api 通信）
src/core/model.js      暂停代次、句柄、描述符、惰性求值、回复队列
src/core/metrics.js    getter 调用计数
src/host/samples.mjs   5 个内置对象
src/host/session.mjs   宿主：pause/resume/expand/evaluate/apply/release
src/host/server.mjs    静态服务 + JSON 指令端点
src/host/cli.mjs       终端演示
test/checks.mjs        官方检查入口的三组断言
test/ui-walkthrough.mjs 无头界面行走
```
