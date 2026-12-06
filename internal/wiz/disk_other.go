//go:build !darwin && !linux

package wiz

// DiskUsage is unsupported on this platform; the preview treats space as
// sufficient and real write failures still drive rollback.
func DiskUsage(path string) (total, available uint64, err error) {
	return 0, 0, nil
}
