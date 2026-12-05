目标入口是 include/exhaleDecl.h 的 C linkage 函数：

```cpp
EXHALE_DECL int exhaleSetShortGroupingRdo(ExhaleEncAPI*, double lambda);
```

只在初始化前设置。lambda=0关闭；其他值必须有限且在[1e-8,1]。上游 ExhaleEncAPI 的原方法继续工作。模式只支持48kHz/双声道或单声道/1024帧长/bitrate mode 3/无SBR；使用原噪声填充配置但不将其作为物理谱误差的额外合成噪声，D只评价传输量化谱的确定性重建。开启模式的短窗禁用MS与预测立体声，仍可用common_window共享分组和原TNS同步规则；长窗保持原工具选择。

SfbQuantizer::initQuantMemory 建表 m_lutSfNorm[s]=2^(-s/4)，m_lutXExp43[q]=q^(4/3)。因此物理单位的带符号反量化为 sign*q^(4/3)*2^(s/4)，q=0时重建为0。s是量化器内部实际传输对应的尺度索引，若从AU中读回，需撤销writer的全局偏移，使其与量化器索引一致。不能用内部归一化域的SSE代替题面物理短窗的D。

逆TNS使用本候选实际发出的量化ParCor系数恢复LP系数，并沿相反滤波运算重建滤波前谱；范围、方向、系数精度和窗口由本候选语法决定，不使用未量化的LPC系数。独立测试可查常量表，但不得调用生产代价函数或生产逆滤波来计算期望。补充可手算的小阶滤波对照，说明整数舍入与浮点误差容差。

用仅在测试构建打开的只读观察器披露每候选的掩码、分组长度、物理TNS窗口、量化谱、符号和尺度、D、完整AU字节数及赢家；接口形状由实现决定并写入README。允许测试控制枚举顺序，控制项不进入正常公开编码ABI。候选历史必须同时保留数组内容与指针归属，不能浅拷贝后共写原来的上下文内存。

tests/grouping_cases.cc 不定义main；用task_cases/task_case_count注册 partition、tns、decision、history、compat，TASK_CHECK表达实际内容断言。例程 examples/grouping_preview.cc 定义普通main，运行 `.task-build/grouping_preview .task-build`，输出 grouping-preview.asc 与 grouping-preview.au（每AU四字节小端长度后紧跟payload），至少20个AU；输出一行 `GROUPING_PREVIEW aus=N short_frames=S novel_masks=M PASS`，N>=20、S>=1、M>=1，三项要从真实编码记录计算。短窗与非旧表赢家需来自非零真实PCM，测试可以另用可控谱证明精确的单窗TNS资格和赢家。

Implementation notes (this delivery)
------------------------------------

* The public entry point is `exhaleSetShortGroupingRdo()` (declared in
  `include/exhaleDecl.h`). It is only accepted before `exhaleInitEncoder()`;
  while enabled, `exhaleInitEncoder()` rejects anything other than 48 kHz,
  1024-sample frames, no SBR, mono/stereo and bit-rate mode 3.
* An eight-short frame evaluates all 128 seven-bit masks
  (`ExhaleEncoder::shortGroupingRdoFrame`). Every candidate starts from one
  identical pre-grouping snapshot; the entropy coder, bit-stream writer,
  spectral/temporal/bit/gap-filler/quantizer/stereo and linear-predictor
  components provide `snapshotState()`/`restoreState()` so the 128 trial
  encodings cannot advance any frame-to-frame history. Only the winner is
  re-encoded once and committed.
* M/S and predictive stereo are disabled for the searched frame; both channels
  keep `common_window`, the common grouping and the existing common TNS
  synchronization rules, and are evaluated on their original left/right MDCT.
* Short-window TNS is probed only for length-1 groups; the internal TNS filter
  storage was widened to eight so every physical window can be eligible.
* The physical-unit reconstruction uses `sign * q^(4/3) * 2^(s/4)` where `s`
  is the internal quantizer scale index; the inverse TNS uses
  `quantTnsToLpCoeffs()` on the transmitted quantized coefficients with the
  same fixed-point rounding as `applyTnsToWinGroup()`. Coefficients above
  `max_sfb` are reconstructed as zero. The candidate AU length is the complete
  `createAudioFrame()` result, so it includes byte alignment and any
  AudioPreRoll extension.
* The observation structures live in `src/lib/groupRdo.h`; they are read-only
  test/inspection support and are not part of the public ABI. The public
  `exhaleGetShortGroupingResult()` exposes the winner mask and its legacy/
  novel classification for the preview example.
* With lambda 0 the new code is never reached and the bit-stream is byte
  identical to the unmodified encoder (verified against a pristine build).
