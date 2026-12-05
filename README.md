# alertifyjs-workbench · flow 发布向导

在 AlertifyJS 现有对话体系上新增了多步向导引擎 `alertify.flow({ start, steps })`，
并附带一个可切换「新建名称 / 覆盖确认」分支的发布示例。原有 `alertify.alert / confirm / prompt`
回调 API 与 `closeAll` 行为保持不变（见 `task_support/baseline.test.cjs`）。

## 运行校验

```bash
# 契约测试：branch / draft / resource / dismiss / errors 五组（可手动结算 Promise）
node task_support/run-target.cjs

# 原有回调 API 基线回归
node --test task_support/baseline.test.cjs

# 发布示例的离线 DOM 演示（真实按钮驱动，两个分支 + 返回修改）
node examples/publish-demo.cjs

# 重新生成浏览器用的合并 bundle（examples/publish.html 依赖 dist/alertify.js）
node examples/build-bundle.cjs
```

`task_support/contracts.mjs` 的导出约定见 `task_support/README.md`：默认导出一个
`async ({ assert, check, createWindow, load }) => {}`，用
`await check('group', async assert => { ... })` 组织五个分组。测试通过 vendored jsdom
（`task_support/host.cjs`）求值**真实源码闭包** `src/js/*.js`（含新增的 `src/js/flow.js`），
并点击真实窗口按钮、关闭按钮、遮罩、派发 Escape、调用 `closeAll`。

## alertify.flow API

```js
const handle = alertify.flow({
  start: 'target',                 // 必须是 steps 中存在的唯一字符串 id
  steps: {
    target: {
      kind: 'prompt',              // 'prompt' | 'confirm'
      title: '选择发布目标',        // 字符串，同步校验
      message: '...',              // 字符串，同步校验
      initial: 'prod',             // 仅 prompt 使用，默认 ''；confirm 忽略
      prepare(context) {           // 可省略；可同步/异步返回 { cleanup }
        // context = { id, answers, draft, signal }
        //   answers: 此前已提交答案的独立快照（不含当前步）
        //   draft:   本步上次离开时的输入，首次为 initial
        //   signal:  撤下/取消时 abort() 的最小 AbortSignal
        return { resource, cleanup() { /* 逆序释放，最多一次 */ } };
      },
      next(value, answers) {       // 必须是函数；同步返回下一 id 或 null（完成）
        // value: prompt 为输入字符串，confirm 为 true
        // answers: 包含本次提交的快照
        return 'name';             // 未知 id / 指向当前路径已有步骤 -> done reject
      }
    }
  }
});

handle.done;    // Promise<{status:'completed', answers}>
                // 或 {status:'cancelled', reason, answers}；异常时 reject（可能是 AggregateError）
handle.back();  // 起点 false；首次有效跳转 true；跳转期间重复调用 false
handle.cancel(reason); // 首次有效 true，之后 false；窗口取消/Escape/×/遮罩/closeAll 均为 'dismissed'
```

关键语义：

- 配置结构 / `start` / `steps` / `kind` / 标题消息 / `next` 在 `alertify.flow(...)`
  调用时**同步校验抛错**，此时不会调用 `prepare`、不会初始化或显示窗口。
- 同一 document（同一源码闭包）内一条 flow 未终结时，再次 `alertify.flow` 同步抛错；
  普通 `prompt/confirm/alert` 不受限制。
- 只有当前步骤的真实对话框可操作；`prepare` 结算前不显示窗口。确定进入下一步时立即关闭
  当前窗口，但保留其资源与 signal；后继 `prepare` 可通过共享上下文使用此前资源。
- 「上一步」保存当前未提交输入、撤销目标步已提交答案（保留草稿），把当前步与目标步的
  资源按从后往前顺序等待 `prepare` 结算并各调用一次 `cleanup`，随后**重新 prepare**
  目标步并恢复草稿；更早前缀资源不释放、不重新 prepare。
- 回退后若目标步 `next` 改走其他分支，旧后继整段的草稿缓存丢弃；同一边缘重走时恢复暂存草稿。
  草稿只缓存输入，不缓存已撤下的资源。
- 完成 / 取消 / 失败都在所有剩余路径资源逆序清理完成后才结算 `done`；prepare 未完成时
  取消，迟到返回的资源仍会被清理且绝不闪现窗口；回退清理期间仍可取消，取消后不再
  prepare 返回目标。
- 业务异常与清理异常同时出现时，`done` 以 `AggregateError` 拒绝，`errors` 顺序为
  业务异常在前、清理实际发生顺序在后；只有一个异常时直接拒绝该对象。

## 生产接线

- `src/js/flow.js` 是与既有片段同一闭包的生产模块：通过官方
  `alertify.dialog('flowStep', factory)` 注册一个带「确定 / 上一步 / 取消」三个按钮的
  对话框，复用现有按钮分发（`dialog/actions.js` 的 `triggerCallback`）、命令按钮
  （`dialog/commands.js`）、键盘 / 遮罩路径与 `dialog.close()` 的 `onclosing` 关闭路径。
- 确定、上一步、取消、Escape、窗口关闭按钮、遮罩、`alertify.closeAll()` 全部汇入
  `FlowController` 的同一组入口；按钮回调设置 `closeEvent.cancel = true`，由引擎统一
  驱动关闭，重复点击受阶段守卫与既有 200ms 分发节流双重保护。
- `task_support/host.cjs` 的加载清单加入了 `src/js/flow.js`；浏览器合并 bundle 由
  `examples/build-bundle.cjs` 按相同顺序生成到 `dist/alertify.js`。

## 发布示例

- `examples/publish-wizard.js`：UMD 的向导配置工厂（浏览器 `window.PublishWizard`，
  Node `require` 共用同一份），路由为 `target(prompt) → name(prompt) →
  [overwrite(confirm)] → publish(confirm) → 完成`。
- `examples/publish.html`：可直接用浏览器打开的示例页（需先 `node examples/build-bundle.cjs`），
  勾选「模拟 prod 下已存在 release-1」后输入 `release-1` 即走覆盖确认分支，输入其他
  名称走新建分支；页面记录每次 `done` 结果。
- `examples/publish-demo.cjs`：在 jsdom 中用真实按钮脚本化两个分支与返回修改，
  断言路由与最终答案。
