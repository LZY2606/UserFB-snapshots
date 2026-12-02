# 条带重建系数/DC 内容回归 — 交付与突变验证报告

本目录保存本次任务的全部原始日志、突变补丁、隔离副本与辅助运行器。
被测代码为仓库根目录的 libtheora（Theora 解码器），新增回归文件为
`tests/residual_reference.c`，通过 `bash task_support/run.sh target` 运行。

## 1. 交付内容与最终结果

| 内容 | 路径 | 说明 |
|---|---|---|
| 新增回归（13 个 case，5 组注册） | `tests/residual_reference.c` | 使用 `task_support/check.h` 的 `TASK_CHECK`；定义 `task_cases[]`/`task_case_count`；**不定义 main** |
| 观察点注册表（内部） | `lib/residueobs.h`、`lib/residueobs.c` | 仅测试构建使用；不在 `include/theora/` 公开接口中 |
| 构建脚本接入 | `repro/build.sh` | 源列表加入 `residueobs`（唯一脚本改动） |
| 生产代码观察点 | `lib/decode.c`、`lib/state.c` | 只记录观察值，不改任何解码状态/结果/公开接口 |
| 最小 config.h | `config.h`（仓库原本由 configure 生成、被 .gitignore） | 让既有 `tests/tests.h` 的 `#include "config.h"` 在直接构建下可用；库本身仍不依赖它 |
| 官方运行日志（绿） | `run_target_pristine.log` | `bash task_support/run.sh target` 退出 0；`TARGET_COMPLETE cases=13`，末尾基线 `THEORA_BASELINE_OK granulepos=6 comment=1 stream=4` |
| 全 case 对照日志（绿） | `run_all_pristine.log` | 证据运行器 `task_evidence/bin/run_all_cases` 直接跑全部 13 case：`failed=0` |

五组与检查计数（来自 `run_target_pristine.log`，计数为驱动统计的 TASK_CHECK 次数；
重量级逐值比对在验证函数内累计 mismatch 后由 `TASK_CHECK(bad==0)` 收口并打印明细）：

```
CASE dc_neighbors dc_weight_rules          checks=10
CASE dc_neighbors dc_uncoded_empty_strip checks=9
CASE dc_neighbors dc_plane_ref_reset     checks=13
GROUP dc_neighbors cases=3 checks=32 COMPLETE
CASE stripe_state stripe_mcu_schedule      checks=393
CASE stripe_state stripe_history_checkpoints checks=4
GROUP stripe_state cases=2 checks=397 COMPLETE
CASE token_runs token_eob_spans            checks=16
CASE token_runs token_zigzag_sparse        checks=382
GROUP token_runs cases=2 checks=398 COMPLETE
CASE coefficients coefficient_multiqi_exact checks=149
CASE coefficients coefficient_dconly_pixels checks=70
GROUP coefficients cases=2 checks=219 COMPLETE
CASE packet_pipeline pipeline_420           checks=8
CASE packet_pipeline pipeline_444           checks=8
CASE packet_pipeline pipeline_encoder_frames checks=19
CASE packet_pipeline pipeline_hand_inter    checks=6
GROUP packet_pipeline cases=4 checks=41 COMPLETE
TARGET_COMPLETE cases=13
```

运行器要求每组至少 1 个实际 case、每个 case 至少 1 次断言、注册总数与运行总数一致；
本套件无空注册、无跳过、无提前结束（驱动在任一 case 失败时返回 4，成功路径打印
`TARGET_COMPLETE` 并被 `task_support/run.sh` 的 grep 校验）。

既有初始化/comment/granulepos 检查原样保留并在同一次 `run.sh target` 末尾由
`bash repro/baseline.sh` 重新跑通（日志 28–50 行）。

### 沙箱备注（不影响交付物）

本代理的 Seatbelt 沙箱中 `/usr/bin/mktemp` 无法在系统 `/var/folders/.../T`
目录 `mkstemp`（`Operation not permitted`），而 `task_support/run.sh` 用裸
`mktemp` 捕获目标输出。为在本机取得完整官方脚本日志，使用了仓库内的 mktemp
shim（`.task-build/bin/mktemp`，仅把临时日志重定向到工作区，**未修改
`task_support/run.sh` 或 `check.h`**）：

```
PATH="$PWD/.task-build/bin:$PATH" bash task_support/run.sh target
# => RUN_SH_EXIT=0，日志即 run_target_pristine.log
```

`run.sh` 的编译行本身已成功产出官方二进制 `.task-build/target`，直接运行同样得到
`TARGET_COMPLETE cases=13`。在 mktemp 可用的常规评分环境中，直接执行题目指定的
`bash task_support/run.sh target` 即可。

## 2. 测试覆盖与题目要求的对应

### DC 预测（dc_neighbors 组，白盒直调真实 `oc_dec_dc_unpredict_mcu_plane_c` + 整包端到端）

- 参照从**自然 fragment 网格、coded 标记、参考身份、原始差分**独立计算：
  `tests/residual_reference.c` 中 `RCell`/`RHist`/`rr_dc_predict`/`rr_dc_run_chunk`。
- 权重模型自己组：按四邻域可用性 mask（L/UL/U/UR，位序与生产几何一致但代码是
  通用表驱动 `RR_DCW[16]`，权重/除数/128 回退行取自规范
  `doc/spec/spec.tex` 的 Table dc-weights），**没有调用生产预测器算期望，也没有
  照抄它的 switch**。
- 每个平面、每种参考身份（GOLD=0/PREV=1/SELF=2/NONE=3）各自保留最后预测值
  （`RHist.last[4]`；生产侧为 `oc_dec_pipeline_state.pred_last[3][4]`）。
- 显式钉住：负数奇数除法的 C 向零截断（`(-3+0)/2 == -1`，区别于 floor 的 -2）；
  mask15 的 128 回退次序 p2(U)→p0(L)→p1(UL) 三个分支；无同参考邻居时的
  `last[ref]` 历史回退（mask=0）。
- 构造了带未编码 fragment（整行 + 散点）、相邻参考不同（0/1/2 循环）、非方形
  连续网格（11×7、8×8、6×6 与 5×5 双平面）。
- 同一帧拆成多个合法 MCU 行调用（2 行/块、空条带 [4,5)、续接 [5,8)），每次调用后
  逐块 `frags[i].dc` 与 `pipe.pred_last` 同独立模型相等（case 1/2，失败会打印
  `whitebox_dc ... got/expected`）。
- 新帧重置（case 3 用 `memset(pipe.pred_last)` 模拟 `oc_dec_pipeline_init`）、
  平面之间不串历史（pli=0/1 独立行）、参考之间不串、空条带不抹已有历史
  （调用前后快照比较）。
- 端到端侧由 `stripe_history_checkpoints`（444 64×96，3 个 MCU/平面）和
  `pipeline_hand_inter`（444 64×64，混合 INTRA/INTER_NOMV 两种参考，
  观察到 self=48 / prev=144 条 DC 记录）按生产真实 MCU 行区间逐块、逐 MCU
  快照比对。

### 系数主序令牌与游程（token_runs 组 + coefficients 组）

- 参照把每块**自然坐标 64 系数矩阵**当作原始事实（`RRScene.ac[3][RR_MAXF][64]`，
  自然序），自己写规范 zigzag 表 `RR_FZIG/RR_IZIG` 和逐系数事件规划器
  `rr_plan_block_ac`（值令牌 ±1/±2 用公开令牌 9–12；零游程用 SHORT_ZRL(7)/ZRL(8)，
  extra = r-1；块尾 EOB1(0)；跨块长 EOB 用令牌 6 + 12 位计数）。
- 写码只用公开的 `TH_VP31_HUFF_CODES[80][32]`（`rr_tok`），**未使用**生产内部
  重排令牌表 `OC_DCT_TOKEN_MAP`、`OC_DCT_CODE_WORD`、`ti0`、`eob_runs` 来计算
  期望；`ti/eob_runs` 仅用于消费连续性的结构性断言。
- 事件按真实 coded order（自实现 Hilbert/超块遍历 `rr_geom_init`，与
  `oc_dec_mark_all_intra`/`oc_dec_coded_flags_unpack` 的遍历同构）关联回自然
  fragment 身份；比对按全局 fragi 索引观察记录。
- 覆盖题目点名的场景：
  - EOB 游程横跨**块**（`token_eob_spans`：28 个 z=1 值块 + 68 块 EOB 长游程）；
  - 横跨 **MCU 边界**（游程从 coded 位置 28 起，落在 444 64×96 的第 0 个
    MCU 块 0–31 内，连续穿过 32、64 两个调度边界，依赖 `pipe.eob_runs` 跨 MCU
    续接）；
  - 横跨**平面交界**（同 case 第二段流：Y 平面 z=1 的 EOB6 计数 14 = 6 个 Y 尾块
    + 8 个带入 Cb 头部的 carry；Cb 前 8 个 coded 块被 carry 覆盖、观察为
    `last_zzi<2` 的 DC-only 块，日志 `b2==0` 断言通过）；
  - **零游程之后的非零 AC**（规划器在零段后放置值令牌；探针阶段已用真实解码器
    验证 ext7 eb=1 的落点：z=1 两零后 ONE 准确落到自然 ci=16、scale=52）；
  - **负系数**（-1/-2 令牌与矩阵）；
  - **同一工作区连续重建**（`token_zigzag_sparse` 在 444 64×64 的 64 块/平面上
    布置跨全部 4 个 Huffman 组（z=1/3/5/6/14/15/27/28）的稀疏、互异模式，
    含 k<4 块的 62 零长游程；逐块精确比较可暴露 `dct_coeffs` 工作区残留/
    令牌重复或遗失）。
- 恢复系数比较：`rr_verify_coefficients` 对每个 authored 非零自然系数，按该块
  实际 `qii` 选择反量化表，计算 `q * dequant[qis[qii]][pli][qti][zig]`，与观察点
  记录的**变换前自然坐标系数**逐值相等；同时检查无额外非零系数。稀疏 AC 不要求
  自写 IDCT（按题目许可只比变换前系数）。

### 接到 `th_decode_packetin` 的合法短码流与流水线（packet_pipeline 组）

- 所有定向场景都是自写的合法 Theora 视频包：头三件套由编码器
  `th_encode_flushheader` 生成（含默认 VP3.1 Huffman 表与量化参数），测试用
  `th_decode_headerin`+`th_decode_alloc` 建立真实解码器；定向视频包（关键帧/
  手工 INTER 的 coded-flags RLE、scheme-7 模式、MV 选择位、多 QI RLE、系数栈）
  由测试自带写入器构造，期望全部来自 authored 矩阵/独立模型，**没有从生产解码
  输出反推期望**。
- 格式覆盖：**4:2:0**（64×192、64×96、64×64、96×144）与 **4:4:4**（64×96、
  64×64）；**两次以上 MCU 调度**由 stripe 回调计数与观察点 MCU 区间双重确认
  （420 64×192：Y 3 个 8 行 stripe、色度各 3 个 4 行；444 64×96：每平面 3 个
  4 行 stripe；编码器 96×144 流 4 帧 ×3=12 次回调）。
- **关键帧**（全部定向流）与**真实帧间参考**：`pipeline_encoder_frames` 用编码器
  生成 4 帧 4:2:0 真实流并经公开入口解码（sum 与 `repro/stream_smoke.c` 完全一致：
  1284872/1380761/1479412/1574100）；`pipeline_hand_inter` 先解码编码器关键帧
  作为 PREV 参考，再喂自写 INTER 包（16 个 MB 中 4 个 INTRA/SELF、12 个
  INTER_NOMV/PREV，零 MV）。
- 反量化区分：DC 始终用首 QI `qis[0]` 的 `[pli][qti][0]`（case 8 对全部 192+48+48
  块断言 `b->dcq == dequant[qis[0]][p][0][0]`）；AC 用 `frag.qii → qis[qii]`。
  `coefficient_multiqi_exact` 真实使用 nqis=3、qis={12,34,56}，两套 RLE 通道
  （首遍 0/非0、次遍 1/2）按全局 coded 列表长游程写入，并断言三个 QI 的 AC
  尺度互不相同、每块 AC 乘积按其 qii 表精确匹配。
- DC-only 块逐像素精确：`rr_verify_dconly_pixels` 用手算整数缩放
  `p=(D*dcq+15)>>5`（与 `oc_state_frag_recon_c` 的 DC-only 特判同式，但是测试
  自己的算术），帧内 `clamp255(p+128)`；帧间 `clamp255(p+src)` 或 inter2 的
  `(src0+src1)>>1`，与观察点在**滤波前**捕获的 8×8 像素逐字节比较。
  绿测覆盖：case9（420 64×64，96 块，0 mismatch；首块手算 D=1/dcq=76/p=2/
  pixel=130）、case11（444 64×96，288 块）、case13（444 64×64 手工 INTER，
  192 块，含 intra 与 inter/inter2 两种路径，0 mismatch）。
- 滤波/后处理不掩盖系数错误：系数断言取自变换前观察点；测试默认 pp_level=0，
  且 in-loop 滤波发生在像素观察点之后，不影响系数比对。
- 亮度与两路色度、不同参考、连续块之间无残留：三个平面分别验证；稀疏模式按块
  互异；case13 同时检查 SELF/PREV 两类记录均出现。

## 3. 独立模型与生产实现在组织方式上的不同（简述）

- **生产实现是"位流组织驱动"的流水线**：令牌按"系数主序"存放——`oc_dec_residual_tokens_unpack`
  先按 zzi=0（DC）与 zzi=1..63（AC，分 5 个 Huffman 组、表索引 +16/+32/+48/+64）
  把整个包的 Huffman 令牌解析进扁平 `dct_tokens`，并用 `ti0[3][64]`、
  `eob_runs[3][64]`、`ntoks_left[3][64]` 做跨块/跨平面/跨系数栈的记账；随后
  `th_decode_packetin` 的 stripe 循环按 MCU（4:2:0 亮度 8 个 fragment 行、色度
  4 行；4:4:4 各 4 行）调用 `oc_dec_dc_unpredict_mcu_plane_c`（自然栅格序做
  DC 反预测，`pred_last[3][4]` 挂在每帧 `oc_dec_pipeline_state`，帧首清零、MCU
  间续接）与 `oc_dec_frags_recon_mcu_plane`（按 coded 列表分块、逐 zzi 回放令牌、
  消费 EOB 游程、反量化、IDCT、重建）。其 DC 预测是 16 路 mask 的优化 switch，
  令牌内部还有重排/折叠（`OC_DCT_TOKEN_MAP`、`OC_DCT_CODE_WORD`），与性能
  数据结构紧耦合。
- **独立参照是"自然事实驱动"的反向闭环**：测试先拥有每块自然坐标矩阵这一原始
  事实，自己实现规范 zigzag、逐系数事件规划与合法包写入（写码只用公开
  `TH_VP31_HUFF_CODES`），DC 参照是通用 mask→权重表→带符号除法→回退的因果
  模拟器并按相同 MCU 行调度推进；期望全部来自 authored 数据与该模型。生产代码
  只作为被观测对象（内部状态 + 观察钩子）提供实际值，测试做逐值裁决。两者组织
  方向相反：生产是"令牌栈→逐 MCU 消费→像素"，参照是"自然矩阵→独立事件/预测
  →合法位流→穿过公开入口→与生产观察比对"。此外测试还白盒直调真实 DC MCU 函数
  喂合成网格，使 DC 历史这一调度焦点不必依赖整包即可被精确锁定。

## 4. 突变验证（隔离副本 + 两种可编译退化）

副本由 rsync 从工作区复制（排除 `.task-build`、`.git`、`task_evidence/copies`）：

- `task_evidence/copies/mutA_predlast/`（突变 A）
- `task_evidence/copies/mutB_eobruns/`（突变 B）

每个副本都：(1) 先跑**原测试** `bash repro/baseline.sh`（日志
`mutation_*/baseline_mut*.log`）；(2) 再跑**同一套新增测试**
`PATH="$PWD/.task-build/bin:$PATH" bash task_evidence/copies/<copy>/task_support/run.sh target`
（日志 `mutation_*/target_mut*.log`，驱动退出码 4 = 有 case 断言失败）；
(3) 用证据运行器 `task_evidence/bin/run_all_cases.c`（链接各副本归档，跑全部
13 case，不受分级驱动"首败即停"影响）取得完整失败面
（`mutation_*/allcases_mut*.log`）；(4) 同样的全量运行器链接未突变主仓归档作
对照（`run_all_pristine.log`：13/13 rc=0）。

### 突变 A：每次 MCU 调用清空 pred_last

- 位置/补丁：`task_evidence/mutation_A_predlast/mutation_A.diff`，
  `lib/decode.c` `oc_dec_dc_unpredict_mcu_plane_c` 中
  `pred_last=_pipe->pred_last[_pli];` 之后插入
  `memset(pred_last,0,sizeof(int)*4);`（每平面每次 MCU 调用都清掉该平面四种
  参考身份的 DC 历史）。补丁可编译。
- 原测试：`baseline_mutA.log` 末尾 `THEORA_BASELINE_OK ...`，退出 0，且四路
  stream sum 与绿测**完全相同**（1284872/1380761/1479412/1574100）——既有
  粗粒度测试不检出该退化。
- 新增测试（官方驱动）：`target_mutA.log` 仅 3 行，首个拒绝为
  `FAIL tests/residual_reference.c:980 bad==0`，伴随具体 DC 断言明细：
  `MISMATCH whitebox_dc frag=22 got=4 expected=0`、
  `MISMATCH whitebox_dc frag=34 got=7 expected=3`
  （`dc_weight_rules` 的分块 MCU 逐块比对）。
- 全量运行：3 个 case rc=1 —— `dc_weight_rules`、`dc_uncoded_empty_strip`、
  `packet_pipeline/pipeline_hand_inter`。`allcases_mutA.log` 中可见
  `MISMATCH dc_after frag=165 got=-3 expected=-1`、
  `MISMATCH dc_pred frag=165 got=-2 expected=0`、
  `MISMATCH pred_last p=2 mcu=4-8 ref=2 got=0 exp=1`（第二个 MCU 调用清空
  跨 stripe 历史）以及随之而来的 `PIXEL MISMATCH p=0 frag=32 ... got=126 exp=130`。
- 判定：由**具体 DC/历史/像素断言**拒绝；编译通过、进程以断言失败码退出，
  无编译失败、崩溃或超时。

### 突变 B：重建时不递减已有 EOB 游程

- 位置/补丁：`task_evidence/mutation_B_eobruns/mutation_B.diff`，
  `lib/decode.c` `oc_dec_frags_recon_mcu_plane` 的
  `if(eob_runs[zzi]){ eob_runs[zzi]--; break; }` 删除递减语句（保留 break）。
  补丁可编译。
- 原测试：`baseline_mutB.log` 末尾仍 `THEORA_BASELINE_OK ...`、退出 0，但
  stream sum 已漂移（1282768/1376350/1473781/1567043，对比绿测
  1284872/1380761/1479412/1574100）——旧测试只查返回码、帧数与首尾和不同，
  不检出内容错误。
- 新增测试（官方驱动）：`target_mutB.log` 显示 dc_neighbors 三组全部
  COMPLETE（符合突变只影响 AC 重建），随后 `stripe_state/stripe_mcu_schedule`
  被具体游程状态断言拒绝：
  `FAIL tests/residual_reference.c:1187 e.dec->pipe.eob_runs[pl][z]==0`
  （帧末 EOB 计数器未排空），驱动退出 4。
- 全量运行：3 个 case rc=1 —— `stripe_mcu_schedule`、`token_eob_spans`、
  `token_zigzag_sparse`。`allcases_mutB.log` 中是成片的系数丢失明细，例如
  `MISMATCH AC p=1 frag=114 ci=1 z=1 q=1 qii=0 qi=30 scale=64 got=0 exp=64`
  （EOB 游程不递减后，后续块在同一 z 栈直接 break、不再消费令牌，预期的
  z=1 系数变 0）；跨平面 EOB 流第二段以
  `FAIL .../tests/residual_reference.c:1304 b2==0` 收口。
- 判定：由**具体游程状态与系数断言**拒绝；编译通过、无崩溃/超时。

### 突变实验结论

两种题目指定的退化都能被本套新增回归以具体断言拒绝，且拒绝发生在测试断言层
（退出码 4/1、日志含文件名行号与 got/expected），不是编译失败、崩溃或超时；
未突变主仓的全量对照为 13/13 通过。这说明该回归对"DC 历史按参考身份的因果
保持"与"系数主序令牌在逐 MCU 重建中的续消费/EOB 游程递减"两类目标缺陷具有
检出能力，可作为 Theora 条带重建调度调整前的独立 C 内容回归基线。

## 5. 证据文件清单

```
task_evidence/
├── REPORT.md                         本报告
├── run_target_pristine.log           官方 run.sh target 绿测完整日志（含基线）
├── run_all_pristine.log              证据运行器 pristine 13/13 对照
├── bin/
│   ├── run_all_cases.c              全 case 证据运行器源码（非交付物）
│   ├── run_all_pristine             链接主仓归档的对照二进制
│   ├── run_all_mutA / run_all_mutB   链接两突变副本归档的二进制
├── mutation_A_predlast/
│   ├── mutation_A.diff               突变 A 补丁（相对主仓 lib/decode.c）
│   ├── baseline_mutA.log             副本原基线结果（EXIT=0，旧测试通过）
│   ├── target_mutA.log              副本上新套件官方驱动结果（EXIT=4，DC 断言拒绝）
│   └── allcases_mutA.log            全 13 case 失败面（3 case rc=1 + 明细）
├── mutation_B_eobruns/
│   ├── mutation_B.diff               突变 B 补丁
│   ├── baseline_mutB.log            副本原基线结果（EXIT=0，sum 已漂移）
│   ├── target_mutB.log             新套件官方驱动结果（EXIT=4，EOB 游程断言拒绝）
│   └── allcases_mutB.log           全 13 case 失败面（3 case rc=1 + 系数明细）
└── copies/
    ├── mutA_predlast/                突变 A 隔离副本（含可编译补丁与各自 .task-build）
    └── mutB_eobruns/                突变 B 隔离副本
```

复现实验命令（在仓库根目录）：

```bash
# 绿测（常规环境直接用；本沙箱需加 mktemp shim 的 PATH）
bash task_support/run.sh target
# 突变副本原测试
bash task_evidence/copies/mutA_predlast/repro/baseline.sh
bash task_evidence/copies/mutB_eobruns/repro/baseline.sh
# 突变副本新套件（mktemp shim 仅为本沙箱）
PATH="$PWD/.task-build/bin:$PATH" \
  bash task_evidence/copies/mutA_predlast/task_support/run.sh target
PATH="$PWD/.task-build/bin:$PATH" \
  bash task_evidence/copies/mutB_eobruns/task_support/run.sh target
```
