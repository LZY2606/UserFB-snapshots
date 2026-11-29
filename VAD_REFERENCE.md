# VAD_REFERENCE — AMR-WB 发送端 VAD/DTX 整数参考模型

本目录（`tests/vad_reference.h`、`tests/vad_reference.c`、`tests/vad_contract.c`）
为 AMR-WB 编码器的静音判定链路提供一套独立的 C 回归：参考模型自己维护全部历
史，逐帧复算十二频带滤波、噪声自适应、VAD 判决、发送端 DTX hangover 与 SID
调度，再和生产代码在只读观察点上逐项对齐。模型不调用生产的滤波、VAD、DTX
或定点宏，也不把生产状态拷贝成模型的下一帧初态；仅引用 `wb_vad_c.h`、
`dtx.h`、`cnst.h` 中的编译期常量。

## 整数运算的含义

模型按生产代码的定点语义逐步复算，所有运算都是本地实现：

- **Q15 乘法**（`ref_mult`/`ref_mult_r`）：两个 16 位操作数相乘后右移 15 位
  （可选加 0x4000 舍入），不饱和；赋值回 Word16 时按二进制补码截断。
- **16 位截断**（`ref_w16`）：生产里 `add1`、`vo_sub`、`vo_L_add` 等是 plain
  int 表达式，赋回 Word16 时按模 2^16 回绕；模型用显式回绕复现这一行为。
- **饱和运算**（`ref_add`/`ref_sub`/`ref_ladd`/`ref_lmac`/`ref_shl`/`ref_lshl`）：
  对应生产中真正饱和的算子（`add`、`sub`、`L_add`、`L_mac`、`shl`、`L_shl`、
  `L_shl2`）。`L_mac` 的 `(x*y)<<1` 乘积先按 32 位回绕、再做饱和累加，与生产
  的 int 移位行为一致（满幅输入时功率累加会回绕为负再被饱和加法钳住）。
- **归一化与除法**（`ref_norm_s`/`ref_norm_l`/`ref_div_s`）：逐位移的规格化
  和 15 次迭代的恢复余数除法，与生产逐位一致。
- **ilog2**：三次平方、32 位回绕移位、查表式尾数近似，输出量纲为
  `-1024*log2(in/2^15)`，用于 VAD 门限的分段线性插值。

### 十二频带树的时间坐标

滤波树写成一张分支节点表（`ref_tree`）。每个节点带时间坐标：`stride` 是它
在该级时间基上的抽取距离，`off0/off1` 是它读取的两个相位（时间位置），
`count` 是每帧的抽取输出数。节点按级顺序作用在同一个样本缓冲上：第 1 级
stride=2（全带一分为二），逐级到 stride=32；同一级内各节点读写的时间位置互
不相交，因此整级抽取完成后下一级再读。五阶节点用 `COEFF5_1/COEFF5_2`、三阶
节点用 `COEFF3`，均为 Q15 系数，滤波记忆分别落在 `a_data5[5][2]` 与
`a_data3[6]`。

### 前后帧的能量归属

每个频带的电平由 `level_calculation` 的等价物给出：区间 `[count1,count2)` 的
样本能量属于本帧；区间 `[0,count1)` 的帧尾能量先按 `scale` 归一化存入
`sub_level`，再计入**下一帧**的 `level`。即帧 N 的尾部能量是帧 N+1 电平的
一部分（`l_temp2 = l_temp1 + (sub_level << (16-scale))`）。频带表
（`ref_bands`）给出 12 个频带各自的 `count1/count2`、时间步长 `ind_m`、相位
`ind_a` 和归一化位移 `scale`。

### 自适应与判决

模型每帧依次推进：输入功率（本帧+上一帧，饱和累加）、低功率清 tone 标志、
滤波树与 12 带电平、SNR 平方和与 `vad_thr` 门限、`vadreg` 移位与中间判决、
背景噪声更新（用**上一帧**的 `old_level` 与 `bckr_est` 的差选择上调/下调，
`stat_count` 与 `vadreg` 共同决定 ALPHA_UP1/UP2 或冻结）、`ave_level` 平稳性
均值、burst/hangover 计数，最后按 `level[1..11]` 之和估计输入电平并推进
`sp_max`/`speech_level`。tone 反馈（`wb_vad_tone_detection`）按真实到达次序
在 step 之后送入模型，影响下一帧判决。

### TX 与 SID 调度

`task_vad_model_tx` 复现 `tx_dtx_handler`：`allow_dtx=0` 时计数器保持不变；
否则 `decAnaElapsedCount` 饱和加一，vad=1 时 `dtxHangoverCount` 重置为
`DTX_HANG_CONST`，vad=0 时递减并在耗尽或满足
`elapsed+hang < DTX_ELAPSED_FRAMES_THRESH` 时把使用模式切到 `MRDTX`。
`task_vad_model_pack` 复现 `PackBits` 的调度：`MRDTX` 帧先递减
`sid_update_counter`，按 `prev_ft` 输出 `SID_FIRST`（计数重置 3）、
`SID_UPDATE`（计数重置 8，或 sid_handover_debt 路径）或 `NO_DATA`；语音帧把
计数重置为 8。

## 观察时点

生产代码在 `TASK_VAD_TEST` 下插入只读回调（见 `task_support/vad_trace.h`），
关闭该宏后没有任何回调或额外分配：

- **reset**：`wb_vad_reset` 成功末尾。模型随之整体复位（VAD、DTX 计数、SID
  调度都回到初始化常量）。`stat_count` 不被 `wb_vad_reset` 赋值；首个判决在
  使用前先写它，复位时刻的取值不参与比较（生产实例由 `mem_malloc` 清零，
  测试里直接栈用的 `VadVars` 也先 `memset` 再 reset，与该行为对齐）。
- **tone**：`wb_vad_tone_detection` 末尾，携带本次 `p_gain`；每帧可能到达两
  次（6.60 kbps 模式一次），在 tx 之后、影响下一帧。
- **step**：`wb_vad` 在 `Estimate_Speech` 之后、返回之前，携带 256 点内部输
  入、12 带 `level`、`pow_sum` 和判决；模型逐步骤结果与其逐项比较（滤波记
  忆、`bckr_est/ave_level/old_level/sub_level`、各计数器与标志、
  `speech_level`、`prev_pow_sum`）。
- **tx**：`coder` 中可选的 `tx_dtx_handler` 块之后（DTX 关闭也触发），携带
  `allow_dtx`、请求模式、使用模式、`dtxHangoverCount`、
  `decAnaElapsedCount`。
- **pack**：`PackBits` 在 `st->prev_ft = frame_type` 之后，携带请求/使用模
  式、帧类型、`sid_update_counter`、`sid_handover_debt`。

`tests/vad_contract.c` 按 `VadVars` 指针把观察路由到各自的模型实例（两个交
错实例、重新初始化都互不借用历史），首个差异打印
`CONTENT_MISMATCH inst=<实例> frame=<帧> stage=<阶段> field=<字段> band=<频带>`，
并置粘性标志，由用例末尾的 `TASK_CHECK(!mismatch)` 收口。

## 覆盖范围

三组用例（`Bands`、`Adaptation`、`Dtx`）全部经 `TASK_CHECK` 注册比较：

- **Bands**：确定性正负脉冲（含贴近帧尾的大幅值）检查各分支滤波记忆
  （`a_data5/a_data3` 均出现非零）；多周期方波扫频加宽带脉冲检查 12 带
  `level` 与 `sub_level` 都非零；帧尾脉冲专查跨帧尾能量归属。
- **Adaptation**：静音与不同幅度非周期噪声交替，确认背景估计上调与下调都实
  际发生；周期音加高 pitch gain 反馈确认 tone 保持
  （`tone_flag & 0x7c00 == 0x7c00`），随后平稳噪声让 `stat_count` 递减到 0；
  语音样突发确认 `speech_level` 离开初值、VAD hangover 在 `hang_count>0` 且
  当前判决位为 0 时仍然输出语音。
- **Dtx**：经 `E_IF_encode` 连续送 320 点真实帧，模式轮换（含 6.60 kbps 的
  单 tone 路径），覆盖语音→静音→恢复与连续 SID_UPDATE；MRDTX 与
  SID_FIRST/UPDATE/NO_DATA 由模型推算后核对实际 RFC3267 帧类型、SID 类型指
  示位（`data[5]>>4 & 1`）和请求模式（`data[5] & 15`）；DTX 关闭时仍逐帧核
  VAD，且输出始终保持请求的语音模式；两个交错实例与重新初始化各自独立。

受控序列必须真正走到 tone 保持、噪声上调/下调、带剩余计数的 hangover（VAD
与 DTX 两侧）等分支：观察回调里设有覆盖计数，用例用 `TASK_CHECK` 断言这些
计数非零，分支没走到不算比较完成。`task_support/run.sh target` 先跑三组，
再用固定消费者（`task_support/binding.c`）把模型接到真实编码路径跑 600 帧；
`task_support/mutants.sh` 的三份退化源码（丢跨帧尾能量、背景更新错用当前
level、提前耗尽 DTX hangover）必须被同一套内容比较拒绝。
