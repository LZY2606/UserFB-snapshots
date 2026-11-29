数据范围
0x35 unit payload为有符号大端int16 x、y，uint8 FLC数量，随后该数量的uint8调色板索引，余下全部为一个完整PNG。PNG限定color type 3、bit depth 8、interlace 0，必须有PLTE，可有tRNS；CRC、DEFLATE、filter等标准细节由随附LodePNG验证。像素数<=1048576，每边<=4096；先检查IHDR再分配，乘法不能溢出。调色板1..256项，像素和FLC均须小于palette.size，重复FLC索引按集合处理；截断、空PNG和不支持类型报错，不输出半条Caption。这里不支持ARIB省略PLTE的预定义调色板PNG。

C++公开类型（放include/aribcaption/caption.hpp）
CaptionBitmap: int x,y,width,height；std::vector<uint8_t> indices（逐行width*height）、std::vector<ColorRGBA> palette、std::vector<uint8_t> flashing_indices。
CaptionPaintKind : uint8_t，kRegion=0、kBitmap=1；CaptionPaintItem含kind和uint32_t index。
Caption新增std::vector<CaptionBitmap> bitmaps、std::vector<CaptionPaintItem> paint_order。
Decoder输出paint_order精确列出所有非空region及bitmap，各项一次，按原文绘制顺序。位图不移动文字活动坐标，不加入Caption.text，不作为DRCS。遇位图必须分断region；后续文字即使位置连续也新开region。CS按原有清屏标志/状态规则处理，本条CS前尚未发布的绘制项清掉。每次Decode独立拥有内容，Flush不改旧结果。

C公开类型（放include/aribcaption/caption.h）
aribcc_bitmap_t: int x,y,width,height；uint8_t* indices、size_t indices_size；aribcc_color_t* palette、size_t palette_count；uint8_t* flashing_indices、size_t flashing_count。
aribcc_paint_kind_t取ARIBCC_PAINT_REGION=0、ARIBCC_PAINT_BITMAP=1；aribcc_paint_item_t含kind和uint32_t index。
aribcc_caption_t新增aribcc_bitmap_t* bitmaps、size_t bitmap_count；aribcc_paint_item_t* paint_order、size_t paint_count。
Decode分配的各嵌套数组由aribcc_caption_cleanup释放并归零，可重复cleanup。Renderer AppendCaption复制调用方内容，不持有输入指针。C与C++转换双方均保留这些字段。Renderer::SetBitmapFlashingEnabled(bool)与aribcc_renderer_set_bitmap_flashing_enabled(aribcc_renderer_t*, bool)均公开、默认true且每实例独立。

绘制与时钟
没有paint_order的手工旧Caption沿用regions顺序；此时非空bitmaps是无效输入。非空序列必须完整、无重复且索引合法，否则AppendCaption返回false，不改已存字幕。支持直接构造CaptionBitmap，无效尺寸、字节长度、索引/颜色/顺序也应在AppendCaption拒绝；不可借无效元数据读取越界。
PNG的straight RGBA先转入现有premultiplied Canvas，按paint_order合成，最终仍返回straight RGBA；关闭merge时图像顺序与合并后的画面相同。平面裁切先于缩放，最近邻取源floor((目标像素中心-映射原点)/比例)；有效目标范围与现有AdjustCaptionArea一致，越出视频区域也裁切。负位置不能在缩放前取无符号值。
enabled且FLC不空时phase=floor((query_pts-caption.pts)/500)，偶数常亮、奇数仅FLC指定索引透明。phase不是缓存全局开关，不改其他实例和旧输出。SetBitmapFlashingEnabled(false)使指定索引常亮；开关实际变化清当前图像缓存。有效相位区间左端=max(caption.pts, phase开始)，右端=min(下一phase边界,有穷字幕结束,后继字幕PTS)，RenderResult报告左端与区间长度；禁用闪烁或无FLC时沿用原有caption区间。所有时钟加减防溢出，禁止对PTS_NOPTS运算；AppendCaption仍拒绝PTS_NOPTS。
相位导致画面改变时TryRender不能报unchanged；同相位已缓存可报unchanged；全透明且无其他内容返回NoImage并清out_result.images，不能沿用旧图。倒序/重复采样合法；Caption和已经返回的Image数组不被后续查询改动。原本没有位图的字幕保留旧状态和图像行为。

示例输入
task_support/bitmap_fixture.h提供手工构造的2x1索引PNG/PES：位置(10,10)，索引0/1都为不透明红色，仅1闪烁。pts=1000，1000ms两像素均红，1500ms仅左像素红。示例输出1000ms画面。新增测试还需独立的交错文字/DRCS、半透明、负坐标和缩放输入。
来源：ARIB STD-B24 v5.2 Part3 Chapter6 Table6-1（https://www.arib.or.jp/english/html/overview/doc/6-STD-B24v5_2-1p3-E1.pdf）。500ms相位、PLTE子集和公开结构是本接口的明确约定，不宣称覆盖完整广播规范。
