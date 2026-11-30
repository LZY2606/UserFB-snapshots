提供 NewFloatDecoder(io.Reader)(*FloatDecoder,error)、(*FloatDecoder).ReadPlanar(left,right []float32)(int,error) 以及 Overloads()[2]uint64。两个输出槽容量不同返回错误且不消费，长度零不推进。固定探针按原解码器整数换算核对真实 PCM。
固定消费者在 fixed_probe.go.in，测试执行时会通过真实公开入口校验结果。
