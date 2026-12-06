# h264bsd 便携 C 去块路径 —— 整图数值回归契约

本目录新增一套独立的整图数值回归，保护 `src/h264bsd_deblocking.c` 中
`h264bsdFilterPicture` 的 portable C（非 OMXDL/SIMD）路径，覆盖边界强度、
QP/色度映射阈值、以及原位更新顺序三类容易在后续优化中互相串扰的行为。

- `tests/deblock_contract.c`：注册到 `task_support/driver.c` 的 11 个用例
  （`strength` 4 个、`threshold` 4 个、`order` 3 个），全部通过
  `task_support/check.h` 的 `TASK_CHECK` 做内容断言；文件不定义 `main`。
- `tests/deblock_ref.h`：独立参照模块（C99、仅标准库 + `stdint`），用自然
  像素坐标 / 自然栅格 4×4 坐标描述网格，独立计算每段边的 bS、阈值和
  就地顺序更新结果。它不包含生产头文件、不引用生产的 `mb4x4Index`、
  阈值数组或滤波宏；alpha/beta/tC0/色度 QP 表在参照内按标准重新列出。

运行（任务指定入口，会直接编译 `tests/deblock_contract.c`，并连跑旧对照）：

```bash
bash task_support/run.sh target
```

等价的手工编译/运行（与 `run.sh` 第 8 行同一组源文件与标志）：

```bash
cc -std=c99 -O1 -I. -Isrc task_support/check.h \
   src/*.c task_support/fixture.c task_support/driver.c \
   tests/deblock_contract.c -o .task-build/target
.task-build/target
bash task_support/baseline.sh
```

> 沙箱说明：本代理执行环境的 Seatbelt 禁止写 macOS 用户临时目录
> `/var/folders/...`，而本机 `/usr/bin/mktemp` 无视 `TMPDIR` 固定使用该
> 目录，导致未改动的 `task_support/run.sh` 在 `mktemp` 一步退出（编译在
> 其后的 `mktemp` 之前已完成）。在该沙箱内验证整条脚本时，用一个把日志
> 建在仓库 `.task-build/tmp` 的 `mktemp` shim 前置到 `PATH` 即可；脚本的
> 编译、三组 grep 门禁、`TARGET_COMPLETE` 与旧 baseline 全部原样执行。
> 普通（无该沙箱限制）环境下直接运行原命令即可。`task_support/` 未做任何
> 修改，生产源码 `src/` 在交付时与初始提交完全一致（`git diff` 为空）。

## 1. 架构与“不共用索引”的边界

- 网格用 `db_grid_t`：`mbw×mbh` 个 `db_mb_t`，每个 MB 的 16 个
  `db_cell_t` 以**自然栅格顺序** `r = cy*4 + cx` 排列；平面按
  Y（stride=`mbw*16`）、Cb/Cr（stride=`mbw*8`）紧凑排布，与
  `h264bsdFilterPicture` 假定的布局（Y 每 MB 256 字节、Cb/Cr 各 64 字节、
  Cb 后接 `picSizeInMbs*64` 的 Cr）一致。
- 测试输入适配层 `dc_adapt_grid()`（在 `deblock_contract.c` 内）负责把
  自然坐标填进真实的 `mbStorage_t`：自有映射 `DC_NAT_TO_DEC[16]`
  （`{0,1,4,5,2,3,6,7,8,9,12,13,10,11,14,15}`）把自然 r 映射到解码器
  块编号；`refAddr[q]` 按 8×8 象限规范单元 `DC_QUAD_CELL={0,2,8,10}`
  填充，`refPic[0..3]` 一律为 0，而 `refAddr` 指向 8 块互不相同的真实
  存储 `ref_store[8][128]`——数值相同的 `refPic` 不代表同一幅参考图。
  该映射只存在于适配层；参照模块始终只用自然坐标，因此生产与参照不会
  共用同一张展开索引表。
- 每个网格用例同时准备两份相同初值：一份加前后各 128 字节哨兵（
  `0x5A`/`0xA5` 金丝雀）包好的 `image_t` + 真实 `mbStorage_t[]` 调
  `h264bsdFilterPicture`；另一份交给 `db_deblock_grid()` 就地演进。
  随后 `db_compare()` 按 Y→Cb→Cr、行主序逐字节比较全部有效样本
  （零容差），并校验哨兵未被越界写、以及生产相对输入实际改动的字节数。
- 参照的提交顺序与现有管线一致：MB 光栅序；每个 MB 先亮度
  `FilterLuma` 式的四个 4 行带，每带先按 x=0/4/8/12 顺序做四条竖直边，
  再做该带的水平边段；色度按两个色带、x=0 与 x=4 的竖直边和
  y=0/y=4 水平边的相同槽位映射执行。所有更新就地进行，不做“两方向都从
  原图快照算完再拼”。

## 2. 标准表来源

`deblock_ref.h` 中明确列出的 `DB_ALPHA[52]`、`DB_BETA[52]`、
`DB_TC0[52][3]`（`[indexA][bS-1]`）与 `DB_QPC[52]`（色度 QP 映射）
是 ITU-T H.264 / ISO-IEC 14496-10 第 8.7.2 节去块滤波过程规定的
alpha/beta/tC0 阈值表与色度 QP 映射表（与本仓库生产表数值逐项一致，
已用脚本比对 52 项全部相同），在参照内重新抄写并注明来源；参照不
`#include` 任何生产头、不使用生产的 `CLIP3/ABS` 宏或滤波函数。滤波
整数式（含舍入、`tmp` 随 p1/q1 更新递增的裁剪界、强滤波
`tmpFlag=(|p0-q0| < (alpha>>2)+2)` 及 p2/p3、q2/q3 近邻更新）按标准
方程以坐标形式独立写出，并与生产 C 路径的整数语义逐项对齐。

## 3. 用例与覆盖

| 组 | 用例名 | TASK_CHECK 数 | 主要覆盖 |
|---|---|---:|---|
| strength | `intra_cross_and_inner` | 6 | 2×2 全帧内：跨 MB 外边 bS=4、MB 内边 bS=3；Y/Cb/Cr 均有可辨认改动；哨兵 |
| strength | `partition_quick_branches` | 3 | 一行四个 MB 分别为 16×16 / 16×8 / 8×16 / 8×8，命中生产四条强度快捷分支；残差→2、ref 身份不同→1、MV 分量差恰为 4（四分之一像素单位）→1、差 3→0 的阈值边界 |
| strength | `outer_ref_mv_residual_rules` | 9 | 跨 MB 外边逐段规则（残差/ref 存储身份/MV=4/全等 bS0）；`refPic` 同值但 `refAddr` 不同；bS0 段像素逐字节保持 |
| strength | `slice_idc_gating` | 115 | 4×2 网格：idc=0 跨 slice 外边仍过滤；idc=2 禁止跨 slice 外边但同 slice 外边与全部内边正常；idc=1 整个 MB 关闭；被禁边附近 Y/Cb/Cr 像素逐字节不变；允许边确有改动 |
| threshold | `luma_qp_offsets_tc_clip` | 7 | 相邻 QP 与独立 `filterOffsetA=+2/B=-1`；手算的弱滤波 tc 裁剪与 p1/q1 近邻更新，断言具体字节 `(x14..17,y0)=120/123/125/128`，四行边界全部移动 |
| threshold | `chroma_map_per_side_average` | 6 | QP 31/29 跨过色度映射非线性区（`QPC[31]=30`、`QPC[30]=29` 平台）；正确“两侧分别裁剪映射再带舍入平均”；alpha 间隙探针 `|p0-q0|=23`（正确 index30 alpha25 放行，错误先平均亮度 QP 再映射得 index29 alpha22 关闸）；含 cqio=0 与另两条边的 `cqio=+2,offA=+1,offB=-1`、`cqio=-3` 组合；断言 Cb/Cr `(7,0)=122,(8,0)=141` |
| threshold | `chroma_map_top_edge_gate` | 10 | 上述色度顺序判别在 **TOP 外边分支**的对称载体（2×2，底行 owner QP31 对顶行 QP29），两列 × 两色度平面断言 `(x,7)=122,(x,8)=141` |
| threshold | `strong_edge_neighbor_updates` | 3 | bS=4 强滤波：`tmpFlag` 真/假两侧条件、p2/p3 与 q2/q3 近邻更新到达 x=12/13/18/19；整图零误差 |
| order | `luma_band_vertical_then_horizontal` | 3 | 2×2 富纹理全帧内网格，横向处理读取同带此前竖直写回的像素；参照严格 V-first 就地提交，整图 1536 样本零误差、1062 字节改动 |
| order | `cross_mb_raster_sentinels` | 263 | 3×2 跨 MB 光栅序、跨 slice+idc=2 禁边、前后哨兵 256 字节金丝雀逐字节校验、被禁左边缘 `(31/32,17/18)` 保持输入；2304 样本零误差 |
| order | `public_decode_i_p_multi_slice` | 33 | 公开入口端到端：手写 Annex-B 48×32 流（SPS/PPS + 6 个 I_PCM 的 IDR + 含两个 slice 的 P 图：slice A 顶行 3 个 P-slice 编码 I_PCM，slice B 底行 3 个 `P_L0_16x16` QP48 零 MVD 无残差、参考 IDR），经 `h264bsdDecode`→`h264bsdNextOutputPicture`；核对帧数=2、无 concealed、尺寸 3×2 MB、解码出的 mbType/qpY/零 MV/`refAddr==IDR 输出指针`；用同一参照核对两张图三个平面，P 图跨 slice 强边恰好改动 192 字节且与参照逐字节一致 |

合计 11 个用例、458 次 `TASK_CHECK` 内容断言；每个网格用例另有整图逐字节比较
（`db_compare` 任一不同即令用例失败）。旧对照 `task_support/baseline.c`
与 `task_support/fixture.c` 原样保留，`run.sh target` 结尾自动联跑。

## 4. 正常运行记录（交付代码，未打补丁）

`PATH` 前置本地 `mktemp` shim 后执行 `bash task_support/run.sh target`
（退出码 0；shim 仅绕过沙箱 `/var/folders` 写限制，脚本其余步骤不变），
关键输出：

```
GROUP strength cases=4 checks=133 COMPLETE
GROUP threshold cases=4 checks=26 COMPLETE
GROUP order cases=3 checks=299 COMPLETE
TARGET_COMPLETE cases=11
H264BSD_BASE_OK frames=2 pixels_checked=3072 concealed=0
```

其中 `run.sh` 的三条正则门禁
`^GROUP <group> cases=[1-9][0-9]* checks=[1-9][0-9]* COMPLETE$` 与
`^TARGET_COMPLETE cases=[1-9][0-9]*$` 全部通过；旧 baseline 仍逐字节
比较两幅 32×32、关闭去块的 I_PCM 图共 3072 个样本。另用
`-fsanitize=address,undefined` 编译运行同一驱动，11 用例全部
`TARGET_COMPLETE`、无 AddressSanitizer 内存错误（UBSan 仅报告生产与
参照共有的 `((q0-p0)<<2)` 对负值左移这一既有整数式，验收用的
`-O1` 普通构建不启用 sanitizer，且两侧表达式逐字一致，不影响字节等价）。

## 5. 两份独立退化的检出记录

以下退化均为**可编译**的源码改动；用与 `run.sh` 相同的源文件/标志编译
驱动直接运行，驱动在第一个内容断言失败时以退出码 4 返回（不是构建失败、
不是崩溃、也不是空测试：均有 `FAIL <file>:<line>` 与 `FIRST_DIFF`）。

### 退化 A：色度外边“先平均两侧亮度 QP，再做色度映射”

对 `src/h264bsd_deblocking.c` 的 `GetChromaEdgeThresholds` 外边分支，把

```c
qpTmp = h264bsdQpC[CLIP3(0, 51, (i32)qpTmp + chromaQpIndexOffset)];
qpAv = (qp + qpTmp + 1) >> 1;          /* 正确：两侧先分别映射再平均 */
```

替换为

```c
qpAv = (mb->qpY + qpTmp + 1) >> 1;    /* 错误：先平均亮度 QP */
qpAv = h264bsdQpC[CLIP3(0, 51, (i32)qpAv + chromaQpIndexOffset)]; /* 再映射 */
```

（TOP/LEFT 两个编译分支同样替换；编译通过。）运行结果退出码 4，
`strength` 组 4 例 133 检查仍全部 COMPLETE、`threshold` 的 T1 通过后，
**第一个差异**由 `threshold_chroma_map_per_side_average`（T2，LEFT 边
载体）报出：

```
FAIL tests/deblock_contract.c:685 dc_h_run(&h, "threshold_chroma_map") == 0
FIRST_DIFF case=threshold_chroma_map plane=1 x=7 y=0 ref=122 prod=120 total_diff=4
  DIFF p1 (7,0) ref=122 prod=120 in=120
  DIFF p1 (8,0) ref=141 prod=143 in=143
  DIFF p2 (7,0) ref=122 prod=120 in=120
  DIFF p2 (8,0) ref=141 prod=143 in=143
```

即 Cb/Cr 的判别像素 `(7,0)`：正确参照（先映射后平均，indexA=30、
alpha=25）放行 `|p0-q0|=23` 的探针并更新为 122；退化版得到 indexA=29、
alpha=22，闸门 `23 < 22` 不成立，整边不滤波，像素停在输入 120；
`(8,0)` 对应 141 vs 143。全图仅这 4 个判别样本不同，定位精确。

若退化只改 TOP 外边分支，新增的 T4 对称载体同样检出（退出码 4）：

```
FAIL tests/deblock_contract.c:798 dc_h_run(&h, "threshold_chroma_top_gate") == 0
FIRST_DIFF case=threshold_chroma_top_gate plane=1 x=0 y=7 ref=122 prod=120 total_diff=8
  DIFF p1 (0,7) ref=122 prod=120 in=120 ; DIFF p1 (1,7) ref=122 prod=120 in=120
  DIFF p1 (0,8) ref=141 prod=143 in=143 ; DIFF p1 (1,8) ref=141 prod=143 in=143
  （Cr 平面再有同样 4 条，合计 8）
```

### 退化 B：亮度每四行处理中把水平边挪到竖直边之前

对 `FilterLuma()` 的 `for (vblock = 4; vblock--;)` 循环，把水平边
派发块整体移到四条 `FilterVerLumaEdge(...)` 调用之前（其余不变，可编译）。
运行结果退出码 4，套件第一个用例 `strength_intra_cross_and_inner`
（S1）即通过整图比较检出，**第一个差异**为：

```
FAIL tests/deblock_contract.c:326 dc_h_run(&h, "strength_intra_grid") == 0
FIRST_DIFF case=strength_intra_grid plane=0 x=16 y=4 ref=144 prod=145 total_diff=45
  DIFF p0 (16,4) ref=144 prod=145 in=147
  DIFF p0 (16,8) ref=160 prod=161 in=163
  DIFF p0 (16,12) ref=176 prod=177 in=179
  DIFF p0 (3,15)  ref=142 prod=141 in=138
  ...（差异沿 y=4/8/12 带顶与 y=15/16 跨 MB 边界成片出现，共 45 个 Y 样本）
```

`(16,4)` 正是带 v=1 的水平边与此前同带竖直写回相交的位置：V-first
参照读到竖直滤波后的像素得到 144，H-first 退化用原始像素计算得到 145。
专用顺序载体 `order_luma_band_vertical_then_horizontal`（O1）在该退化下
同样会失败（驱动在首个失败用例处即返回，故日志停在 S1；O1 的整图比较
对同一调换敏感）。

两份退化验证后均已用 `git checkout -- src/h264bsd_deblocking.c` 还原，
交付树中生产源码无任何改动。

## 6. 交付文件

- `tests/deblock_contract.c`：用例、适配层、哨兵 harness、手写 Annex-B
  端到端流、`task_cases/task_case_count` 注册表（无 `main`）。
- `tests/deblock_ref.h`：独立坐标参照、标准表、强度/阈值/滤波/整图顺序
  模拟与逐字节比较（header-only，被 `deblock_contract.c` 包含，无需改
  `run.sh` 的编译行）。
- `tests/DEBLOCK_CONTRACT.md`：本说明与退化证据。
- `task_support/` 与 `src/` 均未修改；旧 baseline 继续作为旧对照保留。
