package store

import (
	"errors"
	"path/filepath"
	"testing"
)

func TestSaveLoadRoundTrip(t *testing.T) {
	path := filepath.Join(t.TempDir(), "state.json")
	s := New(path)
	if got, err := s.Load(); err != nil || got != nil {
		t.Fatalf("empty store: got=%v err=%v", got, err)
	}
	snap := &Snapshot{
		Version:   1,
		ChannelID: "0102030405060708",
		ChainKey:  "00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff",
		NextIndex: 7,
		Skipped:   []SkippedEntry{{Index: 2, MsgKey: "aa"}},
	}
	if err := s.Save(snap); err != nil {
		t.Fatal(err)
	}
	got, err := s.Load()
	if err != nil {
		t.Fatal(err)
	}
	if got.NextIndex != 7 || len(got.Skipped) != 1 || got.Skipped[0].Index != 2 {
		t.Fatalf("loaded snapshot mismatch: %+v", got)
	}
}

func TestSimulatedFailureKeepsOldState(t *testing.T) {
	path := filepath.Join(t.TempDir(), "state.json")
	s := New(path)
	first := &Snapshot{Version: 1, ChannelID: "c1", ChainKey: "k1", NextIndex: 1}
	if err := s.Save(first); err != nil {
		t.Fatal(err)
	}
	s.ArmFailures(2)
	if err := s.Save(&Snapshot{NextIndex: 2}); !errors.Is(err, ErrPersistFailed) {
		t.Fatalf("fail 1 err = %v", err)
	}
	if err := s.Save(&Snapshot{NextIndex: 3}); !errors.Is(err, ErrPersistFailed) {
		t.Fatalf("fail 2 err = %v", err)
	}
	if s.FailuresArmed() != 0 {
		t.Fatalf("armed = %d, want 0", s.FailuresArmed())
	}
	// The durable file is still the first snapshot.
	got, err := s.Load()
	if err != nil {
		t.Fatal(err)
	}
	if got.NextIndex != 1 || got.ChainKey != "k1" {
		t.Fatalf("state changed despite failures: %+v", got)
	}
	// Once the arm is exhausted, writes succeed again.
	if err := s.Save(&Snapshot{Version: 1, ChannelID: "c1", ChainKey: "k2", NextIndex: 4}); err != nil {
		t.Fatal(err)
	}
	got, _ = s.Load()
	if got.NextIndex != 4 {
		t.Fatalf("recovered write = %d", got.NextIndex)
	}
}
