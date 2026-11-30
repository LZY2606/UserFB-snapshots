公开头是 src/xvc_dec_lib/range_decoder.h，所有声明位于 xvc 命名空间，使用 C++11 标准库：

```cpp
struct RangeNal { std::vector<uint8_t> bytes; int64_t user_data; };
struct RangeReference { int list; int slot; size_t nal_index; };
struct RangeEntry {
  size_t nal_index;
  uint64_t display_index;
  uint32_t soc;
  int32_t poc;
  bool selected, required;
  std::vector<RangeReference> references;
};
struct RangePicture {
  uint64_t display_index;
  uint32_t soc;
  int32_t poc;
  int64_t user_data;
  int width, height, bitdepth;
  std::vector<uint8_t> samples;
};
struct RangeResult {
  std::vector<RangeEntry> plan;
  std::vector<RangePicture> pictures;
  size_t reconstructed_pictures, peak_reconstruction_slots;
};
bool DecodeRange(const std::vector<RangeNal>& input,
                 uint64_t first, uint64_t last, int threads,
                 RangeResult* result);
```

每个 RangeNal 是一条去除应用层4字节长度前缀的 NAL，可直接传给原 decoder_decode_nal。plan 按实际重建调度前的解码次序列出所有图像，不列段头。nal_index 保留输入数组索引。references 按 list=0/1、slot从0起递增列出原始参考列表，重复图像在两个槽中仍分别列出。required 是闭包成员，selected 是显示区间成员。计划元数据和依赖集合不受 threads 影响。

显示序号按完整流解码输出的顺序连续编号，段切换不归零。samples 是有效Y、U、V依次紧凑拼接；10位每样本2字节，小端，低10位有效。每行宽度以原有效图像尺寸计算；4:2:0有效尺寸按上游合法尺寸。checksum继续检查解码内部原始重建，不能对输出转换后的样本代替检查。

reconstructed_pictures 来自实际 PictureDecoder::Decode 次数，peak_reconstruction_slots 来自同时存活的生产重建对象（包括临时参考转换），不含已深拷贝交付给结果的样本向量。测试可增加只读钩子交叉核对，不能把计划计数填进执行计数。threads只接受0和2；result空指针或非法区间/线程值返回false，不修改既有结果。每次调用是独立的视频流生命周期。

新增例程提供普通 main，运行 `.task-build/range_preview .task-build`。生成 `.task-build/range-preview.xvc` 和 `.task-build/range-preview.yuv`，后一文件必须正好是64×48×3/2×3=13824字节的8位I420像素。xvc文件沿用原CLI每NAL四字节小端长度前缀的封装。示例自己逐像素对照全量解码并打印题面要求的成功标记。
