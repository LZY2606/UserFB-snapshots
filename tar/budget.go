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

package tar

import (
	"errors"
	"fmt"
	"io"
)

// Budget specifies the resource limits accepted by ValidateTarBudget.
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

// BudgetSummary reports the resources accepted by ValidateTarBudget.
type BudgetSummary struct {
	// Entries is the number of accepted entries, including directories.
	Entries uint64
	// Bytes is the total logical size of accepted non-directory members.
	Bytes uint64
}

// ErrBudgetExceeded is returned (possibly wrapped) when an archive does not
// fit within the supplied Budget. Use errors.Is to test for it.
var ErrBudgetExceeded = errors.New("safearchive/tar: archive budget exceeded")

// ValidateTarBudget reads the tar stream from r and checks it against budget.
//
// Entries are counted only after the configured security mode has been applied
// to them, matching what a Reader would expose. Directories count towards the
// entry limit but contribute no logical bytes. Members with the same visible
// name are counted each time they occur.
//
// No member payload is materialized; entry bodies are streamed and discarded.
// A complete summary is returned only if the whole archive, including the
// final member's declared body and the terminating blocks, was read
// successfully. On a budget violation or an ordinary read error, a zero
// summary is returned. Budget violations wrap ErrBudgetExceeded, whereas read
// errors preserve their underlying cause.
func ValidateTarBudget(r io.Reader, mode SecurityMode, budget Budget) (BudgetSummary, error) {
	if r == nil {
		return BudgetSummary{}, errors.New("safearchive/tar: nil archive reader")
	}

	tr := NewReader(r)
	tr.SetSecurityMode(mode)

	var summary BudgetSummary
	for {
		h, err := tr.Next()
		if err == io.EOF {
			return summary, nil
		}
		if err != nil {
			return BudgetSummary{}, fmt.Errorf("safearchive/tar: reading archive: %w", err)
		}

		if summary.Entries >= budget.Entries {
			return BudgetSummary{}, fmt.Errorf("%w: entry limit %d", ErrBudgetExceeded, budget.Entries)
		}

		var memberBytes uint64
		if h.Typeflag != TypeDir {
			if h.Size < 0 {
				return BudgetSummary{}, fmt.Errorf("safearchive/tar: entry %q has negative size %d", h.Name, h.Size)
			}
			memberBytes = uint64(h.Size)
			if memberBytes > budget.MemberBytes {
				return BudgetSummary{}, fmt.Errorf("%w: entry %q size %d exceeds member limit %d", ErrBudgetExceeded, h.Name, memberBytes, budget.MemberBytes)
			}
			// Subtract instead of adding so the comparison cannot wrap.
			if memberBytes > budget.TotalBytes-summary.Bytes {
				return BudgetSummary{}, fmt.Errorf("%w: total size exceeds limit %d", ErrBudgetExceeded, budget.TotalBytes)
			}
		}

		summary.Entries++
		summary.Bytes += memberBytes

		// Consume the declared body so the next header is correctly aligned.
		// CopyN reports an error unless exactly h.Size bytes were available,
		// which also verifies that the last declared member is complete.
		if _, err := io.CopyN(io.Discard, tr, h.Size); err != nil {
			return BudgetSummary{}, fmt.Errorf("safearchive/tar: reading entry %q: %w", h.Name, err)
		}
	}
}
