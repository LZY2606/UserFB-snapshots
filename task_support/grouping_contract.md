目标入口是 include/exhaleDecl.h 的 C linkage 函数：

```cpp
EXHALE_DECL int exhaleSetShortGroupingRdo(ExhaleEncAPI*, double lambda);
```

只在初始化前设置。lambda=0关闭；其他值必须有限且在[1e-8,1]。上游 ExhaleEncAPI 的原方法继续工作。模式只支持48kHz/双声道或单声道/1024帧长/bitrate mode 3/无SBR；使用原噪声填充配置但不将其作为物理谱误差的额外合成噪声，D只评价传输量化谱的确定性重建。开启模式的短窗禁用MS与预测立体声，仍可用common_window共享分组和原TNS同步规则；长窗保持原工具选择。

SfbQuantizer::initQuantMemory 建表 m_lutSfNorm[s]=2^(-s/4)，m_lutXExp43[q]=q^(4/3)。因此物理单位的带符号反量化为 sign*q^(4/3)*2^(s/4)，q=0时重建为0。s是量化器内部实际传输对应的尺度索引，若从AU中读回，需撤销writer的全局偏移，使其与量化器索引一致。不能用内部归一化域的SSE代替题面物理短窗的D。

逆TNS使用本候选实际发出的量化ParCor系数恢复LP系数，并沿相反滤波运算重建滤波前谱；范围、方向、系数精度和窗口由本候选语法决定，不使用未量化的LPC系数。独立测试可查常量表，但不得调用生产代价函数或生产逆滤波来计算期望。补充可手算的小阶滤波对照，说明整数舍入与浮点误差容差。

用仅在测试构建打开的只读观察器披露每候选的掩码、分组长度、物理TNS窗口、量化谱、符号和尺度、D、完整AU字节数及赢家；接口形状由实现决定并写入README。允许测试控制枚举顺序，控制项不进入正常公开编码ABI。候选历史必须同时保留数组内容与指针归属，不能浅拷贝后共写原来的上下文内存。

tests/grouping_cases.cc 不定义main；用task_cases/task_case_count注册 partition、tns、decision、history、compat，TASK_CHECK表达实际内容断言。例程 examples/grouping_preview.cc 定义普通main，运行 `.task-build/grouping_preview .task-build`，输出 grouping-preview.asc 与 grouping-preview.au（每AU四字节小端长度后紧跟payload），至少20个AU；输出一行 `GROUPING_PREVIEW aus=N short_frames=S novel_masks=M PASS`，N>=20、S>=1、M>=1，三项要从真实编码记录计算。短窗与非旧表赢家需来自非零真实PCM，测试可以另用可控谱证明精确的单窗TNS资格和赢家。
