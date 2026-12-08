// Copyright 2012 The LevelDB-Go and Pebble Authors. All rights reserved. Use
// of this source code is governed by a BSD-style license that can be found in
// the LICENSE file.

package base

import "fmt"

// A DiskFileNum identifies a file or object with exists on disk.
type DiskFileNum uint64

// String implements fmt.Stringer.
func (dfn DiskFileNum) String() string { return fmt.Sprintf("%06d", uint64(dfn)) }

// FileInfo provides some rudimentary information about a file.
type FileInfo struct {
	FileNum  DiskFileNum
	FileSize uint64
}
