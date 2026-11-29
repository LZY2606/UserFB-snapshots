# L3 独立回归契约（Layer III spectral contract）

这套检查在调整 Layer III 频谱路径之前建立一个**独立于生产实现**的参照，使任何
SCFSI 复用、低采样率（LSF）尺度因子分区、强度立体声或主数据储备（reservoir）上的
偏差都能定位到具体的比特位置、帧与声道，而不是只看到末端 PCM 变化。原有 PCM 向量
（`task_support/upstream-vectors.sh`，83 个用例）保持不变并继续运行。

## 1. 文件与构建

- `tests/l3_model.h` / `tests/l3_model.c`：独立模型（oracle）。自带 MSB 位游标、
  尺度字段计划（分区表与 LSF 混合进制模数表都在模型内重新声明）和 `double` 数值计算，
  **不调用**生产的位读取、尺度解码或立体声处理函数。唯一复用的生产材料是格式频带宽度
  常量（`g_scf_long / g_scf_short / g_scf_mixed`），它们以只读指针经观测快照传入。
- `tests/l3_contract.c`：用 `task_support/check.h` 的 `task_cases` / `TASK_CHECK`
  注册的三组用例：`scfsi`、`lsf`、`stream`。
- 构建入口：`bash task_support/run.sh target`（正常路径用 `bash task_support/run.sh
  baseline`）。目标编译命令强制包含三个新文件，并以 `-include tests/l3_model.h` 打开
  只读观测点。

## 2. 独立数据的来源

期望数据没有任何一部分取自生产函数的输出，来源分两类：

1. **纯单元用例（scfsi / lsf 组）**：测试用模型自带的 MSB 写入器，在独立的字节缓冲里
   按尺度字段计划手工铺设尺度因子整数与（短窗）subblock gain，再用模型自己的位游标读回。
   反量化尺度直接由第一性公式计算
   `pow(2.0, 0.25 * (global_gain - 4 - 210 - 2*ms - (iscf << (scalefac_scale+1))))`
   （与生产 `gain_exp` 的 `-4` 项、`iscf << scf_shift` 移位一致，但用 `pow` 重算）。
2. **连续流用例（stream 组）**：测试用 C 与系统库从头合成连续的 MPEG-1（417 字节、
   1152 采样）与 MPEG-2（208 字节、576 采样）Layer III 帧，包括一帧从前一物理帧尾部
   借入主数据的情形。模型解析的是**测试自己构造的“应然”主数据缓冲**（借入前缀 + 本帧
   局部区拼接），而不是生产恢复后的缓冲——这样生产的 reservoir 指针取错时，两侧不可能
   碰巧一致。

生产侧仅通过 `L3_TEST_HOOKS` 下的**只读观测点**提供事实：尺度因子读取窗口（起止逻辑
位）、整数尺度与保留值标记（`ist_pos == -1`）、浮点尺度、每个 Huffman 系数的带符号
幅值，以及立体声之后、重排之前的 576×声道频谱。没有该宏时这些观测点全部展开为空语句，
因此普通/基线构建的接口、声音和 `mp3dec_t` 实例状态布局完全不变（基线与 83 个 PCM
向量均原样通过）。

## 3. 首个差异的定位方式

所有比较都按 `帧 → granule → 声道 → 分区/频带 → 逻辑位` 的层次组织，失败即返回，
`TASK_CHECK` 打印 `tests/l3_contract.c:<行号>` 与具体断言，从而给出首个差异坐标：

- **位位置**：每个尺度分区记录 `start_bit / width / reused / count`。模型游标读完后的
  绝对位必须等于生产观测到的 `end_bit`；SCFSI 复用或零位宽字段不消耗位，复用的整数尺度
  必须逐带等于 granule 0。SCFSI 位接错会首先在 `cur.bit == sp->end_bit` 或复用整数
  比较处失败，并标出是哪个 granule/声道/分区。
- **帧与声道**：观测快照按 `granule*channels + ch` 编号；stream 用例在每帧解码后立即
  核对，断言信息带 `frame=`、`granule=`、`ch=`。
- **保留值身份**：LSF 全 1 尺度必须在模型与生产两侧都标记为强度保留值（模型
  `ist_marker`，生产 `ist_pos == -1`）。丢掉 `-1` 标记的变异在 `lsf_reserved` 帧的
  `saw_marker` 断言处被检出。
- **实际频谱**：浮点期望值与实值先确认 `isfinite`，再按
  `3e-6*(1+fabs(expected))` 比较，逐系数核对立体声后的左右频谱；不满足时打印首个
  失配系数 `k` 与观测/模型数值。
- **储备借入**：stream 用例额外断言生产恢复出的主数据字节数等于独立拼接缓冲的字节数，
  随后在该应然缓冲上重解析，因此借入旧储备位置错误会落到具体帧的尺度整数比较上。

## 4. 覆盖范围

- MPEG-1 长窗：穷举 granule 1 的 16 种 SCFSI，两个 granule 尺度刻意不同，覆盖全部
  16 个 `scalefac_compress`、`preflag` 0/1 与 `scalefac_scale` 0/1。
- MPEG-2/2.5（LSF）：普通声道与强度立体声右声道的全部合法一/二迭代压缩分区、零位宽
  字段与全 1 保留值；纯短窗保留三个不同的 subblock gain。
- 强度立体声：独立的窗内最后非零带判定，覆盖 MS 同开、左右不对称与隐含顶带继承
  （`lsf/stereo_unit` 做确定性钉测，stream 组在真实帧上端到端复核）。
- 连续帧：真实 `mp3dec_decode_frame`，含跨物理帧 reservoir 借入（借入区与本帧区尺度
  不同）、连续帧改变 SCFSI 与立体声位置、1152/576 采样帧长、非零 PCM、左右声道与输出
  哨兵，以及两个解码器实例交错运行与单独运行结果一致。

## 5. 未覆盖范围（明确保留）

- **mixed block（混合块）**：按要求保留生产原行为，不纳入新的数值约定；模型虽保留
  `n_long/n_short` 与混合分区表索引，但没有为混合块建立独立数值断言。
- 合成滤波器组 / IMDCT / 抗混叠 / 重排之后的时域路径：本契约止于“立体声之后、重排之前”
  的频谱；末端 PCM 正确性仍由既有 83 个上游 PCM 向量负责。
- Huffman 码字表本身与 `count1` 编码正确性：观测点只读取生产已解出的带符号幅值作为
  事实输入，不另写解码器，也不另写合成滤波器。
- 自由格式（free-format）帧长推导、ID3/标签扫描、Layer I/II 与 CRC 校验路径。
- 不下载任何音频、不使用第二个解码器；全部材料仅由 C 与系统库生成。
