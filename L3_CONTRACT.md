# L3_CONTRACT — Layer III 频谱路径独立契约

本契约在不动生产接口、声音和实例状态布局的前提下，为 minimp3 的 Layer III
频谱路径（尺度因子读取 → SCFSI 复用 → 反量化 → 立体声处理 → 重排之前）建立
一套可追溯到逻辑位位置的独立回归。现有 PCM 向量检查继续保留，本契约不替代
它们，也不另写合成滤波器。

## 独立数据的来源

- `tests/l3_model.c` 是独立模型，**不调用**生产的位读取（`get_bits`）、尺度
  解码（`L3_read_scalefactors` / `L3_decode_scalefactors`）或立体声处理
  （`L3_stereo_process` / `L3_intensity_stereo` / `L3_midside_stereo`）函数：
  - 自己的 MSB 位游标：`l3m_get_bits` / `l3m_put_bits`；
  - 自己的尺度字段计划：`l3m_scf_plan`（MPEG-1 的 slen1/slen2 映射、MPEG-2
    的 9 位 scalefac_compress 分区循环、普通/右声道 intensity 两套分区、
    零位宽分区）；
  - 自己的 double 数值计算：反量化尺度用 `pow(2.0, x/4)` 的四分之一幂公式，
    强度立体声位置律用 `pow` 与格式常量（pan 表、频带宽度表
    `l3m_scf_long` / `l3m_scf_short` 是唯一复用的常量）。
- 期望**不来自生产输出**：所有测试帧由生成器按测试计划合成，位流由模型自己
  的写游标产生，因此每个尺度因子的逻辑位位置、每个整数尺度、每个频谱系数在
  解码前就已知。生产解码器只提供"被观察值"，通过 minimp3.h 内
  `MINIMP3_L3_CONTRACT` 宏下的只读观察点（`l3c_*`，普通构建完全编译掉）导出：
  每次尺度因子读取的位位置/位宽/值、复用与零宽事件、复用后的整数尺度、
  ist_pos 保留值身份、反量化尺度，以及立体声之后、重排之前的完整频谱。
- 所有浮点期望和实值先确认有限，再按 `3e-6*(1+fabs(expected))` 容差比较。

## 首个差异的定位方式

比较顺序确定：逐帧 → 逐 granule → 逐声道，先比尺度读取事件流（逻辑主数据
位位置，含从上一物理帧末尾借入的字节），再比整数尺度 `iscf`、保留值身份
`ist_pos`（全 1 → 255）、反量化尺度 `scf`，最后逐系数比立体声后、重排前的
频谱。任何不一致先打印一行 `CONTEXT`（类别 + frame/granule/channel/分区或
系数下标），紧接着 `TASK_CHECK` 失败产生 `FAIL tests/l3_contract.c:行号`：

- **位**：事件流中的逻辑主数据位位置（reservoir 拼接后的坐标系）；
- **帧**：解码循环中的帧序号（`g_frame_no`，stream 组连续帧内定位）；
- **声道**：`ch` 下标（0=左/主，1=右/副）。

## 覆盖

- **scfsi 组**：MPEG-1 长窗，穷举 16 种 SCFSI × 16 种 scalefac_compress ×
  preflag × scalefac_scale，两个 granule 的尺度故意不同；
- **lsf 组**：MPEG-2/2.5 普通与右声道 intensity 的全部合法压缩分区
  （scalefac_compress 0..511）、零位宽分区、全 1 保留值身份、MS 与 intensity
  同开、左右不对称内容、隐含顶带继承与默认顶带、纯短窗三个不同
  subblock_gain；
- **stream 组**：连续 MPEG-1（1152 采样）与 MPEG-2（576 采样）Layer III 帧
  经 `mp3dec_decode_frame` 解码；至少一帧的主数据从前一物理帧末尾借入，借入
  区与本帧区含不同尺度；连续两帧改变 SCFSI 与立体声位置；检查实际帧消费、
  非零 PCM、左右声道、输出哨兵，以及交错运行两个实例与分别运行逐位一致。

## 未覆盖的范围

- mixed block：保留原行为，不纳入本次数值约定（不生成 mixed 帧）；
- 单声道、Layer I/II、free format、CRC、ID3/Xing 标签；
- Huffman 大值表除 table 1 以外的码表（linbits 路径）、count1 表 0 的四联码；
- granule 0 的 scfsi 在 private bits 非零时的映射（测试帧 private bits 恒为 0）；
- PCM 样本的逐值期望（不另写合成滤波器；PCM 只查有限、非零、双声道与输出
  哨兵）；SIMD 路径（本契约以 `MINIMP3_NO_SIMD` 构建）；
- 损坏/截断码流的鲁棒性（由现有 PCM 向量与上游测试覆盖）。
