//go:build aix || darwin || dragonfly || freebsd || linux || netbsd || openbsd || solaris
// +build aix darwin dragonfly freebsd linux netbsd openbsd solaris

package internal

import (
	"os"
	"syscall"
)

// Fileinfo returns syscall fields from a FileInfo object.
func Fileinfo(fi os.FileInfo) (uid, gid int) {
	if fi == nil {
		return -1, -1
	}
	stat := fi.Sys().(*syscall.Stat_t)
	return int(stat.Uid), int(stat.Gid)
}

func fixRootDirectory(p string) string {
	return p
}

// FileIdentity returns a stable identity for a file that survives in-place
// rewrites (such as a SQLite WAL checkpoint) but changes when the file is
// deleted and recreated. On Unix this is the inode number.
func FileIdentity(fi os.FileInfo) (id uint64, ok bool) {
	if fi == nil {
		return 0, false
	}
	stat, ok := fi.Sys().(*syscall.Stat_t)
	if !ok {
		return 0, false
	}
	return stat.Ino, true
}
