# 多显示器应用工作区的停靠恢复

一套桌面设计应用的**多工具窗位置恢复**实现。浏览器负责画出可编辑的显示器桌面，
Go 负责工作区文件、逻辑像素坐标、停靠分组与恢复策略。

- 全部坐标（窗口矩形、组内比例、最小尺寸）都是**逻辑像素（DIP）**。
- 显示器只带三个元数据：逻辑尺寸、缩放倍率、是否主屏。
- 保存时倍率只作为显示器元数据写入，**绝不乘进任何矩形坐标**。
- 恢复时先判断原显示器是否还在；副屏消失则把**整组**迁到主屏再重新分配，
  空间不足时保底最小尺寸并让组滚动。

## 目录

```
cmd/workspace/       Go 服务：HTTP API + 离线 CLI（同一套实现）
internal/model/      工作区文件 schema（Rect/Size/Monitor/Group/Doc）
internal/layout/     Save / Restore / Dock / Undock 的纯逻辑
internal/store/      原子落盘（临时文件 + rename）
internal/scenario/   演示拓扑与三窗场景
web/                 浏览器桌面（index.html / app.js / style.css）
test/checks.mjs      normal / counterexample / recovery 三组真实检查
```

## 启动

需要 Go ≥ 1.22、Node ≥ 18（Node 仅用于 `test/checks.mjs`，应用本身不依赖 Node）。

```bash
# 在仓库根目录：
go run ./cmd/workspace -addr 127.0.0.1:8765 -data ./workspace.json
# 浏览器打开 http://127.0.0.1:8765/
```

工作区文件默认写在 `./workspace.json`。删除它即可回到初始演示状态。
若当前环境禁止本地端口监听（部分沙箱会返回
`listen tcp 127.0.0.1:8765: bind: operation not permitted`），改用离线 CLI：

```bash
printf '{"scenario":"three-window","topology":"default"}' | go run ./cmd/workspace cli scenario
```

## 浏览器操作说明（等价于 cases.json 的抽象交互）

1. **显示器桌面**：`显示器` 卡片和画布上的屏幕都显示逻辑尺寸、倍率、主屏标记。
   屏幕右下角同时给出 `逻辑 · 倍率 · 物理` 预览——物理值只是显示，不写回坐标。
2. **拖拽独立窗口**：按住标题栏拖动，坐标按整逻辑像素吸附并即时显示。
   松开后通过 `PUT /api/workspace` 保存，服务端不会乘以倍率。
3. **三窗停靠**：点工具栏 `三窗停靠演示` 依次执行——
   - 三个窗停靠成一组（900 逻辑像素内按 33/33/33 分配，各最小 250×120）；
   - 模拟拔掉副屏：整组迁到主屏，不拆散；
   - 换成 600px 极小主屏：三窗各保 250 宽，组横向滚动；
   - 拆组中间窗：按它停靠前的独立逻辑矩形恢复。
4. **组内比例**：拖动组顶部的分隔条；最小值不可越过。松手后比例写回
   `groups[].ratios`（比例之和为 1，与倍率无关）。
5. **拆组**：双击任意已停靠窗口的标题栏，窗口回到自己的 `float` 矩形。
6. **模拟拔插**：
   - 顶部 `场景` 选择 `拔掉副屏（只剩主屏）` → 触发整组迁移，状态栏给出迁移提示；
   - 选回 `双屏（1x + 2x）` → 逻辑坐标不动（重新插回不漂移）；
   - 独立的 `主屏倍率` 选择器只改显示器元数据，保存后同样不会重写矩形。
7. **反复保存恢复**：点 `保存` → `恢复 / 重载`，或在同一画布切换倍率多次；
   `工作区文件（逻辑像素）` 卡片可直接看到 JSON 中一直是原值。

`窗口` 的标题栏高度是 32 CSS 像素、最小宽度同为 32，独立窗口在拖动和恢复时
都被限制为“左上 32×32 标题条始终在屏内”。

## API

| 方法 | 路径 | 作用 |
| --- | --- | --- |
| GET/PUT | `/api/workspace` | 读/原子写工作区文件（PUT 前做完整 Restore 校验） |
| GET | `/api/layout?topology=&scale=` | 用当前文件恢复，返回布局（`groups/floats/notices`） |
| POST | `/api/scenario?scenario=three-window&topology=` | 重置为三窗演示并落盘 |
| POST | `/api/windows/dock` | `{"window","group","position":"left|right"}` |
| POST | `/api/windows/undock` | `{"window"}`，恢复独立矩形 |
| GET | `/api/monitors` | 已保存的显示器列表 |
| GET | `/api/health` | 存活检查 |

`topology` 取值：`default`（双屏 1x+2x）、`single`（仅主屏 1x）、
`unplug`（仅主屏 2x）、`narrow`（900px）、`small`（600px）。

### 离线 CLI（与 HTTP 共用同一套 Go 实现）

```bash
echo '{"doc": <Doc>, "topology":"small"}' | go run ./cmd/workspace cli layout
echo '{"doc": <Doc>, "file":"workspace.json", "scales":[1,2]}' | go run ./cmd/workspace cli roundtrip
```

## 检查

```bash
node task_support/check-inputs.mjs   # 材料完整性
node task_support/run-checks.mjs     # normal / counterexample / recovery 全部真实断言
go test ./...                        # Go 单元 + HTTP handler 测试
```

`test/checks.mjs` 的每组都通过真实 Go 二进制（`go build` 后的 `cli` 通道）执行：

- **normal**：`rect=100,50,400,300` 在 1x/2x 之间 10 轮以上 save→load→restore，
  逻辑矩形与磁盘 JSON 均不变；`2x` 屏幕宽度仍是 1280 逻辑像素。
- **counterexample**：三个最小宽 250、可用宽 600 → 每窗严格 250，`scroll_x=true`，
  无零宽窗口；迁移到 600px 屏同样保底。
- **recovery**：保存时组停在已消失的 `m2` → 整组在同一主屏、子窗连续不拆散、
  有迁移提示；重新插回副屏后逻辑矩形不动；拆组后的窗口独立保存恢复无漂移。

浏览器端的等价演示步骤见上一节；交互测试也可由 `三窗停靠演示` 按钮一键重现。
