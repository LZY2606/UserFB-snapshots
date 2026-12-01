# SAO 回归契约说明

本目录是 Kvazaar 样本自适应偏移（SAO）搜索的回归契约，配合
`src/sao_contract_hook.h` 的只读观察点使用。测试不依赖任何参考码流快照，
所有期望值都由 `contract.c` 内的独立模型从样本关系重新计算。

## 1. 两套量的差别：搜索成本 vs. 最终输出

搜索阶段（`kvz_sao_search_lcu` / `sao_search_best_mode`）和最终写回阶段
（`kvz_sao_reconstruct`）使用两套不同的量，测试分别核对：

### 1.1 搜索成本（未裁剪 offset 模型）

- EO 分类只统计 CTU 临时缓冲的内部区域，去掉一圈单样本边界
  （`y in [1,h-1), x in [1,w-1)`），因为缓冲块外没有邻居。
- offset 由各类误差均值四舍五入并裁剪到 `[-7,7]`，再施加锐化符号禁令
  （cat1/cat2 不允许负、cat3/cat4 不允许正）。
- ddistortion 用公式 `N*h^2 - 2*h*E` 在**未做像素范围裁剪**的整数域累加，
  描述的是"假设 offset 可以直接叠加"时的 SSE 变化。
- 语法代价用冻结在搜索开始时刻的 CABAC 上下文按 `kvz_f_entropy_bits`
  估计（regular bin）加固定 bypass bin 数，再乘 `lambda` 四舍五入。

### 1.2 最终输出（真实邻居 + 真实裁剪）

- `kvz_sao_reconstruct` 用画面内真实坐标访问邻居，并按帧边界裁掉
  不可访问的整行/整列（`frame_x + width + off > frame_w` 等条件）。
- 每个样本叠加 offset 后裁剪到 `[0,255]`，得到真正写入重建帧的值。
- 因此最终样本的实际 SSE 变化可能与搜索 ddistortion 不同。

`reconstruction/clipped_output_vs_search_delta` 用一个手算样例展示差别：

```
rec = 250, orig = 252, EO cat1 offset = +7
搜索模型: diff = 2, delta = 2 - 7 = -5, SSE 变化 = (-5)^2 - 2^2 = 21
输出模型: clip(250 + 7, 0, 255) = 255, 真实误差 = 252 - 255 = -3,
          SSE 变化 = (-3)^2 - 2^2 = 5
```

两者分别是 21 和 5，证明未裁剪搜索量与裁剪后输出量不能互相替代。

## 2. 联合决策的三个画面（decision 组）

测试在 128x130（2x3 CTU，最后一行不完整）画面的 CTU(1,1) 上手工构造
邻居 `sao_info_t`，再通过生产入口 `kvz_sao_search_lcu` 触发未改动的选择规则。

- `joint_chroma_flip_to_left`：只看亮度时上合并候选占优（独立模型验证
  `topYdd <= leftYdd`），但左候选携带与色度结构匹配的 offset、上候选色度
  无效；计入色度后联合成本反转，生产选择左合并。merge 标志与整套采用的
  亮/色度参数绑定（不能三路各挑各的），测试逐 offset 校验绑定关系。
- `tie_keeps_up_merge`：通过让 U 平面恰好含
  `N = 2*(rcUp - rcLeft)` 个恒定误差 7 的 cat1 山谷，把左候选一个 U
  offset 下调一档造成的 ddistortion 增量精确调到与合并 flag 费率差相等，
  得到联合成本精确并列。生产的 `<=` 上合并规则先选中上合并，随后左合并的
  严格 `<` 测试不成立，因此保留上合并。同文件还包含一个参数完全相同、左合并
  因 flag 更便宜而胜出的反例，证明并列与非并列行为都被覆盖。
- `reject_neighbours_and_modes`：两个邻居携带满强度有害 offset，独立模型
  验证其联合成本差于重新搜索结果，生产拒绝两个邻居、输出新搜索参数。
  同用例还覆盖 NONE（平坦零误差块）和 BO（band 聚集块）模式。

## 3. 语法与 CABAC（syntax 组）

- 候选试算在 `only_count=1, update=0` 的搜索 CABAC 上进行，
  `trials_do_not_pollute_context` 在搜索前后逐字节比较上下文，确认试算
  不改变正式上下文，也不触碰正式编码 CABAC。
- `context_costs_not_constant` 用 uc_state=14 与 126 两个差异显著的 merge
  上下文证明语法代价随概率变化，不是每个上下文一个常数。
- `committed_events_and_state` 走完整公开编码入口（I+P），用生产底层
  算术编码原语（`kvz_cabac_*`，非 SAO 函数）在私有 bitstream 上重放测试
  自己推导的 SAO 事件序列，核对 regular/bypass bin 数量以及每个 CTU
  起止的 merge/type 上下文状态与生产 `encode_sao` 观察到的状态一致。

## 4. 重建与公开入口（reconstruction 组）

- `independent_sample_prediction` 用独立模型（自带 EO 分类、边界裁剪、
  范围 clip）逐样本预测三个平面的滤波结果，与生产 `kvz_sao_reconstruct`
  写入重建帧的值逐一比对。U、V 使用不同误差幅度以获得不同 offset。
- `public_entry_single_thread` 与 `public_entry_wavefront` 通过公开
  `kvz_encoder_encode` 编码多 CTU、含不完整右下 CTU 的非平坦 YUV420 画面，
  输出 I 帧和后继 P 帧，单线程和 WPP 各跑一次。观察点记录搜索输入、选中
  参数和真正进入 SAO 的延迟重建邻居；命中类型/合并计数证明指定路径确实
  发生，而不是靠运行时间或视频摘要推断。

## 5. 只读观察点

`src/sao_contract_hook.h` 暴露四个函数指针，生产默认全为 NULL，热路径只多
一次判空：

- search：记录 CTU 坐标和生产实际看到的上/左 `sao_info_t` 指针；
- border：记录延迟重建邻居缓冲（`hor/ver_buf_before_sao`）被访问，
  与搜索统计快照分离，不混为一个快照；
- bitstream start/end：记录 `encode_sao` 起止的 bit 位置、参数和上下文状态。

观察点只读不写，不跳过搜索、不替换参数、不代替模型。

## 6. 旧测试的覆盖缺口

原有 `tests/`（greatest 套件）和 `task_support/sao_smoke.c` 只统计激活/合并
CTU 数量并校验整帧摘要哈希：

- 没有独立的 EO 分类/BO band/ddistortion 模型，无法判断单个 CTU 的决策
  是否符合样本关系；
- 不检查亮色度联合决策，无法发现"只算亮度丢掉色度"这类错误；
- 不区分 U、V 的 offset，无法发现 V 误用 U offset；
- 不校验搜索试算对 CABAC 上下文的污染，也不核对提交事件与上下文推进；
- 不区分未裁剪搜索量与裁剪后输出量。

## 7. 隔离退化副本验证

在仓库外的两个隔离副本中各植入一个可编译退化，重新编译后运行本契约：

1. `degraded_luma/src/sao.c`：联合合并比较删除色度项
   （`merge_cost_luma + merge_cost_chroma` 改为只比较 `merge_cost_luma`）。
   契约在 `joint_chroma_flip_to_left` 的 `merge_left_flag == 1` 断言失败，
   退出码非零——退化版本无法被色度翻盘。
2. `degraded_v/src/strategies/generic/sao-generic.c`：
   `sao_reconstruct_color_generic` 把 `offset_v` 强制为 0，使 V 平面套用
   U 的 offset 块。契约在 `independent_sample_prediction` 的逐样本
   `mismatches == 0` 断言失败，退出码非零——退化版本产生可观测的样本差异。

两种退化都能正常编译并真实执行到失败断言，不是构建错误、崩溃或空跑。
正常源码在同一契约下全部 11 个用例通过。
