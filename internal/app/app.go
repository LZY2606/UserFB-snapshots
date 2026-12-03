// Package app wires the one-way key chain to durable storage and enforces the
// teaching demo's transaction rule: a receive is only published as plaintext
// after GCM authentication succeeds AND the new state is persisted. Any
// persistence failure leaves the in-memory state exactly as it was.
package app

import (
	"crypto/sha256"
	"encoding/hex"
	"errors"
	"fmt"
	"sync"

	"keychaindemo/internal/chain"
	"keychaindemo/internal/store"
)

// ReceiveOutcome is the safe-to-display result of one receive attempt. On
// failure Plaintext fields are empty: unauthenticated bytes are never shown.
type ReceiveOutcome struct {
	OK              bool     `json:"ok"`
	Index           uint64   `json:"index,omitempty"`
	Error           string   `json:"error,omitempty"`
	Code            string   `json:"code,omitempty"`
	PlaintextUTF8   string   `json:"plaintext_utf8,omitempty"`
	PlaintextSHA256 string   `json:"plaintext_sha256,omitempty"`
	FrameSHA256     string   `json:"frame_sha256"`
	ConsumedSkipped bool     `json:"consumed_skipped"`
	Advanced        bool     `json:"advanced"`
	NextIndex       uint64   `json:"next_index"`
	SkippedCount    int      `json:"skipped_count"`
	SkippedIndices  []uint64 `json:"skipped_indices"`
	StateSummary    string   `json:"state_summary"`
	Persisted       bool     `json:"persisted"`
}

// Receiver is a mutex-guarded, persistently backed chain.State.
type Receiver struct {
	mu    sync.Mutex
	state *chain.State
	store *store.Store
}

// NewReceiver constructs a receiver, restoring previously persisted state when
// the store file exists, otherwise starting from rootKey at index 0.
func NewReceiver(channelID, rootKey []byte, st *store.Store) (*Receiver, error) {
	snap, err := st.Load()
	if err != nil {
		return nil, err
	}
	var st0 *chain.State
	if snap == nil {
		st0, err = chain.New(channelID, rootKey)
	} else {
		st0, err = chain.Import(snap.ChannelID, snap.ChainKey, snap.NextIndex,
			importSkipped(snap.Skipped))
	}
	if err != nil {
		return nil, err
	}
	return &Receiver{state: st0, store: st}, nil
}

func importSkipped(in []store.SkippedEntry) []chain.StoredSkipped {
	out := make([]chain.StoredSkipped, 0, len(in))
	for _, e := range in {
		out = append(out, chain.StoredSkipped{Index: e.Index, MsgKeyHex: e.MsgKey})
	}
	return out
}

// Store exposes the backing store so callers can arm simulated failures.
func (r *Receiver) Store() *store.Store { return r.store }

// Status returns counts and skipped indices — never key bytes.
type Status struct {
	NextIndex      uint64   `json:"next_index"`
	SkippedCount   int      `json:"skipped_count"`
	SkippedIndices []uint64 `json:"skipped_indices"`
	Capacity       int      `json:"capacity"`
	Summary        string   `json:"summary"`
}

// Status reports the current receiver state for the UI.
func (r *Receiver) Status() Status {
	r.mu.Lock()
	defer r.mu.Unlock()
	return r.statusLocked()
}

func (r *Receiver) statusLocked() Status {
	return Status{
		NextIndex:      r.state.NextIndex(),
		SkippedCount:   r.state.SkippedCount(),
		SkippedIndices: r.state.SkippedIndices(),
		Capacity:       chain.MaxSkipped,
		Summary:        r.state.Describe(),
	}
}

// frameDigest is shown for every attempt, including rejected frames whose
// plaintext must never be displayed.
func frameDigest(raw []byte) string {
	sum := sha256.Sum256(raw)
	return hex.EncodeToString(sum[:])
}

// classifyError maps chain errors to stable short codes for the UI and tests.
func classifyError(err error) string {
	switch {
	case errors.Is(err, chain.ErrAuthentication):
		return "authentication_failed"
	case errors.Is(err, chain.ErrGapTooLarge):
		return "gap_too_large"
	case errors.Is(err, chain.ErrDuplicate):
		return "duplicate"
	case errors.Is(err, chain.ErrFrameTooSmall), errors.Is(err, chain.ErrMalformedFrame):
		return "malformed_frame"
	case errors.Is(err, store.ErrPersistFailed):
		return "persistence_failed"
	default:
		return "error"
	}
}

// Receive processes one raw teaching frame transactionally.
func (r *Receiver) Receive(raw []byte) ReceiveOutcome {
	r.mu.Lock()
	defer r.mu.Unlock()

	digest := frameDigest(raw)
	out := ReceiveOutcome{FrameSHA256: digest}

	channelID, index, sealed, err := chain.ParseFrame(raw)
	if err != nil {
		return r.failLocked(out, 0, err)
	}
	out.Index = index
	if !equalBytes(channelID, r.state.ChannelID()) {
		return r.failLocked(out, index, fmt.Errorf("app: frame channel id does not match this receiver"))
	}

	// Speculative authentication on a copy: nothing is mutated on failure.
	spec, plaintext, meta, err := r.state.Receive(index, sealed)
	if err != nil {
		return r.failLocked(out, index, err)
	}

	// Authentication succeeded, but nothing is published or committed until
	// the speculative state durably persists.
	chHex, keyHex, next, skipped := spec.Export()
	snap := &store.Snapshot{
		Version:   1,
		ChannelID: chHex,
		ChainKey:  keyHex,
		NextIndex: next,
		Skipped:   make([]store.SkippedEntry, 0, len(skipped)),
	}
	for _, k := range skipped {
		snap.Skipped = append(snap.Skipped, store.SkippedEntry{Index: k.Index, MsgKey: k.MsgKeyHex})
	}
	if err := r.store.Save(snap); err != nil {
		// Do NOT commit. The old state stays live; plaintext is discarded so
		// the same ciphertext can be retried successfully later.
		return r.failLocked(out, index, err)
	}

	// Durable commit point: only now swap state and release plaintext.
	r.state.Commit(spec)
	ptSum := sha256.Sum256(plaintext)
	st := r.statusLocked()
	out.OK = true
	out.PlaintextUTF8 = string(plaintext)
	out.PlaintextSHA256 = hex.EncodeToString(ptSum[:])
	out.ConsumedSkipped = meta.Consumed
	out.Advanced = meta.Advanced
	out.NextIndex = st.NextIndex
	out.SkippedCount = st.SkippedCount
	out.SkippedIndices = st.SkippedIndices
	out.StateSummary = st.Summary
	out.Persisted = true
	return out
}

func (r *Receiver) failLocked(out ReceiveOutcome, index uint64, err error) ReceiveOutcome {
	st := r.statusLocked()
	out.OK = false
	out.Index = index
	out.Error = err.Error()
	out.Code = classifyError(err)
	out.NextIndex = st.NextIndex
	out.SkippedCount = st.SkippedCount
	out.SkippedIndices = st.SkippedIndices
	out.StateSummary = st.Summary
	out.Persisted = false
	return out
}

func equalBytes(a, b []byte) bool {
	if len(a) != len(b) {
		return false
	}
	for i := range a {
		if a[i] != b[i] {
			return false
		}
	}
	return true
}
