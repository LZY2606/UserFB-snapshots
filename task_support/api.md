atom.Mp4Reader 新增 QueryDisplayGeometry(trackID uint32, descriptionIndex uint32)(DisplayGeometry,error)，描述编号从1开始。atom.RationalPoint 的 X/Y 为 *big.Rat，DisplayGeometry.Corners 为 [4]RationalPoint，按编码域左上、右上、右下、左下排列。其余裁口、包围框、来源字段可自行命名。
固定消费者在 fixed_probe.go.in，测试执行时会通过真实公开入口校验结果。
