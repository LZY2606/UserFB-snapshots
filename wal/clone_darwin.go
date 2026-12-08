// Copyright 2026 The etcd Authors
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

//go:build darwin

package wal

import (
	"syscall"
	"unsafe"
)

// sysCLONEFILEAT is the darwin syscall number behind libc's
// clonefile(2)/clonefileat(2); the syscall package does not export it.
const sysCLONEFILEAT = 462

// atFDCWD tells clonefileat to resolve the path against the current
// working directory.
const atFDCWD = ^uintptr(1) // -2

// cloneFile creates dst as a copy-on-write clone of src, so the copy is
// instant no matter how large src is. dst must not exist yet.
func cloneFile(src, dst string) error {
	srcp, err := syscall.BytePtrFromString(src)
	if err != nil {
		return err
	}
	dstp, err := syscall.BytePtrFromString(dst)
	if err != nil {
		return err
	}
	_, _, errno := syscall.Syscall6(sysCLONEFILEAT,
		atFDCWD,
		uintptr(unsafe.Pointer(srcp)),
		atFDCWD,
		uintptr(unsafe.Pointer(dstp)),
		0, 0)
	if errno != 0 {
		return errno
	}
	return nil
}
