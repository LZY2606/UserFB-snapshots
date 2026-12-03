// Package store persists receiver chain state to disk atomically. A write
// goes to a temp file in the same directory and is renamed over the target,
// so a crash (or the simulated failure used in the demo) can never leave a
// half-written state file behind.
package store

import (
	"encoding/json"
	"errors"
	"os"
	"path/filepath"
)

// ErrPersistFailed is the simulated failure surfaced when FailNext is armed.
var ErrPersistFailed = errors.New("store: simulated persistence failure: state not committed")

// Snapshot is the JSON-serializable receiver state.
type Snapshot struct {
	Version   int            `json:"version"`
	ChannelID string         `json:"channel_id_hex"` // 8 bytes, hex encoded
	ChainKey  string         `json:"chain_key_hex"`  // 32 bytes, hex encoded
	NextIndex uint64         `json:"next_index"`
	Skipped   []SkippedEntry `json:"skipped"`
}

// SkippedEntry is one buffered skipped message key.
type SkippedEntry struct {
	Index  uint64 `json:"index"`
	MsgKey string `json:"msg_key_hex"`
}

// Store saves Snapshots to one file path.
type Store struct {
	path string
	// failNext > 0 means the next failNext Save calls fail without touching
	// the on-disk file. The counter is decremented on each attempted Save.
	failNext int
}

// New creates a store backed by path.
func New(path string) *Store {
	return &Store{path: path}
}

// Path reports the backing file.
func (s *Store) Path() string { return s.path }

// ArmFailures makes the next n Save calls return ErrPersistFailed. Set to 0
// to cancel. Existing state on disk is left untouched in every failure case.
func (s *Store) ArmFailures(n int) { s.failNext = n }

// FailuresArmed reports how many upcoming Saves will fail.
func (s *Store) FailuresArmed() int { return s.failNext }

// Load reads and decodes the state file. A missing file means no state has
// been committed yet and is reported as (nil, nil), not an error.
func (s *Store) Load() (*Snapshot, error) {
	raw, err := os.ReadFile(s.path)
	if errors.Is(err, os.ErrNotExist) {
		return nil, nil
	}
	if err != nil {
		return nil, err
	}
	var snap Snapshot
	if err := json.Unmarshal(raw, &snap); err != nil {
		return nil, err
	}
	return &snap, nil
}

// Save atomically persists snap. When a failure is armed it returns
// ErrPersistFailed before writing anything, so the previous file remains the
// durable state and retrying the same ciphertext later can still succeed.
func (s *Store) Save(snap *Snapshot) error {
	if s.failNext > 0 {
		s.failNext--
		return ErrPersistFailed
	}
	raw, err := json.MarshalIndent(snap, "", "  ")
	if err != nil {
		return err
	}
	dir := filepath.Dir(s.path)
	if err := os.MkdirAll(dir, 0o755); err != nil {
		return err
	}
	tmp, err := os.CreateTemp(dir, ".state-*.tmp")
	if err != nil {
		return err
	}
	tmpName := tmp.Name()
	defer os.Remove(tmpName) // no-op after a successful rename
	if _, err := tmp.Write(raw); err != nil {
		tmp.Close()
		return err
	}
	if err := tmp.Sync(); err != nil {
		tmp.Close()
		return err
	}
	if err := tmp.Close(); err != nil {
		return err
	}
	return os.Rename(tmpName, s.path)
}
