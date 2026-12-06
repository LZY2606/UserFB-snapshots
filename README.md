# x264 HRD 端到端核对工具集

本目录在不修改正常编码决策与公开 ABI 的前提下，新增一套**独立于 x264
内部实现**的 H.264 HRD 核对工具、端到端示例与 C 回归测试，用来确认
编码器输出的 HRD 信令（SPS/VUI/HRD、buffering period、picture timing）
以及 trace 中的四个时间数字，确实与最终交出的 Annex-B 码流逐 AU 对得上。

核对工具只解析码流自身的语法和磁盘上的真实字节成本，**不使用** x264
内部结构体、生产的位读写函数、trace 里的时间或生产统计作为期望值。

## 文件

| 文件 | 作用 |
| --- | --- |
| `tools/hrd_audit.h` | 公开接口：`struct x264_hrd_audit_result` 与 `x264_hrd_audit_files()` |
| `tools/hrd_audit.c` | 独立核对器：Annex-B 拆分/去转义、SPS/VUI/HRD 解析、SEI 解析、AU 划分、时钟与 CPB 重建、trace 逐行比对 |
| `tools/hrd_audit_main.c` | 命令行入口 `hrd_audit <annexb.264> <trace.tsv>` |
| `examples/hrd_roundtrip.c` | 真实编码器示例：按基线 CBR 配置生成非零 I420 视频，保存 `<prefix>.264` 与 `<prefix>.tsv`（≥48 帧，含 B 重排与 filler） |
| `tests/hrd_audit_cases.c` | 回归用例（无 `main`，配合 `task_support/driver.c`），注册 `Syntax`/`Clock`/`Production` 三组 |
| `task_support/run.sh` | 总入口：重建生产库、编译工具/测试/示例、运行示例与独立核对、跑回归、跑正常基线与三种退化副本 |
| `task_support/mutate.c` / `task_support/mutations.sh` | 在私有构建副本中按固定源码锚点**恰好替换一次**，制造三种生产数值退化并要求核对工具检出 |

## 一键运行

```bash
bash task_support/run.sh target
```

该命令会：

1. 用 `task_support/build.sh` 重新配置并构建固定生产库 `.task-build/x264/libx264.a`
   （`--disable-cli --disable-asm ... --bit-depth=8 --chroma-format=420`）与基线程序；
2. 编译 `tools/hrd_audit.c`、CLI、`task_support/api_consumer.c`、
   `tests/hrd_audit_cases.c`（+ `task_support/driver.c`）和
   `examples/hrd_roundtrip.c`；
3. 运行 `hrd_roundtrip .task-build/example` 生成 `example.264` / `example.tsv`；
4. 用 `api_consumer`（直接调用公开 API）和独立 CLI 分别核对示例输出；
5. 运行完整回归 `.task-build/target`，要求输出
   `GROUP Syntax/Clock/Production cases=... checks=... COMPLETE` 与
   `TARGET_COMPLETE cases=19`；
6. 运行正常编码基线 `.task-build/baseline`；
7. 运行 `task_support/mutations.sh`，在三个互不叠加的私有副本中真实编译、
   编码，并要求核对工具以退出码 1 和 `HRD_MISMATCH au=N reason=...` 拒绝。

只构建/运行核对工具本身：

```bash
cc -std=c99 -O1 -I. -include tools/hrd_audit.h -c tools/hrd_audit.c -o .task-build/hrd_audit.o
cc -std=c99 -O1 -I. -include tools/hrd_audit.h tools/hrd_audit_main.c \
    .task-build/hrd_audit.o -lm -o .task-build/hrd_audit
.task-build/hrd_audit <stream.264> <trace.tsv>
```

只依赖系统编译器、make、线程库与 libm，不调用任何外部编解码器。

## trace 格式

trace 是**无标题纯文本**，每个真实输出的 AU（access unit）写一行，顺序与
Annex-B 中 AU 的出现顺序（即编码/解码顺序）一致。列定义：

```
输出序号  PTS  DTS  cpb_initial_arrival_time  cpb_final_arrival_time  cpb_removal_time  dpb_output_time
```

- 前三列是整数（编码器 timebase 单位；本任务的固定配置中 timebase 为
  `fps_den/fps_num`，例如 30000/1001 对应 `timebase_num=1001,
  timebase_den=30000`）。DTS 允许为负（B 重排造成的起始偏移）。
- 后四列是秒，使用 `%.17g` 形式的 17 位有效数字浮点。
- `x264_encoder_encode` 返回 0（缓冲填充、没有输出 NAL）的调用**不写行**；
  结束后用 `NULL` 输入排空（delayed frames）得到的画面照常写行。
- 行内字段以空格/制表符分隔，每行恰好 7 个字段；不允许标题行、空行、
  缺行、多行、重复序号或非法数字。

CLI 成功时标准输出一行：

```
HRD_AUDIT_OK access_units=N buffering_periods=N filler_nals=N reordered=N
```

- `access_units`：按 AUD 划分（最后一个 AU 由文件结束闭合）得到的 AU 数；
- `buffering_periods`：buffering period SEI（SEI payload type 0）消息数；
- `filler_nals`：NAL unit type 12 的数量；
- `reordered`：按 PTS 排序后的显示位次与 AU/解码序号不一致的 AU 数。

## 核对器如何独立重建时钟

对每个 AU，核对器自己完成：

1. **拆分 Annex-B**：按起始码（`00 00 01` / `00 00 00 01`）切出 NAL，
   去除 emulation prevention 字节（`00 00 03`），并把每个 NAL 在磁盘上的
   完整字节数（起始码、NAL 头、转义后 RBSP 全部计入）累加成 AU 实际成本
   `C_k`。参数集、SEI（含 buffering period / picture timing / 版本 SEI）、
   起始码、转义多出的字节以及 filler NAL 都算进实际成本。
2. **读 SPS/VUI/HRD**：`num_units_in_tick`、`time_scale`、
   `fixed_frame_rate_flag`、`cpb_cnt`、`bit_rate_scale/value`、
   `cpb_size_scale/value`、`cbr_hrd_flag`、四个 delay 长度字段；还原
   `R = bit_rate_unscaled`（bit/s）与 `B = cpb_size_unscaled`（bit）。
3. **读 SEI**：每个关键帧 AU 中的 buffering period 给出
   `initial_cpb_removal_delay` / `_offset`（本生产构建按 90 kHz 时钟导出，
   核对器按 `/90000` 还原秒）；每个 AU 的 picture timing 给出
   `cpb_removal_delay` 与 `dpb_output_delay`，按
   `nu_units_in_tick / time_scale` 的网格还原秒。
4. **时钟重建**：
   - 首个 AU 的移除时间锚定第一个 buffering period 的 initial delay；
   - 其后 `removal_k = base + cpb_removal_delay_k * nu/ts`；遇到新的
     buffering period 时把 `base` 更新为该关键帧 AU 自己的移除时间——
     **切换 BP 不把时间线清零**；
   - `dpb_output_k = removal_k + dpb_output_delay_k * nu/ts`；
   - CBR：到达区间首尾相接，`initial_k = final_{k-1}`，
     `final_k = initial_k + C_k*8/R`（连续到达）；
   - VBR：`initial_k = max(final_{k-1}, removal_k - icrd/90000
     [- offset/90000])`，即考虑最早到达限制（BP 所在 AU 不减 offset）。
5. **逐行比对 trace**：重建的四个时间与 trace 同行四列逐列比较，绝对容差
   `1e-7` 秒；任何一列超差即
   `HRD_MISMATCH au=N reason=<字段> mismatch: trace=... reconstructed=...`。
6. **PTS/DTS 与显示时序**：校验输出序号等于行号、DTS 在 AU 顺序上严格递增、
   PTS 无重复；重建的 `dpb_output_time` 必须与 trace PTS 在固定有理帧率网格
   （逐行流每帧 2 个 HRD tick，即 `2*nu/ts`）上保持仿射一致；并从 slice
   header 的 `slice_type` 独立识别 I/P/B，确认存在 B 片时 PTS 顺序确实重排。
7. **CPB 事件清扫**：把每个 AU 的到达开始/结束与移除作为事件按时间排序，
   以速率 `R` 积分到达比特、在移除边界扣除 AU 成本，检查每次移除前该 AU
   已完整到达（不欠载），且任意到达/移除边界 CPB 占用不超过容量 `B`
   （不超容量）。违例分别报告 `cpb_underflow` / `cpb_overflow`。
8. **严格失败**：未知/不支持的参数、缺 SPS/VUI HRD、缺 buffering period 或
   picture timing SEI、长度损坏/截断、非法数字、缺行/多行、行数字段数错误
   等，都以退出码 1 和 `HRD_MISMATCH au=N reason=...` 明确失败，绝不跳过之后
   宣布成功。

## 支持范围

- 8-bit、逐行（progressive）、I420（4:2:0）；
- 单个 CPB 的 NAL HRD（`i_nal_hrd=X264_NAL_HRD_CBR` 或
  `X264_NAL_HRD_VBR`），CBR 连续到达与 VBR 最早到达限制；
- 固定有理帧率（`fixed_frame_rate_flag=1`），已覆盖 `30000/1001` 与
  `25/1`；
- 每个 AU 一个 AUD（`b_aud=1`），按 AUD 分 AU、EOF 闭合最后一个 AU；
- 重复参数集（`b_repeat_headers=1`）、普通 I/P/B 与 B-pyramid
  （`X264_B_PYRAMID_NORMAL`，三个 B 帧）；
- 单线程与两个帧线程（`i_threads=1/2`，非 sliced threads）；
- CBR 静止段产生的真实 filler NAL，以及 VBR 码流。

以下配置不在支持范围内，遇到会明确报错而不是误判通过：隔行（interlaced）、
VFR（`fixed_frame_rate_flag=0`）、intra-refresh、`pic_struct_present_flag=1`、
多 CPB（`cpb_cnt>1`）、VCL HRD、`time_offset_length>0`、
`low_delay_hrd_flag=1`、非 4:2:0 或非 8-bit、无法解析的 SPS/SEI/slice。

## 退出码与 API

CLI：

- `0`：全部核对通过，打印 `HRD_AUDIT_OK ...`；
- `1`：核对失败（码流/trace 不一致或输入损坏），stderr 至少一行
  `HRD_MISMATCH au=N reason=具体原因`；
- `2`：用法错误、文件无法读取或内存等运行错误。

API（`tools/hrd_audit.h`）：

```c
struct x264_hrd_audit_result {
    unsigned access_units, buffering_periods, filler_nals, reordered;
};
int x264_hrd_audit_files( const char *annexb, const char *trace,
                          struct x264_hrd_audit_result *result );
```

`result` 进入函数时先清零，只有整次核对成功后才填充；返回 `0` 表示全部
通过，返回 `-1` 表示核对失败（已向 stderr 打印 `HRD_MISMATCH ...`），
返回 `-2` 表示 I/O/内存等运行错误。`task_support/api_consumer.c` 是该 ABI
的最小消费者示例。

## 回归测试

`tests/hrd_audit_cases.c` 通过 `task_support/check.h` 的
`task_cases` / `task_case_count` 注册 19 个用例，全部使用 `TASK_CHECK`
做真实断言，自身不提供 `main`（由 `task_support/driver.c` 提供）：

- **Syntax（6）**：基础 CBR 的 API+CLI 契约与计数、多次 IDR/重复 SPS 与
  BP 数、SPS 位破坏、trace 非法数字、多余行、半截 trace 均被拒绝；
- **Clock（6）**：`30000/1001` + 三个 B 帧 + B-pyramid 的单线程与两帧
  线程、`25/1` 有理帧率、VBR 最早到达、交换 trace 行、修改 trace 时间
  均被拒绝；并逐行检查 trace 的序号/DTS 单调/PTS 重排与逆序对；
- **Production（7）**：静止图案/运动纹理/场景切换三段素材的 90 帧两线程
  矩阵（4 个 IDR、filler、重排）、72 帧单线程矩阵、CBR 全静止段非零
  filler、两线程 VBR、删除 filler NAL、尾部截断、CLI 无参数退出码 2。

所有素材都由链接的真实 `libx264.a` 现场编码生成；核对既走进程内 API，也
真实 `system()` 启动 `.task-build/hrd_audit` 子进程检查退出码与输出。

## 生产数值退化的私有副本

`task_support/mutations.sh` 对三种“生产数值退化”各建一个独立私有源码/构建
副本（互不叠加，正常库与源码不被改动），由 `task_support/mutate.c` 按固定
源码锚点校验**恰好替换一次**（替换次数不为 1 即报错）：

1. kind 1（`encoder/ratecontrol.c`）：HRD 到达成本漏掉 filler
   （`(bits + filler_bits)` → `bits`）——核对器在第一个含 filler 的 AU 报
   `cpb_final_arrival_time mismatch`（实测 au=3）；
2. kind 2（`encoder/ratecontrol.c`）：CPB 补给速率倍增（`buffer_diff ...`
   末尾 `* 2`）——码流 filler 失配，CPB 清扫在 AU 移除处报
   `CPB underflow`（实测 au=28）；
3. kind 3（`encoder/encoder.c`）：导出画面改用**上一 AU** 的 `hrd_timing`
   （并在线程局部保留 `previous_hrd`）——核对器在 au=0 即报时间不匹配。

每个副本都必须配置/编译成功、生产者进程正常完成编码并写出 `.264/.tsv`，
随后独立核对工具以退出码 1 和 `HRD_MISMATCH` 指出对应数值错误；编译失败、
进程未启动或仅靠一句失败标志都不算检出。
