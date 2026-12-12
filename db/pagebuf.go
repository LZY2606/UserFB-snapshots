package db

import "sync"

// pagePool reuses scratch buffers for page reads whose contents are consumed
// immediately (overflow chain pages). A buffer taken from the pool is owned by
// the caller until it is returned with putPageBuffer, and it must not be
// retained after that. Cached b-tree pages keep their own, non-pooled buffers.
var pagePool = sync.Pool{
	New: func() interface{} {
		b := make([]byte, 0, 4096)
		return &b
	},
}

// getPageBuffer returns a buffer of exactly the given length.
func getPageBuffer(length int) []byte {
	bp := pagePool.Get().(*[]byte)
	b := *bp
	if cap(b) < length {
		b = make([]byte, length)
	}
	return b[:length]
}

// putPageBuffer returns a buffer to the pool. Buffers which grew unusually
// large are dropped instead of retained.
func putPageBuffer(b []byte) {
	if b == nil || cap(b) > 1<<20 {
		return
	}
	pagePool.Put(&b)
}
