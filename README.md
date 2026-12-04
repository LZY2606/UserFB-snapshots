# DragonBones C++ 运行时 — 显式换装渐隐（Display Dissolve）

本仓库是 DragonBones C++ 5.6 运行时的精简构建环境，附带 RapidJSON 头文件与
`task_support/` 无窗口测试脚手架。本次任务在运行时内部加入了 Slot 级别的
多分支换装渐隐能力：旧网格保存切换瞬间的局部形变快照、之后每帧按当前骨骼
重新蒙皮，新网格继续接收原有 FFD 时间线；无窗口适配器通过
`Slot::getRenderBranches` 消费自有的骨架空间顶点与三角形索引。

## 构建与验证

需要系统 C++17 编译器与 `ar`（macOS 上为 Apple Clang）。

```bash
# 仅构建运行时与原骨架基线（task_support/rig.json）
bash task_support/run.sh baseline

# 完整目标：重编运行时 -> 编译并运行 tests/display_dissolve.cpp
# （Geometry/Redirect/Lifetime 三组 TASK_CHECK）-> 编译并运行
# examples/display_dissolve.cpp -> 运行原基线
bash task_support/run.sh target
```

`task_support/run.sh target` 会校验测试输出中存在：

```
GROUP Geometry cases=... checks=... COMPLETE
GROUP Redirect cases=... checks=... COMPLETE
GROUP Lifetime cases=... checks=... COMPLETE
TARGET_COMPLETE cases=16
```

测试文件 `tests/display_dissolve.cpp` 只包含 `task_support/check.h` 并导出
`task_cases` / `task_case_count`，不写 `main`（由 `task_support/driver.c`
提供）。`examples/display_dissolve.cpp` 是独立示例，实际打印每个分支的
权重与三角顶点坐标。原 `task_support/baseline.cpp` 与 `rig.json` 的行为
保持不变。

## 公共 API

两个方法都在 `dragonBones::Slot` 上（`DragonBones/src/dragonBones/armature/Slot.h`）：

```cpp
// 从当前可见分支权重开始，在 seconds 秒内线性过渡到 index。
// index == -1 表示透明目标（不产生绘制项）。
// 成功后 slot->getDisplayIndex() 立即等于 index。
bool transitionToDisplay(int index, float seconds);

// 收集该槽当前要绘制的分支（按首次加入顺序）。不推进动画；
// 失败（槽已释放等）时不修改 out。
bool getRenderBranches(std::vector<SlotRenderBranch>& out) const;
```

`SlotRenderBranch` 定义在同一头文件，字段为：

| 字段 | 含义 |
| --- | --- |
| `const DisplayData* displayData` | 原 DisplayData 身份（指向共享 ArmatureData 缓存中的数据，两个角色可据此识别同一外观） |
| `float alpha` | 当前分支权重，范围 [0,1]，适配器据此做透明度混合 |
| `DisplayType displayType` | `Image` 或 `Mesh` |
| `const TextureData* texture` | 关联纹理数据（无纹理 mesh 可为空） |
| `std::vector<float> vertices` | **分支自有**的骨架空间 x/y 交错顶点（mesh 每顶点一对；image 为四个角点），不借用运行时下一帧会改写的数组 |
| `std::vector<int> triangles` | 三角形顶点索引，每三个一个三角形，索引指向 `vertices` |
| `std::vector<float> uvs` | 可选的原始 UV（数据纹理空间 x/y 交错）副本 |

适配器按 `Armature::getSlots()` 的顺序逐槽调用 `getRenderBranches`，同一槽
的所有分支作为一组消费，不会穿插到其它槽之间；槽的 zOrder/排序逻辑未改动。

## 坐标与求值约定

- 全部分支顶点位于 **Armature（骨架）坐标系**，与 `Bone::globalTransformMatrix`、
  `Slot::globalTransformMatrix` 同一空间；运行时默认 `DragonBones::yDown = true`
  （y 向下，与导出 JSON 一致），尺度为普通 DragonBones 单位（测试容差 2e-4）。
- **Image**：输出 4 个角点，角点顺序与上游 `reference/SFMLSlot.cpp` 一致：
  `0=(0,0) 1=(0,H) 2=(W,0) 3=(W,H)`，三角形为 `(0,1,2)` 与 `(1,2,3)`。
  尺寸取关联 `TextureData` 的 `frame`（存在时用 `frame.width/height`），
  否则用 `region.width/height`（`rotated && frame==nullptr` 时交换宽高）。
  pivot 完全沿用 `Slot::_updateDisplayData` 的现有约定：
  `pivot = image.pivot * 宽高 * (atlas.scale * armature.scale)`，
  有 frame 时再加上 `frame.x/y * scale`；最终骨架坐标为
  `M_slot * (corner - pivot)`，等价于参考适配器在矩阵平移中减去 `M*pivot`。
  没有真实 `TextureData`（`ImageDisplayData::texture == nullptr`）时
  `transitionToDisplay` 返回 false。
- **Mesh（带权蒙皮）**：按 `WeightData` 的每顶点骨数/骨索引/权重，使用当前
  `Bone::globalTransformMatrix` 做与 SFML 参考相同的加权矩阵求值：
  `pos = Σ wᵢ · M_bone · (bindLocalᵢ + deformΔᵢ)`。bindLocal 来自解析期
  经 `slotPose` 与 `bonePose` 逆矩阵烘焙的权重浮点数据；`deformΔ` 来自
  运行时 FFD 形变缓冲（带权网格按“每个影响一对 x/y”的布局索引）。
- **Mesh（未蒙皮）**：`pos = M_branch · (rawVertex * armatureScale + ffdDeform)`，
  其中 `M_branch` 由该 DisplayData 自身 transform、Slot offset 与父骨骼
  全局矩阵组成（mesh 的 pivot 按运行时约定为 0）。
- 每个分支的矩阵在求值时用**当前父骨骼矩阵**现场组合，因此即使
  `displayIndex == -1` 导致 `Slot::update` 提前返回、Slot 自身矩阵未刷新，
  离开中的 image/未蒙皮分支仍跟随最新骨骼（例如改 bone offset 后
  `invalidUpdate` + `advanceTime(0)`）。

## 过渡权重语义

- 每次调用都以**当时可见的分支权重**为起点，在 `seconds` 秒内线性移向
  目标权重（目标=1，其余=0）。插值在调用时捕获的起点权重与固定终点之间
  进行，并按累计时间计算进度，因此“单次大步”与“相同总时长的小步”得到
  相同权重（浮点下按相同累加/进度公式）。
- 例：A→B 经过一半时 `A=0.5 B=0.5`；此时再切 C，调用瞬间为
  `A=0.5 B=0.5 C=0`，新过渡过半后为 `A=0.25 B=0.25 C=0.5`。
- 新目标从零权重加入；分支按**首次加入顺序**输出；过渡结束后权重为 0 的
  分支被删除并释放其快照；透明目标 `index=-1` 不创建绘制项。
- 重选仍存在的 DisplayData 身份时复用同一分支对象与当前 alpha，不会产生
  第二个同名/同身份分支；该分支恢复使用当前 FFD 时间线采样（其旧快照在
  本次调用前保留）。若重选的就是当前活动目标，则始终保持实时形变。
- `seconds == 0` 立即换装并结算。负数、非有限时长（NaN/Inf）、越界索引、
  不支持的显示返回 false，且显示索引、当前分支与过渡进度均不变。
- 过渡时间只按 `Armature::advanceTime(float)` 的**非负实参**累计
  （负数/NaN 按 0 处理，零步只刷新姿态），不经过 `Animation.timeScale`。
  过渡期间动画的 SlotDisplay（displayIndex）时间线不会改写本槽索引；
  其它骨骼动画、FFD、槽排序照常推进。

## 生命周期与隔离

- 离开活动目标的 mesh 分支在切换提交前复制当时的 `_deformVertices->vertices`
  作为局部形变快照；之后不再读取 FFD 缓冲，但 `getRenderBranches` 每帧用
  当前骨骼重新蒙皮——手臂继续动作时旧衣服跟着骨骼运动，不会冻结世界坐标。
- 不同 mesh 的顶点数、骨权重、三角拓扑各自独立，求值始终按分支自己的
  `VerticesData` 偏移/布局解释，不会用新 mesh 的 deform 缓冲解释旧 mesh。
- 分支状态是每个 Slot 实例私有；共享同一 `ArmatureData` 的多个角色
  （同一工厂/缓存构建的多个 Armature）共享 DisplayData 身份指针但权重、
  快照与姿态互不影响，共享缓存不会被关闭或清空。
- `Slot::_onClear`（Armature dispose 经对象池回收、工厂清理、Slot 复用）
  会清空全部分支与过渡控制器；`Slot::setDisplayList({})` 清空显示列表时
  也会清掉过渡状态；对象池复用后的新 Slot 从单一当前显示分支的干净状态开始。

## 支持范围

- 支持：普通 `Image`（必须有真实 `TextureData`）、`Mesh`（带权蒙皮与
  未蒙皮两种，任意顶点/三角拓扑、两骨及以上权重、非单位 slotPose/bonePose、
  FFD 形变）。
- 不做：`childArmature`（Armature 显示）、`Path`、遮罩、BoundingBox 等；
  这些索引在 `transitionToDisplay` 中按“不支持的显示”拒绝并保持状态不变，
  运行时原有的适配器回调与旧调用行为继续保留。

## 改动文件

- `DragonBones/src/dragonBones/armature/Slot.h` / `Slot.cpp`：
  `SlotRenderBranch`、`transitionToDisplay`、`getRenderBranches`、分支状态机、
  权重推进与几何求值；`_setDisplayIndex` 的过渡期间动画索引保护；
  旧 `setDisplayIndex` / 空显示列表的状态对账；`_onClear` 清理。
- `DragonBones/src/dragonBones/armature/Armature.cpp`：
  `advanceTime` 用原始实参驱动各 Slot 的 `_advanceDissolve`。
- `tests/display_dissolve.cpp`：Geometry / Redirect / Lifetime 三组共 16 个
  用例，使用真实 `Armature::advanceTime` 与独立 RapidJSON 矩阵参照。
- `examples/display_dissolve.cpp`：无窗口适配器用法与权重/三角顶点输出。
- 本 README。
