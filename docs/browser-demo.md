# 浏览器演示步骤（真实界面）

> 本环境沙箱不允许本地端口绑定，也不允许 headless Chrome 启动（profile/socket 目录被拒）。
> 请在普通终端运行下面的命令，再按步骤操作。步骤同时给出可在浏览器控制台核对的
> `window.faultlabSnapshot()` 结果；这是真实浏览器演示，不是脚本断言。

## 0. 启动

```sh
go run .            # 默认 http://127.0.0.1:8080
```

打开页面。左栏“示例下载页”初始为 `idle`，右栏“调度面板”显示空队列与 `0 ms`。

## 1. normal：同时间按 seq、只执行到期事件

1. 点 **开始下载**。队列立刻出现 5 条 `r1` 事件，`time` 为 10/20/30/40/60。
2. 点 **推进到下一到期事件**。时钟到 10 ms，只有 `headers` 执行；响应头区显示
   `Content-Type: text/plain` 与 `Content-Length: 9`。
3. 点 **前进 10 ms** 两次。每次只执行一个到期块；`实际已确认字节` 依次为 6、9，
   `<pre>` 中显示 `hello `，然后 `hello wor`。控制台：

   ```js
   window.faultlabSnapshot()
   // {clock: 30, pageStatus: 'loading', confirmedBytes: 9, received: 'hello wor', ...}
   ```

4. 左侧没有进度条，字节数与内容全部来自已执行事件。

## 2. counterexample：旧完成不标成功（下载中途断开，再重试）

1. 新建会话（点 **新建会话**），点 **开始下载**。
2. 输入 `40` 后点 **执行**（或连点前进）。40 ms 的 `abort` 执行：页面转 `failed`，
   已确认字节 9、内容 `hello wor` 保持不变。控制台：

   ```js
   window.faultlabSnapshot()
   // {clock: 40, pageStatus: 'failed', currentRequest: 'r1', confirmedBytes: 9, received: 'hello wor'}
   ```

3. 点 **重试**：当前请求变为 `r2`，页面回到 `loading`；`r1` 的 UI 完成通知立刻失效。
4. 点 **推进到下一到期事件**（到 60 ms）：`r1` 的晚到完成（`owned:false`）到达。
   回执区出现“晚到完成被忽略”，页面仍为 `loading`，当前请求仍是 `r2`。
5. 点 **推进到下一到期事件**（到 70 ms）：`r2` 自己的 complete 执行，页面才变
   `completed`，内容为 `retry payload`，已确认字节 13。
6. 请求表里 `r1` 保持 `failed`、`received` 为 `hello wor`；回执列表出现一条标红的
   stale 记录。

### 取消的语义（另开会话）

在 `clock=20 ms` 时点 **取消请求**：队列里该请求剩余的两个 owned 事件（30 ms 的块
与 40 ms 的 abort）立即撤销；60 ms 的晚到完成标了 `owned:false`，所以仍留在队列。
页面转 `cancelled`，已确认字节仍为 6、内容仍为 `hello `。取消不改写已交付字节。

## 3. recovery：会话独立、重放一致、暂停不推进

1. 打开第二个浏览器标签页（同一服务）。它的调度面板从 `0 ms` 开始，队列为空；
   在第一个标签页推进时钟，第二个的 `clock` 不变（两页 `faultlabSnapshot().clock` 分别为非 0 / 0）。
2. 回到第一个标签页，点 **从头重放**。面板顶部出现
   “重放 N 步，与原序列完全一致”；右栏状态序列重新列出同样的步骤。
3. 点 **暂停时钟**：推进按钮全部禁用，右上角显示“已暂停”。此时刷新页面（或等待轮询），
   `clock`、队列长度与已收内容都不变。点 **恢复时钟** 后继续推进。

## 4. 自定义脚本

右栏底部“脚本”文本域是当前会话的脚本 JSON（虚拟毫秒、相对请求开始）。
修改后点 **应用脚本** 会创建全新会话；非法的负 `time` 或不认识的 `action`
会被服务端拒绝并提示错误。`owned:false` 的 `complete` 用于构造“取消不撤销的旧回复”。

各会话由服务端 `POST /api/sessions` 创建，`GET /api/sessions/{id}` 只读取状态；
轮询不会推进时钟或交付字节。
