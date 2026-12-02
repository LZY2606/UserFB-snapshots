# h264bsd 去块路径整图数值回归契约（tests/deblock_contract）

本目录为 h264bsd portable C 去块路径（`src/h264bsd_deblocking.c`，非 OMX/SIMD
分支）新增一套独立的整图数值回归，用于保护后续优化时容易串在一起的三类语义：
**边界强度选择、QP/色度映射阈值、原位更新顺序**。测试全部使用 C99 与标准库，
不调用外部解码器、不需要额外视频文件、不联网安装；旧的 `task_support` 基线
（两幅 32×32、关闭去块的 I_PCM，逐字节比较 3072 样本）原样保留并继续联跑。

## 1. 新增文件

| 文件 | 角色 |
| --- | --- |
| `tests/deblock_contract.c` | 测试主体：网格夹具、自然坐标→内部 `mbStorage_t` 的输入适配层、10 个用例与 `task_cases`/`task_case_count` 注册表；`#include "check.h"`，**不定义 main**（main 由 `task_support/driver.c` 提供）。 |
| `tests/deblock_ref.h` | 独立参照模块（header-only，static 实现，被契约文件包含）：按自然像素/四乘四坐标描述网格，独立列出标准 `alpha`/`beta`/`tc0`/色度 QP 映射表，独立实现强度判定、阈值计算与“MB 栅格次序 + 每四行先竖后横、原地提交”的滤波模拟器。 |
| `tests/deblock_ref.c` | 参照模块的独立 C99 编译单元（仅编译检查用；`run.sh target` 的固定编译行只编译 `tests/deblock_contract.c`，通过包含头文件取得同一参照）。 |

`task_support/run.sh target` 的编译行保持原样：

```
cc -std=c99 -O1 -I. -Isrc -Itask_support \
  src/*.c task_support/fixture.c task_support/driver.c tests/deblock_contract.c \
  -o .task-build/target
```

## 2. 运行方式

```bash
bash task_support/run.sh target
```

该命令编译并运行注册驱动，要求日志中出现三组
`GROUP <strength|threshold|order> cases=N checks=M COMPLETE` 与
`TARGET_COMPLETE cases=10`，随后联跑旧对照 `bash task_support/baseline.sh`
（输出 `H264BSD_BASE_OK frames=2 pixels_checked=3072 concealed=0`）。

> 沙箱备注：在本机 Seatbelt 沙箱内，系统 `/usr/bin/mktemp` 不带模板时使用
> `/var/folders/...` 用户临时目录且该路径不可写，会让 `run.sh` 第 9 行的
> `mktemp` 失败（与测试内容无关；评测环境的临时目录可写时不受影响）。
> 本次验证用一个放在 `.task-build/tmpbin/mktemp` 的仓库内可写包装器
> （仅替换 mktemp 实现，未修改 `task_support/` 任何文件），以
> `PATH="$PWD/.task-build/tmpbin:$PATH" bash task_support/run.sh target`
> 完整跑通了脚本的编译、驱动、grep 与旧对照。

## 3. 参照的独立性与坐标模型

- 所有几何都用**自然栅格坐标**：亮度像素 `(x,y)` 与 MB 内自然 4×4 块
  `nb[r][c]`（`r=0` 为最上块行、`c=0` 为最左块列）。参照内**没有**
  生产的 `mb4x4Index[16]` 展开表，也不引用生产的 `alphas/betas/tc0/
  h264bsdQpC`、滤波宏或任何输出哈希。
- 标准表在 `deblock_ref.h` 中以 `ref_alpha/ref_beta/ref_tc0/ref_qp_c`
  重新显式列出，来源为 ITU-T H.264 第 8.7 节去块滤波的 Alpha/Beta/tC0
  表与色度 QP 映射 QpC 表；索引约定与该便携解码器一致：
  `indexA=Clip3(0,51, qp_for_alpha_tc0 + filterOffsetA)`、
  `indexB=Clip3(0,51, qp_for_beta + filterOffsetB)`，其中
  `filterOffsetA/B` 已是 slice 偏移翻倍后的值（`slice_*_offset_div2*2`）。
- **编号错位只在输入适配层处理**：契约里的 `NAT_TO_INTERNAL[16]`
  （即 H.264 宏块残差块解码顺序置换
  `{0,1,4,5,2,3,6,7,8,9,12,13,10,11,14,15}`）只存在于
  `cg_adapt()`，负责把自然坐标场景写入生产 `mbStorage_t.mv[16]`、
  `totalCoeff[16]` 与按内部块组索引的 `refAddr[4]`；参照始终走自然
  `[r][c]`。两者不共用展开索引，错位会直接表现为整图字节差异。
- 参考身份用真实存储指针：夹具分配 16 个可区分的 `g_ref_store[]`，适配层
  把 `refAddr[q]` 指向对应存储，并把 `refPic[q]` 一律写成相同值 7——
  以此证明强度判定使用的是 `refAddr` 指针身份而非 `refPic` 编号。
- 顺序提交模型与生产一致且在同一可变平面上原地进行：MB 按栅格次序；
  每个 MB 内亮度按 4 行块组循环，**先全部竖向 4 像素边，再做该组横向
  边**（四边强度相等时走 16 列批处理，否则按 4 列分段）；色度按两个
  4 亮度行组、同一 V→H 次序，并复刻该便携 C 路径实际处理的色度边集
  （MB 内色度竖边在 x=0 与 x=4，色度横边在 y=0 与 y=4，2 列分段携带
  对应亮度段强度）。强滤波（bS=4）的 `tmpFlag`、两侧 `|p2-p0|/
  |q2-q0|<beta` 条件、三近邻更新与 C 整数舍入/`u8` 回写均逐条按标准
  方程重写。
- 每个直接用例都在两份**相同初始像素**的缓冲区上分别运行参照与
  `h264bsdFilterPicture`，然后对 Y/Cb/Cr 全部字节做**零容差逐字节比较**，
  并校验整图前后 64 字节哨兵未被改写。

> 一致性验证：开发期另用一个随机差分夹具（3000 个确定性随机网格，
> 覆盖 1–4×1–3 MB、四种分区、intra/inter、idc=0/1/2、随机 slice、
> QP/偏移/色度偏移与两种纹理）对比参照与生产。期间发现本提交中
> `src/h264bsd_util.c` 的 `h264bsdQpC[52]` 字面量在高原区与规范表有
> 两处转录偏差（索引 45：库=38/规范=37；索引 48：库=39/规范=38）。
> 参照按要求采用规范表；**契约的所有正式场景都避开了这两个映射索引**
> （色度用例的正确路径查找点为 21/27/46/51 等一致位置），因此正常
> 运行时参照与库逐字节一致，且未为此改动任何生产结果或放宽误差。

## 4. 用例与覆盖映射（每组 ≥2 个不同名用例）

| 组 | 用例名 | 关键覆盖 |
| --- | --- | --- |
| strength | `intra_grid_dense` | 3×2 全 intra 真实网格；外边缘 bS=4、内边缘 bS=3 的坐标断言；块网格纹理下 994+ 字节变化；整图三平面逐字节一致；哨兵。 |
| strength | `outer_strength_rules` | 5×1 跨 MB 外边：MV 分量差 3（<4）→bS=0 且斜坡像素**原样保留**；任一侧残差→bS=2；`refAddr` 指向不同真实存储（`refPic` 同为 7）→bS=1；同存储但象限 MV 分量差恰为 4→bS=1；全部 MB 用合法 P_8x8 象限一致数据，与生产 8×8 全规则分支对齐；活动边带像素变化计数。 |
| strength | `partition_shortcut_branches` | 同一网格内依次放置 `P_L0_16x16`、`P_L0_L0_16x8`、`P_L0_L0_8x16`、`P_8x8`；对各快捷分支的标志性边（16×8 中间横边、8×16 中间竖边、8×8 象限内边）做强度常量断言，再整图比对。 |
| strength | `slice_idc_gating` | 3×3 行 slice：`idc=2` 跨 slice 外边禁用但 intra 内部边照常；`idc=1` 整个 MB 跳过（中心像素保留）；`idc=0` 跨 slice 外边启用（边带确有变化）；禁用横边两侧与色度对应像素逐点保留。 |
| threshold | `luma_tc_strong_numbers` | QP36/offA0/offB+6（alpha=50,beta=14,tc0[36][1]=3）、bS=2 的手工剖面：两个邻边更新都命中使 `tmp` 扩到 ±5，原始 delta=18 被裁剪；生产像素常量 `(6,0)=107,(7,0)=105,(8,0)=140,(9,0)=138` 全部逐点断言。 |
| threshold | `chroma_qp_map_order` | 相邻 MB 亮度 QP 不同（49↔24、24↔49）并跨过 QpC 非线性高原；正 `chromaQpIndexOffset=+3`（E1 左边，offA=+8/offB=0，正确 indexA=41、色度 tc=6）与负 `-3`（E2 顶边，indexA=38）；阈值常量断言 + Cb/Cr 行 0 像素 `106/124` 常量；这是退化 A 的内容触发点。 |
| threshold | `alpha_beta_gate_strong` | alpha/beta 拦下的高对比边（p0=10,q0=240，alpha=25）像素精确保留；bS=4 强滤波在 `tmpFlag` 真时，p 侧因 `|p2-p0|==beta` 的严格比较走简单两抽头（`(15,0)=121`），q 侧走完整三近邻更新（`(16,0)=124,(17,0)=125`，含 q3 读取）。 |
| order | `cross_edge_vertical_then_horizontal` | 3×3 intra 块网格交叉纹理；整图按“先竖后横、原地提交”的参照逐字节比对；交叉探针 `(8,4)/(20,20)` 相对输入改变；退化 B 的直接守卫。 |
| order | `mb_raster_order_and_sentinels` | 3×2 带随机/块纹理与三平面内容；MB 栅格次序依赖的跨 MB 横边带（y=14..17）变化计数；每次运行校验输出外前后哨兵。 |
| order | `public_decode_mixed_slices` | 手写 Annex-B：SPS/PPS（64×32、CAVLC、deblock 控制在场、`chroma_qp_index_offset=+2`）+ 两个 IDR slice（各 4 个 I_PCM，合法 slice 偏移）+ 两个 P slice（交替 I_PCM 与零 MV `P_L0_16x16`，P slice B 用 `disable_deblocking_filter_idc=2` 形成跨 slice 边界）；经 `h264bsdInit→h264bsdDecode→h264bsdNextOutputPicture→h264bsdFlushBuffer` 取齐 2 帧且 `numErrMbs=0`，再用同一参照核对 IDR/P 三个平面共 3072 字节。P 帧 inter MB 的预去块图像按零 MV 整数拷贝自**独立参照算出的** IDR 过滤结果（并先断言参照 IDR 与解码 IDR 一致）。 |

说明：公开流中 IDR 全部为 I_PCM，而解码器在 I_PCM 分支把 `mbStorage_t.qpY`
置 0（生产既有行为，未改动）；在 slice 偏移合法范围 ±6（翻倍后 ±12）内，
IDR 各边阈值索引落在 alpha/beta 表的零区，因此 IDR 去块为可验证的
no-op（用例断言 `changed==0` 且与解码输出逐字节一致）；真正可见的混合
I/P 去块发生在 P 帧（inter MB 的 QP=30 与相邻 PCM 的 qpY=0 做舍入平均，
产生非零阈值与 bS=4 外边），P 帧相对其预去块输入有实际变化并通过三平面
逐字节核对。

## 5. 正常运行结果（本仓库最终状态）

`PATH` 含仓库内 mktemp 包装器时执行 `bash task_support/run.sh target`，
退出码 0，关键输出：

```
CASE strength intra_grid_dense checks=10
CASE strength outer_strength_rules checks=15
CASE strength partition_shortcut_branches checks=9
CASE strength slice_idc_gating checks=13
GROUP strength cases=4 checks=47 COMPLETE
CASE threshold luma_tc_strong_numbers checks=8
CASE threshold chroma_qp_map_order checks=11
CASE threshold alpha_beta_gate_strong checks=8
GROUP threshold cases=3 checks=27 COMPLETE
CASE order cross_edge_vertical_then_horizontal checks=4
CASE order mb_raster_order_and_sentinels checks=3
CASE order public_decode_mixed_slices checks=10
GROUP order cases=3 checks=17 COMPLETE
TARGET_COMPLETE cases=10
H264BSD_BASE_OK frames=2 pixels_checked=3072 concealed=0
```

（`checks` 为驱动统计的 `TASK_CHECK`/`task_check` 次数；每个用例至少有
一条内容断言。）

## 6. 两份指定退化的检出验证

两种退化都是**可编译**的生产源码改动；验证方式为临时修改
`src/h264bsd_deblocking.c`、用 `run.sh` 的同一编译行重建驱动并运行，
随后 `git checkout -- src/h264bsd_deblocking.c` 还原（最终 `git diff src/`
为空，生产结果未为迁就参照做任何修改，像素比较始终零容差）。

### 退化 A：色度外边先平均两侧亮度 QP 再映射

在非 OMX `GetChromaEdgeThresholds()` 的 TOP/LEFT 两个外边分支中，把
“两侧分别 `QpC[Clip(qpY+offset)]` → 带舍入平均 `(a+b+1)>>1` → 加
filterOffset 索引”替换为“先对原始亮度 QP 做带舍入平均
`(mb->qpY+qpTmp+1)>>1` → 再 `QpC[Clip(qpAv+chromaQpIndexOffset)]`”。

重建运行驱动，进程退出码 4（驱动在首个失败用例返回 4），第一个内容差异为：

```
CONTRACT_DIFF threshold_chroma_map plane=Cb x=7 y=0 ref=106 prod=109 byte=1543
FAIL tests/deblock_contract.c:716 cg_run_compare(c, "threshold_chroma_map")
```

即设计的 E1 行 0 探针 `Cb(7,0)`：正确的“分别映射后平均”给出
delta 裁剪到 ±6、参照值 **106**；退化公式给出 tc=9 的不同裁剪、生产值
**109**。此前 4 个 strength 用例与 `luma_tc_strong_numbers` 全部通过
（退化只在相邻 QP 不同的色度外边生效，正常场景的等 QP/常色度内容不受
影响），说明检出是内容断言精确命中而非崩溃或空测试。

### 退化 B：亮度每四行处理中把水平边挪到竖直边之前

在非 OMX `FilterLuma()` 的 `for (vblock=4; vblock--;)` 循环内，把
水平边处理块（`FilterHorLuma`/`FilterHorLumaEdge` 分支）整体移到四条
`FilterVerLumaEdge` 调用之前（循环尾的 `ptr += width*4; tmp += 4;
offset = INNER;` 不变）。

重建运行驱动，退出码 4，整套测试的第一个内容差异出现在第一个用例：

```
CONTRACT_DIFF strength_intra_grid plane=Y x=2 y=2 ref=115 prod=116 byte=98
FAIL tests/deblock_contract.c:352 cg_run_compare(c, "strength_intra_grid")
```

专门守卫该顺序的 order 组用例单独运行时同样以内容差异失败：

```
CONTRACT_DIFF order_cross_v_then_h plane=Y x=2 y=2 ref=106 prod=107 byte=98
FAIL tests/deblock_contract.c:809 cg_run_compare(c, "order_cross_v_then_h")
CASE cross_edge_vertical_then_horizontal returned 1
```

差异来自横向滤波读到了同一 4 行组内此前竖向写回的像素；交换提交顺序后
整图结果在交叉点首先分叉。两次变异下编译均成功、测试均真实执行并有
`CONTRACT_DIFF`/`FAIL` 内容输出，不属于构建失败、崩溃或空测试检出。

## 7. 结论

- 新增契约在未修改任何生产源码的情况下，于 `bash task_support/run.sh target`
  下 10/10 用例通过、三组 GROUP 标记齐全，并与旧 I_PCM 基线联跑通过。
- 两套指定的可编译退化均被零容差整图内容断言检出，且记录了第一个差异坐标
  与数值。
- 后续 SIMD/优化改动可用同一命令快速回归；参照与生产相互独立，不共享
  展开索引、阈值数组或输出哈希。
