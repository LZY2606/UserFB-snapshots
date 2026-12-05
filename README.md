# 本地化消息编辑器的分支变量重命名

离线消息编辑页面 + Node.js 本地服务。依赖只有 Node.js 标准库和浏览器原生 API：
没有 npm 包、数据库、在线字体或网络服务。

## 启动

```bash
npm start            # = node server/server.mjs，默认 http://127.0.0.1:4173/
# 可选：PORT=4173 HOST=127.0.0.1 MESSAGE_DATA_DIR=... node server/server.mjs
```

如果当前终端环境禁止绑定本地端口（沙箱返回 `EPERM`），请在普通终端里运行上面的命令；
代码本身不依赖网络或账号。首次启动会在 `data/messages/` 下生成四条示例消息。

浏览器操作说明、嵌套分支与引号穿插的完整操作样例见 [docs/demo.md](docs/demo.md)。

## 实现结构

- `core/message-syntax.mjs` — 唯一的语法实现（解析、校验、重命名规划、预览渲染）。
  浏览器与服务器 import 同一个文件，语法错误判定不会出现两份实现。
- `core/workspace.mjs` — 文件系统工作区：消息对、草稿、提交/重命名事务、撤销历史。
- `server/server.mjs` — 仅用 `node:http` 的本地服务：静态文件 + `/api`。
- `public/` — 页面：并排双编辑器、错误范围叠加层、预览、重命名影响面板。
- `test/checks.mjs` — 导出 `checks`（normal / counterexample / recovery）。
- `test/parser.test.mjs` — `node --test` 的扩展边界用例。

## 语法约定

- 文本；`{name}`；`{name, plural, =0{...} one{...} other{...}}`，分支可嵌套。
- 单引号成对包住的内容是字面量（可包含 `{`、`}`、`{name}`），两个相邻单引号表示一个单引号。
- 语言可省略不同复数分类，但 plural 必须含 `other`；`=N` 精确分支可与类别分支共存。

## 关键行为

- **重命名**：只替换解析器识别出的语法引用位置；文本节点与 `'…'` 字面量永不修改。
  重命名前返回两种语言的全部受影响位置（行/列/原字符串偏移/上下文）。
- **合并拒绝**：若 `from` 与已存在的 `to` 都是独立参数，重命名被拒绝，两个语言文件都不写入。
  一个语言冲突即整体拒绝。
- **无效草稿**：草稿按原样持久化（`proposed-*.txt`），错误带有原字符串中的范围；
  预览读取 `last-valid-*.txt` / 已提交文件，始终显示最近一次有效版本。
- **提交 / 重新打开 / 撤销**：提交先校验两种语言再原子写入两者；重新打开从服务器状态恢复
  （包括无效草稿与其范围）；撤销恢复上一次提交或重命名前的双语快照，并清掉草稿。

## 检查

```bash
node task_support/check-inputs.mjs   # 材料完整性
node task_support/run-checks.mjs     # APPLICATION_CHECKS_OK
node --test test/parser.test.mjs     # 20 个解析/重命名用例
```

`run-checks.mjs` 通过进程内 HTTP 处理器（`server.createApp()` 的 `server.emit('request')`）
验证真实路由/JSON/状态码；在禁止 `listen()` 的沙箱里也能完整执行。
