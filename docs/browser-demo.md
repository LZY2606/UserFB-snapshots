# 浏览器操作说明（真实演示步骤）

本应用是本地 Go 服务 + 原生 JavaScript 页面，不连接任何线上服务或外部求解器。
字段域与规则全部来自随包 JSON（`materials/table.json`、`web/examples.json`）。

## 启动

```bash
go run ./cmd/ruleserver serve -addr 127.0.0.1:8080 -table materials/table.json -static web
```

然后浏览器打开 <http://127.0.0.1:8080>。

> 说明：当前交付沙箱禁止本地端口绑定（`bind: operation not permitted`），
> 无法在会话内启动浏览器；HTTP 层由 `internal/httpapi` 的 `httptest`
> 进程内测试覆盖。在本机执行上面的命令即可，步骤中的按钮文字与页面一致。

## 页面分区与演示步骤

### 1. 当前判定表
- 随包 `table.json` 以表格展示；省略条件的字段显示“全域（省略）”。
- 字段顺序按字段 ID 的 ASCII 排序（`quality` 在 `width` 前）。

### 2. 穷尽分析（覆盖漏洞 / 冲突）
1. 点击 **运行穷尽分析**。
2. 元信息显示“穷尽分区 N 个区域……未使用随机采样”。
3. 随包表预期：
   - 覆盖漏洞 1 个区域，最小完整配置 `quality=draft, width=601`；
   - 动作冲突 1 个区域，最小完整配置 `quality=final, width=500`，动作 `compact/full`。
4. 点击任一 **展开见证（查看实际命中行）**：
   - 漏洞见证显示“不命中任何规则行（落空）”；
   - 冲突见证列出 `r1 → compact`、`r2 → full`（调用 `/api/match` 实时复核）。

### 3. 部分输入（省略 = 未知）
1. 取消勾选 `width` 的“已知”（保持未知，不会被当作空串或默认值），
   只保留 `quality=final`，点击 **分析部分输入**。
2. 预期：可能动作 `compact`、`full`；`conflictPossible=是`、`gapPossible=否`，
   并给出每个动作与冲突的可展开完整见证。
3. 点击 **全部置为未知** 后再分析：两种动作都可能、且可能落空，
   落空见证为 `quality=draft, width=601`。
4. 在整数框输入越域值（如 99999）后分析：前端直接报输入错误，不发送请求；
   绕过前端时后端 `/api/partial` 返回 400。

### 4. 规则草稿编辑（非法区间保留草稿、不覆盖已发布表）
1. 在草稿框把 `r1` 的区间改成 `[800, 600]`（lo > hi），点击 **校验草稿**。
2. 预期：红色错误“lo > hi”，草稿文本原样保留，**应用为审阅表** 按钮禁用，
   顶部提示“草稿校验未通过……已发布表不受影响”。
3. 改回合法区间后再点校验，按钮变为可用；点击 **应用为审阅表**：
   - 页面顶部出现“⚠ 规则已修改，以下结论已过期”，旧分析结果变暗并提示重新分析；
   - 随包已发布表始终未被改写（服务端 `/api/spec` 仍返回原始 table.json）。
4. 点击 **恢复已发布表** 可回到随包基线，旧结论同样标记过期。

### 5. 交互示例（随包 examples.json）
依次点击每个示例的 **载入并运行分析**：
- `boundary-adjacent`：相邻闭区间 `[0,4]`/`[5,9]`，无假缺口；展开见证核对 4→LOW、5→HIGH。
- `boundary-shared`：共享端点 `x=5` 不同动作 → 冲突，最小见证 `x=5`。
- `duplicate-same-action`：完全重复且同动作的两行 → 允许，无漏洞无冲突；
  见证同时列出 r1、r2，动作集合只有一个。
- `partial-input`：自动填入部分输入并展示可能动作/冲突见证。
- `invalid-draft`：载入非法区间到草稿框，点运行即走校验拒绝流程。

### 6. 独立小域暴力枚举核对
1. 点击 **运行小域枚举核对**。
2. 页面同时调用分区引擎（`/api/analyze`）与独立暴力枚举器（`/api/enumerate`），
   再对暴力枚举的每一个完整配置调用 `/api/match` 逐配置比对。
3. 预期绿色“✓ 核对一致”：`mode∈{a,b} × n∈0..2` 共 6 个配置，
   1 个冲突 `(a,1)`，3 个落空（`mode=b`）。
4. 大域表调用枚举接口会被拒绝（笛卡尔积上限 200000），
   百万尺度域只能走分区引擎——引擎本身不展开笛卡尔积。

## 命令行等价入口

```bash
go run ./cmd/ruleserver analyze   -table materials/table.json
go run ./cmd/ruleserver enumerate -table web/examples/small.json
go run ./cmd/racli analyze -f materials/table.json
go run ./cmd/racli match   -f materials/table.json -c width=500 -c quality=final
go run ./cmd/racli partial -f <fixture.json>
```
