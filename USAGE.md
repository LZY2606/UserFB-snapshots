# 使用说明：离线 .eml 草稿构建器

## 应用启动

只用 Node.js 标准库，无第三方依赖（Node >= 18）：

```bash
node server.mjs            # 默认 http://127.0.0.1:8127/
PORT=9000 node server.mjs  # 换端口
```

服务器仅用 `node:http` / `node:fs` / `node:path` 提供本仓库 `web/`、`src/` 的静态文件，
不连接任何在线服务、不配置账号、不发送邮件。关闭终端即停止。

检查：

```bash
node task_support/check-inputs.mjs   # 材料完整性
node task_support/run-checks.mjs     # 应用三组检查（normal/counterexample/recovery）
```

## 浏览器操作（真实演示步骤）

1. 启动服务器后，浏览器打开 `http://127.0.0.1:8127/`。
2. **收件人与主题**：在 To 输入 `support@example.com`，Subject 输入 `Product diagrams`。
   收件人只作为草稿文本写入 `To:` 头，不做投递、不校验账号。
3. **加入同名图片**：在「本地图片 / 附件」选择两个内容不同但都叫 `a.png` 的文件
   （可先在两个不同目录各放一张同名图片）。表格中可见两行同名文件，但 Content-ID 列是两个不同的 `img-…`。
4. **插入正文引用**：在下方下拉框分别选中两个 `a.png`，点「在 HTML 末尾插入选中图片引用」两次，
   再点「清洗 HTML」。HTML 中出现两个 `<img src="cid:img-…">`，各自指向不同资源。
5. **重命名不影响引用（counterexample）**：把第一行显示文件名改成 `b.png` 并回车，
   状态区提示正文 cid 引用不变；HTML 文本框中的 `cid:` 字符串保持原样。
6. **删除受保护（恢复流程）**：对仍被正文引用的图片点「删除」，弹出确认框，
   逐条列出引用位置（第几行、代码片段）。点「确认删除并移除引用」后，
   对应 `<img>` 元素与资源一起消失，另一张图不受影响；点「取消」则什么都不改。
7. **导出**：点「导出 .eml 草稿」，浏览器下载 `Product_diagrams.eml`。全程无网络请求。
   可用本机邮件客户端（Apple Mail / Thunderbird / Outlook）以草稿方式打开核对。
8. **重新导入**：新刷一个页面，点「导入本工具生成的 .eml」选择刚导出的文件。
   两个同名 `a.png` 仍以不同 Content-ID 分开，字节各自保留；纯文本版与 HTML 版都回填。
9. 「保存到本机浏览器 / 从本机浏览器读取」使用 localStorage（字节以 Base64 存放），同样不离开本机。

## 生成的 MIME 结构

```
multipart/mixed                      （顶层；To/Subject/MIME-Version/Content-Type）
└─ multipart/alternative
   ├─ text/plain; charset=UTF-8      （纯文本版，Base64 传输）
   └─ multipart/related; type="text/html"
      ├─ text/html; charset=UTF-8    （HTML 版，Base64 传输）
      └─ image/png …                 （内联图片，Content-ID 关联，Base64 传输）
└─ 普通附件 / 未被正文引用的内联资源   （mixed 层，Content-Disposition: attachment）
```

## 规则落实

- **身份**：资源身份是随机独立的 Content-ID（`img-<uuid>`），文件名只是可修改的展示属性；
  重命名不改 cid、不改正文引用；两个同名文件天然分开。
- **删除保护**：删除仍被引用的资源时先返回引用位置清单，必须确认；确认后移除对应 `<img>` 元素再删资源。
- **受限 HTML**：白名单标签/属性；`<script>`、事件属性、`javascript:`、非 `cid:` 的图片地址一律清除；
  链接只允许 `http(s):` / `mailto:` / `tel:`。
- **头字段**：顶层仅 To、Subject、MIME-Version、Content-Type；部件仅 Content-Type、Content-ID、
  Content-Disposition、Content-Transfer-Encoding；不生成 Date、Message-ID。
- **CRLF**：所有头与边界行均为 CRLF，输出不含裸 LF。
- **边界防碰撞**：三层边界在确定全部部件内容（含解码后的原始正文/附件字节）后随机挑选，
  候选边界只要出现在任一部件内容中就重新选择；首选边界碰撞时自动改选（recovery 用例）。
- **编码**：正文 UTF-8 并以 Base64 传输；二进制附件 Base64（RFC 2045 每行 76 字符）。
- **导入限制**：只接受本工具导出的结构与头字段子集，遇到子集外的头或结构直接报错。

## 模块划分

- `src/mime.mjs`：CRLF/Base64、边界防碰撞、multipart 组装与严格解析（浏览器与 Node 共用）。
- `src/sanitize.mjs`：受限 HTML 白名单清洗与纯文本降级。
- `src/draft-model.mjs`：资源身份、重命名、引用位置查找、确认删除、导入导出。
- `web/`：浏览器界面（原生 API，无框架、无外链）。
- `server.mjs`：node:http 离线静态服务。
- `test/checks.mjs`：normal / counterexample / recovery 三组真实断言。
