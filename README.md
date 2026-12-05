# Horde3D 双动作根运动播放器（RootBlendPlayer）

本仓库在 Horde3D 引擎中新增了一个 **C++14 双动作根运动播放器**：两份共享的
`AnimationResource` 各自提供 fps、相位和有符号播放速率，按绝对秒数的混合权重键在两个动作
之间混合；播放器不插值两份根坐标，而是先把每个动作周期根轨道的 **body 速度与偏航角速度**
按播放速率换算，再按 `(1-w, w)` 混合，最后从给定的起始世界刚体位姿出发积分出世界根轨迹，
并把积分结果应用到模型的根关节上。其余骨骼仍然走引擎现有的**同层、非加性**动画阶段局部
TRS 混合，JointNode、inverse-bind 调色板、morph 与软件蒙皮全部由引擎既有路径更新。

不接窗口、不使用 GPU、不引入任何新的第三方库；测试与示例都在 Null 渲染设备
（`h3dInit(256)`）下以程序生成的 H3DA/H3DG 数据运行。

## 新增文件

| 文件 | 说明 |
| --- | --- |
| `Horde3D/Source/Horde3DEngine/egRootBlend.h` | 公开接口：`RootBlendActionDesc`、`RootBlendWeightKey`、`RootBlendWorldPose`、`RootBlendPlayer` |
| `Horde3D/Source/Horde3DEngine/egRootBlend.cpp` | 轨道校验、精确导数、分段高精度积分、场景应用与解绑实现 |
| `tests/root_blend.cpp` | 15 个用例，按 `twist / integration / pose / lifecycle / invalid` 五组注册到 `task_support/driver.c`（无 `main`） |
| `examples/root_blend.cpp` | 最小双动作调用示例，编译运行后打印 `ROOT_BLEND_EXAMPLE_OK` |

`task_support/CMakeLists.txt` 已通过 `file(GLOB ... *.cpp)` 把新实现编入真实引擎静态库，
无需修改构建脚本。

## 构建与验证

```bash
# 构建真实引擎 + 原 baseline（阶段动画 / morph / CPU 蒙皮检查）
bash task_support/run.sh baseline

# 构建引擎与新增实现，编译并运行 tests/root_blend.cpp（driver.c 提供 main）
# 以及 examples/root_blend.cpp，并校验五组输出与 TARGET_COMPLETE
bash task_support/run.sh target
```

`target` 模式等价于：先 `task_support/build.sh`（CMake + Release，构建
`motion_baseline` 及其依赖的 `Horde3D` 静态库），然后用 C++14 直接编译
`tests/root_blend.cpp task_support/driver.c` 并链接
`.task-build/CMakeFiles/Horde3D.dir` 下的全部引擎对象，再编译运行
`examples/root_blend.cpp` 与测试二进制。测试输出格式为
`CASE <group> <name> checks=<n>` /
`GROUP <group> cases=<n> checks=<n> COMPLETE` /
`TARGET_COMPLETE cases=<n>`。

## 快速使用

```cpp
#include "egRootBlend.h"
#include "Horde3D.h"
#include "egModules.h"
#include "egAnimation.h"

// 引擎初始化（无头测试使用 Null 后端 256）
h3dInit( static_cast<H3DRenderDevice::List>( 256 ) );
h3dSetOption( H3DOptions::FastAnimation, 0.0f );

H3DRes animA = /* h3dLoadResource 加载的 H3DA */;
H3DRes animB = /* 另一份 H3DA，也可以与 A 相同 */;
H3DNode model = /* h3dAddModelNode(...) */;

Horde3D::RootBlendActionDesc a;
a.animation = static_cast<Horde3D::AnimationResource *>(
    Horde3D::Modules::resMan().resolveResHandle( animA ) );
a.fps   = 12.0;      // 资源每秒帧数，必须为有限正数
a.phase = 0.0;       // 动作时间相位（秒），可为负
a.rate  = 1.0;       // 有符号播放速率（动画秒/真实秒），0 为冻结，负为倒放

Horde3D::RootBlendActionDesc b;
b.animation = /* ... animB ... */;
b.fps = 18.0; b.phase = 0.0; b.rate = 1.0;

const Horde3D::RootBlendWeightKey keys[] = {
    { 0.0, 0.0 },   // 绝对秒；时间严格递增；weight 是“第二动作”的 w，范围 [0,1]
    { 0.5, 0.2 },
    { 1.5, 0.8 },
    { 2.5, 1.0 },
};

Horde3D::RootBlendWorldPose start{ /* yaw, x, y, z */ 0.0, 0.0, 0.0, 0.0 };

Horde3D::RootBlendPlayer player;
if( !player.init( model, "root", a, b, start, keys, 4 ) ) { /* 见“失败语义” */ }

for( double t = 0.0; t <= 30.0; t += 0.1 )
{
    player.evaluate( t );                 // 求值并应用到场景（可乱序、倒查、交错）
    Horde3D::RootBlendWorldPose w;
    player.getWorldRoot( w );             // 读取最近一次成功求值的世界根（double）
}

player.unbind();   // 释放对模型 stage 0/1 的独占；之后普通阶段 API 可继续使用
h3dRelease();
```

示例 `examples/root_blend.cpp` 用程序生成行走/跑步两份 H3DA 与一个小蒙皮网格，完整演示
上述流程并打印每个采样时刻的世界根与场景图根关节平移。

## 输入约束（务必满足）

### 资源与寿命

- 两个 `RootBlendActionDesc::animation` 必须是**已加载完成的 `AnimationResource`**
  （`ResourceTypes::Animation` 且 `isLoaded()`），不能为 null，不能是其它资源类型。
- 播放器**不持有资源所有权**：在 `unbind()`（或播放器析构）返回之前，两份动画资源、
  模型节点及其全部子节点必须保持有效，且不能被 `h3dRemoveResource` / `release` /
  `h3dRelease` 卸载。共享动画资源**只会被读取，绝不会被改写**。
- 模型与根关节的生命周期同样必须覆盖播放器绑定区间；请先 `unbind()`/销毁播放器，
  再销毁模型或 `h3dRelease()`。

### 动作时序参数

- `fps`：有限（`std::isfinite`）且 **> 0**。H3DA 格式本身不存储 fps，由调用方按资源
  实际帧率提供。
- `phase`、`rate`：必须有限；`rate` 允许为 **0**（该动作根轨道导数为零）或**负数**
  （反向播放、可跨周期边界）。
- 动作时间约定为 `tau(t) = phase + rate * t`（秒），帧坐标 `s = tau * fps`。
- 每个动作按 `[0, (N-1)/fps]` 循环，`N` 是资源头中的总帧数且 **N ≥ 2**；最后一帧是
  周期端点，**不添加末帧到首帧的插值段**。循环圈号用 `floor(tau / T)` 计算
  （`T = (N-1)/fps`），因此负 phase / 负 rate 的取圈与跨圈正确。

### 根轨道内容

- 根关节名（`rootJointName`）必须是非空字符串，且是模型节点的**直接 `Joint` 子节点**
  （按名称匹配）；找不到即“缺根”失败。
- 根实体轨道必须完整：未压缩时帧数等于资源总帧数 `N` 且 `N ≥ 2`；单帧压缩的常量根
  轨道也接受（其根速度/角速度恒为 0）。
- 根轨道每帧只允许：**XZ 平面平移**（`transVec.y ≈ 0`）、**绕 Y 轴旋转**
  （四元数 `x ≈ z ≈ 0`，四元数非退化、分量有限；`q` 与 `-q` 视为同一旋转，最短弧
  nlerp 自动处理反号四元数）、**单位缩放**（`scale ≈ (1,1,1)`）。任何越界分量或
  非有限数据都会使 `init` 失败。
- 位置按帧间线性插值；旋转按 Horde3D `Quaternion::nlerp` 的**最短弧归一化线性插值**
  （点积为负时翻转目标四元数）。积分使用的角速度是该 nlerp 曲线关于真实秒的**解析
  导数**（已包含 `fps * rate`），不使用固定步长差分。

### 混合权重键

- `weightKeys` 与 `weightKeyCount` 描述第二动作的权重 `w(t)`；第一动作权重恒为 `1-w`。
- 每个键的 `time` 必须有限，且**严格递增**（相等或逆序即坏键）。
- 每个键的 `weight` 必须有限且在 **[0, 1]**。
- 相邻键之间对 `w` 做线性插值；查询时间落在键范围之外时**夹到首/末端值**。
- `weightKeyCount == 0` 且指针为 null 时，按常量 `w = 0`（仅第一动作）处理。
- 键时间使用与 `evaluate` 相同的绝对秒轴（从播放器时间零点起算）。

### 时间查询

- `evaluate(t)` 的 `t` 必须有限且位于 **[0, 30] 秒**；`t < 0`、`t > 30`、NaN、Inf
  均为越界/非有限查询，返回失败且不修改场景与缓存的世界根。
- 求值是**无状态从 0 积分到 t**，因此支持倒查时间、暂停（不调用即可）、多个播放器
  交错使用以及乱序查询；同一绝对时间重复查询结果逐位一致。

### 场景层级与刚体性

- 传入句柄必须解析为 `SceneNodeTypes::Model`。
- 根关节自身的当前局部变换，以及模型节点及其祖先链的合成世界变换，必须是**刚体变换**
  （3×3 旋转列正交、列长约为 1、行列式约为 1；允许任意平移与绕 Y/任意轴旋转）。
  父节点可以带任意刚体变换（示例使用平移 + 15° 偏航）。根或祖先带非均匀缩放/剪切时
  `init` 失败。
- 根是模型的直接子关节；**其它旁支（如兄弟关节、网格）允许非均匀缩放**，播放器不会
  校验或改写它们。

### 阶段独占与解绑

- 绑定期间播放器独占模型的 **stage 0 与 stage 1**：`init` 会把两份动画以相同 layer
  （0）、非加性方式配置到这两个阶段，并在每次 `evaluate` 时写入与积分一致的帧时间和
  `(1-w, w)` 权重。调用方不应在绑定期间自行配置或驱动这两个阶段；其它 stage 不受影响。
- `unbind()`（及析构）会把 stage 0/1 清空（以 null 动画重新 setup），此后普通阶段
  播放（如 `h3dSetupModelAnimStage` + `h3dSetModelAnimParams` + `h3dUpdateModel`）
  可正常使用。`unbind()` 可重复调用，对未绑定播放器也是安全的。

## 数值方法与精度

- 对每个动作在给定绝对时间求周期根曲线 `G(u) = (R(u), p(u))` 的 body 速度
  `v = R(u)^T dp/dt` 与角速度 `omega = dyaw/dt`，均先乘入播放速率 `rate * fps`。
- 混合得到 `Omega(t) = (1-w) omega0 + w omega1`、`V(t) = (1-w) v0 + w v1`。
- 世界根 `W = (R(theta), x)` 从 `startWorld` 出发：
  `dtheta/dt = Omega(t)`、`dx/dt = R(theta) V(t)`，Y 始终保持起始值。
- 积分在**权重键、所有帧节点穿越、周期边界**处分段；每段内系数光滑，使用 double 的
  20 点 Gauss-Legendre 求积（theta 先积分，位置在求积节点用 `theta(t)` 耦合积分）。
  边界处速度不要求连续（周期接缝允许跳变）。
- 测试用独立的标量参照（事件分段 + 精细 RK4 / 独立 GL 求积）核对：0..30 s 内世界位置
  与朝向相对高精度参照误差 ≤ `2e-5`；同一时间一次查询与任意拆分查询一致 ≤ `2e-6`；
  乱序/重复查询逐位一致。
- 应用时把 double 世界根转为 float 矩阵，按 `rootRel = modelAbs^-1 * W` 换到根关节
  （模型直接子节点）的父坐标，写入 `JointNode::_relTrans`，随后重跑根 subtree 的
  `updateTree()`（重建 `_relModelMat` 与 inverse-bind 调色板）并调用
  `ModelNode::update(Geometry)` 走真实 morph + 软件蒙皮路径。没有另写专用蒙皮器。

## 失败语义（原子性）

- `init` 的所有校验（参数有限性、键合法性、资源类型/加载、根轨道约束、模型/根节点、
  刚体性）都在**触碰场景之前**完成；任一失败返回 `false`，播放器保持未绑定（若该对象
  此前已有成功绑定，失败的重新 init 不会破坏旧绑定），模型、阶段、节点变换与已有世界
  根均保持原样。
- `evaluate` 在参数/范围非法或积分失败时返回 `false`，且在任何场景调用之前返回，
  因此模型、阶段和最近一次成功的世界根缓存不变；失败后合法调用仍可继续。
- 每个 `RootBlendPlayer` 只操作自己的模型与阶段；两个模型/两个播放器互不污染
  （测试含双模型交错与失败隔离用例）。

## 测试覆盖（tests/root_blend.cpp）

- **twist**：反号/负单位四元数的最短弧方向与解析锚点（-30°/-60°、线性位移重建）、
  四元数整体取反轨迹不变、不同 fps + 非零相位对照独立参照。
- **integration**：30 s 时变权重下转弯、乱序绝对查询、重复查询逐位一致、任意拆分
  一致性；负速率 + 非零相位反向跨圈（含精确接缝时刻）；权重键夹取与 0/30 s 边界。
- **pose**：带刚体变换的父节点、非单位 inverse-bind（含旋转矩阵）、根/子关节调色板、
  morph 开关、软件蒙皮顶点与独立标量世界顶点参照、旁支非均匀缩放；双模型顶点隔离。
- **lifecycle**：解绑后普通阶段恢复（帧 1.5 插值 y=3）、交错/倒查/暂停、同对象失败后
  恢复与重新绑定、堆对象析构解绑。
- **invalid**：非法参数矩阵（空/错类型/单帧资源、fps≤0/NaN/Inf、phase/rate 非有限、
  起始位姿非有限、坏键、坏句柄）、非刚体父/根与嵌套缺根、越界查询后缓存保持、
  失败 init 不影响另一模型并可恢复。

测试通过 `task_support/check.h` 的 `TASK_CHECK` 与 `task_cases/task_case_count`
注册；`task_support/driver.c` 依次运行五个组并要求每组至少一个用例与检查。
