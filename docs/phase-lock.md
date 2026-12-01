# 移调器相位锁定模式（AL_PITCH_SHIFTER_PHASE_LOCK_SOFT）

本目录为 OpenAL Soft 的 `AL_EFFECT_PITCH_SHIFTER` 增加了一个**可选的相位锁定
频谱内核**。它是随本项目使用的局部参数扩展，**不宣称已经成为 OpenAL 标准**，
也没有改动 EAX 路径。默认关闭；从不启用时，旧声音以及粗调/微调行为与上游
1.23.1 的算法逐位一致（`task_support/pitch_baseline.cpp` 与
`task_support/baseline.cpp` 持续守护这条基线）。

## 新增参数（`include/AL/efx.h`）

| 常量 | 值 | 类型 | 范围 | 默认 | 含义 |
| --- | --- | --- | --- | --- | --- |
| `AL_PITCH_SHIFTER_PHASE_LOCK_SOFT` | `0x0003` | 整数（`alEffecti`/`alEffectiv`/`alGetEffecti`/`alGetEffectiv`） | `0` 或 `1` | `0` | 相位锁定开关 |
| `AL_PITCH_SHIFTER_TRANSIENT_THRESHOLD_SOFT` | `0x0004` | 浮点（`alEffectf`/`alEffectfv`/`alGetEffectf`/`alGetEffectfv`） | 有限浮点数 `[0,2]` | `0.5` | 谱通量瞬态重置阈值；`0` 表示关闭瞬态重置 |

`alGetEnumValue("AL_PITCH_SHIFTER_PHASE_LOCK_SOFT")` 与
`alGetEnumValue("AL_PITCH_SHIFTER_TRANSIENT_THRESHOLD_SOFT")` 分别返回
`0x0003`、`0x0004`（名称已加入 `alc/alc.cpp` 的 `alcEnumerations` 表）。

错误语义与项目内其它效果参数一致：

- 整数开关取 `0/1` 以外的值、浮点阈值非有限或超出 `[0,2]` →
  `AL_INVALID_VALUE`，且**上一次的合法值保持不变**（校验先于赋值）。
- 用错类型的 getter/setter（例如对 `0x0003` 走 `alEffectf`、对 `0x0004` 走
  `alEffecti`）→ `AL_INVALID_ENUM`，已存合法值不变。

用法示例：

```c
ALuint effect, slot;
alGenEffects(1, &effect);
alEffecti(effect, AL_EFFECT_TYPE, AL_EFFECT_PITCH_SHIFTER);
alEffecti(effect, AL_PITCH_SHIFTER_COARSE_TUNE, 7);   /* 约 +7 半音 */
alEffecti(effect, AL_PITCH_SHIFTER_FINE_TUNE, 0);
alEffecti(effect, AL_PITCH_SHIFTER_PHASE_LOCK_SOFT, 1);
alEffectf(effect, AL_PITCH_SHIFTER_TRANSIENT_THRESHOLD_SOFT, 0.5f);

alGenAuxiliaryEffectSlots(1, &slot);
alAuxiliaryEffectSloti(slot, AL_EFFECTSLOT_EFFECT, effect);
/* 之后照常把源的辅助发送接到 slot。 */
```

运行中改参数时，按既有流程在效果对象上 `alEffecti/f` 后，把**同一个效果**重新
赋给**同一个辅助槽**（`alAuxiliaryEffectSloti(slot, AL_EFFECTSLOT_EFFECT,
effect)`）即可。同一类型重新赋值不会重建 `EffectState`，因此输入 FIFO、输出
累加缓冲和播放位置都不会被清空，也不需要重新 `alSourcePlay`。

## 内核与算法约定

生产内核位于 `core/phase_lock.h` / `core/phase_lock.cpp`，类型为
`al::PhaseLock1024`：

```cpp
struct al::PhaseLockBin { float magnitude; float phase; float frequency; };
class al::PhaseLock1024 {
public:
    void reset() noexcept;
    void process(const PhaseLockBin *bins, float ratio, float threshold,
                 std::complex<float> *output) noexcept;
};
```

每次输入/输出都是 513 格（FFT 格 `0..512`，对应 1024 点实 FFT 的 DC 到
Nyquist）。`frequency` 是现有分析给出的、以 FFT 格为单位的瞬时频率
（整数格 + 相位差解卷绕得到的亚格偏差）。`ratio` 直接复用
`PshifterState::update()` 中由粗调 `coarse*100+fine` 经
`2^(cents/1200)` 换算、再量化到 `MixerFrac` 定点并夹在 `[0.5,2]` 的比例
`mPitchShift`。对象工作区全部是固定数组成员，`process()` 与 `reset()`
不分配、不释放堆内存。新对象与 `reset()` 后的行为相同。

每个分析帧（1024 窗、128 步长，与旧路径完全相同的 Hann 窗、前向 FFT、
瞬时频率估计、共轭补全、IFFT 和重叠相加）按以下约定处理：

1. 只处理源格 `1..511`；输出的 DC（格 0）与 Nyquist（格 512）恒为零。
2. 记 `M` 为格 `1..511` 的最大幅值。`M==0` 时输出全零并清空峰轨迹。
3. 有效谱峰：幅值 `>= M*1e-4`，严格大于左邻，且不小于右邻（平台取最左端）。
   没有有效峰时输出全零并清空轨迹。
4. 每个幅值不低于地板 `M*1e-4` 的源格归给**最近**的有效峰；距离相同归编号
   较低（源格较小）的峰。低于地板的源格不贡献。
5. 峰匹配沿本帧源峰编号递增进行，在上一帧尚未被使用的轨迹中选择：源格距离
   `<=3`、瞬时频率距离 `<=1.5` 格；取频率距离最小者，平局取旧峰编号较低者；
   每条旧轨迹最多匹配一个本帧峰。当前峰编号不是永久身份——每帧都用源格
   距离/频率门重新继承。
6. 匹配上的峰，其合成相位沿旧合成峰相位推进
   `2π * 128/1024 * 本帧峰频率 * ratio`，并包回 `[-π,π)`；新生峰从当前
   输入峰相位开始。
7. 瞬态检测在映射与合成之前、与匹配同一帧进行：
   `flux = Σ_{k=1..511} max(0, mag_cur[k]-mag_prev[k]) /
   (Σ_{k=1..511} mag_prev[k] + 1e-12)`。当 `threshold != 0` 且
   `flux > threshold` 时，本帧**所有**峰（包括已匹配的）都改从当前输入
   峰相位开始（匹配/身份仍照常进行，轨迹不清空）。`threshold==0` 关闭该
   重置。上一帧幅值在静音帧也照常更新，因此静音后的第一个有声帧按新生峰
   处理。
8. 每个源格的合成相位 = 所属峰的合成相位 +（本帧该格输入相位 − 本帧峰输入
   相位）。其复数贡献累加到目标格 `floor(k*ratio+0.5)`，只保留目标格
   `1..511`；多个源格落到同一目标格时做**复数相加**（不再是旧路径的幅值
   相加 + 最强频率覆盖）。

随后接回原有的共轭补全、`inverse_fft`、输出 Hann 窗与
`scale = 3/8/1024` 的 OLA 累加、按 `mPos` 旋转的 128 样本块拷贝/清除，
输出延迟与旧路径一致。

## 接入点与设置生效时机

`alc/effects/pshifter.cpp` 中的 `PshifterState` 仍然每个 hop 都执行旧的分析
相位推进（`mLastPhase`）和旧的输出相位累加（`mSumPhase`）以及旧频谱映射，
并把每格 `{magnitude, phase, FreqBin}` 快照进 `mPhaseBins`。仅当
`mPhaseLockEnabled` 为真时，在旧半谱生成之后、共轭补全之前调用
`mPhaseLock.process(...)` 覆盖 `mFftBuffer[0..512]`；关闭时完全使用旧频谱。

设置在 `update()`（混音线程应用待处理属性快照时）锁存到状态成员
`mPhaseLockEnabled / mTransientThreshold / mPitchShift`，同一次
`process()` 调用内完成的所有 hop 都使用同一组设置；而一个 hop 的分析只在
128 个新样本累积完成时才发生，因此跨碎块 render（如 1/7/257/1025 帧分块）
不会把一个未完成的 hop 拆成两套设置。新设置在**下一个完成的分析 hop**
生效。

- 开关发生翻转时只调用 `mPhaseLock.reset()` 重置新内核的峰轨迹/历史幅值；
  `mFIFO`、`mOutputAccum`、`mLastPhase`、`mSumPhase` 全部保留。
- 关闭相位锁定后立即恢复选择旧频谱；旧输出相位从未停止推进，已在 OLA
  累加器/FIFO 中的尾音继续正常排出，分块连续性不受影响。
- 同一辅助槽重新赋同一效果不重建状态（`ALeffectslot::initEffect` 仅在效果
  类型变化时创建新 `EffectState`），所以不会清缓冲、不会重播源。

## 延迟与时间对齐

该 STFT 以 1024 为窗、128 为 hop（8 倍过采样）。初始 `mPos=896`，FIFO 同时
充当输入循环延迟线与输出块队列：前 128 个输出样本为静音；第 `h` 个完成的
分析 hop 产生的 128 样本 OLA 块 `O_h` 被写入旋转区域 `R_{h+1}`，并在之后
累积第 `h+1` 个输入块的同一个分块过程中被复制到输出流的第
`128*(h+1) .. 128*(h+2)-1` 个样本位置。render 组的独立参照按完全相同的
FIFO 旋转、hop 调度、窗口（含与生产一致的 float 取整 Hann 表）、OLA 累加/
清除和块发布顺序逐帧推导，不做任何整数延迟搜索对齐；实测最佳偏移为 0，
稳定段复数/样本误差约 `6e-8`（阈值 `3e-4`）。

此外，效果输出经 `MixSamples` 的增益斜坡进入设备 Dry 总线；整段渲染时斜坡
在前 1024 个输出样本内从 0 线性到目标增益，分块渲染在约第一个 1025 帧块后
收敛。测试在增益稳定之后的区间比较（同时覆盖滑音与脉冲比较区，启动等待
期间持续播放，不丢弃瞬态区），并用每通道最小二乘标量增益计入外部
混音/解码增益（立体声两通道对该居中湿声的拟合增益完全相同）。

## 测试与跑法

契约测试为 `tests/phase_lock_contract.cpp`，配合 `task_support/check.h` 与
`task_support/driver.c`（提供 `main` 和分组驱动），导出
`task_cases` / `task_case_count`，不含自己的 `main`，注册三组共 10 个用例：

- **spectral**：邻域相位保持、碰撞复数抵消（对拍独立双精度逐格参照，复数
  距离容差 `abs 2e-4 + rel 2e-5`）、DC/Nyquist 为零、静音清零、
  `reset()` 与新对象等价。输入帧专门设计为能区分“直接沿用旧算法”“峰按
  下标存相位”“幅值碰撞相加”三种错误实现。
- **tracking**：移动谱峰的一对一继承与手算相位推进、双峰交叉/平局取旧峰
  编号较低者、谱通量超阈值重置（以及 `threshold=0` 关闭）、静音清轨迹后
  新生。
- **render**：48 kHz 立体声浮点 loopback、单声道源、真实辅助槽、零增益
  direct lowpass 隔离干声、关闭限幅与抖动；信号为自生成的非整频点谐波、
  滑音和带静音间隔的短脉冲；测试侧用 float 精度直接 FFT + 独立双精度逐帧
  内核参照 + 相同窗/步长/OLA 推导湿声，计入 FIFO 块延迟与初始混音增益，
  稳定段误差 `<= 3e-4`；整段与 `1/7/257/1025` 帧分块在同一绝对输出帧比较
  （`<= 2e-5`，实测为 0）；在第 1000 帧（`1000 mod 128 == 104`，非 hop
  边界）把锁定从关切到开并重新赋同一槽，参照按“前 1000 样本走旧链、
  第 7 个 hop（样本 1024 完成）起用全新锁定内核”建模，同样达到
  `<= 3e-4`；另有完整的参数 getter/setter/`alGetEnumValue`/错误码/
  失败保留旧值断言，以及锁定与旧路径 PCM 差异和移位后 DFT 峰位置检查。

运行全部验收（配置并构建静态库、编译运行契约目标、运行两个起点基线）：

```sh
bash task_support/run.sh target
```

成功时末尾会打印三个分组的 `GROUP <group> cases=.. checks=.. COMPLETE`
和 `TARGET_COMPLETE cases=10`，随后 `task_support/baseline.cpp` 与
`task_support/pitch_baseline.cpp` 分别输出 `STARTPOINT_OK` 与
`PITCH_STARTPOINT_OK`。只跑起点冒烟可用 `bash task_support/run.sh baseline`。

调试时也可手动编译运行契约目标：

```sh
bash task_support/build.sh
bash task_support/link.sh task_support/driver.c tests/phase_lock_contract.cpp \
    -o .task-build/target
ALSOFT_CONF="$PWD/task_support/alsoft.conf" .task-build/target
```

## 改动文件

- `include/AL/efx.h`：两个局部参数常量与范围/默认宏。
- `core/effects/base.h`：`EffectProps::Pshifter` 增加 `PhaseLock`、
  `TransientThreshold`。
- `al/effects/pshifter.cpp`：标量/向量 getter/setter、类型与范围校验、
  默认值。
- `alc/alc.cpp`：枚举名表登记两个新名称。
- `core/phase_lock.h`、`core/phase_lock.cpp`：新相位锁定内核（加入
  `CMakeLists.txt` 的 `CORE_OBJS`）。
- `alc/effects/pshifter.cpp`：真实移调路径接入内核、设置锁存与模式切换
  重置。
- `tests/phase_lock_contract.cpp`：契约测试。
- `docs/phase-lock.md`：本文档。

实现、测试、信号与示例仅使用 C++ 与 shell，未引入任何外部包。
