# CNG 独立数值回归模型说明（CNG_REFERENCE.md）

本文件说明 `tests/cng_reference.h` / `tests/cng_reference.c` 这套独立 C 数值模型的
边界、逐操作整数规则、实际被用例命中的分支，以及 `CONTENT_MISMATCH` 首差异的读法。
配套用例在 `tests/cng_contract.c`，变异检出脚本是 `tests/check_cng_variants.sh`。

保护对象是仓内**当前 Annex B 定点 CNG 路径**（`src/cng.c` 的
`computeComfortNoiseExcitationVector` 与 `decodeSIDframe` 的增益平滑、
`src/decoder.c` 的帧调度/历史搬移）。生产算法与公开接口保持原行为，本次没有修改
任何 `src/`、`include/` 或 `task_support/` 文件。

## 1. 模型边界

独立模型**只重建 CNG 激励解算与 CNG 状态推进**，具体包括：

- 16 位 LCG 随机序列（`seed*31821 + 13849`，模 2¹⁶）以及每子帧的随机位提取
  （分数延迟相位、整数延迟、四个脉冲的位置/符号、随机自适应增益 `Ga`）；
- 12 个有符号 16 位随机数求和 → 算术右移 7 的高斯项，以及其能量 `Eg`；
- 高斯缩放系数的两级 `MULT16_32_Q15`、Q7 平方根 / Q31 反平方根多项式重建
  （常量与多项式系数照抄 `src/g729FixedPointMath.h`，但用模型自己的宽整数原语
  逐拍执行，不调用生产内联函数或运算宏）；
- `b30[31]` 分数延迟因果插值（含原地写回时后序 `n` 读到本帧已写样本的行为）；
- `Ga` 的 Q15 舍入乘、饱和、高斯项相加饱和；
- `Ea`、四脉冲交叉项 `Ei`、`K`、二次方程判别式 `delta` 的 64 位表达式，
  包括负判别式高斯回退时 **`Ei` 不清零、在原累加值上再累计一次** 的顺序；
- `delta` 缩放到 32 位的“偶数次缩放”修正、平方根与 `Ei` 同尺、两根计算与
  “取绝对值较小根”的选择、带符号最终右移、四脉冲写入（32 位加减后截断到 int16，
  此步无饱和）；
- timeline/isolation 状态机：`receivedSIDGain`（`SIDGainCodebook[32]` 的独立副本）、
  首 SID 直接采用、其后 `7/8 旧平滑 + 1/8 新接收` 的两次整数运算、
  每帧后按 `memmove(buf, buf+80, 154*2)` 搬移 154 点历史、活动语音把种子重置为
  `11111`、CNG 擦除/停发继续原种子。

模型**不**证明、也不重建以下部分（任务明确允许使用生产结果）：

- SID 的 LSP/LSF 解码、LSP→LP、LP 合成滤波、后滤波、后处理与最终 PCM；
- 正常语音的编解码（用现有 `bcg729Encoder` 从整数公式 PCM 生成 10 字节帧，
  再喂真实 `bcg729Decoder`）；
- 生产解码器内部的其它上下文。

模型自身的 `cng_reference.c` 只包含标准头与 `cng_reference.h`，**不 include、
不调用**任何生产 CNG / 随机数 / 自适应码本 / 定点数学函数或
`fixedPointMacros.h` 运算宏。`b30` 与 `SIDGainCodebook` 是作为“格式表/数值常量”
逐字复制的只读数据。`cng_contract.c` 才是比较 harness：它同时调用生产
`computeComfortNoiseExcitationVector` 与真实 `bcg729Decoder` 作为对照 oracle。

### 每段 CNG 入段的唯一一次生产读数

timeline/isolation 中，每一段连续 CNG 的**第一帧之前**，允许从一个“独立回放相同
输入前缀的旧 decoder”（`rp`）读取**一次** `excitationVector[0..153]` 注入模型，
随后模型完全自推进：入段后的每一 CNG 帧都不再读取生产激励或生产平滑状态；
种子、SID 增益、平滑增益、活动标志全部由模型维护。首次入段（8 帧语音后，事件
k=8）与恢复语音后的再次入段（6 帧恢复语音后，k=23；isolation 长静音用例在
k=37）都按同一边界处理。

## 2. 显式整数规则

模型用 `int64_t` 中间量 + 显式截断复刻生产宏在 clang/arm64（库以 `-O0` 构建、
测试以 `-O2` 构建）上的低 32/16 位回绕语义：

- `wrap_i32(x) = (int32_t)(uint32_t)x`（经 `memcpy` 保留二进制位模式）；
  `wrap_i16` 同理截到 2¹⁶；
- 有符号右移一律按算术移位 = 向下取整 `floor(a / 2^s)`（生产 `SHR` 对负
  `word32/word64` 在该工具链上生成 `asr`）；
- `PSHR(a,s) = asr32(wrap32(a + (1 << (s-1))), s)`（对应宏先加
  `(1<<s)>>1` 再算术右移）；
- `SATURATE(x, 0x7fff)` 钳到 `[-32768, 32767]`；
- `MULT16_16(a,b)` 按宏原样把两个操作数当 **int32** 相乘并回绕 32 位
  （名字里的 16 不代表操作数截断为 int16——这是移植时最容易错的一点，
  高 Q3 增益下 `(40*g)>>3` 可超过 32767）；
- `MULT16_32(a,b)` 只把第一个参数截到 `int16`；`MULT16_32_Q15/P15` 按宏拆成
  `a*(b>>15)` 与 `a*(b&0x7fff)>>15`（P15 的低积用 `PSHR` 舍入）后 `ADD32`；
- 赋值给 `int16_t` 存储时按低 16 位截断（与生产对同一工具链的实现定义转换一致）。

这些原语已用一个独立 scratch 程序把 `ref_sqrt_q0q7` / `ref_invsqrt_q0q31` /
各 Q15 乘与生产头文件内联实现做过数十万组逐值比对，全部一致；契约的逐点比较
则是最终防线。

## 3. 可核对的逐操作公式（与 `src/cng.c` 同序）

记一个子帧的输入为：Q3 目标增益 `G`、种子 `s`、234 字缓冲 `ev`（`ev[-154..-1]`
为 154 点历史，`ev[0..39]` 为本子帧 40 点输出槽；第二子帧基准为 `ev+40`）。

### 3.1 随机序列

```
R_n = (uint16_t)(s_n * 31821 + 13849)      # 乘法/加法按 uint32，再取低16位
s_{n+1} = R_n
```

每个子帧恰好消耗 **483** 次：3 个参数字 + 40×12 个高斯随机数；每帧 966 次
（与 `task_support/baseline.c` 的 `advance(...,966)` 一致）。

### 3.2 前三个随机字的位布局（严格按代码移位顺序）

字 `R0`（音调/脉冲参数）：

```
f_raw = (R0 & 0x0003) - 1          # 取值 -1..2；若 f_raw==2 则改 0
f     = f_raw                      # 最终相位 -1/0/+1
r = R0 >> 2
k = (r & 0x003F) + 40              # 整数延迟 40..103
r = r >> 6
p0 = (r & 7) * 5
r = r >> 3;  s0 = r & 1
r = r >> 1;  p1 = (r & 7) * 5 + 1
r = r >> 3;  s1 = r & 1
```

字 `R1`（脉冲 2、3）：

```
p2 = (R1 & 7) * 5 + 2
r = R1 >> 3;  s2 = r & 1
r = r >> 1;  p3 = (r & 1) + 3
r = r >> 1;  p3 += (r & 7) * 5
r = r >> 3;  s3 = r & 1
```

字 `R2`（随机自适应增益）：

```
Ga = (R2 & 0x1FFF) << 1            # 0..16382，Q15，严格 < 0.5
```

### 3.3 高斯项与能量

```
T_i = Σ_{j=0..11} (int16)R_{...}          # 12 个 uint16 按 word16 解释后 ADD32
g_i = (int16)(T_i >>s 7)                   # 算术右移
Eg  = Σ_{i=0..39} g_i^2                    # MAC16_16 逐次 int32 回绕累加
```

缩放系数两级（完全复刻宏）：

```
Gg1 = MULT16_32_Q15(25905, InvSqrt_Q0Q31(Eg))   # 25905 = 1/2·sqrt(40) 的 Q1.13
Gg  = MULT16_32_Q15((int16)G, Gg1)
```

`InvSqrt` 与 `Sqrt` 是 `g729FixedPointMath.h` 中静态内联的多项式近似
（`C0=3634,C1=21173,C2=-12627,C3=4204`，以及
`k=(19-clz32(x))>>1` 的规整化、`VSHR32` 方向、每层 `ADD16` 截断），模型逐拍
重建；`Eg==1` 时 `InvSqrt` 特判返回 `0x7fffffff`，`Eg==0` 生产会除零——
受控用例与 timeline 中均不出现 `Eg==0`。

每个高斯样本缩放（注意负样本是“先对正幅度缩放、饱和、**再取负**”）：

```
若 g_i < 0:
    t  = PSHR2( MULT16_32_Q15((int16)(-g_i), Gg) )
    g'_i = (int16)( - SATURATE16(t) )
否则:
    g'_i = (int16)( PSHR2( MULT16_32_Q15(g_i, Gg) ) )     # 此分支无饱和
```

### 3.4 分数延迟因果插值

相位映射（与 `computeAdaptativeCodebookVector` 相同的指针/下标）：

```
f == +1: base = &ev[-(k+1)]; t = 2
otherwise: base = &ev[-k];       t = -f        # f=0 -> 0；f=-1 -> +1
对 n=0..39:
  acc = 0
  对 i=0..9, j=0,3,...,27:
    acc += ev[base[n-i]]      * b30[t  ][j]    # ITU 符号约定 u(n-k-i)
    acc += ev[base[n+1+i]]    * b30[3-t][j]    # u(n-k+1+i)
  ev[n] = SATURATE16(PSHR15(acc))
```

循环按 `n` 递增**原地写 `ev[n]`**；当 `k=40`、`n` 较大时第二求和会读到
`ev[0..8]` 这些本帧刚写出的自适应样本——模型在同一个 234 字缓冲上按相同顺序
执行，自然复现这一因果反馈。第二子帧的基准是 `ev+40`，其插值读到
`ev[80..193]`，其中 `ev[154..193]` 正是**第一子帧已加完四脉冲的最终激励**，
即跨子帧反馈。

随后：

```
ev[i] = SATURATE16( MULT16_16_P15(ev[i], Ga) )          # Ga 缩放（舍入）
ev[i] = SATURATE16( ev[i] + g'_i )                      # 加高斯
```

### 3.5 能量、交叉项、K 与判别式

```
Ea = Σ_{i=0..39} ev[i]^2                       # 此时 ev 已是 Ga 缩放+高斯混合
Ei = Σ_{i=0..3} sign_i ? +ev[p_i] : -ev[p_i]    # 四个高度为 1 的未缩放脉冲
K  = MULT16_32( (int16)G,  SHR( MULT16_16(40, G), 3) )
   = G * ((40*G) >> 3)                          # 注意：是现有整数顺序，不是理想 40G
```

判别式的 64 位表达式保留宏的截断怪癖（`SUB64(a,b)` 会把第二个 64 位操作数
截成 `word32`）：

```
T   = (int32)( (int64)Ea << 3 )                # SHL64 后被 SUB64 强转 word32
D   = (int64)Ei*Ei + asr64( (int64)K - (int64)T, 1 )
```

**负判别式回退（`D < 0`）**：

```
ev[0..39] = g'[0..39]                           # 丢弃自适应混合，只留高斯
# 关键：Ei 不重置为 0，在旧 Ei（混合向量在四个脉冲位置的带符号和）上再累计一次：
Ei = Ei + Σ_{i=0..3} sign_i ? +g'[p_i] : -g'[p_i]
D  = Ei*Ei + MULT16_32_P15(24576, K)            # 24576 = 0.75 的 Q15（舍入乘）
```

### 3.6 偶数次缩放、同尺平方根与两根

```
dsf = 0
while D >= 0x80000000:  D = asr64(D,1); dsf++   # D 此处非负
if dsf 为奇数:          D = asr64(D,1); dsf++   # 强制 dsf 为偶数
S  = Sqrt_Q0Q7( (uint32)D )                     # Q7 近似
EiS = SVSHR32(Ei, dsf/2 - 7)                    # 把 Ei 移到 Q(7-dsf/2) 尺
Rp = wrap32(S - EiS)                            # -b + sqrt
Rm = wrap32(-(S + EiS))                         # -b - sqrt
Gf = Rp; chosen=0
if ABS(Rm) < ABS(Gf): Gf = Rm; chosen=1         # 生产规则：取绝对值较小根
shift = 2 + 7 - dsf/2
Gf = VSHR32(Gf, shift)                          # 算术右移（shift 可为负=左移），再除 4
for i in 0..3:
    ev[p_i] = (int16)( sign_i ? wrap32(ev[p_i] + Gf)
                               : wrap32(ev[p_i] - Gf) )   # 无饱和，截断 int16
```

### 3.7 增益平滑与帧推进（timeline 状态机）

每帧 CNG（`decodeSIDframe` 尾部）：

```
若本帧带 2 字节 SID：received = SIDGainCodebook[gainIndex]
若上一帧活动标志 prevActive == 1（段首 SID）：
    smoothed = received                          # eq B.19 首 SID 直接采用
否则：
    smoothed = (int16)( smoothed - (smoothed >> 3) )
    smoothed = (int16)( smoothed + (received >> 3) )
随后以 smoothed 作为 G 跑 3.1–3.6 的两个子帧；
帧末 memmove(hist, ev_base+80, 154*2)；activeFlag = 0。
活动语音帧：activeFlag = 1；CNG 种子 = 11111（每帧重置）。
CNG 停发（NULL,len0,SIDFlag=1）与 CNG 擦除（NULL,frameErasureFlag=1 且上一帧非活动，
decoder 内部把 SIDFrameFlag 置 1）：不带新增益，received 保持，平滑照常，种子继续。
```

## 4. 四脉冲手算小例子（取自 `exc-E1` 子帧 0，全部数字可复核）

用例坐标：`instance=exc-E1`，历史生成器 `profile=0, cap=300`
（`cng_make_history`），`seed=1`，`targetGain G=160`（Q3，对应码表索引 11 的
160）。生产函数与模型逐点一致（`diffs=0`），下列中间量由模型诊断结构打印，
且每一步都能用第 3 节公式手算闭合。

**三个随机字与位提取**（LCG 递推）：

| 字 | 值（十进制/十六进制） | 提取结果 |
|---|---|---|
| R0 | 45670 / `0xB266`（LCG(1)） | `f=+(2-1)=+1`；`k=(11417&63)+40=25+40=65`；`p0=(178&7)*5=10`；`s0=22&1=0`；`p1=(11&7)*5+1=16`；`s1=1&1=1` |
| R1 | 18119 / `0x46C7` | `p2=(7)*5+2=37`；`s2=2264&1=0`；`p3=(1132&1)+3=3`，再 `+(566&7)*5=+30` → `33`；`s3=70&1=0` |
| R2 | 58356 / `0xE3F4` | `Ga=(58356&0x1FFF)<<1 = 1012<<1 = 2024` |

即四脉冲为 `(p,s) = (10,负),(16,正),(37,负),(33,负)`，相位 `f=+1`
（插值基准 `ev[-(65+1)]`、`t=2`），整数延迟 65。第一子帧 483 次随机调用后
种子为 `52116`（整帧两子帧后 `1251`）。

高斯/混合阶段关键值：`Eg = 13009012`，两级系数 `Gg1 = 470396`、`Gg = 2296`；
自适应+高斯混合后 `Ea = 6692`。四个脉冲位置上的**脉冲写入前**混合样本可由
最终值反推（见下表），它们给出交叉项：

```
Ei = -x[10] + x[16] - x[37] - x[33]
   = -( 4) + ( 1) - (11) - ( 5) = -19          # 与诊断 Ei=-19 完全一致
```

`K` 与判别式（本路径 `D≥0`，无回退）：

```
K = 160 * ((40*160) >> 3) = 160 * 800 = 128000
Ea*8 = 6692*8 = 53536
D = (-19)^2 + ((128000 - 53536) >> 1)
  = 361 + (74464 >> 1) = 361 + 37232 = 37593   # 与 deltaRaw=37593 一致
```

`37593 < 2^31`，故 `dsfRaw=dsf=0`（不触发偶数修正）。平方根/同尺/两根：

```
S   = Sqrt_Q0Q7(37593) 重建 = 24834           # Q7 多项式近似（非 IEEE sqrt）
EiS = SVSHR32(-19, -7) = (-19) << 7 回绕 = -2432
Rp  = S - EiS = 24834 - (-2432) = 27266       # -b + sqrt
Rm  = -(S + EiS) = -(24834 - 2432) = -22402    # -b - sqrt
|Rm|=22402 < |Rp|=27266  → 选 Rm（rootChosen=1）
shift = 2 + 7 - 0 = 9
Gf = asr(-22402, 9) = floor(-22402/512) = -44  # 带符号算术右移
```

四脉冲写入（负脉冲做 `cur - Gf`，正脉冲做 `cur + Gf`）：

| i | 位置 p | 符号 | 写入前 x[p] | 运算 | 写入后最终样本 |
|---|---:|:---:|---:|---|---:|
| 0 | 10 | 负 | 4 | `4 - (-44)` | **48** |
| 1 | 16 | 正 | 1 | `1 + (-44)` | **-43** |
| 2 | 37 | 负 | 11 | `11 - (-44)` | **55** |
| 3 | 33 | 负 | 5 | `5 - (-44)` | **49** |

这四个最终值正是模型缓冲 `buf[154+{10,16,37,33}]` 与生产函数输出逐点相等的值。

**变异对照**：若按 `check_cng_variants.sh` 的第一个变异把选择改成“绝对值较大根”，
则会选 `Rp=27266`，缩放后 `Gf' = asr(27266,9) = 53`；位置 10 的负脉冲变为
`4 - 53 = -49`，而锁定模型/原生产在该样本为 `48`。这正是根选择变异运行时
第一个 `CONTENT_MISMATCH` 落在 `subframe=0 sample=10` 的原因（见第 7 节）。

## 5. 用例与实际命中分支

驱动 `task_support/driver.c` 固定按 excitation → timeline → isolation 分组，
每组都必须有非零用例与非零检查数，且 `TARGET_COMPLETE cases=11`。

### 5.1 excitation 组（7 个注册用例，512 项检查；每例逐点比较 80 样本 + 最终种子）

| 用例 | 输入 `(profile,cap,seed,G)` | 实际命中的关键分支 |
|---|---|---|
| `exc_e1_root_x2_frac_plus` | `(0,300,1,160)` | 子帧0：`D≥0`、选较小根 `Rm`（chosen=1）、相位 `+1`、`dsf=0`、带符号 `>>9`；子帧1：**负判别式回退**；首差异哨兵（根变异在 sample 10 发作） |
| `exc_e2_neg_fallback_reaccum` | `(0,300,11111,2)` | 两子帧均 `D<0`（子0 `D=-213686`、子1 `D=-32846`）；高斯回退后 **`Ei` 在旧值上二次累计**；相位 `-1`；最小 Q3 增益 2 |
| `exc_e3_root_keep_signed_shift` | `(0,300,11111,3185)` | 两子帧 `D≥0` 且 `|Rm|≥|Rp|`，保留 `Rp`（chosen=0）；相位 `-1/0`；大码表增益下的有符号根缩放（`Gf=902/1001`） |
| `exc_e4_mixed_seed_gain` | `(2,300,7777,505)` | 子0 回退 + 选 `Rm` + 相位 `+1`；子1 正常保留 `Rp` |
| `exc_e5_discriminant_even_scale` | `(1,10000,29190,20000)` | `D=2178069260 ≥ 2³¹`：while 原始计数 `dsfRaw=1` 为奇 → 再移一位，最终 `dsf=2`（`fix=1`），`D'=544517315`，最终根移位 `shift=8`；并经过 `Ea*8` 越过 2³¹ 后 `SUB64` 截断为负的整数顺序 |
| `exc_e6_alt_seed_signed_root` | `(4,300,65535,2530)` | 种子 65535；子1 选 `Rm` 得到负 `Gf=-823` 走算术移位；子0 相位 `-1` |
| `exc_branch_coverage` | 汇总 `g_exc_cov` | 断言掩码 `0xff`：负判别式、两种根选择、三种分数相位、`dsf≥2`、奇偶修正全部至少命中一次（实际打印 `EXC_COVERAGE mask=0xff`） |

跨子帧反馈不需要单独开关：每个用例的第二子帧插值都读取第一子帧最终激励，
80 点逐点比较（含子帧 1 的 40 点）把它锁死；另外每子帧断言 `randCalls==483`、
整帧 `seedAfterFrame` 与返回种子一致。

### 5.2 timeline 组（1 个用例，10706 项检查）

`timeline_full_script_interleaved` 真实调用 `bcg729Decoder`，8 kHz 单声道、
每帧 80 点，脚本共 31 个事件：

1. 8 帧整数公式语音（现有 encoder 出 10 字节包）；
2. 段 1：2 字节 SID（字段计划 `L0=0,L1=10,L2=3,GainIdx=7` → 收到增益
   `SIDGainCodebook[7]=64`）→ 3 个停发帧（`NULL,0,SIDFrameFlag=1`）→
   2 个 CNG 擦除帧（`NULL,frameErasureFlag=1`，decoder 按 B.27 转入 CNG）→
   第 2 个 SID 更新（`GainIdx=16` → **505**）→ 2 个停发；
3. 6 帧恢复语音（相同整数公式的延续帧，同一 encoder 序列出包）；
4. 段 2：2 字节 SID（`L0=1,L1=28,L2=15,GainIdx=24` → **3185**）→
   2 停发 → 1 擦除 → 第 2 个 SID 更新（`GainIdx=3` → **13**）→ 3 停发。

两个完整实例 A/B 的 decoder、回放 decoder、模型各自独立，按事件
`A(k)` 然后 `B(k)` **交错运行**；每帧比较：种子、`receivedSIDGain`、
`smoothedSIDGain`、活动标志、完整 154 点保留历史、当前 80 点激励；
并核对 A/B 的 80 点 PCM 逐样本相同、主 decoder 与同前缀连续回放 decoder 的
PCM 逐帧相同（语音恢复对照），所有 31 帧 PCM 实际生成且非零（每帧非零样本
77–80）。

锁定的增益平滑轨迹（模型与生产逐帧一致，并用独立整数重算再钉一遍）：

```
段1: 首SID 直接采用 64；5 个同增益帧（3 停发+2 擦除）后仍 64
     k=14 收到 505（prevActive=0）: 64 - 64>>3 + 505>>3 = 56 + 63 = 119
     k=15: 119 - 14 + 63 = 168
     k=16: 168 - 21 + 63 = 210
恢复语音: 活动路径把 CNG 种子重置 11111
段2: k=23 首SID 直接采用 3185；3 个同增益帧后仍 3185
     k=27 收到 13: 3185 - 398 + 1 = 2788
     k=28: 2788 - 348 + 1 = 2441
     k=29: 2441 - 305 + 1 = 2137
     k=30: 2137 - 267 + 1 = 1871
```

种子轨迹也与独立 LCG 推进一致：段首帧后 `5273`，随后
`12987, 2637, 39887, 33729, 6819, 38133, 9015, 4585`；恢复语音后再次从
`11111` 开始，段 2 重复同一序列。

### 5.3 isolation 组（3 个用例，16151 项检查）

- `iso_distinct_instances_ownership`（3364 检查）：两个不同输入实例
  （不同语音公式 profile、不同 SID 增益计划 64/505 与 3185/13）各自跑
  decoder+replay+模型，逐帧状态一致；最终两份 154 点历史有 >20 个样本不同
  （实测显著不同），证明上下文/历史归属不串。
- `iso_destroy_recreate_determinism`（5598 检查）：跑完同一脚本后销毁
  decoder/replay，再新建实例回放**完全相同的数据包**；重建后的 154 点历史、
  种子、两个增益与全部 13 帧 PCM 与首次运行逐值相同（无跨通道可变全局状态）。
- `iso_long_silence_reentry_history`（7189 检查）：1 个 SID + **24 个连续
  停发帧**的长静音（种子连续推进 25 个 CNG 帧不重置），再 6 帧语音，再进入
  一段 SID；断言两次边界注入都发生，且长静音结束时快照的 154 点历史与恢复语音
  后第二次注入的历史 **154 个样本全部不同**（`ISO_LONG historyDiffAtReentry=154`），
  重入段 5 帧后种子 `33729`、平滑增益 `505`（首 SID 直接采用）。

## 6. `CONTENT_MISMATCH` 首差异怎么读

任何内容比较失败时，harness 先向 stderr 打印一行（随后 `TASK_CHECK` 再打印
`FAIL tests/cng_contract.c:<line> ok`）：

```
CONTENT_MISMATCH instance=<实例> frame=<帧/用例帧> subframe=<0|1|-1> sample=<样本下标|-1> name=<状态名> expected=<值> actual=<值>
```

字段含义：

- `instance`：`exc-E1..E6`（excitation 受控用例）、`tl-A`/`tl-B`（timeline
  两个交错实例）、`iso-D1`/`iso-D2`/`iso-r1`/`iso-r2`/`iso-long`；
- `frame`：timeline/isolation 的事件下标（0..30 / 0..41 等）；excitation 组
  固定为 0（单次两子帧调用）；
- `subframe`：激励样本为 0/1；状态量（种子、增益、标志、154 历史）为 `-1`，
  此时用 `sample` 给出历史下标或 `-1`，`name` 说明状态名；
- `name`：`excitation`（80 点之一）、`retainedHistory154`、`frameExcitation80`、
  `CNGpseudoRandomSeed`、`receivedSIDGain`、`smoothedSIDGain`、
  `previousFrameIsActiveFlag`、`pcmNonzeroSamples`、`interleavedInstancePcm`、
  `prefixReplayPcm`、`recreatedHistory154` 等；
- `expected/actual`：该比较两个操作数的值。excitation 样本比较按
  **独立模型 = expected、生产 oracle = actual** 传参（变异运行时 actual 即被
  变异的生产库）；状态比较同样以模型为 expected、生产上下文为 actual；
  阈值/相等性检查里 expected 是阈值或基准。

driver 遇到第一个失败用例即停止（返回 4），所以日志里的第一条
`CONTENT_MISMATCH` 就是整个目标的首个内容差异；`tests/check_cng_variants.sh`
正是抽取这一行并校验七个字段齐全。

### 变异脚本实测的首差异（本仓当前源码）

`bash tests/check_cng_variants.sh` 在三个隔离副本中运行同一套用例：

-  pristine 副本：`PRISTINE_PASS`，日志含三个 `GROUP ... COMPLETE` 与
  `TARGET_COMPLETE cases=11`，并并联跑完原 `task_support/baseline`
  （`BCG729_BASELINE ... seed=33729`）；
-  变异 `root-larger-abs`（把 `if (ABS(x2)<ABS(Gf))` 改成 `>`，即选绝对值
   较大根）：目标以状态 4 失败，首差异为
   `CONTENT_MISMATCH instance=exc-E1 frame=0 subframe=0 sample=10 name=excitation expected=48 actual=-49`
   ——`expected` 是独立模型/原规则锁定值 48，`actual` 是变异后生产值 -49，
   与第 4 节手算完全对应（大根 `Gf'=53`，位置 10 负脉冲 `4-53=-49`）；
-  变异 `seed-reset-subframe2`（第二子帧开始把种子重置为 11111）：首差异为
   `CONTENT_MISMATCH instance=exc-E1 frame=0 subframe=1 sample=0 name=excitation expected=-24 actual=74`
   ——`expected` 是模型连续推进的第二子帧样本 -24，`actual` 是重置种子后
   生产的 74；第二子帧随机流整体改变，第一个样本即分叉。

脚本把编译错误、缺失 `target` 二进制、以及未产出结构化 `CONTENT_MISMATCH` 的
崩溃/空跑都判为 `VARIANT_CHECK_ERROR` 并以非零退出，不会把它们算作检出。
每次运行的副本与日志保留在
`.cng-variant-work.<pid>/`（`copies/{pristine,root-larger-abs,seed-reset-subframe2}`
与 `logs/*.log`），可直接复查。

## 7. 复现

```bash
# 1) 编译 libbcg729、编译 driver+cng_contract+cng_reference 并运行三组用例，
#    最后并联运行 task_support/baseline（原语音/CNG 起点）。
bash task_support/run.sh target

# 2) 隔离副本变异检查：正常源码必须通过；两个可编译变异必须在具体内容差异处失败。
bash tests/check_cng_variants.sh
```

依赖仅为 CMake、系统 C 编译器（c99）与数学库（链接 `-lm`）；新增素材/生成器
全部是 C（`tests/cng_reference.c`、`tests/cng_contract.c`），隔离与打补丁用
Shell（`tests/check_cng_variants.sh`，rsync 缺失时回退 `cp`）。

> 沙箱会话备注：若运行环境把 `mktemp` 的默认 `TMPDIR` 指向被 Seatbelt 拒绝的
> 系统临时目录，`run.sh target` 会在其 `output_log=$(mktemp)` 处报
> `mkstemp ... Operation not permitted`。`check_cng_variants.sh` 已在自己的
> 工作目录内放置 `mktemp` 包装并导出 `PATH/TMPDIR`，不受影响；手动验证
> `run.sh target` 时可同样用一个指向仓内可写目录的 `mktemp` 包装前置 `PATH`。
