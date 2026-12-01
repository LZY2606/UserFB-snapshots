# DragonBones C++ 运行时
[README in English](./README.md)
## [DragonBones 公共库](./DragonBones/)
## 强烈建议使用 [DragonBones Pro](http://www.dragonbones.com/) 制作动画。

## 支持的引擎
* [Cocos2d-x](http://cocos2d-x.org/) - [如何在 Cococs2d-x 中使用 DragonBones](./Cocos2DX_3.x/)
* [SFML](https://www.sfml-dev.org/) - [如何在 SFML 中使用 DragonBones](./SFML/)

## 了解更多
* [DragonBones 官网](http://www.dragonbones.com/)

## 在线示例
[![PerformanceTest](https://dragonbones.github.io/demo/demos.jpg)](https://github.com/DragonBones/Demos)

## 分层 FFD 混合（Layered Deform Blending）

默认情况下 DragonBones 保持原有 FFD 行为：当多个动画状态驱动同一份网格时，
各个 `DeformTimelineState` 按遍历顺序直接写共享的 `DeformVertices` 数组，
最后遍历到的状态会覆盖其他状态的形变。

新增的分层 FFD 混合是按骨架实例开启的可选功能，在真实更新链
（`Animation` -> `AnimationState` -> `DeformTimelineState` ->
`LayeredDeformBlender` -> `DeformVertices` -> `Slot::_updateMesh`）上完成
layer 与权重归约，而不是覆盖：

```cpp
armature->setLayeredDeformBlending(true);          // 默认关闭
if (armature->getLayeredDeformBlending()) { ... }
```

* 只有非 additive、通过该槽 `displayControl` / `Slot::displayController`
  允许、且槽的父骨通过该状态 bone mask 的状态才参与。
* 参与者权重为 `AnimationState::weight * AnimationState::fadeProgress`
  （有限、非负）。`resetToPose = true` 且当前 mesh 没有显式 FFD 轨的状态
  以零形变参加并占用层权；其余缺轨状态不占权。Additive 状态不走这条新的
  FFD 路径，其他通道照旧。
* 按 layer 从高到低处理，初始剩余权重 `R = 1`。同层权重和 `S > 0` 时，
  贡献 `R * min(1, S) *`（该层按权重归一后的形变），随后
  `R *= 1 - min(1, S)`；`S == 0` 的层跳过，未分配的权重对应零形变。
  同层交换状态创建顺序结果不变。
* 各轨先各自保有独立采样值，最后才归约到最终 mesh。常量轨、播放已停止、
  `advanceTime(0)`、仅改 weight/fade/当前显示都会重新提交正确结果。
  一次 `advanceTime` 内的显示轨切换会先按原规则确定最终显示，再只合成该
  显示对应的 FFD，并在同一调用内生效；没有参与者时该 mesh 的 FFD 归零，
  不残留上一帧。
* 网格身份包含 `(DragonBonesData*, VerticesData::offset)`，不能仅凭槽名或
  offset 认定同一份网格。带骨权与未蒙皮 mesh、packed 稀疏前后段以及
  插值都经过同一展开逻辑兼容。
* `Slot::_updateMesh` 第一次收到的就是最终形变；结果未变时跳过重复上传。
  混合状态归属于 Armature 实例，销毁或对象池复用时清空；共享同一份
  `DragonBonesData` 的两个 Armature 互不串用。

### 混合与缓存的边界

* 切换只改变本实例的模式，不重启动画，也不重置动画时间，从下一次
  `advanceTime`（包括 `advanceTime(0)`）起生效；关闭后恢复原有
  last-writer FFD 链。
* 共享的 `DragonBonesData`、packed 数组、动画键以及共享资产缓存
  （`Armature::cacheFrameRate` / `AnimationData` 帧缓存）都不会被修改，
  也不会全局关闭共享缓存。开启分层模式的实例只会为自己的骨/槽/FFD 更新链
  绕开“同一缓存帧跳过更新”的短路，以保证 weight、fade、显示变化被重新
  计算；其他实例与共享缓存资产仍照常使用缓存。

示例见 `examples/layered_deform.cpp`（无窗口、无头环境下实际运行两动作
混合并写出 `LAYERED_FFD` 帧文件），测试见
`tests/layered_deform_target.cpp`（mix / topology / publication 三组）。
核心归约代码位于
`DragonBones/src/dragonBones/armature/LayeredDeformBlend.h/.cpp`。

Copyright (c) 2012-2018 The DragonBones team and other contributors.
