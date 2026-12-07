# AudioTransportSource::notifySourceChanged —— 播放途中原地改写源 PCM 的刷新接口

## 背景

音频剪辑器可能在播放过程中改写一段“还没被听到”的源 PCM。播放链路上的两层缓存
会继续提供旧数据：

```
AudioTransportSource
  └─ ResamplingAudioSource   （可选：重采样 + 抗混叠滤波，内部有输入环形缓冲、
   │                          分数相位 subSampleOffset 和双二阶滤波状态）
  └─ BufferingAudioSource    （4096 帧环形预读缓存 + TimeSliceThread 后台读取，
                              bufferValidStart/End 描述已缓存的源帧区间）
  └─ 调用方的 PositionableAudioSource（有限、可寻址、非循环的单/双声道 float 源）
```

旧接口下没有“源内容已变”的通知：`BufferingAudioSource` 的预读块可能已经把旧数据
放进环形缓存，`ResamplingAudioSource` 也可能已经把旧输入样本拉进自己的缓冲并跑过
预滤波。直接重新 `setSource()`、重新 `prepareToPlay()`、`flushBuffers()`、暂停后
恢复或 `setNextReadPosition()` 都会改变相位/滤波历史或造成跳转，不符合“连续播放、
只换未来内容”的要求。

本任务在真实 JUCE 7.0.10 源码上新增并连通了
`AudioTransportSource::notifySourceChanged(Range<int64> sourceFrames)`，并为
`BufferingAudioSource`、`ResamplingAudioSource` 增加了配套的状态保持式刷新。

## 公共接口

```cpp
namespace juce {

class AudioTransportSource : public PositionableAudioSource,
                             public ChangeBroadcaster
{
public:
    // ...
    /**
        @param sourceFrames  被改写区间，单位是“传给 setSource() 的原始源
                             PositionableAudioSource 的采样帧”，不是设备帧，
                             也不随重采样比例缩放。区间为半开 [start, end)。
                             空区间（或与素材长度不相交）直接返回，什么都不做。
    */
    void notifySourceChanged (Range<int64> sourceFrames);

    /** 阻塞等待 notifySourceChanged 触发的后台重读全部完成（离线渲染/测试用）。 */
    bool waitForSourceChangedRefresh (int timeoutMs = 5000);

    /** 转发 BufferingAudioSource::waitForNextAudioBlockReady（显式定位同步用）。 */
    bool waitForNextAudioBlockReady (const AudioSourceChannelInfo& info, uint32 timeoutMs);
};

}
```

底层配套接口（同一模块内，也可单独使用）：

```cpp
class BufferingAudioSource : public PositionableAudioSource, private TimeSliceClient
{
public:
    void notifySourceChanged (Range<int64> sourceFrames);          // 标记脏区间 + 纪元递增
    void readSourceRangeDirectly (int64 startFrame, int numFrames,
                                  AudioBuffer<float>& destination,
                                  int destinationStartSample);      // 绕过环形缓存/游标直读源
    bool waitForSourceChangedRefresh (int timeoutMs);              // 等脏区间全部重读
    bool hasPendingSourceChanges() const;                          // 是否还有未完成的刷新
};

class ResamplingAudioSource : public AudioSource
{
public:
    void notifySourceChanged (Range<int64> sourceFrames);          // 相位/滤波保持的窗口修复
    void resetPositionTracking (int64 sourceFrame);               // 显式 seek 后重建帧坐标
};
```

## 坐标与调用契约

- 通知区间一律使用**原始源采样帧**坐标（即 `setSource(newSource, ...)` 里那个源的
  帧坐标，也就是 `BufferingAudioSource::getNextReadPosition()` 所在的坐标；当存在
  重采样时，它是 `ResamplingAudioSource` 的**输入**坐标）。素材长度与采样率不变。
- 设最近一次显式定位的源起点为 `q0`（本任务测试中为 0），此后已交付的设备帧数为
  `D`，源率/设备率为 `r = sourceSampleRate / sampleRate`，则当前播放头对应的源位置

  ```
  q = q0 + D * r
  ```

  要求改写区间从 `ceil(q) + 2` 或更后面开始，并且完全落在素材长度内。`+2` 余量
  覆盖线性插值需要的相邻样本以及重采样器向前预取/滤波的少量样本。库对越界区间会
  钳制到 `[0, source->getTotalLength())`，但不保证对已播放区域的改写能追溯生效
  （已经交付的 PCM 按定义保持不动）。
- 改写由调用方自己同步：每次源读取要么看到完整旧快照、要么看到完整新快照；库不修复
  源自身的数据竞争。推荐用法是“先完成内存改写，再调用 `notifySourceChanged()`”。
- 对同一尚未播放区间反复改写时，每次通知都会合并脏区间并触发重读，最终以最后一次
  内容为准。
- 通知设计为在两次音频回调之间调用；`AudioTransportSource` 内部用 `callbackLock`
  与正在进行的回调互斥。它**不**等待后台预读线程空闲，因此预读线程正在读取时调用
  也是安全的（测试用可控读屏障精确复现了这种相交）。

## 刷新语义与内部机制

### 1. BufferingAudioSource：脏区间 + 纪元，旧在途读取不能发布有效缓存

- `notifySourceChanged()` 在 `bufferRangeLock` 下把区间合并进有序、归并的
  `dirtyRanges`，并把单调 `changeEpoch` 加一；随后 `moveToFrontOfQueue()` 唤醒
  后台线程。它**不**改动 `nextPlayPos`（不 seek）。
- 回调拷贝路径 `getNextAudioBlock()` 不再只看单一 `[bufferValidStart,
  bufferValidEnd)`，而是把请求区间与有效窗口求交后，再逐段减去 `dirtyRanges`：
  脏段一律先清零（与原有 cache-miss 静音语义一致），其余段仍从环形缓存按
  `frame % bufferSize` 拷贝。因此即使一个旧的预读块在通知之后才完成发布，其覆盖
  的脏区间也永远不会被当作有效数据拷给回调。
- 后台 `readNextBufferChunk()` 只要发现 `dirtyRanges` 非空，就优先按每片最多
  2048 帧重读第一个脏区间，读到环形缓存的对应槽位。修复块在规划时记录
  `plannedEpoch`；发布时若纪元已变（说明读取期间又有新通知，该块可能对应被取代的
  快照），则**不**清除脏标记，下一轮重新读取；纪元一致才从脏集合中减去已读段，
  集合清空时 `refreshCompleteEvent.signal()` 唤醒等待者。
- 与在途旧读取的同步不依赖睡眠猜顺序：测试中的 `BarrierSource` 在第一次命中目标
  区间的读取里先把旧快照写入环形缓存，然后 `entered.signal()` 并在 `release`
  事件上阻塞；测试线程等到 `entered` 后改写并调用通知（断言
  `hasPendingSourceChanges()==true`），再 `release.signal()`，最后用
  `waitForSourceChangedRefresh()` 等新内容重读完成。

### 2. ResamplingAudioSource：保持分数相位与滤波状态的窗口修复

重采样器在两次回调之间的状态包括：分数相位 `subSampleOffset`、环形读指针
`bufferPos`（对应整数插值头 `headSourceFrame`）、缓冲中尚未消费的输入样本
`[headSourceFrame, nextInputFrame)`，以及（`r > 1` 下采样时）已对预读输入跑过的
双二阶抗混叠滤波状态 `filterStates`。这些状态全部保持，不调用 `flushBuffers()`。

- 新增绝对帧坐标跟踪：每次拉取输入推进 `nextInputFrame`，每次相位回绕推进
  `headSourceFrame`；`prepareToPlay()/flushBuffers()` 归零，显式 seek 时
  `AudioTransportSource::setNextReadPosition()` 在 `flushBuffers()` 之后调用
  `resetPositionTracking(seekSourceFrame)`，保持与 seek 语义一致。
- 下采样 `r = 3/2`（源率高于设备率）时，滤波作用在**输入**上且状态超前于插值头
  约几个样本。刷新时：
  1. 用每通道最近 64 个已滤波样本的 `(绝对帧号, FilterState)` 检查点环，恢复到
     改写起点前一帧 `repairStart - 1` 的滤波状态；
  2. 通过 `BufferingAudioSource::readSourceRangeDirectly()` 从底层源按显式位置
     同步重读 `[repairStart, nextInputFrame)` 的**新原始样本**（绕过环形缓存与
     游标，与后台读用 `BufferingAudioSource::callbackLock` 串行化）；
  3. 把新样本写回重采样环形缓冲的对应槽位，并以恢复的状态按相同的双二阶运算逐样本
     重新滤波、记录检查点。之后正常拉取路径从同一状态继续，轨迹与“一开始就用新
     源播放”的参照链逐样本一致。
- 上采样 `r = 2/3`（源率低于设备率）时，滤波作用在**输出**上，其状态只依赖已经
  交付的输出样本（前缀不受改写影响），因此只把重采样缓冲中与改写区间重叠的原始
  输入样本替换为新内容；输出滤波状态原样保留。
- 若改写区间与重采样器已拉取窗口不相交（`changeStart >= nextInputFrame` 或
  `changeEnd <= headSourceFrame`），重采样器无需本地修复；后续正常拉取经过已失效
  的 Buffering 缓存时自然拿到新内容。

### 3. AudioTransportSource：串联与序列化

- `notifySourceChanged()` 先取 transport `callbackLock`（与回调互斥），把区间
  钳制到原始源长度，然后依次调用
  `bufferingSource->notifySourceChanged()`（预读层失效/重读）和
  `resamplerSource->notifySourceChanged()`（相位/滤波保持修复）。
- 不调用 `setSource()`、不调用任何层的 `prepareToPlay()/releaseResources()`、
  不调用 `flushBuffers()`、不改变播放/暂停状态与位置；因此不是 seek，不会跳过或
  重复输出帧。
- 无 read-ahead（`readAheadBufferSize == 0`）时没有环形缓存，回调直接读源，改写
  在下一次读取自然生效；若同时有重采样，其窗口修复仍通过 `dynamic_cast` 到
  `PositionableAudioSource` 的显式定位-读取-恢复游标路径完成。

## 行为保证与参照验证

测试 `task_tests/test_source_edits.cpp`（由 `task_support/driver.c` 提供 main，
`task_cases/task_case_count` 注册 10 个用例，分三组）用独立参照链核对：

- **prefetch**：信号控制的读屏障竞态；直接源 vs 预读路径的 PCM 逐样本一致；
  非对称双声道（两声道不同改写区间/内容）；同一区间连续两次编辑以最后内容为准。
- **resampling**：源/设备率 `3/2`（预滤波）与 `2/3`（输出端滤波）分别与“先替换好
  未来区间、从相同起点用相同比例播放”的参照链比较：前缀最大误差 ≤ 1e-6，通知后
  PCM 最大绝对误差 ≤ 2e-5（实测三类场景均为 0，即逐样本一致）；不同回调分块
  （统一 64 与 37/27/96/… 碎片调度、总帧数与前缀帧数相同）输出互相一致且与各自
  参照一致。
- **continuity**：ratio 1 长流、16/32/48 等小分块下整条流与预编辑参照完全一致
  （无跳帧/重复）；空区间与越界通知为 no-op；显式 seek 到 6000 再回 0 仍正确；
  无通知播放、`stop()` 淡出块、`start()` 恢复后从帧 192 精确续播。
- 基线程序 `task_support/baseline.cpp` 不调用新接口，继续复现旧缓存现象
  （源 128..191 改为 -0.5 后，输出仍为 0.25），并在 `run.sh target` 末尾照常
  执行、退出码 0，证明旧行为与基线功能未被改变。

## 如何运行

```bash
# 1) 基线：看到原地改写后旧缓存仍在输出（预期 cached_output=0.25）
bash task_support/run.sh baseline

# 2) 目标：编译并运行 task_tests/test_source_edits.cpp，
#    校验三组 GROUP ... COMPLETE 与 TARGET_COMPLETE，最后再跑一遍 baseline
bash task_support/run.sh target

# 3) 无设备播放示例（48k->32k, 3/2 预滤波链路，自带参照比对）
bash task_support/run_example.sh
```

正常 macOS/Linux 环境下直接运行上述命令即可（仅需 C++17 编译器与系统库，无
CMake、无网络）。

> 沙箱备注：本仓库所在的 Seatbelt 沙箱会拒绝裸 `mktemp` 对 macOS 每用户临时目录
> `/var/folders/.../T` 的 `mkstemp`（EPERM），而 `task_support/run.sh` 原本用
> `mktemp` 存放目标程序日志。`run.sh` 已增加回退：`mktemp` 失败时改用可写的
> `$TMPDIR` 探测，再不行自动创建并使用仓库内 `.task-build/tmp`，因此在该沙箱中
> 直接运行 `bash task_support/run.sh target` 即可通过（已在删除 `.task-build`
> 后的全新构建上验证）。若你的沙箱连 `$TMPDIR` 也限制写入，可显式
> `TMPDIR=<仓库内可写目录> bash task_support/run.sh target`。

## 改动文件

- `modules/juce_audio_devices/sources/juce_AudioTransportSource.{h,cpp}`：新增
  `notifySourceChanged()`、`waitForSourceChangedRefresh()`、
  `waitForNextAudioBlockReady()`；seek 时重建重采样帧坐标。
- `modules/juce_audio_basics/sources/juce_BufferingAudioSource.{h,cpp}`：脏区间
  失效/段过滤拷贝、纪元保护的修复发布、后台优先重读、显式直读与刷新等待。
- `modules/juce_audio_basics/sources/juce_ResamplingAudioSource.{h,cpp}`：绝对帧
  坐标跟踪、滤波检查点历史、相位/滤波保持的窗口修复。
- `task_tests/test_source_edits.cpp`：三组 10 个用例（无独立 main）。
- `task_src/playback_example.cpp` + `task_support/run_example.sh`：无设备示例。
- `task_support/run.sh`：仅增加 `mktemp` 失败时的可写临时目录回退（测试逻辑与
  输出校验不变）。
