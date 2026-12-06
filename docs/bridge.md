# AC-3 缺口桥接（gap bridge）设计说明

本文说明 liba52 新增的缺口补帧能力：当音轨剪辑出现 1～2 个完整 AC-3 帧的缺口时，
利用缺口前最后一个已解完块与缺口后第一个完整好帧的**源声道频谱**做线性桥接，
合成 `missing*6` 个补块，再按播放顺序播出未来好帧的 6 个真实块。
不重复最后一块 PCM，也不把缺口清零。

公开入口只有两个，声明在 `include/a52.h`：

```c
int a52_bridge_frame(a52_state_t *s, const uint8_t *next, size_t length,
                     unsigned missing, int *flags, sample_t *level, sample_t bias);
int a52_bridge_block(a52_state_t *s);
```

旧的 `a52_init / a52_syncinfo / a52_frame / a52_block / a52_samples / a52_free`
调用方式与输出完全不变；普通无缺口路径的 PCM 与重构前逐样本一致
（已用初始提交的原始源码对两个 fixtures × 四种输出布局 × 全部 78 块做
float 位级比对，全部相同）。

## 1. 管线阶段拆分

`liba52/parse.c` 把原来的 `a52_block()` 拆成两个阶段，`a52_block()` 现在只是
带状态守卫和端点捕获的薄包装：

- `a52_block_parse(state, blksw[5])`：块语法解析、比特分配、反量化、
  coupling（耦合）、rematrix（仅 acmod=2）、以及原有 level/DRC 增益，
  结束时各源声道的 256 条系数停留在 `state->samples` 的约定平面上。
  这是“解量化、coupling、rematrix、原有 level 及 DRC 处理完成之后、
  任何降混和 IMDCT 之前”的源频谱。
- `a52_block_synthesize(state, blksw[5])`：按每声道 block-switch 类型调用
  `a52_imdct_512`（长块）/ `a52_imdct_256`（短块），沿实例的重叠
  delay 历史做 IMDCT/重叠相加，再调用 `a52_downmix()` 输出请求布局。

平面约定（与历史代码一致）：

- 输出带 `A52_LFE`（本次支持的全声道请求 `A52_3F2R|A52_LFE = 23`）时，
  `a52_samples(s)[0..255]` 是 LFE，随后 5 个 256 平面依次是
  L、C、R、SL、SR；对应 delay 平面为 LFE `samples+1536`、
  主声道 ch_i `samples+1792+256*i`。
- 输出不带 LFE（`A52_MONO=1`、`A52_STEREO=2`、`A52_DOLBY=10`）时，
  5 个主声道平面从 `samples+256*i` 开始，delay 为 `samples+1536+256*i`；
  LFE 按原解码器语义跳过（其系数在 parse 阶段以 level 0 读入暂存区）。

## 2. 前视等待（look-ahead staging）与两套入口的衔接

典型播放流程：

```
普通路径（缺口前）：
  a52_init
  for 每个已播帧:
      a52_frame(s, frame, &flags, &level, bias)
      for b in 0..5: a52_block(s)          # 第 6 块(parse 后、合成前)
                                               自动捕获左端点到 s->bridge_left
缺口（missing=1 或 2 帧，调用方没有这些压缩帧）
未来好帧到达：
  a52_bridge_frame(s, next, length, missing, &flags, &level, bias)
      # 全部校验通过后：
      #  - 复制 next 的 length 字节（含 16 字节尾部填充），调用返回后
      #    调用方可立即释放/覆盖 next；
      #  - 在私有 scratch 状态 fp 上调用 a52_frame + 6 次 a52_block_parse，
      #    把未来帧 6 个块的源频谱与各自 blksw 复制进桥接暂存；
      #    全程不调用 IMDCT/降混，不触碰 s 的 delay 与输出平面；
      #  - 预计算 K=missing*6 个补块谱；
      #  - 提交 s->bridge / phase=PLAY，回写 *flags、*level。
  for p in 0 .. (missing+1)*6 - 1:
      a52_bridge_block(s)                  # 每次产出一块，返回 0；
                                           # 结果在 a52_samples(s)
  a52_bridge_block(s)                      # 排空确认，返回 1，释放暂存
普通路径恢复：
  a52_frame(s, 下一帧, ...) + 6*a52_block(s)
  或再次 a52_bridge_frame(...) 补另一个缺口
```

关键衔接点：

1. **左端点由普通路径自动保存**：实例每解完一帧的第 6 个块（块索引 5），
   `a52_block()` 在 parse 完成、synthesize 覆盖系数平面之前，把 6 个源
   声道（5 主声道 + LFE）的 256 系数和该块每声道的 block-switch 类型
   复制进实例内的 `bridge_left[6][256]` / `bridge_left_blksw[6]`。
   LFE 类型恒记为长块（0），未用频点在 parse 阶段已清零。
   因此 `a52_bridge_frame` 要求实例至少完整解完过一帧
   （`frame_complete` 与 `bridge_left_ready`）。
2. **未来帧只解析、不合成**：`a52_bridge_frame` 用一次性的私有
   `a52_state_t` 完成未来帧的帧头解析（与 `a52_frame` 相同的
   DRC 默认策略、不更换任何回调）和 6 个块的频谱重建；解析完即释放
   scratch 状态，只保留自包含的频谱/类型暂存。不会提前跑未来帧 IMDCT、
   不会污染实例 delay、不会丢掉旧尾音，也不会在播出时再读调用者缓冲。
3. **排出时沿同一实例的重叠历史合成**：`a52_bridge_block` 把补块/未来块
   谱复制到 `s->samples` 的规范源平面，用 `s` 自己的 delay 平面调用
   生产 IMDCT，再用同一个 `a52_downmix()` 按本次确定的输出布局混音，
   最后把 bias 恰好加到每个导出 PCM 平面一次。
4. **未来 6 个真实块保留原始长短类型与增益**：排出序列的后 6 块使用
   暂存的 `fut[block][ch]`（已含未来帧本次 `level` 与每块 DRC 增益）
   和 `fut_blksw[block][ch]`（短块走 `a52_imdct_256`），不做任何
   重新归一化或重算增益。

状态机（`s->bridge_phase`）：

- `A52_BRIDGE_IDLE(0)`：无桥接。`a52_bridge_block` 返回 1（重复排空安全）。
- `A52_BRIDGE_PLAY(1)`：尚有块未产出。`a52_bridge_block` 产出一块并返回 0；
  此时 `a52_frame`、`a52_block`、`a52_bridge_frame` 一律返回非零，
  不推进、不替换正在排出的内容。
- `A52_BRIDGE_DONE(2)`：最后一块已产出（该次调用仍返回 0），等待终结调用。
  下一次 `a52_bridge_block` 释放暂存、回到 IDLE 并返回 1，
  且不改动 PCM/delay。之后即可普通解码或再补缺口。

## 3. 端点规则与插值内容契约

- 左端点 E_L：缺口前最后一个块，即缺口前最后完整帧的块 5，
  其频谱是旧帧形成时的增益（旧 level/DRC）。
- 右端点 E_R：未来好帧的**第一个块（块 0）**，其频谱按本次
  `a52_bridge_frame` 的 `level`/DRC 处理。前后帧允许 level 不同；
  补块直接在两条已带各自增益的谱之间插值，**补块不再叠加一次 DRC 或
  level**。
- 每条源声道独立保存自己的 block-switch 类型。桥接只在长块基底上
  插值：若某端点某声道是短块，则该端点在该声道的整路 256 系数视为零
  （`E = 0`），不把短块交错的两个 128 点变换直接当成长谱。
- LFE 按长块处理；未用频点保持零。
- 设 `K = missing*6`（missing∈{1,2}，故 K∈{6,12}）。第 j 个补块
  （j=1..K，实现中下标 p=j-1）的谱为

  ```
  S_j[ch][i] = (1 - j/(K+1)) * L_eff[ch][i]
             +      j/(K+1)   * R_eff[ch][i]
  ```

  其中 `L_eff = left_blksw[ch] ? 0 : E_L[ch]`，
  `R_eff = right_blksw[0][ch] ? 0 : E_R[ch]`。
  每个补块对全部 6 条源声道一律使用长块合成（`a52_imdct_512`）。
- 不做能量归一化、不取谱绝对值、不逐块重置相位。
- `bias` 不进入 IMDCT（传 0），只在最终混音后的导出 PCM 上加一次。

注意插值序列的最后一个补块权重是 `K/(K+1)`，并不等于右端点本身；
右端点 E_R 随后作为未来帧块 0 以其真实长短类型再播一次，形成
“补块渐近到未来首块 → 真实首块”的衔接。

## 4. 格式检查与失败语义

`a52_bridge_frame` 在修改实例或回写 `*flags/*level` 之前完成全部检查，
任一失败返回非零，且 `*flags`、`*level` 保持调用前的值：

1. `s/next/flags/level` 非空；实例不在桥接排出中；`missing` 为 1 或 2；
   实例已完整解完至少一帧。
2. `a52_syncinfo(next)` 成功，且 `length == 同步头给出的帧长`；
   采样率 48 kHz；编码布局为 `A52_3F2R`(acmod=7)。
3. 缺口前实例同样是 48 kHz 3F2R（`fscod==0 && halfrate==0 && acmod==7`），
   LFE 在场情况与未来帧一致。
4. AC-3 CRC 校验：CRC-16 多项式 0x8005、MSB 优先、初值 0；
   `crc1` 位于字节 2..3，对字节区间 `[2, length)` 做 CRC 的残差为 0
   （与 ffmpeg 等解码器和随附 fixtures 的 CRC 约定一致；
   `tools/gen_bridge_material.c` 用同一约定生成/修复 CRC）。
5. 本次 `*flags` 请求经 `a52_downmix_init()` 解析并补上 LFE 位后，
   必须等于缺口前实例实际使用的 `s->output`；即只支持
   全声道 `23`、`MONO(1)`、`STEREO(2)`、`DOLBY(10)` 四种输出，
   不处理中途切换输出布局。
6. 复制帧并在私有 scratch 状态上解析未来帧 6 块；若帧语法合法但解析
   失败（如指数越界、chbwcod 非法、delta 段越界等），同样返回非零。
   所有临时状态释放，`s` 不受影响，后续普通解码可继续
   （测试用“CRC 有效但语法被改坏”的帧验证了与不间断控制解码的
   PCM 逐样本一致）。

桥接期间（PLAY 与 DONE 两个相位）调用普通 `a52_frame/a52_block`
或再次 `a52_bridge_frame` 均返回非零。`a52_free(s)` 在任何相位都
可用，会释放暂存结构。

## 5. 测试与验证

```bash
bash task_support/run.sh target     # 构建参考 IMDCT、编译并运行
                                    # tests/bridge_contract.c（含 driver），
                                    # 随后运行 baseline 解码两个 fixtures
bash task_support/run.sh baseline   # 仅原始 baseline 解码
```

`tests/bridge_contract.c` 用 `task_support/check.h` 注册三组用例
（不定义 main，`task_support/driver.c` 提供 main），共 10 个用例、
1400+ 项检查：

- **spectral**（3 例，787 项检查）：fixtures 的端点材料属性
  （surround 全长长块；surround-mixed 块 5 在 ch1/ch4 为短块、
  块 0 在 ch0/ch3 为短块；正负系数与 LFE 非零频点）；missing=1/2
  下逐声道逐系数核对库内预计算补块谱与独立公式完全一致（worst=0）；
  未来帧 level=0.5 时右端点相对 level=1 控制解码按 0.5 缩放。
- **playout**（2 例，691 项检查）：2 fixtures × 4 布局 ×
  missing{1,2} × 未来 level{1,0.75} × bias{0,0.01} 共 64 个场景，
  每块用 `task_support/reference.h` 的原始长短 IMDCT（独立编译、
  符号改名的同算法副本）+ 测试自有持续 delay（从实例真实 delay 平面
  播种）+ 独立布局混音 + 一次性 bias 作参照，浮点 PCM 最大绝对误差
  **≤ 6e-8**（契约限 3e-5）；另一个深场景覆盖 missing=2、
  level=0.5、bias=0.01、首个恢复块以及未来帧之后两帧的普通解码。
- **lifecycle**（5 例，228 项检查）：覆盖 next 缓冲覆盖后排空、仅解完一帧即桥接
  且 bridge_frame 返回后立即 free next、排出中未排空重入
  （bridge_frame/frame/block/空参）、重复排空（返回 1 且
  `a52_samples` 内存不变）、错误调用后继续播放并与不间断控制解码
  逐块比对（maxdiff=0）、拒绝表（空指针、missing 越界、
  length/同步头不符、坏 sync、CRC 失败且 flags/level 不变、
  不支持/不一致布局、上一帧未完成、CRC 有效但解析失败）、
  排空后普通解码两帧再补第二个缺口。

另外已做的验证：

- 用初始提交的原始 liba52 源码构建 dumper，与重构后库对两个 fixtures ×
  四种布局 × 78 块的导出 PCM 做 `cmp`，**8 组全部逐字节相同**。
- 以 `-fsanitize=address,undefined` 构建并运行全部契约用例：
  无 AddressSanitizer 报告，新代码（bridge.c / bridge_contract.c）
  无任何 UBSan 报告；日志中的 UB 提示均为上游原有比特流/量化代码的
  历史模式。
- `tools/gen_bridge_material.c` 生成的 `bridge-crc-bad.ac3` 被
  ffmpeg `crccheck` 判为 CRC mismatch；`bridge-syntax-bad.ac3`
  CRC 通过但块解码失败；两个 window 文件可被 ffmpeg 正常解码。

测试专用只读观察点（仅在 `-DA52_BRIDGE_TEST` 下编译，
普通构建的 `include/a52.h` 与 baseline 不暴露）声明在
`liba52/a52_internal.h`：

```c
a52_bridge_test_obs_spectrum / _obs_blksw     # 最近一个普通块的源谱/类型
a52_bridge_test_left_spectrum / _left_blksw   # 左端点
a52_bridge_test_right_spectrum / _right_blksw # 未来帧块0（右端点）
a52_bridge_test_gen_spectrum(s,j,ch)          # 第 j 个预计算补块谱
a52_bridge_test_future_spectrum(s,block,ch) / _future_blksw
a52_bridge_test_delay(s,ch)                   # 桥接使用的实例 delay 平面
a52_bridge_test_phase / _left_ready
```

## 6. 素材生成程序

`tools/gen_bridge_material.c` 是纯 C 程序，只做文件/CRC 操作，
不链接 liba52、不调用外部解码器、不联网：

```bash
cc -std=gnu11 -O2 -Iinclude tools/gen_bridge_material.c \
   -o .task-build/gen_bridge_material
.task-build/gen_bridge_material [fixtures-dir] [output-dir]
# 默认 fixtures/ 与 .task-build/material
```

它从两个随附 fixtures 派生：前 10 帧的全长窗口、前 10 帧的混合块类型
窗口、CRC 损坏帧（F4 字节 100 翻转）、CRC 修复但语法损坏帧
（F4 字节 10 翻转后重算 crc1），以及 `manifest.txt`。
`task_support/run.sh target` 会自动编译并运行该工具。

## 7. 新增/修改文件

| 文件 | 说明 |
| --- | --- |
| `include/a52.h` | 新增 `a52_bridge_frame` / `a52_bridge_block` 声明；补 `<stddef.h>`/`<stdint.h>` |
| `liba52/parse.c` | `a52_block` 拆为 `a52_block_parse` / `a52_block_synthesize`；`a52_frame` 加桥接守卫与帧计数；`a52_init`/`a52_free` 初始化/释放桥接状态；正常路径代码逐行搬迁，输出不变 |
| `liba52/a52_internal.h` | 桥接状态字段、阶段常量、拆分函数与捕获原型、`A52_BRIDGE_TEST` 观察点声明 |
| `liba52/bridge.c` | 新增：CRC、左端点捕获、`a52_bridge_frame` 暂存与公式、`a52_bridge_block` 排出/合成/混音/bias、测试观察点 |
| `tests/bridge_contract.c` | 新增：spectral/playout/lifecycle 三组共 9 个用例、1401 项检查，无 main |
| `tools/gen_bridge_material.c` | 新增：C 素材生成程序 |
| `task_support/run.sh` | target 模式增加生成器构建/运行；测试日志改为构建树内文件以兼容受限沙箱；其余构建/门禁不变 |
| `docs/bridge.md` | 本文档 |

工作区上界：桥接暂存结构约 111 KB（6×256 左端点在状态内约 6 KB、
12×6×256 补块谱与 6×6×256 未来块谱），私有解析状态在
`a52_bridge_frame` 返回前释放；同一时刻只保存“这一次未来帧 +
端点 + 解码器状态”，不重放录音、不累计整条音轨。
