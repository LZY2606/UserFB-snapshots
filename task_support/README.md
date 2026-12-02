# 本地检查

`bash task_support/run.sh baseline` 运行原测试，`bash task_support/run.sh target` 需要新增 `spectral_report_test.go` 并联跑原测试。

在 `mp3` 包实现 `func TestSpectralReport(t *testing.T)`，导入 `github.com/hajimehoshi/go-mp3/task_support/taskcheck`。在该函数内使用 `taskcheck.Run(t, func(c *taskcheck.C) { … })`，通过 `c.Check(条件, "失败时的说明")` 记录题面指定的实际内容断言。测试体应各自执行断言并正常返回。脚本以库中已有 runner 的规则核对真实 Go 测试结果、断言和完成记录。

## 时频观测顺序读取入口

新增的顺序读取入口是 `mp3.NewSpectralReader(r io.Reader, observer func(SpectralReport)) *SpectralReader`（见仓库根目录 `spectral.go`，观测点系数与分带能量在 `internal/frame/spectral.go` 的 `Frame.DecodeSpectral` 中计算）：

- 只顺序读一遍源，不 Seek、不扫描整轨；非 `io.Seeker` 的 `io.Reader` 也可使用。
- PCM 与 `NewDecoder` 的输出逐字节一致（始终为 16bit 小端、双声道交错，单声道复制到两个声道）；`NewDecoder` 与既有 `Seek` 行为未改动。
- 每个 granule 在原解码流程中“已反量化、完成 short reorder 与联合立体声还原、尚未 antialias”的系数上，按长块 scalefactor band 或短块 band/window 计算 `sum(x*x)`。
- 报告带具体块类型（`SpectralBlockLong` / `SpectralBlockShort` / `SpectralBlockMixed`）、输出声道（0=左，1=右；单声道两声道报告相同）、绝对 PCM 样本起点 `SampleStart`（每 granule 576 样本）与字节起点 `ByteStart=SampleStart*4`。
- mixed block：低频 0..35 系数走长窗，按 long sfb 0..7 归并；高频走短窗，按实际 reorder 后的索引 `coeff[3*(shortIdx[s]+j)+window]` 分开三个 window（short sfb 3..12）。长/短区间互不重叠，576 个系数恰好各计一次。
- 报告在调用方首次读到该 granule 的 PCM 时才经回调送出，每组仅一次、按 granule 顺序；支持任意小缓冲（含非 4 字节倍数）。报告切片为每 granule 新分配的值副本，不会被后续帧写坏；读取器只保留当前帧 PCM，不保留整条音轨。

## 独立核对程序与向量

`task_support/spectralcheck` 是不共享分带索引代码的独立核对小程序（Go 标准库 + 本模块包），用自带的 ISO 表和索引映射重算全部频带能量、校验分区无重复计数、与 `NewDecoder` PCM 逐字节比对，并与 `testdata/` 下 CC0 的 minimp3/ISO 合规模量参考 PCM 比对。用法与已记录结果见 `task_support/spectralcheck/README.md`；向量来源与覆盖点见 `testdata/README.md`。

`TestSpectralReport` 内还包含一套进程内的独立索引重算与少量硬编码已知值（`spectralGolden`），因此 `bash task_support/run.sh target` 本身即完成题面要求的位置/原 PCM 核对与真实非零频带已知值核对（联合立体声混合块的左右差异、混合块三个短窗的差异均有断言）。
