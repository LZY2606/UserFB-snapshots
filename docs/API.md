# 协议说明

## HTTP

服务默认监听 `127.0.0.1:8080`，静态文件来自 `web/`。

| 方法 | 路径 | 请求体 | 说明 |
| --- | --- | --- | --- |
| GET | `/api/state` | — | 返回完整 `state` |
| POST | `/api/set` | `{"addr":"A1","text":"=SEQ(2,2,1)"}` | 输入整数或公式 |
| POST | `/api/clear` | `{"addr":"B2"}` | 清空手写输入 |
| POST | `/api/move` | `{"from":"A1","to":"C3"}` | 移动源格/常量 |
| POST | `/api/undo` | `{}` | 撤销 |
| POST | `/api/redo` | `{}` | 重做 |
| POST | `/api/sample` | `{}` | 重新载入 `sample/workbook.json` |
| POST | `/api/reset` | `{}` | 清空整个工作簿 |

统一响应：

```json
{
  "outcome": {"ok": true, "version": 3, "undo": 2, "redo": 0},
  "state": {"rows": 40, "cols": 26, "cells": {...}, "arrays": [...], "version": 3}
}
```

被拒绝的操作返回 `outcome.ok=false` 且带 `code`：

- `result-cell`：目标是某数组的结果格（无论写入常量还是公式），`source` 给出源格地址；不会写入撤销栈。
- `blocked-target`：移动目标矩形被已有输入或结果格占用。
- `bad-input` / `bad-address` / `out-of-bounds`：语法或坐标错误。
- `empty-source`：移动的起点没有内容可移动。
- `nothing-to-undo` / `nothing-to-redo`：历史为空。

`cells` 中每个非空格：

```json
{"address":"A1","kind":"blocked","text":"阻挡B2","blockers":["B2"],
 "input":"=SEQ(2,2,1)","formula":"=SEQ(2,2,1)","rows":2,"cols":2}
```

`kind` 取值：`value`、`formula`、`array`（源格且已发布）、`blocked`、`array-result`、`cycle`、`error`、`empty`。

## CLI（`cmd/sheetcli`）

每行一个 JSON 请求，每行一个 JSON 响应；Go 引擎不带 UI 状态，供 `test/checks.mjs` 使用真实实现。

```text
{"cmd":"load","inputs":{"A1":"=SEQ(2,2,1)"}}
{"cmd":"set","addr":"B2","text":"9"}
{"cmd":"clear","addr":"B2"}
{"cmd":"move","from":"A1","to":"C3"}
{"cmd":"undo"} / {"cmd":"redo"}
{"cmd":"cell","addr":"A1"}
{"cmd":"state"} / {"cmd":"export"}
```

`load` 的结果中 `inputs` 为手写工作簿内容（不含派生溢出格），可用于保存示例。
