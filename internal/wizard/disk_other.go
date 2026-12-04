//go:build !darwin && !linux

package wizard

func diskFreeBytes(_ string) int64 { return -1 }
