# RExt 跨分量残差预测 × RDPCM 交互回归说明

本目录新增三个文件，构成一套不依赖 Python / 外部编解码器 / 下载工具的 C++17 回归：

- `rext_residual_cases.cc` —— 用真实 `seq_parameter_set` / `pic_parameter_set`、
  `de265_image`、`thread_context`、`CABAC_decoder` 与 `CABAC_encoder_bitstream`
  手工规划语法字节，直接连续调用生产代码 `read_transform_unit()`；包含
  `task_support/check.h`，不写 `main`，通过 `task_cases[] / task_case_count`
  向 `task_support/driver.c` 注册 `syntax / residual / reference` 三组共 9 个用例。
- `rext_residual_model.h / .cc` —— 独立整数参照模型（纯 C++17，不链接、不调用
  libde265 的变换/解码函数），按自然坐标独立计算反量化、transform skip 缩放、
  水平/垂直 RDPCM 累加、跨分量 scale 与最终加预测+裁位，以及全 pel 运动补偿参照。

构建与运行入口（仓库根目录）：

```bash
bash task_support/run.sh baseline   # 构建原库并真实解码 testdata/girlshy.h265
bash task_support/run.sh target    # 干净构建原库 -> 编译运行本回归 -> 三份变异副本检出 -> 再跑 girlshy 基线
```

`task_support/link_cases.sh` 用 `c++ -std=c++17 -DLIBDE265_STATIC_BUILD` 把
`rext_residual_cases.cc`、`rext_residual_model.cc`、`task_support/driver.c` 与
`libde265.a` 直接链接；没有改动顶层 CMake 或生产算法。

## 1. 范围与配置约定

- 仅覆盖逐行、单层的小规模 YUV 4:4:4；位深 8 与 10；TU 边长 4×4 与 8×8；
  CTB/CB 取 8×8（`set_CB_log2size_range(3,3)`），TB 范围 4..8
  （`set_TB_log2size_range(2,3)`）；默认缩放矩阵
  （`scaling_list_enable_flag=0`，走 `levelScale` 表的默认反量化）。
- 不使用 16 位系数、SCC、分层、tile/WPP、显示重排、SAO/去块；测试直接驱动
  `read_transform_unit`，因此不经过 CTB/CU 树和 slice 头解析。
- 每个用例都自建真实 SPS/PPS 对象并调用 `compute_derived_values()` /
  `set_derived_values()`（含扫描表），再 `de265_image::alloc_image(..., sps, ...)`
  分配真实平面与元数据；`thread_context` 挂到真实 `decoder_context`（SIMD 关闭，
  全部使用随附的标量 fallback 核）。
- CABAC 码流由 `CABAC_encoder_bitstream` 写出，编码器使用一份与解码器
  `tctx.ctx_model` 同 `initType/QPY` 初始化的独立 `context_model_table`，
  上下文随编码同步演化；输出经终结位 + trailing bits + `flush_VLC` 后，
  再去掉 `CABAC_encoder_bitstream` 插入的防竞争字节，才交给
  `CABAC_decoder::init/init_CABAC`。字段顺序、上下文下标、期望系数全部由本文件
  手工给出，没有用生产解码器反向生成参照。
- 为让 QP 推导落在统一的手算点，8 位用例 `SliceQPY/上下文 QPY=26`
  （推导得 `qPYPrime=26`）；10 位用例取 `SliceQPY=14`，经
  `QPY = ((14 + 52 + 2*12) % (52+12)) - 12 = 14`，故
  `qPYPrime = QPY + QpBdOffset_Y(=12) = 26`，4:4:4 的 Cb/Cr 不经
  `table8_22`，`qPCbPrime=qPCrPrime=26`。所有手算都用 `qP=26`。

## 2. 独立整数模型（与生产核逐一对应）

`qP=26` 时 `levelScale[2]=51`，`fact = 51 << (26/6=4) = 816`。

默认反量化（`transform.cc` 无缩放表分支，`bdShift = BitDepth + Log2n - 9`，
`offset = 1 << (bdShift-1)`，有符号右移按向下取整）：

| 位深 | n | bdShift | offset | 量化 level | 反量化 d |
|---|---|---|---|---|---|
| 8 | 4 | 1 | 1 | +1 | `(816+1)>>1 = 408` |
| 8 | 4 | 1 | 1 | −1 | `(-816+1)>>1 = -408` |
| 8 | 8 | 2 | 2 | +1 | `(816+2)>>2 = 204` |
| 8 | 8 | 2 | 2 | −1 | `(-816+2)>>2 = -204` |
| 8 | 8 | 2 | 2 | +2 | `(1632+2)>>2 = 408` |
| 10 | 8 | 4 | 8 | +1 | `(816+8)>>4 = 51` |
| 10 | 8 | 4 | 8 | +2 | `(1632+8)>>4 = 102` |

transform-skip 缩放（`fallback-dct.cc`，`tsShift=5+Log2n`，
`bdShiftTS=max(20-BitDepth,0)`，`rnd=1<<(bdShiftTS-1)`）：

| 位深 | n | tsShift | bdShiftTS | rnd | d | 缩放项 |
|---|---|---|---|---|---|---|
| 8 | 4 | 7 | 12 | 2048 | +408 | `(408<<7 + 2048)>>12 = 13` |
| 8 | 4 | 7 | 12 | 2048 | −408 | `(-52224+2048)>>12 = -13` |
| 8 | 8 | 8 | 12 | 2048 | +204 | `(204<<8 + 2048)>>12 = 13` |
| 8 | 8 | 8 | 12 | 2048 | −204 | `(-52224+2048)>>12 = -13` |
| 8 | 8 | 8 | 12 | 2048 | +408 | `(408<<8 + 2048)>>12 = 26` |
| 10 | 8 | 8 | 10 | 512 | +51 | `(51<<8 + 512)>>10 = 13` |
| 10 | 8 | 8 | 10 | 512 | +102 | `(102<<8 + 512)>>10 = 26` |

RDPCM：每个系数先单独做上面的缩放取整，再沿方向做前缀和
（`rdpcm_h/v_fallback`）：水平（mode=1）按行 `sum += term[y*n+x]`；
垂直（mode=2）按列 `sum += term[y*n+x]`。注意单个 DC 项会让整行/整列的
累积残差保持该值（后续零项不改变和）。

跨分量（`transform.cc cross_comp_pred`，本套件 YUV444 位深相同，
`BitDepthY-BitDepthC=0`）：

```
cross[y,x] = ( ResScaleVal * lumaRaw[y,x] ) >> 3      // 有符号向下取整
chromaResidual[y,x] += cross[y,x]
```

其中 `lumaRaw` 是亮度**未加预测、未裁范围**的有符号残差缓冲
（`tctx->residual_luma`，skip/RDPCM 之后、`add_residual` 之前），这正是
girlshy 摘要看不到、而本回归逐样本保护的状态。

最后重建（`fallback-dct.h add_residual_fallback`）：

```
pixel = Clip_BitDepth( prediction[y,x] + residual[y,x], BitDepth )
```

裁剪发生在每个平面各自加完预测之后；模型按同一顺序逐样本计算。

## 3. 语法计划与样本的对应关系

所有残差用例都把系数计划成**单个 DC 系数**（扫描位置 0，即
`last_significant_coeff_x/y_prefix=0`，4×4 亮度前缀上下文
`LAST_X/Y+0`，8×8 亮度 `LAST_X/Y+3`；色度统一 `LAST_X/Y+15`）。该系数是
解码器播种的最后一个显著系数，因此不编码任何 `significant_coeff_flag`；
其后只编码 `coeff_abs_level_greater1_flag`（首系数、ctxSet=0、
greater1Ctx=1 → 亮度 `G1+1`，色度 `G1+17`），`|level|=2` 时再编码
`coeff_abs_level_greater2_flag`（亮度 `G2+0`、色度 `G2+4`，本套件 g2=0），
最后一个 bypass `coeff_sign_flag`（1 表示负）。

跨分量 scale 语法（`read_cross_comp_pred`）：
`log2_res_scale_abs_plus1` 用一元上下文（每分量 4 个上下文，
`LOG2_SCALE + 4*cIdxMinus1 + binIdx`，值 v 编码为 v 个 1 后接 0，v=0 只有
一个 0）；v≠0 时再编码 `res_scale_sign_flag`（`RES_SCALE_SIGN+cIdxMinus1`，
0 正 1 负），得到 `ResScaleVal = (1 << (v-1)) * (1-2*sign)`，可取
0、±1、±2、±4、±8。

| 用例（组） | 画面/位深/TU 序列 | 语法计划要点 | 关键手算样本（绝对坐标，got=生产，expected=模型） |
|---|---|---|---|
| `syntax_4x4_adjacent_scales`（syntax） | 8×8/8bit；TU A@(0,0) 4×4、TU B@(4,0) 4×4，同一 CABAC 流连续两次 `read_transform_unit`；INTER | A：qpδ=0；亮度 skip=1、显式 RDPCM flag=0、DC +1；Cb scale=+1（v=1,sign=0）+ DC +1；Cr scale=−2（v=2 一元 `1,1,0`,sign=1）+ DC −1。B：亮度 DC −1；Cb/Cr scale 均显式 0（只发一个 0，无 sign），Cb DC +1、Cr DC +1 | A：Y(0,0)=160+13=**173**；Cb(0,0)=120+(13+`(+1·13)>>3=1`)=**134**；Cr(0,0)=200+(−13+`(−2·13)>>3=−4`)=**183**。B：Y(4,0)=160−13=**147**；Cb(4,0)=120+13=**133**；Cr(4,0)=200+13=**213**。状态断言：A 后 `ResScaleVal==-2`、各 `nCoeff==1` 与 `coeffList` 符号；B 后 `ResScaleVal==0`（scale 不带入下一 TU） |
| `syntax_8x8_state_switch`（syntax） | 16×8/8bit；TU A@(0,0) 8×8、TU B@(8,0) 8×8 全 CBF=0 | A：亮度 DC −1；**Cb CBF=0 但 scale=−1**（走 `slice.cc` 的零 CBF 跨分量重建分支）；Cr CBF=1、DC +1、scale=+1。B：三分量 CBF 全 0，不发任何语法；`cbf_luma=0` 使 `do_cross_component_prediction=false` | A：Y(0,0)=150−13=**137**；Cb(0,0)=100+`((−1·−13)>>3)=1`=**101**（零 CBF 仍加入亮度残差）；Cr(0,0)=190+13+`((+1·−13)>>3=−2)`=**201**。B：整块保持预测常量 150/100/190；A 后 `ResScaleVal==+1`，B 后 `==0` |
| `residual_cross_scales_8bit`（residual） | 8×8/8bit；单 TU@(0,0) 8×8；Cb/Cr 不同正负 scale | 亮度 DC −1（RY=−13）；Cb scale=+1 + DC +1；Cr scale=−2 + DC −1 | Y(0,0)=200−13=**187**；Cb(0,0)=120+13+`(−13>>3=−2)`=**131**（负且不可整除：−13/8 向下取整 −2，而非向零 −1）；Cr(0,0)=200−13+`((−2·−13)>>3=3)`=**190** |
| `residual_zero_cbf_10bit_sequence`（residual） | 24×8/10bit；TU A@(0,0)、B@(8,0)、C@(16,0) 均 8×8，同一流连续处理 | A：亮度 DC **+2**（g1=1,g2=0,sign=0）→ RY=+26，预测 1023 → 末级高位饱和裁到 1023；Cb CBF=0、scale=−1，预测填 0 → 跨项 `(−1·26)>>3=−4` 后加 0 裁到 **0**（低位饱和）；Cr CBF=0、scale=+2，预测 500 → `(2·26)>>3=6` → **506**。B：两色度 scale 显式 0 且各自有 DC（Cb +1、Cr −1），亮度 DC +1；验证 A 的 scale 不泄漏。C：全 CBF=0、无语法 | A：Y(0,0)=clip(1023+26)=**1023**；Cb(0,0)=clip(0−4)=**0**；Cr(0,0)=**506**。B：Y(8,0)=clip(1023+13)=**1023**；Cb(8,0)=0+13=**13**；Cr(8,0)=500−13=**487**。C：24×8 平面保持 1023/0/500。并断言三个 `qPPrime==26` |
| `residual_explicit_rdpcm_hv_4x4`（residual） | 8×8/8bit，关闭跨分量；TU A@(0,0) 4×4 dir=0(H) DC −1；TU B@(4,0) 4×4 dir=1(V) DC +1 | INTER 且 `explicit_rdpcm_enabled=1`；每块编码 `explicit_rdpcm_flag=1` 与方向位；上下文 `RDPCM_FLAG+0`、`RDPCM_DIR+0`（色度用 +1） | A：H 前缀和使第 0 行四个样本残差均为 −13 → Y(0,0..3,y=0)=**147**，其余 160。B：V 前缀和使局部第 0 列（绝对 x=4，y=0..3）残差均为 +13 → Y(4,0..3)=**173**。状态断言解码后 `explicit_rdpcm_dir` 分别为 0/1 |
| `residual_intra_implicit_rdpcm_h_8x8`（residual） | 8×8/8bit；角落 8×8 帧内 TU，亮度模式 10（水平），Cb/Cr CBF=0 用 DC 帧内预测 | SPS `implicit_rdpcm_enabled=1`、PPS skip=1；元数据 `set_IntraPredMode(0,0,3,10)`；角点无邻样，参考样本替换为中点 128，模式 10 角预测（angle=0 + 顶部边界滤波）恒为 128；亮度 DC −1 + skip → 隐式 H RDPCM（`decode_TU` 中 mode 10→residualDpcm=1） | 预测全 128；H 累积后第 0 行残差 −13 → Y(x,0)=**115**（x=0..7），其余 Y=**128**；Cb/Cr 零 CBF 的 DC 角预测恒 128 |
| `residual_intra_implicit_rdpcm_v_8x8`（residual） | 同上，亮度模式 26（垂直），DC +1 | mode 26→residualDpcm=2；模式 26 角预测 + 左边界滤波恒 128 | V 累积后第 0 列残差 +13 → Y(0,y)=**141**（y=0..7），其余 Y=**128**；Cb/Cr=128 |
| `reference_mc_fullpel_8bit_sentinels`（reference） | 24×16/8bit 重构参考图（由一个带跨分量的 8×8 TU 重建，写入确定性图案）；后继 24×16 目标图，PB@(4,4) 8×8，MV=(8,4)（1/4 像素单位 → 整 pel 偏移 (2,1)），L0 `refIdx=0` → 真实 `RefPicList[0][0]=0` 与 `generate_inter_prediction_samples()` | `McTestContext : public base_context` 的 `get_image(0)` 返回重构图像；置 `PicState=UsedForShortTermReference`；目标平面按 stride=32 整行填哨兵 `0xA5` | 真实全 pel 路径 `ref<<6` 再 `(+32)>>6` 回裁等于原参考样本；模型从实际重构平面按源原点 (6,5) 独立计算，逐平面逐样本比对 PB 矩形（首差格式 `MISMATCH ... c=.. x=.. y=.. got=.. expected=..`）；PB 矩形外、行尾/stride 空隙与块四周全部哨兵保持 `0xA5` |
| `reference_mc_fullpel_10bit_sentinels`（reference） | 同上，10bit（哨兵 `0x0A5`，shift3=4，`(src<<4 + 8)>>4` 回裁） | 同 8bit | 逐平面一致且哨兵不变 |

失败时统一由模型比较器在**首个差异样本**打印：

```
MISMATCH case=<用例名> c=<0|1|2> x=<绝对横坐标> y=<绝对纵坐标> got=<实际整数> expected=<模型整数>
```

随后 `TASK_CHECK` 令该用例返回非零，`task_support/driver.c` 打印
`FAIL <file>:<line> <expr>` 并以状态 4 退出。

## 4. 三份变异副本的检出对应（`task_support/mutations.sh`）

入口在三份独立临时源码副本中分别注入一个最小变异，要求副本都能编译、
且测试因上述断言失败（`mutations.sh` 同时 grep `^FAIL ` 与严格的
`^MISMATCH ... c=[0-2] x=[0-9]+ y=[0-9]+ got=-?[0-9]+ expected=-?[0-9]+$`）：

| 变异 | 注入点 | 首先触发的用例 / 实测首条 MISMATCH |
|---|---|---|
| `no_cross`：跨分量相加被禁 | `libde265/transform.cc` `cross_comp_pred` 内 `const int ResScaleVal = tctx->ResScaleVal;` → `= 0;` | `syntax_4x4_adjacent_scales`：`MISMATCH case=syntax_4x4_adjacent_scales c=1 x=0 y=0 got=133 expected=134`（Cb 少加 `(+1·+13)>>3=1`） |
| `no_zero_cbf`：零 CBF 色度重建被禁 | `libde265/slice.cc` `else if (!cbf && cIdx != 0 && tctx->ResScaleVal)` → `else if (false && ...)` | `syntax_8x8_state_switch`（第 1 个语法用例仍全过）：`MISMATCH case=syntax_8x8_state_switch c=1 x=0 y=0 got=100 expected=101`（Cb CBF=0 的跨分量项丢失） |
| `swap_direction`：交换显式 RDPCM 方向 | `libde265/slice.cc` `residualDpcm = (tctx->explicit_rdpcm_dir ? 2 : 1);` → `? 1 : 2` | `residual_explicit_rdpcm_hv_4x4`（两个语法组与前两个 residual 用例均过）：`MISMATCH case=residual_explicit_rdpcm_hv_4x4 c=0 x=1 y=0 got=160 expected=147`（dir=0 本应水平铺行，变异后走垂直，(1,0) 回到预测 160） |

原版树 `bash task_support/run.sh target` 必须全部用例通过，驱动输出
`GROUP syntax cases=2 checks=18 COMPLETE`、
`GROUP residual cases=5 checks=28 COMPLETE`、
`GROUP reference cases=2 checks=34 COMPLETE` 与
`TARGET_COMPLETE cases=9`，随后 `MUTATIONS_COMPLETE count=3`，
最后运行 `task_support/baseline.cc` 完成 girlshy 公开码流的整块 vs 17 字节
碎块 + `de265_reset` 重放对照（帧数/字节数/FNV 哈希一致）。

## 5. 与 girlshy 基线的关系

`testdata/girlshy.h265`（316×240，75 帧）的公开推流、取图、排尾
（`de265_flush_data` + `de265_get_next_picture`）、`de265_reset` 后
17 字节碎块重放与整块输入的帧数/字节数/FNV-1a 哈希一致性，由随附的
`task_support/baseline.cc` 与 `run.sh baseline/target` 末尾的
`.task-build/baseline` 负责，本回归不修改 `task_support/` 与现有素材，
只新增 `tests/` 下三个源文件与本说明。
