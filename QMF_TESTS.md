# QMF 独立数值回归契约（QMF_TESTS）

本文件说明 `tests/qmf_reference.c` / `tests/qmf_reference.h` /
`tests/qmf_contract.c` 与 `examples/qmf_trace.c` 的设计、采样轴、证明边界，
以及如何运行和理解突变（mutant）检出。

运行入口：

```bash
bash task_support/verify.sh        # 全量：正确代码 + 三个临时突变变体（float/fixed）
bash task_support/run.sh target    # 只构建并运行本契约（float 与 fixed）
```

`verify.sh` 会先在当前仓库跑 `run.sh target`，然后把仓库复制到临时目录、
分别打上 `task_support/mutants/` 下的三个补丁，要求每个突变体的测试二进制
以 **退出码 4** 结束且日志包含 `CONTENT_MISMATCH`（编译失败或崩溃不算检出）。

---

## 1. 为什么两半滤波器要分别证明

Speex 宽带（WB，16 kHz）与超宽带（UWB，32 kHz）入口都递归经过同一个
64 抽头 QMF：

- 分析 `qmf_decomp()`（`libspeex/filters.c`）把全速率输入分成低带/高带；
- 合成 `qmf_synth()` 把两路半速率带信号合并回全速率。

`libspeex/testenc.c` 累计的 lookahead 与 SNR 只能说明“声音跑通”。若分析与
合成的相位/增益错误恰好互相抵消，往返结果仍可能看似正常。因此本契约把
**分析** 与 **合成** 当作两个独立对象，各自与同一个独立参照实现逐样本核对：

- 参照 `tests/qmf_reference.c` 从 QMF 的教科书定义出发：完整 64 抽头
  低通卷积、镜像高通、按 2 抽取、插零后卷积；
- 参照**不调用**生产 `qmf_decomp/qmf_synth`，也**不照搬**生产代码的对称
  折叠（`a[M-i-1]`、`ADD16(x[i+j],x2[i-j])` 配对）或合成的四输出
  （y0..y3）展开循环；
- 契约**不使用“分析接合成”的往返结果**作为任一半正确的证据。分析组直接
  调用生产 `qmf_decomp`，合成组直接调用生产 `qmf_synth`，分别对拍参照；
- `frames` 组才把同一参照接到**真实的公开递归解码层**上（见第 5 节）。

已用独立差分程序验证：在随机/极端向量与 28 块非均匀分块上，定点参照与生产
**逐点精确相等**；浮点参照（double 累加）与生产 float32 路径的差异远小于
规定容差。

---

## 2. 参照的数学定义与系数来源、尺度

系数表是格式常量，来源为 `libspeex/sb_celp.c` 中文件级
`static const spx_word16_t h0[64]`（Speex 1.2.1，见 `UPSTREAM.json`）。
本测试把该表**原样整理**进：

- `tests/qmf_reference.c` 的 `qmf_ref_h0_q16[64]`（定点分支整数表）；
- `tests/qmf_reference.c` 的 `qmf_ref_h0_float[64]`（浮点分支小数字面量，
  以 `float` 存储后提升到 double 累加）；
- `tests/qmf_contract.c` 的 `qmf_h0_prod[64]`（按当前配置的 `spx_word16_t`
  类型，用于驱动生产入口；因为生产的 `h0` 是 `static`，外部不可见）。

尺度已由 `case_analysis_coefficient_table` 逐条断言：

- 定点整数表恰好等于 `round(h0_float * 65536)`（64/64 抽头误差为 0），
  即定点系数是 **Q16** 尺度（中心抽头 30153 = 0.4600981 × 2^16）；
- 表关于中点对称；有符号和为 65534（≈ 2×32767，原型直流增益≈1），
  偶/奇下采样相位的系数和各为 32767，L1 范数为 129902。

### 分析参照（绝对采样时间轴）

设输入全速率样本为 `x[t]`，块起点的绝对时间为 `T0`，输出 `k` 对应抽取位置
`n = T0 + 2k`（与生产循环 `i = 2k` 的相位一致）。折叠代数展开后，生产
`qmf_decomp` 的净效果就是两个完整 64 抽头卷积：

```
固定: q[t] = floor(x[t] / 2)                 # 生产 SHR16(xx[i],1)，卷积前取半
      Y_lo[k] = sat_qmf16( round15( Σ_{m=0..63} h0_q16[m]      * q[n-m] ) )
      Y_hi[k] = sat_qmf16( round15( Σ_{m=0..63} (-1)^m h0_q16[m] * q[n-m] ) )
浮点: Y_lo[k] = Σ h0_float[m]      * x[n-m]   # float 构建中 SHR16 是恒等
      Y_hi[k] = Σ (-1)^m h0_float[m] * x[n-m]
```

即低通是 `h0`，镜像高通是 `(-1)^m h0`。定点的负数右移、加偏置舍入
（`+2^14` 后算术右移 15）、16 位饱和（与生产 `SATURATE(x,32767)` 一致，
钳到 `[-32767,+32767]`）都在 `qmf_reference.c` 用 int64 独立定义，
不引用 `libspeex/fixed_generic.h` 的任何算术宏。

浮点容差严格按任务规定：

```
tol = 2e-5 * (1 + max |reference|)
```

### 合成参照（插零定义）

两路半速率带序列 `x1[k]`（低）、`x2[k]`（高）按 `U[2k]=x[k]`、
`U[2k+1]=0` 插零到全速率绝对时间轴；每个合成块的输出绝对时间为
`n = 2*K0 + j`（`K0` 为此前累计的带样本数）：

```
浮点: y[n] = Σ_m 2 h0_float[m] U1[n-m]
           + Σ_m 2 (-1)^(m+1) h0_float[m] U2[n-m]
固定: raw  = Σ_m h0_q16[m] U1[n-m]
           + Σ_m (m 奇 ? +h0_q16[m] : -h0_q16[m]) U2[n-m]
      y[n] = sat_qmf16( round15(raw) )
```

浮点路径里生产代码在折叠累加后显式乘 `2.f`；这个显式增益**没有**搬到定点：
定点用 Q16 系数配合偏置 `>>15`，其尺度恰好等价于浮点的 `2*h0`
（`h0_q16/2^15 = 2*h0_float`），每层每次调用各做一次自己的舍入与饱和。

参照上下文按**绝对采样时间**保存完整历史（动态数组），因此“一个长块”与
“任意 4 的倍数非均匀分块”在逐样本结果和跨块历史上必须一致；参照状态按
实例分别持有，可交错运行。

---

## 3. 各层的采样轴与帧尺寸

| 层 | 公开模式 | 输入采样率 / 帧长 N | QMF 角色 | 两路带（半速率，长度 N/2） |
|---|---|---|---|---|
| NB | `speex_lib_get_mode(0)` | 8 kHz / 160 | 无 QMF（最内层 CELP） | — |
| WB | `speex_lib_get_mode(1)` | 16 kHz / **320** | 单层 QMF（`QMF_ORDER=64`，`M=64`） | 低带 160 @8 kHz → 内层 NB 编码器；高带 160 @8 kHz → WB 高带 CELP |
| UWB | `speex_lib_get_mode(2)` | 32 kHz / **640** | 外层 QMF | 低带 320 @16 kHz → **内嵌完整 WB 解码器**（其内部再做一次 N=320 的 QMF，分出 160+160 @8 kHz）；高带 320 @16 kHz → UWB 高带 CELP |

契约里的 `layer` 标记对应采样轴/递归深度：

- `layer=1`（`QMF_OBS_LAYER_QMF16`）：16 kHz 轴 QMF——独立 WB 的外层，
  或 UWB 内部 WB 的那一层（N=320）；
- `layer=2`（`QMF_OBS_LAYER_QMF32`）：32 kHz 轴 UWB 外层 QMF（N=640）。

直接 QMF 分组使用的块长全部是 4 的倍数且 ≥64（满足 `qmf_decomp/qmf_synth`
注释中 “N and M are multiples of 4” 的接口约束，M 恒为 64，与生产调用点
`st->full_frame_size ∈ {320,640}`、`QMF_ORDER=64` 一致）。两套非均匀
调度分别为 28 块（合计 6144）与 24 块（合计 5332），每块长度取自
`{64,72,80,...,512}`。

lookahead 的递归核对（`frames/lookahead_recursion`）按同一关系独立计算，
并与公开 ABI 的 `SPEEX_GET_LOOKAHEAD` 对拍：

```
NB 编码器 LA = 40 (= NB_WINDOW_SIZE 200 - NB_FRAME_SIZE 160)
NB 解码器 LA = 40 (= NB_SUBFRAME_SIZE)
WB 编码器 LA = 2*40 + (64-1) = 143
WB 解码器 LA = 2*40          = 80      （sb_decoder_ctl 不加 QMF 项）
UWB 编码器 LA = 2*143 + 63   = 349
UWB 解码器 LA = 2*80         = 160
```

突变 `recursive_delay.patch` 恰好删掉编码器公式里的 `+ QMF_ORDER - 1`，
正确构建下该用例断言 143/349，突变后实际得到 80/160，立即输出
`CONTENT_MISMATCH ... layer=frames-lookahead-wb-encoder ...` 并以 4 退出。

---

## 4. 测试分组与覆盖矩阵

注册于 `tests/qmf_contract.c` 的 `task_cases[]` / `task_case_count`
（声明在 `task_support/check.h`，由 `task_support/driver.c` 运行；
本文件不定义 `main`）。driver 按 `analysis → synthesis → frames` 三组
顺序执行，每个用例至少有一次成功的 `TASK_CHECK`；用例返回非零即进程退出 4。

### analysis 组（3 个用例）

1. `coefficient_table`：表长、对称性、Q16↔浮点尺度逐拍一致、奇偶相位和、
   L1 范数、中心抽头锚点；并核对契约所用生产类型表与参照表在当前配置下
   完全一致（约 200 次检查）。
2. `block_contract`：4 个历史不同的实例（单脉冲相位扫描 / 交替符号 /
   非对称双音 / 静音尾块）**交错逐块运行**，每个实例 28 或 24 个调度块
   + 4 个零尾块（合计 120 个交错块，每实例 ≥24 块）。每块核对：
   - 参照分块结果 vs 生产 `qmf_decomp` 分块输出（定点逐点相等 / 浮点容差）；
   - 生产分块拼接 vs 一次长块生产结果（逐样本一致）；
   - 每次调用后生产 `mem[0..62]` 的历史布局 vs 参照按绝对时间算出的历史；
   - 64 槽 QMF 内存两侧各 8 个 canary 保护区、未使用的 `mem[63]`；
   - 末尾 4 个零块直到有限滤波尾音交齐（最终块输出与历史全零）。
3. `edge_vectors`：独立定点原语（负数移位、中点偏置舍入、QMF/int16 饱和）
   + 针对性向量：舍入中点（`x[0]=±16384` → k=0 输出 1/0）、正负奇数
   满幅样本经中心抽头（`±32767` → k=16 低/高输出 `±15076`）、低带与
   镜像高带各自的最终饱和对齐向量（定点断言 `32767`）。代码同时打印
   `QMF_OVERFLOW_PROOF`：对齐最坏向量的 32 位累加 L1 界
   （分析 2,128,184,466；合成 1,299,020,000）均 `< INT32_MAX`，
   且加偏置后仍不溢出，从而证明所构造输入下生产的中间 32 位累加不溢出。

### synthesis 组（2 个用例）

1. `block_contract`：6 个历史不同的实例交错运行 180 块（每实例 ≥24 块），
   覆盖三种喂法——**只喂低带**（高带清零）、**只喂高带**（低带清零）、
   **两路不同序列**（两个不同参数的双音；以及两个不同的静音尾序列），
   避免只看两路相同的特殊抵消。信号族同样是单脉冲相位扫描、交替符号、
   非对称双音、静音尾块。每块核对参照 vs 生产 `qmf_synth`、分块 vs 长块、
   `mem1/mem2` 奇数槽历史（下一次调用实际读取的位置）与偶数槽保持为零、
   两侧 canary 保护区、零尾块冲刷。
2. `edge_vectors`：合成侧中点（`x1[0]=±8192` → 输出 1/0）、正负奇数
   冲激（`±32767` → n=0 输出 `±2`）、低/高路径最终饱和对齐向量
   （定点断言 `ry[128]==32767`）与累加溢出证明。

### frames 组（2 个用例）

1. `lookahead_recursion`：新建 NB/WB/UWB 公开编码器/解码器，按第 3 节
   递归关系独立计算期望 lookahead 并与 `SPEEX_GET_LOOKAHEAD` 核对；
   这是 `recursive_delay` 突变的检出点。
2. `public_qmf_observation`：经 `speex_encode_int/speex_decode_int`
   生成并解码 **WB 18 帧、UWB 18 帧**（均 ≥16），帧图案在 f=5 显式单帧
   丢包（`bits=NULL`）、f=10/11 连续丢包、f=6 与 f=12 恢复；另有 6 帧
   **合法 NB 码流直接交给 WB/UWB 解码器**（仅公开入口，无高层模式设置），
   走 null-high QMF 路径。输出缓冲两侧有 canary，解码返回值与保护区都核对。

#### 只读观察点

在 `libspeex/sb_celp.c` 的三个 `qmf_synth` 调用点（PLC 丢帧路径
`sb_decode_lost`、null/NB-only 路径、常规路径）加了仅在
`-DTASK_QMF_OBSERVE=1` 下编译的钩子
`qmf_observe_synth_begin/end`（实现在 `tests/qmf_reference.c` 的观察存储）。
钩子在调用前**复制**两路带样本、调用后**复制**输出，不修改任何编解码状态；
生产/示例/baseline 构建不定义该宏，钩子整体编译掉，生产算法、公开 ABI、
原码流行为不变（三个突变补丁也针对未改动的原始行，可正常 apply）。

每条记录按 **decoder 实例指针 + layer（递归层）** 区分，带 site 标记
（0=lost，1=null/NB-only，2=normal）和全局序号。本次正确运行的记录计数
恰为：

```
总记录 72 = WB 18 + UWB(内+外) 36 + NB→WB 6 + NB→UWB(内+外) 12
layer1=48（16 kHz 轴）  layer2=24（32 kHz 外层）
site(lost/null/normal)=9/18/45
UWB 外层链式核对 24 次；UWB 内嵌 WB 实例指针与公开 wb/uwb 句柄均不同
```

每条记录都把“调用前的两路样本 + 调用后的输出”交给**同一个独立合成参照**，
按该 (实例, 层) 各自持久的参照状态推进并核对：定点逐点精确，浮点按各自
内部表示（生产 float32 → 观察存储 double；参照 double 累加）适用容差。

UWB 递归链的额外要求通过独立的 `chain_outer` 参照上下文满足：每个 UWB
外层记录的低带输入不取生产外层捕获的 `x1`，而是取**同一次解码中内层 WB
参照输出**（内层自身的舍入/饱和已包含）逐级推进；高带用捕获的真实 UWB
高带。两级合成是两个独立的直接卷积上下文，**没有**合并成一次理想浮点卷积，
也**没有**另解一次码流来冒充观察；期望从不按帧从生产中间结果刷新——参照
状态在整个帧序列上持续维护。

契约不把有损 PCM 与原始输入做等同比较；frames 组的数值证据全部来自 QMF
观察点的逐样本对拍与 lookahead 递归核对。

---

## 5. 公开链证明的边界

本契约能够证明：

1. 生产 `qmf_decomp` 的分析半滤波器在受控输入、分块、历史、尾块和边界
   内存上与独立直接定义一致（浮点容差内 / 定点逐点），且能检出高带符号
   错误（`analysis_sign` 突变）。
2. 生产 `qmf_synth` 的合成半滤波器在低-only、高-only、两路不同序列、
   非均匀分块、历史与保护区、尾冲刷上与独立定义一致，并能检出高带历史
   被清空（`high_history` 突变）。
3. 真实公开 WB/UWB 递归解码层在 72 次真实 QMF 调用（含丢帧、连续丢帧、
   恢复、NB 码流跨模式）中，其 QMF 合成输入/输出与同一参照一致；UWB
   外层低带由内层参照输出逐级推进，每层舍入/饱和独立包含。
4. 公开 ABI 报告的 WB/UWB 编码 lookahead 满足递归关系，能检出漏加 QMF
   延迟（`recursive_delay` 突变），无需用平移 PCM 掩盖首差。

本契约**不**声称：

- 编码器内部 CELP/LPC/码本的码流保真度或解码 PCM 与原输入的 SNR/逐样本
  一致性（那是 `libspeex/testenc.c` 等既有工具的范围；码流是有损的）；
- 对 `qmf_decomp` 编码器侧的递归观察（观察点按任务要求接在真实递归
  **解码**层；分析半滤波器由 analysis 组直接调用生产函数证明，且
  `analysis_sign` 突变正是在该组被检出）；
- 第三方平台汇编（ARM/Blackfin/SSE）路径；本环境用通用 C（clang，
  macOS arm64）构建 float 与 fixed 两种配置。

---

## 6. 示例 `examples/qmf_trace.c` 与 CSV

`qmf_trace` 只使用公开 `speex_encoder_init/speex_decoder_init/
speex_encode_int/speex_decode_int` 与 `SPEEX_GET_FRAME_SIZE/
SPEEX_GET_LOOKAHEAD`，自带 `main`，不链接测试参照、不使用观察宏。

用法：

```bash
.task-build/trace-float  <output.csv> [mode=1|2] [frames]
.task-build/trace-fixed  <output.csv> [mode=1|2] [frames]
```

`task_support/run.sh target` 每次用 `mktemp .task-build/trace-<variant>.XXXXXX`
给出**新的输出路径**并运行，然后用 awk 校验至少 3 行数据、每行至少 4 个
逗号字段、第 1 列是整数帧号、第 2 列样本数为正。CSV 列：

```
frame,samples,cum_samples,cum_time_coord,cum_signal_coord,frame_energy,cum_energy
```

- `frame`：从 1 开始的帧号；
- `samples`：`SPEEX_GET_FRAME_SIZE`（WB=320，UWB=640）；
- `cum_samples`：累计样本数；
- `cum_time_coord`：累计样本时间坐标减去公开报告的
  `encoder_lookahead + decoder_lookahead`（WB 223，UWB 509，已含递归
  QMF 延迟）；
- `cum_signal_coord`：解码 PCM 按补偿后全局样本坐标加权的累计坐标；
- `frame_energy` / `cum_energy`：本帧 / 累计 `Σ out[i]^2`。

默认 12 帧（≥3），已在 float/fixed、WB/UWB 下验证写出且通过格式校验。

---

## 7. 退出码与突变检出约定

- 正确代码：`.task-build/tests-float` 与 `.task-build/tests-fixed` 均输出
  三个 `GROUP ... COMPLETE` 与 `TARGET_COMPLETE cases=7`，退出 0；
  `bash task_support/verify.sh` 最后打印 `QMF_CONTRACT_OK mutants=3`。
- 任一内容不符：比较器打印一行
  `CONTENT_MISMATCH config=<float|fixed> layer=<组/层> frame=<帧/块序号>
  expected=<首样本期望> actual=<首样本实际>`，随后 `TASK_CHECK(0)` 使
  用例返回非零，`task_support/driver.c` 以 **4** 退出。
- 三个规定突变及预期检出组：
  - `analysis_sign`（`filters.c` 分析高带输出取负）→ analysis 组
    `block_contract` 首条高带长块对拍；
  - `high_history`（`filters.c` 合成高带历史槽填 0）→ synthesis 组
    `block_contract` 的第二个分块起的历史对拍；
  - `recursive_delay`（`sb_celp.c` 编码 lookahead 漏加 `QMF_ORDER-1`）
    → frames 组 `lookahead_recursion`。
  每个突变在 float 与 fixed 两个测试二进制中都必须因 `CONTENT_MISMATCH`
  退出 4；编译失败或崩溃（非 4）会被 `verify.sh` 判为
  `MUTANT_REJECTED_INCORRECTLY` / `MUTANT_VARIANT_FAILURE`。

测试只在 `TASK_QMF_OBSERVE` 宏下增加只读观察点；除此之外生产算法、公开
ABI 与原码流行为保持不变。`task_support/check.h`、`driver.c`、
`build.sh`、`verify.sh` 与三个突变补丁均未改动；仅 `task_support/run.sh`
中临时日志的 `mktemp` 调用改为优先使用 `$TMPDIR` 模板、失败回退到
`.task-build/`（纯环境兼容性修正，不改变构建、用例注册、退出码或
`CONTENT_MISMATCH`/GROUP 校验逻辑）。在受限沙箱中直接执行
`bash task_support/verify.sh` 已通过，结尾为 `QMF_CONTRACT_OK mutants=3`。
