# Sustain Loop Crossfade（延音循环重叠淡化）

采样乐器的延音段首尾不一定接得平。DUMB 提供一个**可选**的延音循环交叉淡化，
直接挂在 IT 声部（`IT_PLAYING`）和现有重采样路径上，把循环接缝处的突变换成一段
线性重叠淡化。

## 调用方式

```c
int dumb_it_set_sustain_crossfade(DUMB_IT_SIGRENDERER *sigrenderer,
                                  int source_frames);
```

- `source_frames`：期望的淡化宽度，单位是**源帧**（不是输出帧）。`0` 为默认值，
  表示关闭，行为与旧版完全一致。
- 返回 `0` 表示接受，`-1` 表示拒绝。
- 只能在渲染器刚创建、**尚未生成任何声音**时调用。下列情况返回 `-1` 并保留
  原状态：
  - `sigrenderer` 为 `NULL`；
  - `source_frames` 为负值；
  - 已经通过 `duh_sigrenderer_generate_samples()`（或 `duh_render*()`）生成过声音。

典型用法：

```c
DUH_SIGRENDERER *s = duh_start_sigrenderer(duh, 0, 2, 0);
DUMB_IT_SIGRENDERER *it = duh_get_it_sigrenderer(s);
dumb_it_set_resampling_quality(it, DUMB_RQ_LINEAR);
dumb_it_set_sustain_crossfade(it, 256); /* 必须在第一次生成之前 */
/* 之后照常 duh_sigrenderer_generate_samples(...) */
```

## 生效范围

只有同时满足下列条件的采样/声部会走新路径，其余一律保持旧播放行为：

- 采样带**正向** sustain loop（`IT_SAMPLE_SUS_LOOP`，无 ping-pong 标志）；
- 采样**没有**普通 loop（`IT_SAMPLE_LOOP`）；
- 非反向播放；
- 重采样质量为 `DUMB_RQ_ALIASING`(0)、`DUMB_RQ_LINEAR`(2)、`DUMB_RQ_CUBIC`(4)。

下列情况继续原行为（设置被忽略，不报错）：

- ping-pong sustain loop，或同时带普通 loop 的采样；
- `DUMB_RQ_BLEP`(1)、`DUMB_RQ_BLAM`(3)、`DUMB_RQ_FIR`(5) 等其余质量。

支持 8 位/16 位、单声道/双声道源采样，以及单声道/立体声输出。

每个声部实际宽度 `C = min(source_frames, (E - S) / 2)`。若算出来 `C == 0`
（例如循环太短），该声部回退到旧路径。

## 虚拟源序列与淡化公式

把 sustain loop 记作半开区间 `[S, E)`。

- 从原始采样正常起音；
- 读到 `E - C` 后，接下来的 `C` 个源帧把循环**尾段**与循环**头段** `[S, S+C)`
  混合。第 `j` 帧（`j = 0 .. C-1`）为：

  ```
  frame(j) = tail * (1 - j/C) + head * (j/C)
  tail = source[E - C + j]
  head = source[S + j]
  ```

- 混合结束后接到 `S + C`，稳态重复周期为 `E - S - C`。

混合在送入内插器**之前**于虚拟源序列上完成，并保持完整浮点精度——中间值不会
先截回 8/16 位，因此保留了原插值的增益与相位。非整数播放步长时，先按这条虚拟
源序列求出插值所需的整数邻点，再走所选插值（aliasing/linear/cubic），而不是在
两个已重采样的输出之间淡化。

多声道采样的两个声道共用同一个源位置（同一淡化权重）。位置可以一次越过多圈，
分数位置（`subpos`）始终保留；因此调用方每次取 1 帧还是取大块，听到的有效 PCM
相同（在关闭引擎按块做的消爆音/音量斜坡时为逐位一致）。

## 松键（key off）行为

松键需要与当前重叠平滑衔接，判断依据是声部当前的**源位置**，插值预读不会提前
改变这个判断：

- **尚未进入淡化段**就松键：取消之后所有循环，沿当前物理位置一直播到原采样
  末尾；
- **正在淡化段中**松键：先完成本轮混合，再从当时到达的 `S + C` 起播到原采样
  末尾，不再开始下一轮；
- 重复松键没有额外影响。

音量包络仍按原 tracker 时钟释放，不会因为等待淡化完成而延迟。

## 共享采样与声部独立性

同一份 sample 常被多个音符共用。本特性**不预先改写 sample PCM**，也不重播整曲
做输出淡化：所有淡化状态（`DUMB_XFADE`）都挂在各自声部的重采样器上，按声部
分配与释放。因此：

- NNA 留下的旧声部继续自己的重叠；
- 新音符与重触发（retrigger）独立起音，互不改写循环状态；
- 原有的声像、滤波、消爆音处理仍然只执行一次。
