入口为 bash task_support/run.sh baseline / target，仅使用 C++17 编译器和系统库，无 CMake 配置或网络下载。Linux 使用 pthread/dl/rt，macOS 使用系统 Cocoa/Foundation/IOKit/Security/Accelerate；作者实际运行的是 macOS arm64，未宣称已测试其他平台。三块完整生产模块 juce_core/juce_events/juce_audio_basics 直接编译，AudioTransportSource.cpp 以自身公开头加入单独翻译单元；不编译设备驱动，不打开声卡。四个模块在 LICENSE.md 中明确为ISC许可。

基线使用8192帧可编辑内存源、4096帧后台预读，先输出64帧0.25，再将128..191帧改成-0.5，随后请求192帧。现有路径的源128帧处仍输出0.25。它描述无通知旧接口的缓存现状，不把这个现象冒称已违反原接口保证；要开发的是新编辑通知接口。

新增 task_tests/test_source_edits.cpp 使用 task_support/check.h 的 task_cases/task_case_count，注册 prefetch/resampling/continuity 三组，函数返回int。每个用例通过 TASK_CHECK 检查实际条件后正常返回0。driver.c 也按C++编译。新增生产单元可放task_src/*.cpp，build.sh会全部编译链接到基线和目标程序。基线正常功能与旧缓存现状在目标运行后仍执行；目标必须实际调用新通知，不能把基线现象当成新能力证明。使用真实 JUCE transport、buffering 和 resampling，内存源及调度信号可在测试中构造。

TimeSliceThread.removeTimeSliceClient 已等待正在执行的客户端；可复用这个同步行为，不要求发明新的线程调度器。flushBuffers 会清相位和滤波历史，不能替代连续编辑。

## 新增的源改写通知接口

`juce::AudioTransportSource` 新增 `void notifySourceChanged (juce::Range<int64> sourceFrames)`（完整 Doxygen 见 `modules/juce_audio_devices/sources/juce_AudioTransportSource.h`）。区间以**原始源采样帧**为单位，即传给 `setSource()` 的 `PositionableAudioSource` 的帧坐标，不是设备帧；区间为半开 `[start, end)`，不改变素材长度或采样率，也不做坐标缩放。通知在音频回调之间调用；源数据改写的快照同步由调用方负责。约定改写区间起点不早于 `ceil(q)+2`（`q` = 最近一次定位的源起点 + 此后已交付设备帧数 × 源率/设备率）且整个区间在素材内；空区间或与素材不相交时直接返回。

通知沿 `AudioTransportSource → BufferingAudioSource（后台预读）→ ResamplingAudioSource` 连通：Buffering 层先用 `TimeSliceThread::removeTimeSliceClient(this)` 等待任何在途 `readNextBufferChunk()`/源读取结束（读屏障相交的旧读取其发布也在等待之内），再把环中与区间重叠的槽位用新内容同步重读，并泵一次 `readNextBufferChunk()` 填满预读窗口，随后重新注册客户端；函数返回后旧读取结果不可能再作为有效缓存发布。Resampling 层只重建与自身输入环相交的窗口：比例 ≤1（含 2/3 输出端滤波）直接替换原始输入样本；比例 >1（3/2 预滤波）利用每次填充前保存的滤波器边界检查点重放同一二阶滤波，把受影响的环内滤波样本和 `filterStates` 精确重建。`subSampleOffset` 分数相位、`bufferPos`/`anchorSourceFrame` 与输出端滤波状态保持不变；全程不调用 `flushBuffers()`、`prepareToPlay()`、`releaseResources()`，也不改变播放/定位状态，因此不是 seek，不跳帧、不重播。

测试 `task_tests/test_source_edits.cpp` 通过 `task_support/check.h` 的 `task_cases/task_case_count` 注册 prefetch（含可控读屏障与在途旧读取相交、非对称双声道、直接源与预读路径对比）、resampling（3/2 预滤波的预读与直接输入两条路径、2/3 输出滤波， tight margin 与独立已编辑参照逐样本比对，容差 2e-5）、continuity（分块无关、空/越界通知、无通知播放、显式定位、暂停/恢复、同一区间连续两次编辑）三组共 9 个用例，每个用例用 `TASK_CHECK` 检查实际 PCM 并返回 0，不含 main。无设备播放示例在 `task_example/device_free_source_edit.cpp`（自带 main，故放在 `task_src/` 之外，不会被 build.sh 的 `task_src/*.cpp`  glob 编译；编译/运行命令见文件头注释）。
