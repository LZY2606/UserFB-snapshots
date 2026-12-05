# test/checks.mjs 的检查说明

自动化检查不启动 TCP 监听（沙箱里端口绑定需要额外授权）。它们通过
`cmd/protocol` 这个按行 JSON 的 stdio 适配器驱动**同一个** Go 会话引擎
（`internal/app`），也就是 HTTP 服务与浏览器演示所用的实现。撤销检查直接
加载浏览器同款的 `web/undoModel.js`。

## normal（正常路径）
- 拖动开始 `begin` 只登记元数据：状态 `advertising`、无内容、耗时不包含生成；
- 目标 `accept` 后服务端才开始生成；两侧都支持两种格式时按显式优先级选
  `application/x-fragment`；
- 源只提供 `text/plain` 时回退到 `text/plain`；目标不支持的格式永不选中；
- 生成完成后 `complete` 恰好导入一次，内容带 fragment 包装；
- 一次导入在撤销模型里恰好是一个条目，撤销恢复导入前的文档。

## counterexample（用例中的反例）
- `begin:s1 → cancel:s1 → begin:s2 → complete:s1`：s1 被取消后
  `complete:s1` 失败、无内容返回，旧结果不会贴到 s2 的落点；
- s3 在确认后、完成前用户开始新一轮拖动（落点轮换），s3 的完成被服务端以
  “落点已过期”拒绝；
- s2 使用自己的落点正常导入。

## recovery（恢复路径）
- 已确认的会话在源窗口关闭后，生成仍可完成且只导入一次；
- 未确认的会话在源窗口关闭后立即 `invalid`，不能接受、不生成内容；
- 生成中取消会释放等待者（wait 不超时，看到 `cancelled`，无内容）；
- 目标窗口关闭后已无接收方，生成被终止、等待者释放、没有遗留内容。
