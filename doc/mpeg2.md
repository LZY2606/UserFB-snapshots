# TinyMPG 的 MPEG-2 (H.262) 解码支持

TinyMPG 在原有同一套 `tinympg::Decoder<Allocator>` 与公开入口
`tinympg::TinyMPGDecoder<Allocator>` 上新增了 MPEG-2 video elementary
stream 解码；**不转码、不调用外部解码器、不另起播放器**。MPEG-1 的
I/P/B 解码路径、参考管理、显示重排与全部既有调用约定保持不变。

实现位于：

- `src/decoder/mpg_mpeg2.h`：MPEG-2 扩展参数结构、H.262 块/宏块/
  slice 的 inline 模板编排（复用 `mpg_idct.h`、`mpg_motion.h`、
  `mpg_frame.h` 与既有 VLC 表）。
- `src/decoder/mpg_mpeg2.cpp`：`sequence_extension` /
  `picture_coding_extension` 解析、第二张 intra AC VLC 表、
  alternate scan、非线性量化表，以及 H.262 块重建核心。
- `src/decoder/mpg_decoder.h`：start-code 分发在同一 `next()` 循环里
  按扩展类型进入 MPEG-2 分支；分片 carry、参考帧与显示序逻辑原样复用。

## 支持范围

输入为 elementary stream，8-bit、4:2:0，固定尺寸；分辨率仍受
`mpg_config.h` 的 `MPG_MAX_WIDTH/MPG_MAX_HEIGHT`（默认 352×288）或
`TinyMPGDecoder::setMaxDimension()` 上限约束，不新增变分辨率/变帧率/
时钟接口。

明确支持的语法与工具：

- 画面类型 I / P / B；`progressive_sequence=1`；
  `picture_structure=3`（帧图像）；`progressive_frame=1`；
  `frame_pred_frame_dct=1`。
- `sequence_extension` 与**每幅** `picture_coding_extension` 的字段
  真正参与解析与重建；每个画面在解析到首个 slice 前必须已有本画面的
  完整图片扩展，不继承上一幅画面的参数（picture header 处理时清空）。
- 四个 `f_code` 按 **前向/后向 × 水平/垂直** 四个独立值使用
  （`f_code[0][0]`、`f_code[0][1]`、`f_code[1][0]`、`f_code[1][1]`），
  分别驱动对应运动分量的 residual 位宽与模回绕；不使用 picture header
  里旧的 3 位 `forward_f_code/backward_f_code`。I 画面中未使用方向的
  `f_code=15` 合法，不会被当作运动解码。
- `intra_dc_precision = 0..3`（DC 预测器初值 `128 << precision`，
  DC 系数按 `1 << (3 - precision)` 缩放）。
- `q_scale_type=0`（线性，量化码 ×2）与 `q_scale_type=1`（H.262
  非线性量化表）。
- `intra_vlc_format=0`（Table B.14 AC 表）与 `=1`（第二张 intra AC
  VLC 表，EOB 为 `0110`）。
- `alternate_scan=0`（zigzag）与 `=1`（alternate vertical scan）。
- sequence header 自带的两张合法量化矩阵（`load_intra_quantizer_matrix`
  / `load_non_intra_quantizer_matrix`）照常使用；缺省矩阵为标准默认表。
- MPEG-2 escape：6 位 run + 12 位有符号 level；`level=0` 与
  `level=-2048` 判为非法。
- H.262 块重建：DC 尺度、AC 反量化（intra `>>4`、inter
  `(2*level+1)` `>>5`）、饱和裁剪，以及**自然坐标系数域、IDCT 之前**
  的整块 mismatch control（翻转 raster `[7][7]` 即 `coef[63]` 的最低位
  使整块系数和为奇数）。MPEG-2 分支不再使用 MPEG-1 的逐系数
  `(dq-1)|1` oddification；MPEG-1 分支规则完全未改。
- slice 开始以及 intra/inter 切换后的 DC/运动预测器按本画面精度与类型
  复位；B 画面的前向、后向、双向与 skipped 宏块继续使用原有参考管理
  与显示序；完整重建之后才发布/轮换参考。
- `write(data, size, isLastChunk)` 的分片路径：扩展或起始码被拆成任意
  小块时先等待完整 start-code 单元，不提前使用半份新参数。

可以跳过的单元：`sequence_display_extension`（extension id=2）、
`picture_display_extension`（id=7）、user data（`0xB2`）、GOP、
sequence end 等元数据。

## 明确不支持 / 拒绝策略

遇到范围之外的**实际编码方式**，在解当前画面的第一个 slice 之前返回
`Status::kUnsupported`（内部 `DecodeStatus::kUnsupported`），不会把扩展
跳过去再按 MPEG-1 出一张错误图：

- field picture（`picture_structure` 为 1 或 2）；
- `progressive_frame=0`、`frame_pred_frame_dct=0`；
- `concealment_motion_vectors=1`；
- `repeat_first_field=1`；
- scalable 扩展（其他 extension id）；
- `quant_matrix_extension`（extension id=3）——无论内容如何，明确返回
  `kUnsupported`；
- composite display 标志置位的图片扩展。

截断或非法扩展/码流（位读取越界、`f_code=0`、非法 escape level、
slice/宏块语法错误等）返回 `Status::kError` / `kError`；分配失败为
`kAllocationError`。错误是终态：该解码器实例不应继续解码，测试中用新
实例或 `reset()/end()` 后复用。

## 调用示例

### 一次性喂入整个 elementary stream（回调按显示序出帧）

```cpp
#include "TinyMPGDecoder.h"
#include <vector>
#include <cstdint>

using namespace tinympg;

static void onFrame(TinyMPGDecoder<>& dec, void* user) {
  auto* out = static_cast<std::vector<uint8_t>*>(user);
  size_t n = dec.toYUV420(out->data(), out->size()); // 需先按 w*h*3/2 分配
  (void)n;
  // dec.width()/height()/y()/u()/v()/strideY()/strideUV() 在回调内有效
}

int main() {
  std::vector<uint8_t> es = readFile("progressive.m2v");   // 任意方式读入
  std::vector<uint8_t> i420(64 * 48 * 3 / 2);

  TinyMPGDecoder<> dec;                 // 默认 StdAllocator<uint8_t>
  dec.setCallback(onFrame, &i420);
  auto st = dec.write(es.data(), es.size(), /*isLastChunk=*/true);
  if (dec.hasError()) {
    // st == kUnsupported / kError / kAllocationError
  }
}
```

回调按**显示序**触发：含 B 帧时锚点画面会延迟一个锚点释放，与 MPEG-1
路径完全一致；最后一个锚点在输入耗尽后的 flush 中交付，因此整段流的
帧数不会少。

### 分片喂入（容器/直播风格，任意切块）

```cpp
TinyMPGDecoder<> dec;
dec.setCallback(onFrame, nullptr);

size_t off = 0;
const size_t CHUNK = 128;
while (off < es.size()) {
  size_t n = std::min(CHUNK, es.size() - off);
  bool last = (off + n == es.size());
  auto st = dec.write(es.data() + off, n, last); // 中间块 isLastChunk=false
  if (dec.hasError()) break;
  off += n;
}
```

按 1 字节、1/3/7 交替字节或任意边界切块，与一次送完交付相同的显示序
三平面；未完整的 start-code 单元由内部 carry 保留到后续 `write()`。

### 切换流 / reset

```cpp
dec.reset();   // 等价于 dec.end()：释放帧缓冲并清空全部流状态，
               // 包括 MPEG-2 的 scan / DC 精度 / 量化 / f_code 残留
dec.write(mpeg1Es.data(), mpeg1Es.size(), true);  // 重新从 MPEG-1 开始
```

### 资源上限

```cpp
TinyMPGDecoder<> dec;
dec.setMaxDimension(640, 480);  // 覆盖编译期 MPG_MAX_WIDTH/HEIGHT
```

## 构建与验证

任务脚本（仓库根目录执行）：

```bash
bash task_support/run.sh baseline   # 旧 MPEG-1 I/P/B 三条内容基线
bash task_support/run.sh target     # 构建并运行 task_tests/mpeg2.cpp
                                    # （syntax/pixels/stream 三组 + 旧基线）
bash task_support/demo.sh           # examples/mpeg2_demo.cpp：
                                    # 分片解码 progressive.m2v，逐帧核对
                                    # progressive-ref.yuv，写出
                                    # .task-build/mpeg2-decoded.yuv
```

新增生产代码 `src/decoder/mpg_mpeg2.cpp` 会被 `task_support/run.sh` 中
`find src -name '*.cpp'` 自动加入所有测试/例程链接；CMake 构建通过
`CMakeLists.txt` 的 `TinyMPG INTERFACE` 源与 ESP-IDF `SRCS` 同样包含它。

素材与独立参照（`task_support/fixtures/`，`*-ref.yuv` 为独立解码得到的
显示序 I420，与 `ffmpeg` 解码结果逐字节一致）：

| 素材 | 尺寸 | 帧数 | 覆盖点 |
| --- | --- | --- | --- |
| `progressive.m2v` | 64×48 | 10 | I/P/B、非线性 qscale、第二张 intra VLC 表、10 位 DC 精度、逐轴 f_code |
| `intra-default.m2v` | 64×48 | 4 | 普通 MPEG-2 I 画面、默认矩阵/表 |
| `alternate.m2v` | 16×16 | 1 | 12 位 escape、alternate scan |

本实现对三份素材的输出与参照相比每像素最大绝对差为 1、每帧平均绝对差
约 0.01–0.02（浮点 IDCT 与参照整数 IDCT 的舍入差异），远严于任务要求的
单像素 ≤4、每帧平均 ≤0.3。`task_tests/mpeg2.cpp` 的 syntax 组另用独立
C++ 位写入器构造小码流，把正负 12 位 escape、四种 DC 精度、非对称矩阵、
两种扫描、mismatch 与逐轴不同 f_code 贯通到真实像素，并含两幅相邻图片
不同扩展标志的继承对照；stream 组覆盖逐字节/1·3·7 补数/完整输入、
reset 后 MPEG-1、两个实例、场图像与截断扩展在发布前拒绝。
