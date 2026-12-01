# Layer II 定点化契约回归（tests/layer2_contract.c）

## 目的

minimp3.h 里除了 Layer III，还有一条 MPEG Audio Layer II 解码分支
（`L12_read_scale_info` / `L12_dequantize_granule` / `L12_apply_scf_384`）。
本回归把这条分支里**分组量化**和**尺度因子（SCFSI 复用）**的现有含义固定成一份
独立的 C 契约，为后续定点化改造提供可核对的基准：定点化重写必须逐位复现这些行为。
生产解码算法、公开接口和原有的向量检查（minimp3_test.c 的 PCM PSNR）都不改动。

## 独立模型

测试的期望值全部来自测试内部的独立模型，不调用、不缓存生产实现：

- 自带 MSB-first 的位写入器 / 读取器（`bw_put` / `br_get`），从显式计划逐位生成字节；
- 分组码字用正向打包描述：第一个样本是模 `mod ∈ {3,5,9}` 的最低位数字，
  `code = t0 + mod*(t1 + mod*t2)`，分别占 5、7、10 位（`mod^3-1` 的最大值 26/124/728 决定位宽）；
- SCFSI 复用语义显式写成时隙表：scfcod 0→`[s0,s1,s2]`、1→`[s0,s0,s1]`、
  2→`[s0,s0,s0]`、3→`[s0,s1,s1]`，对应传输 3/2/1/2 个 6 位字段；
- 尺度期望用 double 计算 `2*pow(2,-index/3.0)/levels`，与生产浮点结果比较，
  容差 `2e-6*(1+|期望|)`；码字整数与位消费必须精确相等；
- bit allocation 码表、分配表分段、码率表作为格式常量内嵌在测试里
  （码率表按 minimp3.h 当前实际生效的 MPEG-1 Layer II 行取值）；
- 模型不调用生产的 `get_bits`、拆组或反量化函数，也不把生产输出缓存为期望。

被测对象是真实生产函数：`L12_dequantize_granule`、`L12_read_scalefactors`、
`L12_read_scale_info`、`L12_apply_scf_384`，以及公开入口 `mp3dec_decode_frame`。

## 三组检查

### digits —— 分组码字

- 遍历全部合法三元组（3³=27、5³=125、9³=729），逐位生成字节后交给真实的
  `L12_dequantize_granule`；
- 核对样本先后、去中心后的整数值（`t - mod/2`）、零位分配子带不读位也不写缓冲、
  以及最终位位置；
- 分组码字前后夹普通（非分组）量化样本，起始位偏移取 0..7，让读取跨字节；
- 只覆盖合法码字，码字的容错行为不在本契约内定义。

### scfsi —— 尺度因子复用

- Part A：直接驱动 `L12_read_scalefactors`，四种 scfcod 模式各配不同的段索引，
  核对实际读取的 6 位字段个数（位消费精确）和每个 12 子带时刻使用的尺度；
  索引覆盖 0、1、2、62、63；
- Part B：joint-stereo 边界（ext=2，边界在第 12 子带）走完整函数级流水线
  （`L12_read_scale_info` → `L12_dequantize_granule` → `L12_apply_scf_384`）：
  边界内两声道各自有码字，边界外共用左声道样本码字但保留两套尺度。
  右声道按自己的尺度逐项核对（不是只判断左右能量非零，也不是把左声道尺度复制过来），
  分组与非分组子带的重建值都核对，总位消费精确核对。

### frames —— 整帧公开接口

- 由显式计划生成连续两个 Layer II 帧（mono 128k、stereo 192k、joint-stereo 192k
  ext=2，均 44.1 kHz），每种配置同时带分组量化和普通量化，SCFSI 四种模式全部出现；
- 帧由独立读取器读回后算出三个尺度区段（igr=0..2）每个子带的期望；
- 通过测试宏 `MINIMP3_L12_TEST_OBSERVE` 在 `L12_apply_scf_384` 之后、合成之前
  记录真实解码的子带值（只读观察点，正常构建不定义该宏，不增加任何状态或回调），
  与模型逐项比较；
- 公开契约：返回 1152 个样本、`frame_bytes` 消费字节数、channels/hz/layer/bitrate、
  PCM 非零、输出缓冲区前后保护区不被踩。

## 与原 PCM PSNR 测试的区别

原有测试（minimp3_test.c + vectors/）对最终 PCM 算 PSNR，回答的是"整体听起来差多少"，
仍然保留。本契约回答的是"差异首先出现在哪里"：

- 期望不是另一遍解码的 PCM，而是从格式语义独立推导的码字、尺度和子带值；
- 每个断言都带定位信息。失败时先打印一行 `L2CONTRACT <检查点>: got=… want=… at (…)`
  指出具体的码字值、子带号、声道、12 子带时刻或位位置，再由 `TASK_CHECK` 以
  `CONTENT_MISMATCH`（退出码 42）报告**首差**——即按解码顺序的第一个不一致点，
  而不是一批 PCM 的整体偏差。

## 运行

```sh
bash task_support/target.sh   # 编译 tests/layer2_contract.c，跑 digits/scfsi/frames 三组，
                              # 再对两份变异源码（拆组除数错误、SCFSI 多读一个尺度字段）
                              # 验证能以 CONTENT_MISMATCH/42 检出，最后联跑旧 baseline
```

两份变异（`task_support/mutations/radix.patch`、`reuse.patch`）都必须能编译、
能运行到内容比较：radix 在 digits 组被某个具体三元组码字检出，reuse 在 scfsi 组
被 6 位字段计数检出。崩溃或构建错误不算检出。

## 不在本次范围

合成滤波器不另写参照（由保留的 PCM PSNR 测试覆盖）；Layer III 的短窗、
位储备（bit reservoir）和后端 SIMD 选择不在本次改动范围。
