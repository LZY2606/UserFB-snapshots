// Copyright 2026 Google LLC. All Rights Reserved.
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

package proof

import (
	"bytes"
	"errors"
	"fmt"
	"runtime"
	"sync"

	"github.com/transparency-dev/merkle"
)

// Errors reported by CheckpointLedger. They are wrapped with context about the
// offending log, so callers can use errors.Is to distinguish the failure mode.
var (
	// ErrUnknownLog is returned when an update references a log ID that the
	// ledger was not initialized with.
	ErrUnknownLog = errors.New("unknown log ID")
	// ErrStaleExpected is returned when the expected checkpoint of an update
	// does not match the current checkpoint of the log.
	ErrStaleExpected = errors.New("stale expected checkpoint")
	// ErrVersionRegression is returned when an update tries to move a log to a
	// smaller tree size.
	ErrVersionRegression = errors.New("checkpoint size regression")
	// ErrRootConflict is returned when an update keeps the tree size unchanged
	// but presents a different root hash.
	ErrRootConflict = errors.New("conflicting root at the same tree size")
	// ErrInvalidProof is returned when a consistency proof does not verify, or
	// when a checkpoint is malformed.
	ErrInvalidProof = errors.New("invalid consistency proof")
)

// Checkpoint is a trusted, immutable view of a log at a given tree size.
type Checkpoint struct {
	// Size is the number of leaves in the log's Merkle tree.
	Size uint64
	// Root is the root hash of the log's Merkle tree at Size.
	Root []byte
}

// CheckpointUpdate describes a single transition of a log checkpoint, together
// with the consistency proof between the old and the new tree.
type CheckpointUpdate struct {
	// LogID identifies the log this update applies to.
	LogID string
	// Expected is the checkpoint the caller believes is currently trusted.
	Expected Checkpoint
	// Next is the checkpoint the log moves to.
	Next Checkpoint
	// Proof is the RFC 6962 consistency proof between Expected and Next.
	Proof [][]byte
}

// CheckpointLedger tracks trusted checkpoints for a set of logs. All updates in
// a committed batch are verified against each other and the currently trusted
// state, and are then applied atomically.
//
// A CheckpointLedger is safe for concurrent use. Batches submitted by
// concurrent goroutines are linearized in a single observable order: each
// batch is applied entirely or not at all, and the resulting state is as if the
// batches were committed one after another.
type CheckpointLedger struct {
	hasher merkle.LogHasher

	mu      sync.RWMutex
	state   map[string]Checkpoint
	version uint64
}

// NewCheckpointLedger creates a ledger initialized with the given trusted
// checkpoints. The initial checkpoints and their root hashes are copied, so the
// caller may reuse or modify the input map and byte slices afterwards.
//
// The hasher must be the same one used to build the logs the ledger tracks.
func NewCheckpointLedger(hasher merkle.LogHasher, initial map[string]Checkpoint) (*CheckpointLedger, error) {
	if hasher == nil {
		return nil, errors.New("nil Merkle hasher")
	}
	state := make(map[string]Checkpoint, len(initial))
	for id, cp := range initial {
		state[id] = cloneCheckpoint(cp)
	}
	return &CheckpointLedger{hasher: hasher, state: state}, nil
}

// Get returns the currently trusted checkpoint for the given log. The returned
// root hash is a copy owned by the caller.
func (l *CheckpointLedger) Get(id string) (Checkpoint, bool) {
	l.mu.RLock()
	defer l.mu.RUnlock()
	cp, ok := l.state[id]
	if !ok {
		return Checkpoint{}, false
	}
	return cloneCheckpoint(cp), true
}

// CommitBatch atomically verifies and applies a batch of checkpoint updates.
//
// Updates are processed in the order given. An update for a log sees the
// checkpoint produced by earlier updates for the same log in the same batch, so
// a batch may contain consecutive steps of one log. Every update must verify;
// otherwise no part of the batch is committed.
//
// A submission whose Next checkpoint is already the current checkpoint of the
// log is treated as idempotent and is a no-op. A submission that keeps the tree
// size unchanged but presents a different root is reported as
// ErrRootConflict.
//
// The input is deep-copied before verification, so the caller may reuse its
// buffers as soon as CommitBatch returns (or concurrently, as long as it does
// not mutate them while this call is copying them).
func (l *CheckpointLedger) CommitBatch(items []CheckpointUpdate) error {
	if len(items) == 0 {
		return nil
	}
	// Take ownership of every byte slice referenced by the batch up front. This
	// keeps the verification and any committed state independent of the
	// caller's buffers.
	updates := make([]ownedUpdate, len(items))
	for i, item := range items {
		updates[i] = ownedUpdate{
			logID:    item.LogID,
			expected: cloneCheckpoint(item.Expected),
			next:     cloneCheckpoint(item.Next),
			proof:    cloneProof(item.Proof),
		}
	}

	// Verify against a snapshot outside of the state lock. User-provided
	// callbacks (the LogHasher) are therefore never invoked while the ledger is
	// locked, and concurrent readers are not blocked by verification.
	for {
		l.mu.RLock()
		base := cloneState(l.state)
		version := l.version
		l.mu.RUnlock()

		staged, err := l.verifyBatch(base, updates)
		if err != nil {
			return err
		}
		if len(staged) == 0 {
			// Every update was already reflected in the snapshot: an idempotent
			// batch, which is a no-op regardless of concurrent commits.
			return nil
		}

		l.mu.Lock()
		if l.version != version {
			// Another batch committed since the snapshot was taken. Discard the
			// verification result and try again against the new state.
			l.mu.Unlock()
			runtime.Gosched()
			continue
		}
		for id, cp := range staged {
			l.state[id] = cp
		}
		l.version++
		l.mu.Unlock()
		return nil
	}
}

// ownedUpdate is a CheckpointUpdate with all referenced bytes owned by the
// ledger's commit operation.
type ownedUpdate struct {
	logID    string
	expected Checkpoint
	next     Checkpoint
	proof    [][]byte
}

// verifyBatch verifies all updates against base, letting each update observe
// the checkpoints staged by earlier updates for the same log. It returns only
// the checkpoints that need to be committed.
func (l *CheckpointLedger) verifyBatch(base map[string]Checkpoint, updates []ownedUpdate) (map[string]Checkpoint, error) {
	staged := make(map[string]Checkpoint)
	for _, u := range updates {
		current, ok := staged[u.logID]
		if !ok {
			current, ok = base[u.logID]
			if !ok {
				return nil, fmt.Errorf("log %q: %w", u.logID, ErrUnknownLog)
			}
		}
		if err := l.verifyUpdate(u, current); err != nil {
			return nil, err
		}
		if !checkpointsEqual(current, u.next) {
			// Store a copy so that committed state owns its bytes.
			staged[u.logID] = cloneCheckpoint(u.next)
		}
	}
	return staged, nil
}

// verifyUpdate checks a single update against current, the effective
// checkpoint for its log.
func (l *CheckpointLedger) verifyUpdate(u ownedUpdate, current Checkpoint) error {
	// An update whose target is already the trusted checkpoint is a replay.
	// This check intentionally precedes the expected-checkpoint check: retrying
	// a previously committed update must be idempotent even though its Expected
	// field is now stale.
	if checkpointsEqual(current, u.next) {
		return nil
	}
	if !checkpointsEqual(current, u.expected) {
		return fmt.Errorf("log %q: %w: expected size %d, current size %d",
			u.logID, ErrStaleExpected, u.expected.Size, current.Size)
	}
	if u.next.Size < current.Size {
		return fmt.Errorf("log %q: %w: next size %d, current size %d",
			u.logID, ErrVersionRegression, u.next.Size, current.Size)
	}
	if u.next.Size == current.Size {
		// Sizes match but the roots differ, which checkpointsEqual would have
		// reported as equal otherwise.
		return fmt.Errorf("log %q: %w: size %d", u.logID, ErrRootConflict, u.next.Size)
	}
	if got, want := len(u.next.Root), l.hasher.Size(); got != want {
		return fmt.Errorf("log %q: %w: next root size %d, want %d",
			u.logID, ErrInvalidProof, got, want)
	}

	// There is no consistency proof from an empty tree: any non-empty tree is
	// trivially an extension of it. The empty checkpoint commits to nothing.
	if u.expected.Size == 0 {
		return nil
	}
	if got, want := len(u.expected.Root), l.hasher.Size(); got != want {
		return fmt.Errorf("log %q: %w: expected root size %d, want %d",
			u.logID, ErrInvalidProof, got, want)
	}
	if err := VerifyConsistency(l.hasher, u.expected.Size, u.next.Size, u.proof, u.expected.Root, u.next.Root); err != nil {
		return fmt.Errorf("log %q: %w: %v", u.logID, ErrInvalidProof, err)
	}
	return nil
}

func checkpointsEqual(a, b Checkpoint) bool {
	return a.Size == b.Size && bytes.Equal(a.Root, b.Root)
}

func cloneCheckpoint(cp Checkpoint) Checkpoint {
	if cp.Root == nil {
		return Checkpoint{Size: cp.Size}
	}
	root := make([]byte, len(cp.Root))
	copy(root, cp.Root)
	return Checkpoint{Size: cp.Size, Root: root}
}

func cloneProof(proof [][]byte) [][]byte {
	if proof == nil {
		return nil
	}
	out := make([][]byte, len(proof))
	for i, h := range proof {
		if h == nil {
			continue
		}
		out[i] = make([]byte, len(h))
		copy(out[i], h)
	}
	return out
}

func cloneState(state map[string]Checkpoint) map[string]Checkpoint {
	out := make(map[string]Checkpoint, len(state))
	for id, cp := range state {
		out[id] = cloneCheckpoint(cp)
	}
	return out
}
