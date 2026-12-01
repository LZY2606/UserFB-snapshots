# XLL 整数重建：独立模型与生产算法的边界

本文件用两个可以完全手算的例子，说明 `tests/xll_model.[ch]` 里的独立整数
参照如何从声明的原声道 PCM 反向构造合法 XLL 输入，以及它和
`libdcadec/xll_decoder.c` 生产重建路径之间的边界。

所有运算都是整数。舍入统一写成显式的商和余数，负数按
`floor((a + 2^(b-1)) / 2^b)` 处理，而不是依赖 C 的向零除法：

```
num = a + 2^(b-1)
q   = num / 2^b            (C 截断除法)
r   = num % 2^b            (余数与 num 同号)
若 r != 0 且 num < 0，则结果 = q - 1，否则 = q
```

预测（Q16）和解相关（Q3）各自发生一次舍入，二者不合并、不转浮点。

## 1. 可手算的反射系数展开（order = 2）

传输的是两个 8 位反射系数**索引**，不是直接型系数。取索引
`k0 = 7`、`k1 = -11`。索引先经固定常量表 `refl_coeff_table` 解释（这是
模型唯一从生产侧读取的表）：

```
rc0 = +refl_coeff_table[7]  = +15085
rc1 = -refl_coeff_table[11] = -22588     (表[11] = 22588)
```

模型从**完整的系数向量**逐阶重建，而不是照抄生产里的原地成对更新。

- 第 0 阶：`coeff = [ rc0 ] = [ 15085 ]`
- 第 1 阶，代入 `rc = rc1 = -22588`：
  - `next[0] = current[0] + round16(rc1 * current[0])`
  - `next[1] = rc1`

先算 Q16 乘积（负半格舍入，显式商/余数）：

```
rc1 * current[0] = -22588 * 15085 = -340739980
num = -340739980 + 32768 = -340707212
-340707212 / 65536 = -5198 余 -51084   (余数非零且为负)
floor 商 = -5199
=> round16(-340739980) = -5199
```

于是：

```
next[0] = 15085 + (-5199) = 9886
next[1] = -22588
直接型系数向量 coeff = [ 9886, -22588 ]
```

### 预测一步与符号约定

对历史 `buf[j], buf[j+1]`，自适应预测项为：

```
sum    = buf[j] * coeff[1] + buf[j+1] * coeff[0]
normed = round16(sum)              <- Q16 舍入，先发生
pred   = clip23(normed)            <- 23 位限幅，后发生（独立的一步）
```

生产滤波的自适应分支是 `buf[k] -= clip23(norm16(err))`，即传输残差等于
**样本加预测**。因此模型的两个方向严格对应：

```
编码(反向构造):  resid[j+order] = target[j+order] + pred
解码(正向重建):  out[j+order]    = resid[j+order]  - pred
```

注意这个符号与固定预测相反：固定预测是逐次前缀和（解码时
`buf[k] += buf[k-1]`），其残差是一阶/多阶差分。模型把两条路径分开实现，
前 `order` 个样本作为原始起始值原样传输，之后的预测只使用已经重建的历史。

限幅边界单独可验：当 `normed` 落在 `[-8388608, 8388607]` 之外时，`pred`
被夹到边界，而 `normed` 本身保留在追踪数组里，因此不会把中间值改成浮点
后只比较最终波形。

## 2. 可手算的低位归属与拼接

生产侧 `xll_filter_band_data` 只重排 **MSB 平面指针**
（`msb_sample_buffer[orig_order[i]] = tmp[i]`）；LSB 平面
`lsb_sample_buffer` 和宽度数组 `nscalablelsbs` 始终按线序（编码域）索引，
不随声道重排移动。拼接 `xll_assemble_msbs_lsbs` 在解相关和重排**之后**
才按原声道槽位进行。

设两声道、`orig_order = [1, 0]`（非自逆：槽 0 装原声道 1，槽 1 装原声道
0），`nscalablelsbs = 2`、`bit_width_adjust = 0`，于是
`shift = 2`。对原声道 `ch` 的一个样本 `x`：

```
M = floor(x / 4)
L = x - 4M            (0 <= L < 4)
拼接:  x = M * 2^2 + L * 2^0 = 4M + L
```

关键点：`lsb_sample_buffer[0]` 存的永远是**原声道 0** 的 `L`，即使该槽位的
MSB 平面此刻装的是原声道 1 的数据。“按编码域拿低位”的错误实现会把原声道
1 的 `L` 放进槽 0，拼接出错误 PCM；`ordering/lslb_ownership_and_widths`
用每声道互不相同的低位图案专门抓住这一点。

### 重叠情形：scalable LSB 与 bit_width_adjust 同时非零

取 `nscalablelsbs = 2`、`bit_width_adjust = 1`，则
`shift = 2 + 1 - 1 = 2`，生产拼接式为：

```
x = M * 2^2 + L * 2^1
```

此时 `L` 名义上是 2 位，但低位段只有 `shift = 2` 位、且最低 1 位被
authoring 丢弃，所以 `L` 只有 `shift - adj = 1` 个有效位（最高位与 MSB
重叠），合法取值为 0/1。模型在 `xmd_split_channel` 里强制
`r == L << adj`，丢弃位非零或往返拼接不闭合就直接判非法，不靠未定义移位
制造预期。

### 三种 shift 规则（`xmd_lsb_shift`）

```
fixed_lsb_width != 0            -> shift = fixed_lsb_width   (优先级最高)
否则 nscalablelsbs 且 adjust    -> shift = nscalablelsbs + adjust - 1
否则                            -> shift = nscalablelsbs + adjust
```

没有 scalable LSB 但 `bit_width_adjust > 0` 的声道仍需移位（纯
`M * 2^shift`），其低位平面为 `NULL`。

## 3. 模型与生产算法的边界

独立模型（`tests/xll_model.c`）自行实现，不调用任何生产的
norm/mul/clip/反射转换/预测/声道重排函数：

- `xmd_floor_div_pow2` / `xmd_round_shift`：显式商和余数的 floor 舍入；
- `xmd_mul_q16` / `xmd_mul_q3`：预测与解相关两处独立的舍入点；
- `xmd_clip23`：独立的 23 位限幅；
- `xmd_refl_to_direct`：从完整向量逐阶更新的 Levinson-Durbin；
- `xmd_adapt_encode/decode`、`xmd_fixed_encode/decode`：方向相反、符号
  各自明确的预测逆过程；
- `xmd_decor_encode/decode`：Q3 配对解相关，奇数声道末尾不配对；
- `xmd_split_channel` / `xmd_assemble_channel`：MSB/LSB 分裂与拼接的
  精确整数往返。

模型只读取格式的固定常量（`refl_coeff_table`、`ch_nbits`）。期望值全部
来自声明的原声道整数样本和这些独立整数运算，**从不**以生产重建结果作为
期望。

生产算法只在 `tests/xll_contract.c` 的位流组里通过真实公开入口被驱动：
`xll_parse` 成功后，按生产顺序调用 `xll_filter_band_data` 和
`xll_assemble_msbs_lsbs`，再逐样本与模型数据比对（解析参数、解包残差、
重建 MSB、最终 PCM、声道平面指向、物理缓冲哨兵）。夹具
`xll_fixture.c` 用 C 位写入器生成 header/子 header/NAVI/段长度与 CRC16
全部真实闭合的普通单 channel-set、48 kHz、单频带 XLL 帧，残差只用 linear
或 Rice 编码，不含混合 Rice、core residual、分层 downmix、PBR 或双频带。
