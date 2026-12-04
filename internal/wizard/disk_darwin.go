package wizard

import (
	"syscall"
)

// diskFreeBytes returns the number of bytes available to an unprivileged
// process on the filesystem containing path. Returns -1 when the platform
// does not expose the information.
func diskFreeBytes(path string) int64 {
	var st syscall.Statfs_t
	if err := syscall.Statfs(path, &st); err != nil {
		return -1
	}
	return int64(st.Bavail) * int64(st.Bsize)
}
