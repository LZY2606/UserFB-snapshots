# 运行说明：手写应用笔压设置

## 1. 启动应用（Go 服务，内嵌浏览器静态资源）

```bash
go run ./cmd/penapp -addr 127.0.0.1:8080 -data ./data
```

- `-addr`：监听地址，默认 `127.0.0.1:8080`
- `-data`：设备配置持久化目录，默认 `./data`，配置以原子写方式保存为 `config.json`
- 前端为原生 HTML/CSS/ES Module，已通过 `go:embed` 打进二进制，启动后浏览器打开 <http://127.0.0.1:8080/>

也可以先构建再运行：

```bash
go build -o penapp ./cmd/penapp
./penapp -addr 127.0.0.1:8080 -data ./data
```

## 2. 浏览器操作说明

页面即独立的笔压设置页，分六个区块：

1. **设备**：设备 ID 是显式字符串（不做浏览器硬件指纹推断）。输入新 ID 点“添加设备”，在下拉框切换当前设备；每支笔各自保存一套曲线与阈值。
2. **响应曲线编辑（草稿）**：
   - SVG 曲线上直接拖动控制点；两端 (0,0)/(1,1) 固定不可拖；可用按钮加/删点、把草稿恢复为已发布版本。
   - 规则：输入严格递增、输出不减、数值均在 0–1、点间线性插值。
   - 非法拖动会**保留为草稿**（红色虚线 + 错误列表），发布按钮保持禁用，不会发布半条曲线。
3. **接触阈值**：分开的 press/release，press 必须严格大于 release；非法时发布按钮禁用。点“发布新版本”后，服务端生成新的单调版本号，**只影响下一笔**。
4. **手写板（Pointer Events）**：在画板上 PointerDown 起笔，按下瞬间冻结该笔的曲线与阈值版本；书写中保存新设置或切换设备都不改变这笔；压力跌过 release 只翻转接触状态。`pointercancel` 的笔划不计入历史。四个读数实时区分**原始压力 / 映射压力 / 接触状态 / 配置版本**。
5. **逐样本数值回放**：输入逗号分隔的原始压力样本，逐行显示原始压力、映射压力、接触状态、配置版本；无平滑滤波、无图像处理。
6. **完整笔历史**：仅列出 PointerUp 正常结束的笔，取消的笔划不出现。

### 保存回复乱序的表现

服务端每次保存要求携带 `expectedVersion`（乐观并发）：旧回复基于过期版本时返回 `409`，绝不覆盖已发布的新配置；前端另外记录已知最新版本，迟到的旧回复会被标记“旧回复晚到，已忽略”。

## 3. 没有笔设备时：随包脚本

脚本复用浏览器同一套纯逻辑模块（曲线映射、接触状态机、笔划生命周期），不接任何厂商 SDK：

```bash
# 内置演示剖面（含一笔正常结束 + 一笔取消，后者不进历史）
node tools/simulate-pen.mjs

# 自定义参数
node tools/simulate-pen.mjs --press 0.2 --release 0.1 \
  --curve '[[0,0],[0.5,0.2],[1,1]]' --samples '0.21,0.15,0.11,0.09'

# 使用已发布的配置快照 JSON
node tools/simulate-pen.mjs --config ./data/snapshot.json
```

## 4. 测试与检查

```bash
# 材料完整性
node task_support/check-inputs.mjs

# 应用检查入口：test/checks.mjs 三组（normal/counterexample/recovery），
# 每组调用真实 JS 实现并 spawn 真实 go test
node task_support/run-checks.mjs

# 仅跑 Go 侧全部测试（含 httptest 进程内集成测试，无需监听端口）
go test ./...
```

## 5. HTTP API 摘要

| 方法 | 路径 | 说明 |
| --- | --- | --- |
| GET | `/api/devices` | 设备列表 |
| GET | `/api/devices/{id}` | 该设备最新已发布配置 |
| GET | `/api/devices/{id}/history` | 全部已发布版本 |
| GET | `/api/devices/{id}/versions/{v}` | 指定历史版本（在途笔划固定引用） |
| POST | `/api/devices/{id}/config` | 发布新版本，body 含 `expectedVersion`；过期返回 409 |
