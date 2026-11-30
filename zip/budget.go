// Copyright 2024 Google LLC.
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

package zip

import (
	"archive/zip"
	"errors"
	"fmt"
	"io"
)

// Budget specifies the resource limits accepted by ValidateZipBudget.
//
// Entries limits the number of entries that are visible after the security
// mode has been applied. MemberBytes limits the logical size of any single
// non-directory member. TotalBytes limits the sum of the logical sizes of all
// accepted non-directory members.
type Budget struct {
	Entries     uint64
	MemberBytes uint64
	TotalBytes  uint64
}

// BudgetSummary reports the resources accepted by ValidateZipBudget.
type BudgetSummary struct {
	// Entries is the number of accepted entries, including directories.
	Entries uint64
	// Bytes is the total logical size of accepted non-directory members.
	Bytes uint64
}

// ErrBudgetExceeded is returned (possibly wrapped) when an archive does not
// fit within the supplied Budget. Use errors.Is to test for it.
var ErrBudgetExceeded = errors.New("safearchive/zip: archive budget exceeded")

// ValidateZipBudget checks the metadata of the zip archive in r against budget.
//
// Entries are counted only after the configured security mode has been applied,
// matching what a Reader would expose. Directories count towards the entry
// limit but contribute no logical bytes. Members with the same visible name are
// counted each time they occur. The declared uncompressed sizes from the
// central directory are used; no member is opened or decompressed.
//
// This is a pre-check: it does not replace the existing member reading path,
// which remains responsible for verifying the actual number of bytes and the
// CRC of each member. On a budget violation or a metadata read error, a zero
// summary is returned. Budget violations wrap ErrBudgetExceeded, whereas read
// errors preserve their underlying cause.
func ValidateZipBudget(r io.ReaderAt, size int64, mode SecurityMode, budget Budget) (BudgetSummary, error) {
	if r == nil {
		return BudgetSummary{}, errors.New("safearchive/zip: nil archive reader")
	}
	if size < 0 {
		return BudgetSummary{}, fmt.Errorf("safearchive/zip: invalid archive size %d", size)
	}

	zr, err := zip.NewReader(r, size)
	if err != nil {
		return BudgetSummary{}, fmt.Errorf("safearchive/zip: reading archive: %w", err)
	}

	var summary BudgetSummary
	for _, f := range applyMagic(zr.File, mode) {
		if summary.Entries >= budget.Entries {
			return BudgetSummary{}, fmt.Errorf("%w: entry limit %d", ErrBudgetExceeded, budget.Entries)
		}

		if f.FileInfo().IsDir() {
			summary.Entries++
			continue
		}

		memberBytes := f.UncompressedSize64
		if memberBytes > budget.MemberBytes {
			return BudgetSummary{}, fmt.Errorf("%w: entry %q size %d exceeds member limit %d", ErrBudgetExceeded, f.Name, memberBytes, budget.MemberBytes)
		}
		// Subtract instead of adding so the comparison cannot wrap.
		if memberBytes > budget.TotalBytes-summary.Bytes {
			return BudgetSummary{}, fmt.Errorf("%w: total size exceeds limit %d", ErrBudgetExceeded, budget.TotalBytes)
		}

		summary.Entries++
		summary.Bytes += memberBytes
	}

	return summary, nil
}
