# 判定表的覆盖漏洞与冲突见证

实现语言：Go + 原生 JavaScript（无框架、无外部依赖）。输入约定及公开操作样例在 `materials/`；
核心实现、测试与示例不使用 Python，不接在线服务或账号，字段域与规则全部来自随包 JSON。

## 启动应用

```bash
go run ./cmd/ruleserver serve -addr 127.0.0.1:8080 -table materials/table.json -static web
```

浏览器打开 <http://127.0.0.1:8080>。完整浏览器操作步骤见 [docs/browser-demo.md](docs/browser-demo.md)。

命令行等价入口：

```bash
go run ./cmd/ruleserver analyze   -table materials/table.json     # 穷尽分析（分区 DFS，非采样）
go run ./cmd/ruleserver enumerate -table web/examples/small.json  # 独立小域暴力枚举
go run ./cmd/racli analyze -f materials/table.json                # 检查脚本使用的真实实现入口
go run ./cmd/racli match   -f materials/table.json -c width=500 -c quality=final
go run ./cmd/racli partial -f <fixture.json>
```

## 检查入口

```bash
node task_support/check-inputs.mjs   # 材料完整性（sha256 清单）
node task_support/run-checks.mjs     # test/checks.mjs：normal/counterexample/recovery 三组
go test ./...                        # Go 单元测试（引擎、暴力枚举交叉核对、httptest 接口）
```

`test/checks.mjs` 的每组检查都编译并调用真实 Go 程序 `cmd/racli`，并用文件内独立实现的
JavaScript 小域暴力枚举器逐配置交叉核对，不与被检查引擎共享代码。

## 设计要点

- `internal/engine`：按每条规则的区间端点对字段域做分段，DFS 穷尽所有分区区域。
  区域数只随规则端点增长（最多 12 条规则、4 个字段），不展开 0..1_000_000 的笛卡尔积，
  也不做随机采样；每个漏洞/冲突给出按字段顺序（字段 ID ASCII、整数数值、枚举 ASCII）
  字典序最小的完整配置。
- 行之间无优先级：同动作重叠允许，不同动作重叠为冲突，无任何行命中为覆盖漏洞。
- 部分输入中省略的字段保持“未知”，按全域探索并给出可能动作并集、落空/冲突可能性及完整见证；
  越域或类型错误直接报输入错误，绝不当作空串或默认值。
- 服务端接口无状态：浏览器随请求提交审阅表，非法草稿只在编辑框保留并由校验接口拒绝，
  随包已发布表（`/api/spec`）永远不会被覆盖；规则修改后页面明确标记旧结论过期。
- `internal/enumerate` 与 `test/checks.mjs` 各自独立实现小域暴力枚举，仅用于核对分区引擎；
  笛卡尔积超过 200000 时暴力枚举器拒绝执行。

## 目录结构

```
cmd/ruleserver        HTTP 服务与 analyze/enumerate 命令
cmd/racli             检查脚本调用的真实实现入口（analyze/partial/match/enumerate）
internal/engine       规格校验、区间分段、穷尽分区分析、部分输入、见证下钻
internal/enumerate    独立小域暴力枚举核对
internal/spec         随包 JSON 加载
internal/httpapi      本地 HTTP API 与静态页服务
web                   index.html / app.js / app.css / examples.json（随包交互示例）
test/checks.mjs       normal、counterexample、recovery 三组自动检查
docs/browser-demo.md  真实浏览器演示步骤
```
