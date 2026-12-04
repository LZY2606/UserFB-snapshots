package web

import "fmt"

func errInvalidStep(mode string) error {
	return fmt.Errorf("未知单步模式 %q，可选 into/over/out/run", mode)
}
