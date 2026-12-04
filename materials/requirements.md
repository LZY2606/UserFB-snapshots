技术支持要离线准备可用邮件客户端打开的 .eml 草稿，正文有产品示意图，同名图片经常来自不同文档。请用 Node.js 标准库和浏览器做一个草稿构建器，不发送邮件、不接账号。收件人仅作为草稿文本；正文支持纯文本及受限 HTML，图片从本地文件选择。
内联资源用独立 Content-ID 关联，不能用文件名当身份。重命名附件不改正文引用；删除仍被正文引用的图片要先列出引用位置，用户确认后移除对应图片元素。导出为 multipart/mixed 包住 multipart/alternative，HTML 与其内联图片放在 related 中；材料给出了需要支持的头字段和 CRLF 规则，不要求实现完整邮件协议。边界串不得出现在任一部件内容中，二进制附件用 Base64。重新导入自己生成的草稿后，两个同名资源仍分得开，文本版与 HTML 版都保留。

导出头字段限定To、Subject、MIME-Version、Content-Type、Content-ID、Content-Disposition、Content-Transfer-Encoding。样例To与Subject只用ASCII；正文为UTF-8，正文和附件都可Base64。所有头及边界行使用CRLF；不用生成Date或Message-ID。只导入自身导出的这个子集。
