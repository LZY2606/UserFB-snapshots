# ProRes 4444 编解码（逐行，带 16 位 alpha）

JCodec 原有 ProRes 链路只写 4:2:2。本次在不改变旧 4:2:2 行为的前提下，
为逐行（progressive）ProRes 4444 增加了完整的编码、解码与无损 alpha 通路。

## 新增接口

### 编码

```java
EncodedFrame ProresEncoder.encodeFrameWithAlpha(Picture picture,
                                                 short[] alpha16,
                                                 ByteBuffer output)
```

- 只接受逐行编码器（构造时 `interlaced = false`）、`ColorSpace.YUV444` 的
  有效 `Picture`，以及非空、长度恰为 `width * height` 的 `alpha16`；
  其他组合抛 `IllegalArgumentException`。
- 颜色仍走现有 10 位表示：高字节在 `Picture.getData()`，低两位在
  `getLowBits()`，DCT 与 HQ 等量化矩阵不变。
- `alpha16` 按存储宽高逐行排列，`short` 按无符号 0..65535 解释，完整保留
  16 位整数；不做 RGB 转换、不做预乘、不做 DCT/量化。
- 颜色与 alpha 的源数组只读，不会被改写。
- 输出是普通 `icpf` 帧：`chroma_type = 3`、`alpha_info = 2`（16 位 alpha）、
  格式版本 1；每个 slice 使用 8 字节头，显式写出无符号 16 位 Y/U/V 长度，
  alpha 字节紧随 V 平面。长度字段按无符号值处理，超出 16 位即报错。

### 解码

```java
Picture ProresDecoder.decodeFrameWithAlpha(ByteBuffer data,
                                           byte[][] target,
                                           byte[][] lowBits,
                                           short[] alpha16)
```

- 返回的 `Picture` 沿用 `decodeFrameHiBD` 的颜色空间、存储尺寸（宽高向上补齐
  到 16 的倍数）与裁口（crop）约定。
- 4:4:4 每个宏块的三个颜色平面各有四个 8×8 块，线序为 TL、BL、TR、BR，
  解码时恢复到光栅上的真实位置（修复了旧实现 TR/BL 互换的问题）。
- `alpha16` 容量至少为存储宽高乘积，按存储宽度逐行排布。
  - `alpha_info = 2`：16 位原值返回；
  - `alpha_info = 1`：8 位值乘以 257 扩展为 16 位；
  - 无 alpha 的普通 4:2:2 或 4:4:4 输入：整片填 65535。
- 每个 slice 的 alpha 先完整恢复成该 slice 的矩形，再按行放回正确位置；
  预测器每片从 65535 重新开始，不跨 slice 沿用状态，填充列也不会写入下一行。
- 缺少平面、长度损坏、alpha 位流截断、游程超过本片剩余像素等情况一律抛出
  `IllegalArgumentException`，不会借用下一个 slice 的字节。
- 新入口遇到隔行输入直接报错；旧的 `decodeFrame`、`decodeFrameHiBD` 与
  `encodeFrame` 的 4:2:2 行为和字节保持兼容。

## Alpha 位流

Alpha 使用 ProRes 的差分 + 游程编码，按每个 slice 的完整矩形逐行扫描
（与颜色的 8×8 块次序不同）：

- 片内预测器初值为 `2^depth - 1`（16 位时为 65535），差分在 16 位域回绕。
- 标志位 `1`：随后读 16（或 8）位长差分，模 `2^depth` 加到预测器上。
- 标志位 `0`：随后读 7（8 位 alpha 时为 4）位短码，最低位为符号，
  幅值为 `(code + 2) >> 1`。
- 每个变化样本之后：`1` 表示继续读下一个差分；`0` 引入游程，先读 4 位，
  为 0 时再读 11 位扩展计数；计数不含已经发出的那个样本。
- 编码器在短差分可表达时优先短码，游程 1..15 用 4 位、16..2047 用 11 位。

## 切片与填充

保持现有布局：每行宏块默认每片最多 8 个宏块，行尾继续对半拆成小片。
宽高不足 16 的右侧和下侧，对颜色高字节、低两位以及 alpha 都复制最近的
有效像素；显示尺寸仍取有效图像，填充仅用于编码。

## 示例与测试

- 示例程序（默认包，`public static void main`，接收两个输出路径）：

  ```bash
  java -cp <classes> Prores4444RoundTrip out.prores out.alpha16le
  ```

  构造 130×33 的 10 位 YUV444 与任意 16 位 alpha，写出 ProRes 帧，并把读回的
  可见区域 alpha 写成小端无符号 16 位 `alpha16le`。
- 测试 `org.jcodec.codecs.prores.Prores4444Test` 提供 `color`、`alpha`、
  `boundaries` 三个 `public static void` 分组，并带 `main` 独立核对示例产物；
  断言全部通过 `task_support.Check.check(boolean, String)` 记录。
- 一键入口：

  ```bash
  bash task_support/run.sh baseline   # 旧 4:2:2 往返
  bash task_support/run.sh target     # 三组测试 + 示例产物与独立核对
  ```

实现、测试与示例只使用 Java 标准库和仓内代码，不调用 FFmpeg，也不下载依赖。
外部素材 `task_support/fixtures/`（另一套编码器产生的 `normal.prores`、
`quad-color.prores` 等）用于独立核对，测试不会用自身编码输出替代这些外部输入。
