//go:build darwin

package wiz

import "syscall"

// DiskUsage returns total and available bytes for the filesystem containing path.
func DiskUsage(path string) (total, available uint64, err error) {
	var st syscall.Statfs_t
	if err := syscall.Statfs(path, &st); err != nil {
		return 0, 0, err
	}
	bsize := uint64(st.Bsize)
	total = st.Blocks * bsize
	available = st.Bavail * bsize
	return total, available, nil
}
