# folds.createPanelFold — 闭环刚性面板折叠会话

为 JSCAD `geom3` 增加的刚性板折叠建模预览能力。每个源多边形视为一块零厚度、
凸的刚性板；`hinges` 指定的共边是铰链；根板固定为 identity 变换。驱动角沿
连续路径变化时，会话用预测/校正延续求解同一装配解支上的闭合几何，支持板网中
的非树环、多环共享板与非平行铰链轴。

仅使用 Node 标准库与随附的 `@jscad/modeling` 源码，没有新增 npm 依赖。

## 文件

- `rigidPanelState.js`：`RigidPanelState` 求解状态类（`module.exports = RigidPanelState`）。
  会话的 `solver()` 返回构造时创建的同一个持久实例，所有延续计算都在该状态上进行。
- `createPanelFold.js`：`createPanelFold(source, { root, hinges })` 会话工厂。
- `index.js`：`folds` 操作模块入口，导出 `createPanelFold` 与 `RigidPanelState`。
- 建模主入口 `src/index.js` 暴露 `model.folds.createPanelFold`，与
  `require('./operations/folds').createPanelFold` 是同一函数引用。

## 快速使用

```js
const model = require('@jscad/modeling') // 本仓库内即 packages/modeling/src
const { squareTube, hinges } = require('../../../task_support/fixtures.cjs')

const session = model.folds.createPanelFold(squareTube(), { root: 0, hinges: hinges() })

const result = session.advance(
  [{ hinge: 0, angle: Math.PI / 3 }],
  { tolerance: 1e-9, maxIterations: 100, maxSteps: 128, maxAngleStep: 0.1 }
)
// result.ok === true; session.version() 已递增

const geom = session.geometry()          // 独立拥有的当前姿态 geom3（identity 输出变换）
const matrices = session.panelTransforms() // 每面一个列主序 16 项矩阵（rest -> world）
const angles = session.angles()          // 按 hinges 顺序的有符号二面角
session.solver().diagnostics()          // { closureResidual, angleResidual,
                                        //   iterations, acceptedSteps, converged }
```

## 输入约定

- `source` 是 geom3 形态对象：`polygons` 为 1..24 个有限、凸、正面积平面多边形，
  每面 3..8 个角；可带 `color`，每个多边形可带 `color`；可带惰性 `transforms`
  （有限、可逆；允许全局非均匀缩放与剪切，物化后板面仍须合法）。
- 构造时先把源几何深隔离（复制顶点、颜色与变换矩阵），再在**私有快照**上调用
  `geom3.applyTransforms` 物化惰性变换。调用方的源模型、其多边形缓存
  （包括 `poly3.plane` 写入的 `plane`）不会被写穿；构造后修改源数组或 hinges
  记录也不影响会话。
- `hinges` 最多 48 项，每项 `{ a, b, edgeA, edgeB }`：
  - `a`、`b` 是两个源多边形下标，`a !== b`，图必须连通且 `root` 合法；
  - `edgeA` 是 `a` 面有向边的**起始角下标**（边为 `edgeA -> (edgeA+1) % n`），
    `edgeB` 同理；
  - 同一面边最多属于一个铰链；未列出的接触边不会自动成为铰链；
  - 端点按**交换对应**严格重合：`a` 边起端 == `b` 边末端，`a` 边末端 == `b` 边起端；
    边长非零。

## 铰链方向与角度符号（重要）

- 铰链轴方向由 **`a` 面 `edgeA` 从起端到末端**的有向边定义，单位化后随 `a` 板的
  刚体变换运动。因此调换记录里的 `a/b`（或改用相反方向的边）会改变角度符号。
- 面法线取物化 rest 多边形原绕序的单位法线（Newell）。
- 有符号二面角为

  ```
  phi = atan2( axis . (n_a × n_b), n_a . n_b )
  ```

  取值 `(-pi, pi]`，**正负号保留，不使用绝对值**。测试与诊断都按同一公式从返回
  几何独立重算。

## 运动学与闭合

对铰链图取一棵以 root 为根的生成树。每个树铰链角度 `phi[h]` 通过精确的转动副
关系确定子板位姿：

```
T_b = T_a · H_h(phi[h])
H_h(phi) = 绕 a 面 rest 铰链直线（锚点 = a 边起端，方向 = a 有向轴）
           旋转 (phi - phi0[h]) 的刚体变换
```

其中 `phi0[h]` 是 rest 姿态下用同一公式算出的初始角。若记录方向使子板是 `a`
侧，则反向使用 `H_h^{-1}`。root 的矩阵恒为 identity；所有面板只接受同一个
proper SE(3) 变换（旋转正交、`det = +1`，不含剪切/缩放），边长与对角线天然保持。

非树铰链（环）不进入前向运动学，而是构造六维相对位姿闭合残差
（旋转向量 3 分量 + 按 `D = max(1, rest 包围盒对角线)` 归一的平移 3 分量），
再加上每个驱动角的硬等式残差，用中心差分 Jacobian + 阻尼 Gauss–Newton
（法方程 + 部分主元高斯求解 + 回溯线搜索）求解。系统对冗余/超定约束按最小二乘
处理，但**只有真实残差达到容差才接受**；软拟合不会被当作成功。

## advance 与延续规则

`advance(targets, options)` 的 `targets` 是本段硬驱动的**绝对角度**数组
`{ hinge, angle }`；不在列表中的铰链角自由，由闭合机构与延续决定。

- 参数：`tolerance`（正有限，默认 `1e-9`，同时约束归一化闭合残差与驱动角误差，
  刚性误差要求 `<= 1e-9`）、`maxIterations`（正整数，默认 100，整次调用的非线性
  校正迭代总预算）、`maxSteps`（正整数，默认 128，接受的延续子步预算）、
  `maxAngleStep`（`(0, 0.25]`，默认 `0.1` 弧度）。
- 路径：对每个驱动铰链，从**上一次成功姿态的当前角**到目标做线性参数路径。
  每个子步先做切向预测（线性化约束系统求路径切向步），再做固定路径参数的
  预测/校正；每个**被接受**子步的**全部**铰链角变化都不超过 `maxAngleStep`，
  超标则缩短步长重试。
- 延续始终从上次成功姿态出发，沿同一局部解支前进；不会独立重求后跳到另一个
  装配支。重复同一目标（差异小于求解精度）或空目标 `[]` 合法：保持原姿态，
  仍提交一个新版本（0 次校正）。
- 成功时完整提交最终状态，`version()` 加一；`geometry()`、`panelTransforms()`、
  `angles()` 与 `solver().diagnostics()` 此后反映新姿态。
- 失败（冲突驱动、无正则闭合解、秩变化、迭代/步数预算耗尽、最终残差不达标等）
  返回 `{ ok: false, reason, diagnostics }`，`reason` 非空；**整段路径不发布任何
  中间姿态**：版本、几何、矩阵、角度与 `solver().diagnostics()` 都保持上一次成功
  的值，返回对象可携带本次失败的真实诊断。失败后给一个合法目标即可从旧版本继续。
- 非法参数（重复 hinge、非有限/越界角、非法 option 等）抛 `TypeError`/
  `RangeError`，且不改变已提交状态。

## 使用范围（正则路径假设）

本实现面向**远离 `±pi` 角度分支切口与机构秩变化的正则可行路径**：

- 支持的驱动路径上所有铰链角位于 `(-pi + 0.05, pi - 0.05)` 附近的安全区间，
  不跨越 `atan2` 的 `±pi` 切口；角度以连续解支值参与延续。
- 驱动与闭合约束在当前解支上局部唯一；允许其他装配支存在，但会话只延续构造时
  的 rest 支。
- 不处理奇异起点、秩变化/机构锁死处的越界运动、物理动力学、自碰撞与板厚。
- 预算不足或目标在该解支上不可达时明确返回失败；调用方应缩小步长、拆分路径或
  更换目标，而不是依赖软拟合结果。

## 返回数据的所有权与缓存

- 每次 `geometry()` 都新建 geom3、多边形、顶点数组与颜色数组；输出 geom 的
  `transforms` 为 identity，所有点属于当前姿态。返回对象、嵌套坐标、颜色与
  `panelTransforms()` 的 16 项数组均可由调用方修改而不影响会话。
- 新多边形是全新对象，不携带旧板面的 `plane` 缓存；因此
  `measureArea`、`poly3.plane`、`geom3.toPolygons` 以及对返回几何再做普通
  `transform` 都能直接消费，且旧快照始终表示其被创建时的姿态。
- 两个会话可以交错推进：状态全部保存在各自的 `RigidPanelState` 实例中，
  模块级无可变求解状态。

## 测试与示例

- `task_tests/panel_fold.cjs` 导出 `cases` 数组（`kinematics` / `continuation` /
  `geometry` 三组），由 `task_support/panel_checks.cjs` 计数执行；覆盖菱形筒
  独立解析解、非平行铰链空间板网、多环共享板、冲突目标、失败回退、输入隔离、
  惰性变换、颜色、旧快照与双会话交错。
- `examples/panel_fold.cjs <output-dir>` 真实推进菱形筒，写出
  `folded.obj`、`restored.obj`、`trajectory.json`。
- `bash task_support/run.sh target` 会检查并加载本模块、运行固定 API 消费者、
  三组测试与示例，最后联跑原有建模生产路径（baseline）。
