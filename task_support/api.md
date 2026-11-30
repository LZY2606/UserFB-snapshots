新增 WithTailCues() BlockWriterOption。沿用 NewSimpleBlockWriter，TrackDescription 与 Write/Close，不增加另一个封装入口。
固定消费者在 fixed_probe.go.in，测试执行时会通过真实公开入口校验结果。
最后一轨 Close 返回前完成一次 onFatal 通知。重复关闭同步返回所保存的错误，不再发通知。
