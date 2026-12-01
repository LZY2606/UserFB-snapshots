# Paired Motion Matching（无窗口联合检索 + 成对播放器）

在现有 Motion-Matching 代码库（`database.h` / `animation.h` / `character.h` /
`quat.h` / `vec.h` / `array.h` / `spring.h`）之上，新增了**两个角色共享同一
世界接触点**的联合检索与同步提交能力。所有实现仅使用 C++17 与标准库，
不依赖 raylib、现成动作数据或窗口。

## 新增/修改文件

| 文件 | 说明 |
| --- | --- |
| `paired_controller.h` | 成对控制器 API、配置、接触描述、播放器状态、结果与统计结构 |
| `paired_controller.cpp` | 联合分支限界检索、共享惯性化→双骨 IK→FK 校验流水线、原子提交、FK/蒙皮输出、SVG 无关的几何工具 |
| `checks/paired.cpp` | 用 `task_support/check.h` 注册 `search` / `contact` / `skinning` 三组共 12 个用例（不定义 `main`） |
| `examples/paired.cpp` | 程序化生成两份小动作库与蒙皮网格，输出多帧 `paired.svg` 并打印双手最大距离 |
| `README.md` | 本文件 |
| `database.h` / `animation.h` / `character.h` | 仅给头文件中的自由函数定义加上 `inline`（行为不变），使 `paired_controller.cpp`、`checks/paired.cpp`、`examples/paired.cpp` 多个翻译单元可以一起链接；`database_search` 等单角色 API 完全保持可用 |

## 构建与运行

```bash
bash task_support/run.sh baseline   # 只构建并运行既有生产基线（BASELINE_OK）
bash task_support/run.sh target    # 构建并运行 checks/paired.cpp 全部用例 + examples/paired.cpp + 基线
```

`run.sh target` 期望的输出标记（由 `task_support/driver.c` 与脚本 grep 校验）：

```
GROUP search    cases=5 checks=47 COMPLETE
GROUP contact   cases=6 checks=171 COMPLETE
GROUP skinning  cases=1 checks=105 COMPLETE
TARGET_COMPLETE cases=12
```

示例也可单独构建运行：

```bash
c++ -std=c++17 -O2 -I. paired_controller.cpp examples/paired.cpp -o example
./example [输出目录]          # 默认写 ./paired.svg；run.sh 传入 .task-build/demo
# 控制台打印：
# EXAMPLE_FRAMES=12
# EXAMPLE_MAX_HAND_DISTANCE=7.7e-06 (world units)
# EXAMPLE_SVG=.task-build/demo/paired.svg bytes=...
```

当前环境下全套检查实际结果：12 个用例、223 个 `TASK_CHECK` 全部通过；
两套不同骨架（5 骨 / 7 骨、不同臂长与根朝向）的蒙皮顶点与独立 4×4 矩阵链
参考的最大误差约 `3.6e-7`；连续 16 帧接触的独立矩阵链手腕误差最大约
`6e-6`，两手间距最大约 `4.5e-6`；`dt=0` 初始化时肘部位置变化为 0。

## 输入单位与坐标约定

- 长度单位由调用方决定，示例与测试使用**米**；时间单位为**秒**，固定
  `dt = 1/60`；`halflife > 0`（示例/测试用 `0.08~0.1` 秒）。
- `lambda`、`mu` 为两个**非负**权重，分别加权腕部世界位置项与速度项；
  `dt >= 0`（`dt=0` 是零时间过渡初始化特例），非法配置在 `activate()` 拒绝。
- 数据库帧保存**局部**骨变换：`bone_positions(f, b)` 是骨 `b` 相对父骨的
  局部偏移，`bone_rotations(f, b)` 是局部旋转；骨 0 为根。
- 每个角色有固定的**世界根放置** `root_position / root_rotation`。成对播放器
  把世界根放置安装到播放器的骨 0，因此对播放器直接做
  `forward_kinematics_full` 得到的就是共享世界坐标下的关节。
- 候选帧 `f` 的腕部世界位置/速度按“候选根对齐到当前世界根”的同一刚性映射
  计算（与惯性化锚点一致）：

  ```
  H(f) = root_pos + root_rot * inv(db_root_rot(f)) * (wrist_clip(f) - db_root_pos(f))
  V(f) = root_rot * inv(db_root_rot(f)) * wrist_clip_velocity(f)
  ```

  其中腕速度用现有 `forward_kinematics_velocity`（含父级速度与角速度项）。
- 三份骨编号 `shoulder/elbow/wrist` 必须构成直接父子链
  （`parents[elbow]==shoulder`、`parents[wrist]==elbow`）；骨长
  `L1=|bone_positions(f,elbow)|`、`L2=|bone_positions(f,wrist)|` 必须有限、
  为正且跨帧不变（关节缩放恒为 1，数据模型本身无缩放通道）。骨架可以不同，
  但该链与长度校验对每份库独立进行。
- 特征约定沿用现有 `database_search`：`db.features` 存放**已归一化**的
  `F`，`features_offset/features_scale` 描述原始查询 → 归一化查询的变换：

  ```
  q[k] = (query_raw[k] - features_offset[k]) / features_scale[k]
  F(i,k) = db.features(i,k)
  ```

  任一 `features_scale[k]` 为 0 或非有限、维度不匹配、骨架非法都会在
  `activate()` / `prepare()` 阶段拒绝，并保留原播放器状态。

## 接触状态与激活校验

`Contact` 包含固定的共享世界接触点 `point`、两条手臂各自**固定的世界弯曲
方向** `bend_a/bend_b`（活动期间接触点与弯曲方向都不变）。接触激活前，
调用方负责把两个播放器初始化为“两只手已经位于该点”的可达姿态（测试/示例
用同一套 `paired_lock_wrist` 双骨 IK 工具生成该姿态）。

`Controller::activate()` 依次校验，任一失败返回对应 `Status` 且**不修改任何
播放器状态**：

1. 配置合法：`dt>=0` 有限、`halflife>0`、`lambda/mu>=0`、各 eps 为正；
2. 接触点有限；两条弯曲方向有限且非零；
3. 两份库的特征/offset/scale/range 合法、scale 全部 `>0`；
4. 肩—肘—腕直接父子链合法、骨长正且跨帧一致；播放器尺寸与库一致、
   播放器根与声明的世界根放置一致；
5. 对每条手臂，用真实 FK 取肩 `S`、肘 `E`、腕 `W`，令
   `t = normalize(point - S)`：
   - 弯曲方向投影比 `r = |proj_perp(bend, t)| / |bend|` 必须
     `r >= 1e-4`（方向平行于 `t` 的退化情形拒绝）；
   - 初始肘相对肩的同平面投影 `E_perp = proj_perp(E-S, t)` 必须非零；
   - 归一化肘投影与归一化弯曲投影（弯支极向量 `pole = normalize(proj_perp(bend,t))`）
     的距离必须 `<= 2e-4`（`branch_eps`）；
   - 初始腕到接触点的 FK 误差必须 `<= 2e-4`（调用方提供的是已到位姿态）。

活动期间每次候选预演都复用**同一份**可达性/弯支/退化处理
（`paired_run_arm_step` → `ik_lock_and_verify`）：

- 可达区间（带 `1e-4` 裕量）：

  ```
  |L1-L2| + 1e-4 <= |point - S_preview| <= L1 + L2 - 1e-4
  ```

  不满足的帧对直接不可行；
- 重新计算弯曲投影比，低于 `1e-4` 或肘平面投影退化即拒绝；
- 运行现有 `ik_two_bone`（以投影后的 `pole` 为弯支、`max_length_buffer=0`，
  只写肩/肘局部旋转，**不挪根、不改骨长/缩放**），随后用真实
  `forward_kinematics_full` 复核：腕到接触点误差 `<= 2e-4`，且肘仍在指定
  弯支上（预览弯支保持阈值 `branch_keep_eps=1e-2`，用于容纳单遍 delta IK
  在近解种子上的约 `1e-2` 级求解残差；真正翻支的距离为 O(0.1~2)，仍被拒绝。
  激活时的初始弯支对齐仍严格使用 `2e-4`）。

`dt=0` 是特例：零时间初始化不做惯性推进、不重解 IK，直接把已有发布姿态
作为下一状态，保证逐分量复现原姿态、不改变已有肘部弯支（测试断言旋转完全
相等且肘位置变化 `<1e-6`）。正 `dt` 时，每一步从“上一次经 IK 后实际发布的
姿态与速度”初始化一次全新的惯性过渡（偏移清零，源为当前发布姿态，目标为
候选匹配帧 `i`），再用同一 `dt` 向候选的下一 tick 帧 `i+1` 推进，调用与正式
播放相同的 `inertialize_pose_transition` / `inertialize_pose_update`。

未激活接触时，原有单角色路径不受影响：`database_search` 仍可直接对每份库
独立检索（`checks` 的 `legacy_database_search_still_works` 与
`task_support/baseline.cpp` 持续验证）。

## 联合代价与候选资格

候选是两份库各一帧 `(i, j)`。每帧必须落在某个 range 内且**留有同一 range
内的下一 tick**：`range_start <= f` 且 `f+1 < range_stop`（即最后一帧
`range_stop-1` 与跨段帧不可选）。

令 `F_A(i)` / `F_B(j)` 为库中已归一化特征，`q_A` / `q_B` 为各自用
offset/scale 归一化后的查询，`H_A(i),H_B(j)` 为根对齐后的腕世界位置，
`V_A(i),V_B(j)` 为速度 FK 的腕世界速度，则联合代价为

```
C(i,j) = ||F_A(i)-q_A||^2 + ||F_B(j)-q_B||^2
       + lambda * ||H_A(i)-H_B(j)||^2
       + mu     * ||V_A(i)-V_B(j)||^2
```

平局按 `(i, j)` 字典序升序（代价比较使用同一 `(cost,i,j)` 键，搜索与穷举
oracle 完全一致）。联合最优是在**通过真实过渡预演的可行帧对**中取最小
`C`；不能用两次独立最近邻再修补代替——`joint_coupling_beats_independent`
用数值构造证明：各自特征最近的 `(0,0)` 因腕位置错位代价 `0.49`，而特征略差
但腕部对齐的 `(1,1)` 代价 `0.02` 才是联合最优。

## 分块界与搜索统计口径

搜索在帧对笛卡尔积上做最佳优先分支限界，复用并扩展现有分块 AABB
（`BOUND_LR_SIZE=64`、`BOUND_SM_SIZE=16`，界由 `database_build_bounds`
建立；若库未建界，`prepare` 会补建）。对一个块对 `(BA, BB)`，下界由各
非负项的可靠下界相加得到：

- 特征项：查询点到该块特征 AABB 的平方距离（与
  `motion_matching_search` 的盒距离相同），两份库分别求和；
- 腕位置项：预计算每个候选帧的 `H`，按同一 LR/SM 分块建立 3D AABB，
  取两盒间最近距离平方 `dH²`，贡献 `lambda * dH²`；
- 腕速度项：对 `V` 同样建盒，贡献 `mu * dV²`。

该下界对块内任意帧对都成立（浮点上留 `prune_margin=1e-5` 安全裕量）。
堆按下界升序处理：LR 块对展开为 SM 块对，SM 块对才枚举叶子帧对；叶子先算
精确代价，只有可能改进当前**可行**最优键的帧对才运行完整过渡预演
（惯性化 + IK + FK 复核）。块下界不可能优于当前可行最优时整块剪枝；堆顶
下界超过当前最优加裕量时停止。搜索全程只在播放器状态的**副本**上预演，
不修改当前状态。

`PairedSearchStats`（`Result.stats` / `Controller::last_stats()`）口径：

| 字段 | 含义 |
| --- | --- |
| `candidate_pairs` | 两份库合格候选帧数之积（满足下一 tick/range 条件的 `(i,j)` 总数），即未剪枝笛卡尔积大小 |
| `node_visits` | 实际计算过下界的块对节点数（所有 LR 块对 + 展开出的 SM 块对） |
| `cost_evals` | 在展开的 SM 叶子块中计算过精确联合代价的帧对数 |
| `pair_tests` | 真正运行完整双臂过渡预演（含惯性化/IK/FK）的叶子帧对数——`run.sh target` 的 2048×2048 预算用例断言 `pair_tests < 2047*2047/32`（实测 `8`，而总帧对数约 `4.19e6`） |
| `feasible_pairs` | 到达预演且双臂都通过可行性闸门的次数（受代价键提前跳过影响，不等于穷举可行数） |

小库用例（`joint_oracle_tie_tail_unreachable`、
`pruning_matches_exhaustive_medium`）在 `checks/paired.cpp` 内用独立
穷举循环对**每个**合格帧对调用同一个共享预演原语，得到 oracle 最优，再与
分块搜索结果比较 `(i,j,cost)`，覆盖：独立检索组合更差、最低原始代价帧对
不可达（FLIP 簇预演后 FK 误差 `~4e-2/1e-1` 被拒）、重复帧平局取小索引、
两段 range 的段尾（`stop-1` 不可选、`stop-2` 仍有下一 tick）、以及剪枝不
漏掉可行次优候选（64 帧分簇库 BB 与 3969 对穷举一致）。

## 提交与输出

`Controller::search` 返回最优可行帧对及两份**下一状态**（预演产生的
post-IK `Player`）与逐臂诊断 `ArmStepInfo`。`Controller::commit(result, out)`
在两个实时播放器的副本上**重跑同一条共享流水线**，双臂都成功后才一次性
安装两个状态——两人一起切换，不存在先发布一个角色再等另一个的中间态；
若正式重跑失败则两个当前状态都保持不动。随后 `render()` 对两套已提交局部
姿态做真实 `forward_kinematics_full`，并在挂载了 `character` 蒙皮数据时调用
现有 `linear_blend_skinning_positions` 输出两套世界顶点；`FrameOutput`
同时给出两套全局骨变换、腕位置与 `hand_separation=|wrist_a-wrist_b|`。

连续多帧测试在同一固定接触点下推进 16 帧，每帧重新搜索+原子提交，并用以
独立 4×4 矩阵链（`checks/paired.cpp` 内 `M4` 链，不经过
`forward_kinematics`）复核：两手始终落在接触点 `2e-4` 内、手间距
`<=4e-4`、弯支不越阈、脊柱等非约束骨随播放推进。`examples/paired.cpp`
用同样流水线生成 12 个面板的 SVG（骨架线段 + 蒙皮三角轮廓 + 接触点 +
帧/帧对/手距标注）。

## 测试组与运行方式

`checks/paired.cpp` 注册的 12 个用例（驱动
`task_support/driver.c` 按 `search → contact → skinning` 分组执行，每个
`TASK_CHECK` 比较实际数值，失败会打印 `file:line` 并使进程非零退出）：

- **search（5 例 / 47 checks）**：旧 `database_search` 数值不变；小库
  oracle（平局/段尾/最低代价不可达/独立 NN）；联合耦合优于独立组合；
  64 帧分簇 BB 对穷举；2048×2048 分簇预算与独立原始代价扫描一致。
- **contact（6 例 / 171 checks）**：非法配置/零 scale/非法骨架/退化方向/
  弯支不一致/手未到位的拒绝与状态保持；重复搜索不改状态且结果确定；
  双人同步提交与独立矩阵链手位；无解（全 FLIP 候选与无下一 tick 库）
  原状态不动；`dt=0` 零时间初始化逐分量复现；16 帧连续接触。
- **skinning（1 例 / 105 checks）**：5 骨与 7 骨两套不同骨架、含 0.5/0.5
  加权顶点的蒙皮结果对独立矩阵链参考的逐顶点比较。

> 沙箱备注：在受限沙箱内直接运行 `task_support/run.sh target` 时，脚本
> 中的 `mktemp` 可能因系统临时目录不可写而失败（与代码无关）；在正常
> 环境或为 `mktemp` 提供可写垫片后，脚本退出码为 0，上述 GROUP/
> TARGET_COMPLETE/BASELINE_OK 标记均正常输出。
