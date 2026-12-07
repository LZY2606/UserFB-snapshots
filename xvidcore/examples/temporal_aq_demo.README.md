# temporal_aq_demo — XVID_GLOBAL_TEMPORAL_AQ 示例

`temporal_aq_demo.c` 演示如何使用 Xvid 新增的**全局时域自适应量化**
（`XVID_GLOBAL_TEMPORAL_AQ`，定义于 `src/xvid.h`，默认不启用）。
程序自行生成一段含移动纹理、静止高频纹理和遮挡式变化的 96×96
8-bit YUV420 序列（16 帧），按“三帧有界窗口”协议编码，把 MPEG-4
码流写入命令行给定的路径，并打印每一输出根画面的输入/输出数量与诊断。

## 构建与运行

任务 harness 的构建方式（`task_support/build.sh target` 已包含此示例）：

```sh
cc -std=c99 -O2 -Ixvidcore/src \
   xvidcore/examples/temporal_aq_demo.c \
   .task-build/codec/libxvidcore.a -lm -lpthread \
   -o .task-build/demo
.task-build/demo .task-build/temporal-demo.m4v
```

直接运行：

```sh
./temporal_aq_demo out.m4v
```

成功时最后一行打印 `TEMPORAL_AQ_DEMO_COMPLETE`，并生成非空的 `out.m4v`。

## 启用条件（非法组合直接返回参数错误，不会静默降级）

在 `xvid_enc_create_t.global` 中置 `XVID_GLOBAL_TEMPORAL_AQ (1<<6)`，
并且只支持：

- 宽高均为 16 的倍数且至少 32；8-bit YUV420、`XVID_CSP_PLANAR` 输入；
- 单线程（`num_threads <= 1`）、单 slice（`num_slices <= 1`）、
  `max_bframes = 0`、无插件（`num_plugins = 0`）、无 zone；
- H.263 量化（不带 `XVID_VOL_MPEGQUANT`）、半像素 P 预测
  （不支持 quarterpel、GMC、interlacing、`XVID_VOP_INTER4V` 与
  四分之一像素细化，也不使用旧的亮度掩蔽插件）；
- 每个非空输入的 `quant` 是 3..29 的基值；`type` 只接受
  `XVID_TYPE_IVOP / XVID_TYPE_PVOP`，且第一张输入必须是 IVOP；
  `XVID_VOP_TRELLISQUANT` 等开关照常可用。

关闭该标志时，编码器走原有路径，接口行为与码流字节保持不变；
此时 `xvid_temporal_aq_get()` 也返回空的初始诊断状态。

## 两帧等待与三帧窗口

开启后，模块会**复制输入像素和这张的参数**，维护一个最多 3 张画面的
有界窗口（窗口内画面从老到新记为 0..h-1，h ≤ 3，窗口最老的一张称为
**根画面 root**）。调度时序（以 6 帧为例）：

| 调用 | 送入 | 窗口内容 | 返回 | 实际编码的根 |
|------|------|----------|------|--------------|
| encode #0 | f0 (I) | [f0] | **0**（等待） | — |
| encode #1 | f1 (P) | [f0,f1] | **0**（等待） | — |
| encode #2 | f2 (P) | [f0,f1,f2] 收满 | >0 码流 | **f0**（IVOP，诊断 frame_index=0） |
| encode #3 | f3 (P) | [f1,f2,f3] | >0 | **f1**（frame_index=1） |
| … | … | 滑动 | >0 | f2、f3 |
| csp=NULL flush #1 | 不再收图 | [f4,f5] | >0 | f4（短尾 h=2） |
| csp=NULL flush #2 | 不再收图 | [f5] | >0 | f5（短尾 h=1） |
| csp=NULL flush #3 | — | 空 | **XVID_ERR_END (-5)** | — |

即：**前两次带图调用返回 0；每次收满三张只编码最老的一张**；
`input.csp = XVID_CSP_NULL` 的调用只排空剩余窗口、不再收图，
窗口排空后按原库约定返回 `XVID_ERR_END`。输出码流写入**当前调用**
提供的 `xvid_enc_frame_t.bitstream` 地址，`xvid_enc_stats_t` 与
`xvid_temporal_aq_get()` 的诊断都属于实际输出的那张老画面。
由于像素在入队时已被复制，调用方在返回后立即释放或复用输入缓冲
（示例每次调用后 `memset` 输入）不会造成身份串扰。

## 前瞻运动、传输与反馈关系

前瞻分析**不试编码任何画面，也不试 QP 候选**；每张画面最终只编码一次，
模式搜索/量化/重建全部走现有生产链。

1. 对相邻两张原图的每个 16×16 亮度块，枚举水平/垂直半像素单位均在
   [-8,8] 的 17×17 个向量，用全部 256 个样本的 SAD 选向量；采样使用
   未取整双线性，画面外每个 tap 分别夹到边缘；同分时按
   （SAD、向量平方长度、dy、dx）排序。
2. 由运动场建立稀疏传输 T：目标块 j 的 256 个像素各自把双线性权重
   分给对应参考像素所属的宏块 i，再除以 256，故 T 的每一行和为 1
   （负半像素与跨宏块的权重不会只投给块中心）。
3. 最新一层 u 恒为 1，沿 T 反向递推
   `u[t-1,i] = 1 + Σ_j T[t,j,i]·rho[t,j]·u[t,j]`，其中
   `rho = max(0, 1 - P/(I+1))`，I 是块相对自身精确均值的 SAD，
   P 是最优预测 SAD；目标画面为 IVOP 时 rho 全为 0。
4. **反馈**：根为 IVOP 或还没有已完成的前帧时 `g[i]=1`。否则沿根到
   上一张原图的同规则运动场，采样“上一张真实源图 vs 该帧编码器重建”
   的逐像素亮度平方误差 e（e 只在前一帧编码完成后更新；排队中的新 I
   画面不会提前清除老前缀反馈，窗口滑动/flush 也不会重复累积）：

   ```
   g[i] = 1 + min(4, mean(W(e)) / (q_prev*q_prev + 1))
   ```

   `q_prev` 是上一张输入的基值。递推到根层时把基值 1 换成 `g[i]`，
   于是根重要性 `u[0]` 同时包含“未来画面反复引用”的传播质量和
   “上一张真实编码误差”的反馈质量。
5. 由根 u 计算 `mean_u` 与连续目标
   `a[i] = clamp(q_base·sqrt(mean_u/u[i]), 2, 31)`，
   再在光栅顺序上用后缀动态规划求全局最优整数 QP 序列 q（q∈[2,31]，
   相邻差绝对值 ≤ 2，同成本取字典序最小）——不逐块四舍五入后局部修差，
   也不枚举序列组合。该序列通过生产链的首 QP 与 dquant 表注入；
   零残差宏块允许按现有合法语法延后量化变化，后续非零块的实际 QP
   与计划一致（契约测试用 `xvid_decore` 的 qscale 与编码器只读观察点
   双向核对）。

## 诊断查询

```c
xvid_temporal_aq_stats_t st;
double importance[MB_COUNT];
unsigned char qp[MB_COUNT];
xvid_temporal_aq_get(handle, &st, importance, qp, MB_COUNT);
```

`xvid_temporal_aq_stats_t` 字段：`accepted/encoded/analyses`
（uint64）、`pending/mb_count`（int）、`frame_index`（int64，首次输出
前为 -1）、`feedback_mass = Σ(g-1)`、`propagated_mass = Σ(u-g)`、
`projection_cost`（最小目标值）。查询只读、不推进状态；
`analyses` 统计实际完成的 16×16 块匹配数。

契约测试见 `xvidcore/tests/temporal_aq_contract.c`
（transport / projection / pipeline 三组，由 `task_support/driver.c`
驱动），固定调用方见 `task_support/fixed_consumer.c`。
