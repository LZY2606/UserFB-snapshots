internal/verify 提供 LayerEvidence{EncodedDigest, DiffID v1.Hash; EncodedBytes, DecodedBytes int64}、LayerSequenceReport{Layers []LayerEvidence; RootFingerprint string} 及 VerifyLayerSequence([]v1.Descriptor, []v1.Hash, func(v1.Hash)(io.ReadCloser,error), int64, int64)(LayerSequenceReport,error)，两个 int64 分别是每层和全链的解码上限。
固定消费者在 fixed_probe.go.in，测试执行时会通过真实公开入口校验结果。
RootFingerprint 非空值统一为 sha256:<64位小写十六进制>，与 v1.Hash.String() 一致。
