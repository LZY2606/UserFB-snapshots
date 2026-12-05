// Copyright 2026 Google LLC.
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

//go:build linux
// +build linux

package safeopen

import (
	"errors"
	"os"
	"path"
	"sync"
	"syscall"

	"golang.org/x/sys/unix"
)

// openat2BackendFunc opens file relative to dfd through the openat2 backend.
type openat2BackendFunc func(dfd int, file string, flag int, perm os.FileMode, resolveHow uint64) (int, error)

// legacyBackendFunc opens file relative to dfd by walking components one at a time.
type legacyBackendFunc func(dfd int, file string, flag int, perm os.FileMode) (int, error)

// The openat2(2) capability is probed lazily, exactly once, and only inside a
// temporary root created by this package. No host-supplied tree is ever read.
var (
	openat2ProbeOnce sync.Once
	openat2ProbeOK   bool
	openat2ProbeErr  error
)

// Seams between the production routing logic and the concrete system calls.
// Production wiring uses the real implementations; the restricted-open
// regression may temporarily substitute controlled doubles and must restore
// the originals in its test cleanup.
var (
	openat2BackendFn openat2BackendFunc = openFileImplBeneath
	legacyOpenFn     legacyBackendFunc  = openFileImplLegacy
	unixOpenatFn                        = unix.Openat
	unixCloseFn                         = unix.Close
)

// Backend attribution counters, inspected by the restricted-open regression to
// verify which backend actually served each call.
var (
	openat2BackendCalls int
	legacyBackendCalls  int
)

// probeOpenat2InTempRoot determines whether openat2 with RESOLVE_BENEATH is
// usable. Every probe artifact lives in a fresh temporary root created here;
// the root is removed before returning.
func probeOpenat2InTempRoot() (bool, error) {
	root, err := os.MkdirTemp("", "safeopen-openat2-probe-")
	if err != nil {
		return false, err
	}
	defer os.RemoveAll(root)

	if err := os.WriteFile(path.Join(root, "probe"), nil, 0o600); err != nil {
		return false, err
	}

	dfd, err := unix.Open(root, os.O_RDONLY|unix.O_DIRECTORY, 0)
	if err != nil {
		return false, err
	}
	defer unix.Close(dfd)

	fd, err := unix.Openat2(dfd, "probe", &unix.OpenHow{
		Flags:   uint64(os.O_RDONLY),
		Resolve: unix.RESOLVE_BENEATH,
	})
	if err != nil {
		return false, err
	}
	_ = unix.Close(fd)
	return true, nil
}

func openat2CapabilitySupported() bool {
	openat2ProbeOnce.Do(func() {
		openat2ProbeOK, openat2ProbeErr = probeOpenat2InTempRoot()
	})
	return openat2ProbeOK
}

// isOpenat2UnavailableErrno reports whether err means the openat2 backend
// itself cannot be used (as opposed to a working backend refusing one specific
// resolution).
func isOpenat2UnavailableErrno(err error) bool {
	var errno syscall.Errno
	if !errors.As(err, &errno) {
		return false
	}
	switch errno {
	case syscall.ENOSYS, syscall.EOPNOTSUPP: // Linux aliases ENOTSUP to EOPNOTSUPP.
		return true
	}
	return false
}

// selectLegacyBackend is the pure production routing decision. A successful
// openat2 call always stays on openat2; when the capability probe says the
// backend is unavailable the legacy backend takes over. With a working backend,
// only an explicit "unsupported" errno triggers a fallback; an explicit refusal
// such as ELOOP, EXDEV, EPERM or EINVAL is returned to the caller instead of
// being silently retried with different path-walking semantics.
func selectLegacyBackend(probeSupported bool, openat2Err error) bool {
	if openat2Err == nil {
		return false
	}
	if !probeSupported {
		return true
	}
	return isOpenat2UnavailableErrno(openat2Err)
}

// routeOpenFile executes one open against the injected backends. The boolean
// reports whether the legacy fallback actually served the request. A nil error
// always carries a descriptor that the caller wraps with os.NewFile (which is
// never a nil handle), so a nil handle and a nil error can never reach a caller.
func routeOpenFile(probeSupported bool, dfd int, file string, flag int, perm os.FileMode,
	resolveHow uint64, primary openat2BackendFunc, fallback legacyBackendFunc) (int, bool, error) {
	fd, err := primary(dfd, file, flag, perm, resolveHow)
	if err == nil {
		return fd, false, nil
	}
	if !selectLegacyBackend(probeSupported, err) {
		return 0, false, err
	}
	fd, err = fallback(dfd, file, flag, perm)
	return fd, true, err
}

func openFileImplBeneathFirst(dfd int, file string, flag int, perm os.FileMode, resolveHow uint64) (int, error) {
	if forceLegacyMode || !openat2CapabilitySupported() {
		fd, err := legacyOpenFn(dfd, file, flag, perm)
		legacyBackendCalls++
		return fd, err
	}

	fd, fellBack, err := routeOpenFile(true, dfd, file, flag, perm, resolveHow, openat2BackendFn, legacyOpenFn)
	if err != nil {
		return 0, err
	}
	if fellBack {
		legacyBackendCalls++
	} else {
		openat2BackendCalls++
	}
	return fd, nil
}

// resetOpenat2ProbeForTesting clears the cached capability probe so the next
// call re-probes inside a fresh temporary root.
func resetOpenat2ProbeForTesting() {
	openat2ProbeOnce = sync.Once{}
	openat2ProbeOK = false
	openat2ProbeErr = nil
}

func resetBackendCountersForTesting() {
	openat2BackendCalls = 0
	legacyBackendCalls = 0
}
