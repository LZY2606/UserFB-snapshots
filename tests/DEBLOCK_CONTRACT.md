# h264bsd 去块路径整图数值回归契约（tests/deblock_contract）

本目录新增一套**独立的整图数值回归**，保护 portable C 去块路径（`src/h264bsd_deblocking.c` 的非 OMXDL 路径）在后续优化时不串扰边界强度、QP/色度映射阈值与原位更新顺序。生产解码能力与生产源码逻辑不变，不扩展 B 画面，不新增 SIMD 后端；测试只用 C99 + 标准库，不调用外部解码器、不需要额外视频、不联网安装。

## 1. 交付文件与运行方式

| 文件 | 角色 |
| --- | --- |
| `tests/deblock_ref.h` / `tests/deblock_ref.c` | **独立参照模块**。纯自然栅格坐标描述网格，自行推导每段边的 bS、阈值与滤波更新；C99 + 标准库，不 include 任何生产头文件，也不调用 `h264bsdFilterPicture`。 |
| `tests/deblock_contract.c` | 契约用例。`#include "check.h"`，定义 `task_cases[]` / `task_case_count`，注册 `strength`、`threshold`、`order` 三组共 10 个用例；**不定义 `main`**（由 `task_support/driver.c` 提供）。 |
| `task_support/run.sh` | `target` 编译行加入 `tests/deblock_ref.c` 与 `-Itests`（参照模块是独立编译单元）；`mktemp` 改为优先使用 `$TMPDIR` 模板并保留裸 `mktemp` 回退（仅为兼容受限沙箱，正常环境行为不变）。三组 `GROUP ... COMPLETE`  grep 门禁、`TARGET_COMPLETE` 门禁、以及末尾联跑 `task_support/baseline.sh` 的检查力度全部原样保留。 |

运行：

```bash
bash task_support/run.sh target     # 编译并运行契约，随后联跑旧 I_PCM 对照
bash task_support/run.sh baseline   # 仅跑原有 32x32 关闭去块的两幅 I_PCM 对照
```

本次环境（Apple clang 21，`-std=c99 -O1`）实测 `run.sh target` 退出码 0，输出摘要：

```
CASE strength partition_branches_16x16_16x8_8x16_8x8 checks=6
CASE strength edge_decision_matrix_intra_residual_ref_mv checks=23
CASE strength slice_id_and_disable_idc_ownership checks=7
CASE strength public_decode_mixed_ip_two_slices_stream checks=24
GROUP strength cases=4 checks=60 COMPLETE
CASE threshold chroma_qp_mapping_nonlinear_offsets checks=25
CASE threshold gates_tc_clipping_and_strong_neighbours checks=22
CASE threshold luma_qp_rounding_offsets_clamp checks=13
GROUP threshold cases=3 checks=60 COMPLETE
CASE order luma_cross_directions_vertical_before_horizontal checks=3
CASE order mb_raster_cascade_across_rows checks=2
CASE order chroma_cross_edges_ordering checks=3
GROUP order cases=3 checks=8 COMPLETE
TARGET_COMPLETE cases=10
H264BSD_BASE_OK frames=2 pixels_checked=3072 concealed=0
```

即三组都真实执行（共 128 次 `TASK_CHECK` 内容断言），旧对照仍逐字节比较 3072 个样本并通过。

## 2. 参照模块的独立性与标准表来源

参照不复制生产函数的展开索引表、不使用生产的 `alphas/betas/tc0/h264bsdQpC` 数组、不使用滤波宏或任何原版输出哈希。它按像素与 4×4 块的自然栅格坐标工作：

- 画面为 `mw × mh` 个宏块；每个宏块内 16 个自然 4×4 块编号 `k = by*4 + bx`；每条边段由它两侧相邻的自然块描述（跨宏块边取右/下宏块的左列/顶行与左/上宏块的右列/底行）。
- 边界强度按 H.264 规范 8.7.2.1 的通用规则逐段推导：任一侧宏块帧内则宏块外边 bS=4、宏块内边 bS=3；否则任一块有残差（`totalCoeff != 0`）→ 2；参考图像存储身份不同 → 1；MV 分量（四分之一像素单位）差 `≥ 4` → 1；否则 0。分区快捷分支（16×16 只查系数、16×8/8×16 只在分区边界查 MV/ref、8×8 全查）是生产侧的等价优化，参照一律走通用坐标规则，从而反过来校验这些快捷分支与坐标参照对齐。
- `deblock_ref.c` 显式列出规范常数表 `dc_alpha_table[52]`、`dc_beta_table[52]`、`dc_tc0_table[52][3]`、`dc_chroma_qp_table[52]`，来源为 **ITU-T H.264 | ISO/IEC 14496-10（Advanced Video Coding）条款 8.7.2「Deblocking filter process」** 中 α/β/tC0 表与 QP_Y→QP_C 映射表（与所有合规解码器相同的标准常数），注释中已注明。
- 滤波更新按规范 8.7.2.2（bS<4 常规滤波，含 `tc/tmp` 裁剪、p1/q1 近邻更新、带舍入移位）与 8.7.2.3（bS=4 强滤波，`tmpFlag = |p0-q0| < (α>>2)+2`、两侧各自的 `|p2-p0|<β` / `|q2-q0|<β` 条件与三像素近邻更新）的整数形式独立实现，舍入与截断语义与生产一致。
- 参照按**有序原地**提交：宏块栅格次序；每个亮度宏块四个 4 行带，带内先提交四条竖边、再提交该带横边；色度两个 4 行半带同样先竖后横（Cb、Cr 各自）。参照在同一个活动网格上更新，因此横边处理能读到此前竖边、以及更早宏块写回的像素——不是对原始图算两个方向再拼接。

## 3. 宏块内编号差异只在输入适配层处理

生产 `mbStorage_t` 的 `mv[16]/totalCoeff[16]` 采用 H.264 4×4 块编码顺序（`mb4x4Index` 的逆映射），与自然栅格坐标不同。`deblock_contract.c` 的输入适配层用私有表 `DC_NAT2STORE[16] = {0,1,4,5,2,3,6,7,8,9,12,13,10,11,14,15}` 把场景的自然块属性填入生产结构；**参照模块只认自然坐标，从不接触该表**，因此不会让生产与参照共用同一套展开索引而掩盖错位。

参考身份用 `refAddr` 指向 16 个真实、可区分的静态存储 `dc_ref_storage[16][64]`；所有宏块的 `refPic[q]` 故意统一写成 42——`refPic` 数值相同不代表同一幅图，生产强度比较的是 `refAddr` 指针，参照比较的是场景里的 `ref_id`，适配层把每个 `ref_id` 映射到不同真实地址。

每个直接网格场景的生产缓冲区前后各放 128 字节 `0xA5/0x5A` 哨兵，`dc_run_scene()` 在滤波后逐字节校验；被禁用边的核心列、`idc=1` 宏块整体、以及 `idc=2` 跨 slice 被禁外边的邻域都有「与输入逐字节相同」的断言。测试中对输入图片的有意纹理修改属于场景初始内容，不会被误判为越界写。

## 4. 用例与需求覆盖矩阵

| 组 | 用例 | 关键覆盖 |
| --- | --- | --- |
| strength | `partition_branches_16x16_16x8_8x16_8x8` | 真实 4×2 `image_t/mbStorage_t` 网格；四种分区类型各自的生产强度快捷分支与坐标参照对齐；16×8 中横边 MV 差 8、8×16 中竖边 MV 差 −8、8×8 四象限不同 ref/MV/系数；帧内宏块外边 bS=4；每条签名边都断言有可识别像素变化；3 平面逐字节。 |
| strength | `edge_decision_matrix_intra_residual_ref_mv` | 8 个隔离 2×1 子场景，逐一覆盖：帧内 owner→4、帧内 neighbour→4、残差在 owner 侧→2、残差在 neighbour 侧→2、`refAddr` 真实不同而 `refPic` 同为 42→1、MV 分量差恰好 4（四分之一像素单位阈值边界）→1、差 3→0、完全相同→0；bS=0 子场景整幅 Y/Cb/Cr 必须与输入完全一致；并断言适配层指针身份。 |
| strength | `slice_id_and_disable_idc_ownership` | `sliceId` 与 `disableDeblockingFilterIdc` 共同决定外边：`idc=2` 跨 slice（slice 0/1 在 x=32 分界）的 x=32 顶行外边被禁、核心列 x=31 与像素 (32,0) 保持输入；同一宏块的内部边仍滤波并产生变化；`idc=0` 所有者跨 slice 外边正常滤波；`idc=1` 的 MB(3,1) 亮度 16×16 与色度 8×8 整体不动；哨兵校验。 |
| strength | `public_decode_mixed_ip_two_slices_stream` | 公开入口内容回归：手写 Annex-B（SPS/PPS + IDR 8 个 I_PCM 的 64×32 帧 + 一个 P 帧两个 slice）。slice A（顶行，sliceId 1）含 1 个 P-slice 码型 I_PCM（mb_type=30）+ 3 个零 MVD、cbp=0 的 `P_L0_16x16`，QP26，去块 `idc=0`、`alpha/beta_div2=+6`（生产 `filterOffsetA/B=+12`）；slice B（底行，sliceId 2，`first_mb=4`）含 1 个 I_PCM + 3 个 P16x16，QP24，`idc=2`。经 `h264bsdDecode` 循环到 `h264bsdNextOutputPicture` 取两帧（0 错误、2 帧），用独立参照按编码内容与库的实际约定（**I_PCM 宏块 `mbStorage.qpY=0`**、零 MV P 块复制已滤波/未滤波 IDR——本流 IDR 因 qp0 阈值为 0 而不滤）建模，三平面 6 段逐字节核对，并断言帧 1 的 x=16 强边确有真实去块改写。 |
| threshold | `chroma_qp_mapping_nonlinear_offsets` | 相邻宏块 QP 不同且跨过色度映射非线性区：敏感边 owner QP28 / neighbour QP32、`chromaQpIndexOffset=0`，正确顺序为两侧分别 `QpC` 映射（28→28、32→31）再带舍入平均 =30 → α[30]=25/β[30]=8；退化的「先平均亮度 QP」得 `QpC[30]=29` → α[29]=22/β[29]=7。另含 `chromaOffset=+2` 与独立 `offA=+2/offB=-4`（迹线断言 indexA=31/α=28、indexB=25/β=4）、`chromaOffset=-3` 与 `offA=-2/offB=+4`（indexA=24/α=12、indexB=30/β=8）；纹理把 `|p0-q0|=22` 放在 α=25 通过、α=22 拦截的边界；手算具体像素 Cb/Cr (x=7,y=0)=102、(x=8,y=0)=120 等。 |
| threshold | `gates_tc_clipping_and_strong_neighbours` | 5 个聚焦场景：常规 bS=1 的 `tc/tmp` 裁剪（手算行 0 常量 col14=121/col15=125/col16=141/col17=141，且多行一致）；α 门拦截（`|p0-q0|=30 ≥ α=15`，核心列不变）；bS=4 双侧三像素近邻更新（手算 col13=123/14=122/15=123/16=125）；`tmpFlag=false` 的 2-tap 回退（col15=123、col16=128）；仅 q 侧满足近邻条件的混合分支。每个场景先过整平面字节相等，再钉具体数值。 |
| threshold | `luma_qp_rounding_offsets_clamp` | 亮度外边相邻 QP 的带舍入平均 `(qp+qpN+1)>>1`、独立 `filterOffsetA/B`、索引裁剪到 0/51：QP50/40 + off +6/+6 → 平均 45 → index 51（α=255、β=18、tc=25）；QP2/40 + off −6/−6 → 平均 21 → index 15（α=β=0）该边不滤并断言区域不变；QP26/27 舍入迹线 index=27。 |
| order | `luma_cross_directions_vertical_before_horizontal` | 交叉边纹理：全帧内网格 + 在 (E=20,Y=20) 等处布置跨越 4×4 交叉点的剖面，使带内横边读到同带竖边刚写回的像素；参照按「每四行先竖后横」有序提交；区域变化断言。**是顺序退化 B 的专用检出用例。** |
| order | `mb_raster_cascade_across_rows` | 3×2 网格上的宏块栅格级联：上一行最后一个横边（Y=12）写回的行与下一行顶外边（Y=16）滤波读取的 p2/p1/p0 行重叠，验证跨宏块处理次序。 |
| order | `chroma_cross_edges_ordering` | Cb/Cr 平面在色度网格边 E=8/Y=8 与宏块中心 E=4/Y=4 的交叉顺序与近邻更新，两平面分别核对。 |

## 5. 两份目标退化的检出证据

按任务要求，用**能编译的退化**验证测试的内容断言能力。方法：取当前未改动的 `src/h264bsd_deblocking.c`，分别注入下列两处退化生成副本，用与 `run.sh target` 相同的编译参数（仅把 `src/*.c` 中的 `h264bsd_deblocking.c` 换成退化副本）链接本契约 + driver 运行；构建均成功，二进制以 driver 的内容断言失败码 4 退出（`TASK_CHECK` 失败 → 用例返回 1 → driver `return 4`），不是编译失败、崩溃或空测试。

### 退化 A：色度外边先平均两侧亮度 QP 再映射

在 `GetChromaEdgeThresholds()` 的 `FILTER_TOP_EDGE` 与 `FILTER_LEFT_EDGE` 两个外边分支，把

```c
qpTmp = h264bsdQpC[CLIP3(0, 51, (i32)qpTmp + chromaQpIndexOffset)];
qpAv  = (qp + qpTmp + 1) >> 1;
```

改成先对**原始亮度 QP** 带舍入平均、再做色度映射：

```c
qpAv  = (mb->qpY + qpTmp + 1) >> 1;
qpAv  = h264bsdQpC[CLIP3(0, 51, (i32)qpAv + chromaQpIndexOffset)];
```

实测（最终契约二进制）：

- 正常源：`run.sh target` 退出 0，`TARGET_COMPLETE cases=10`。
- 退化 A：strength 组 4 用例全部通过（该组 QP 相同或不经过色度外边平均分支），进入 threshold 组第一个用例 `chroma_qp_mapping_nonlinear_offsets` 后失败：

```
FAIL tests/deblock_contract.c:583 dc_run_scene(s, &o) == 0
DEB_DIFF plane=Cb first=(x=7,y=0) library=100 reference=102 total_diff_bytes=28
DEB_DIFF plane=Cr first=(x=7,y=0) library=100 reference=102 total_diff_bytes=28
MUTATION=mut_chroma EXIT=4
```

首个差异正是设计的边界像素：正确顺序下 α=25 放行 `|p0-q0|=22`，色度 bs1/bs2 常规滤波把 p0 列 (x=7,y=0) 从 100 更新到 102；退化路径得到 α=22，门条件 `22 < 22` 不成立而保留 100。用单例 runner 单独运行该 threshold 用例得到同一首差（`(7,0) 100 vs 102`，每平面 28 字节差异）。

### 退化 B：亮度每四行处理中把水平边挪到竖直边之前

在 `FilterLuma()` 的 `for (vblock = 4; vblock--;)` 循环内，把四个 `FilterVerLumaEdge(...)` 竖边调用整体移到横边分支（`FilterHorLuma` / 四个 `FilterHorLumaEdge`）之后，其余不变——即任务指定的「在亮度每四行的处理里，把水平边挪到竖直边之前」。

实测（最终契约二进制）：

- 整套 driver 运行在 strength 组第一个用例 `partition_branches...` 就被内容断言拦下（该网格含大量交叉边）：

```
FAIL tests/deblock_contract.c:348 dc_run_scene(s, &o) == 0
DEB_DIFF plane=Y first=(x=59,y=5) library=119 reference=120 total_diff_bytes=28
MUTATION=mut_order EXIT=4
```

- 用单例 runner 单独运行专用顺序用例，证据更直接：

```
----- mut_order :: luma_cross_directions_vertical_before_horizontal -----
FAIL tests/deblock_contract.c:843 dc_run_scene(s, &o) == 0
DEB_DIFF plane=Y first=(x=20,y=2) library=133 reference=132 total_diff_bytes=99
RAN order/luma_cross_directions_vertical_before_horizontal rc=1 checks=1
----- mut_order :: mb_raster_cascade_across_rows -----
DEB_DIFF plane=Y first=(x=16,y=2) library=128 reference=127 total_diff_bytes=159
RAN order/mb_raster_cascade_across_rows rc=1
----- mut_order :: chroma_cross_edges_ordering -----
RAN order/chroma_cross_edges_ordering rc=0 checks=3
```

专用 O1 用例的首差 `(20,2) library=133 / reference=132` 与交叉点设计一致；O2 同样检出；纯色度顺序用例 O3 在这个**亮度专用**退化下仍通过（符合预期——退化只改 `FilterLuma`，色度 `FilterChroma` 顺序未动，O3 继续锁定色度次序）。

两份退化的复现编译方式（仓库根目录）：

```bash
SRCS=$(ls src/*.c | grep -v h264bsd_deblocking.c)
cc -std=c99 -O1 -I. -Isrc -Itask_support -Itests \
   $SRCS <退化副本 h264bsd_deblocking.c> \
   task_support/fixture.c task_support/driver.c \
   tests/deblock_contract.c tests/deblock_ref.c -o /tmp/target_mut
/tmp/target_mut ; echo "exit=$?"   # 期望非 0（driver 内容断言失败码 4），并打印 DEB_DIFF/FAIL
```

本会话用于生成退化副本与单例 runner 的辅助脚本/日志位于 `.task-build/`（`mut/mut_chroma.c`、`mut/mut_order.c`、`run_mutation.sh`、`run_one_mut.sh`、`mut_chroma.log`、`mut_order.log`），属于可再生成的构建产物，不是交付源码的一部分。

## 6. 旧对照与未改动项

- `task_support/baseline.c`、`task_support/fixture.c`、`task_support/fixture.h`、`task_support/baseline.sh`、`task_support/check.h`、`task_support/driver.c` 均未修改；`src/` 生产源码零改动（`git status -- src/` 为空）。
- `run.sh target` 在契约通过后仍执行 `bash task_support/baseline.sh`，实测输出 `H264BSD_BASE_OK frames=2 pixels_checked=3072 concealed=0`，旧的两幅 32×32 关闭去块 I_PCM 逐字节对照继续保留，且不被新路径替代。
- 未引入 B 画面测试、未新增 SIMD 后端、未使用任何外部视频或网络依赖。

## 7. 本地环境备注

本代理沙箱中裸 `mktemp` 会尝试写被拒绝的 `/var/folders/...` 系统临时目录而报 `Operation not permitted`；`run.sh` 的日志文件创建已改为 `mktemp "${TMPDIR:-/tmp}/dc_deblock_target.XXXXXX"` 并在失败时回退裸 `mktemp`，在普通开发/评测环境（`TMPDIR` 正常可写）行为与原脚本一致。契约本身仅依赖 C99 与标准库，使用 `cc`（Apple clang）即可编译。
